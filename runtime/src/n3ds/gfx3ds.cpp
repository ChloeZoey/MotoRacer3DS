// citro3d context (docs/notes/30-3ds-port.md, Graphics): see gfx3ds.h.
#include "gfx3ds.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <vector>

#include "runtime.h"
#include "n3ds_shaders_shbin.h"

using rt::fatal;
using rt::log;

extern "C" void C3Di_RenderQueueWaitDone(void);   // citro3d (internal, exported): waits until the GPU queue is idle
// citro3d's context (internal). citro3d 1.7.1 (the container's pinned version): C3D_Context starts with
// its gxCmdQueue_s (source/internal.h), the queue every GX command of a frame goes to.
extern "C" char __C3D_Context[];
extern "C" char __start__[], __exidx_start[];   // 3dsx.ld: start of .text; end of .text + .rodata

namespace n3ds_gfx {

uint16_t morton_x[1024], morton_y[1024];
Stats stats{};
RStats rstats{};
bool cpu_frame_presented = false;
uint64_t game_wait_us = 0;

namespace {

// Colour buffers RGB565 (the game draws a 16-bit 565 back buffer: half the colour bandwidth of RGBA8,
// the same picture); default RGBA8 + D24S8 (RGB565 + D24 only with MOTORACER_3DS_RGB565=1: a hardware GPU hang).
bool rgba8_targets = false;
// The screens' framebuffers (libctru gfx, double-buffered): BGR8 in linear memory by default.
// MOTORACER_3DS_FB565=1: RGB565 (the game's own 16-bit picture; a third less for the display transfers
// to write and the LCDs to read). MOTORACER_3DS_VRAM_FB=1: in VRAM (the transfers then never touch the
// FCRAM the CPU works in).
bool fb565 = false;
uint32_t transfer_flags() {
    return GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
           GX_TRANSFER_IN_FORMAT(rgba8_targets ? GX_TRANSFER_FMT_RGBA8 : GX_TRANSFER_FMT_RGB565) |
           GX_TRANSFER_OUT_FORMAT(fb565 ? GX_TRANSFER_FMT_RGB565 : GX_TRANSFER_FMT_RGB8) |
           GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);
}
bool env_on(const char *k) {
    const char *e = getenv(k);
    return e && *e && *e != '0';
}

bool ready = false, framing = false;
C3D_RenderTarget *targets[3] = {};
DVLB_s *dvlb = nullptr;
shaderProgram_s program;
int u_mapx = -1, u_mapy = -1, u_eye = -1, u_eyc = -1, u_texm = -1, u_dep = -1;
float cur_map[6] = {}, cur_eye[4] = {}, cur_texm[4] = {}, cur_eyc = 0, cur_eyc_min = 0;
bool cur_map_set = false, cur_eye_set = false, cur_texm_set = false, cur_eyc_set = false;
int cur_persp = -1;   // dep.zw: the game's rhw (1) or w = 1 (0); -1 unknown
bool mirror = false;

// Three per-frame arenas, in turn (vertices in the first 3/4, indices in the rest, both allocated
// upwards so consecutive draws' indices are contiguous): one recorded, one replayed by the render thread,
// one drawn by the GPU. `ticket`: the frame that used it last.
constexpr size_t ARENA_BYTES = 2u << 20, ARENA_VTX = ARENA_BYTES / 4 * 3;
constexpr int NARENAS = 3;
struct Arena {
    uint8_t *base = nullptr;
    size_t vtx = 0, idx = ARENA_VTX;
    uint32_t ticket = 0;
};
Arena arenas[NARENAS];
int cur_arena = 0;
bool arena_warned = false;

// draw_quad's vertices: a small arena per executing frame (three in turn; frame_begin has waited for
// the GPU to finish the frame two before).
constexpr size_t QUAD_BYTES = 16u << 10;
uint8_t *quad_mem[NARENAS] = {};
size_t quad_used = 0;
int quad_cur = 0;

// tickets
uint32_t issued_v = 0;                     // recording thread only
std::atomic<uint32_t> done_v{0};           // written by the replaying thread (frame begin)

// render thread
LightLock job_lock;
CondVar job_cv;
void (*job_fn)(void *) = nullptr;          // queued job
void *job_arg = nullptr;
bool job_running = false;
void *running_arg = nullptr;               // the running job's argument
bool async_on = false;
Thread render_thread = nullptr;
bool render_stop = false;                  // exit: the render thread leaves its loop (under job_lock)
volatile bool watchdog_stop = false;
Thread watchdog_thread = nullptr;
uint32_t lost_wakeups = 0;                 // render thread: a queued job found only by a wait's timeout
// Every wait on job_cv has a timeout and re-tests its condition: a wakeup that never arrives (the
// hardware hang "game thread in post, render thread idle", 2026-12-19) costs at most this much instead
// of hanging the game. The render thread counts the jobs it found that way (logged with the GPU stats).
constexpr s64 JOB_WAIT_NS = 20000000;      // 20 ms

constexpr uint32_t CMDBUF_BYTES = C3D_DEFAULT_CMDBUF_SIZE * 8;   // 2 MB: citro3d's one command buffer, for the whole frame
bool cmdbuf_dropping = false;   // cmdbuf_full(): this frame's draws are dropped (reset at frame begin)

uint64_t now_us() { return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000000); }

// ---------- the GX command queue ----------
// citro3d keeps the queue stopped during a frame: every command list (one per C3D_FrameSplit), memory
// fill and display transfer of the frame is only queued, and C3D_FrameEnd runs the lot, so the GPU starts
// when the CPU has built the whole frame. libctru's gxqueue then hands up to three entries at a time to
// GSP and the next ones from the GSP event thread on each completion interrupt (P3D: a command list,
// PSC0: a memory fill, PPF: a display transfer); the last completion calls the queue's callback
// (citro3d's onQueueFinish: the screen swaps of a frame's transfers). The queue holds 32 entries.
gxCmdQueue_s *gxq() { return reinterpret_cast<gxCmdQueue_s *>(__C3D_Context); }

// Start-up check of those internals (after C3D_Init): the queue citro3d made has libctru's 32 entries
// and a callback inside the program's code. If not (another citro3d / libctru than the checked ones,
// CMakeLists.txt), nothing here touches the queue: no callback wrapper, no early submission, no queue
// room checks, queue waits by libctru's gxCmdQueueWait only.
bool queue_ok = false;
void check_queue() {
    const gxCmdQueue_s *q = gxq();
    const uintptr_t cb = reinterpret_cast<uintptr_t>(q->callback);
    queue_ok = q->entries && q->maxEntries == 32 && q->numEntries <= q->maxEntries &&
               cb >= reinterpret_cast<uintptr_t>(__start__) && cb < reinterpret_cast<uintptr_t>(__exidx_start);
    if (queue_ok && env_on("MOTORACER_3DS_NO_QUEUE_HOOKS")) {   // (dev: the fallback, as if the check failed)
        queue_ok = false;
        log("3ds gfx: queue hooks off (MOTORACER_3DS_NO_QUEUE_HOOKS)\n");
    } else if (!queue_ok)
        log("3ds gfx: citro3d's GX queue is not as expected (entries %p, max %u, callback %p, code %p..%p): "
            "early submission and the queue hooks are off\n", static_cast<const void *>(q->entries),
            static_cast<unsigned>(q->maxEntries), reinterpret_cast<const void *>(cb), static_cast<const void *>(__start__),
            static_cast<const void *>(__exidx_start));
    else
        log("3ds gfx: citro3d's GX queue checked (32 entries, callback %p in the code)\n", reinterpret_cast<const void *>(cb));
}

// Our wrapper around citro3d's queue callback: notes which completion it ran for (cb_last = the queue's
// lastEntry then), so a wait for the queue can also wait until citro3d's callback has run (libctru clears
// isRunning before it calls the callback), and the time for the GPU timeline.
void (*c3d_queue_cb)(gxCmdQueue_s *) = nullptr;
std::atomic<uint32_t> cb_last{0};
std::atomic<uint64_t> tl_fin{0};
void queue_cb(gxCmdQueue_s *q) {
    if (c3d_queue_cb) c3d_queue_cb(q);
    tl_fin.store(svcGetSystemTick(), std::memory_order_relaxed);
    cb_last.store(q->lastEntry, std::memory_order_release);
}
void hook_queue_cb() {
    if (!queue_ok) return;
    gxCmdQueue_s *q = gxq();
    if (q->callback == queue_cb) return;
    c3d_queue_cb = q->callback;
    q->callback = queue_cb;
}

// GPU timeline (MOTORACER_GPU_STATS / MOTORACER_PROF): the completion time of every queue entry of a
// frame (GSP event callbacks, on the event thread), so the log can say where the GPU time of a frame
// goes: memory fills, command lists (draws), display transfers, and the gaps between them.
enum TlKind : uint8_t { TL_FILL = 0, TL_FILL1, TL_XFER, TL_LIST, TL_KINDS };
constexpr uint32_t TL_MAX = 64;
uint64_t tl_t[TL_MAX];
uint8_t tl_k[TL_MAX];
std::atomic<uint32_t> tl_n{0};
uint64_t tl_start = 0, tl_end_call = 0;   // ticks: first run of the queue in the frame; C3D_FrameEnd
bool tl_on = false;
void tl_event(void *kind) {
    const uint32_t n = tl_n.load(std::memory_order_relaxed);
    if (n >= TL_MAX) return;
    tl_t[n] = svcGetSystemTick();
    tl_k[n] = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(kind));
    tl_n.store(n + 1, std::memory_order_release);
}
struct TlStats {
    uint32_t frames = 0, ev[TL_KINDS] = {};
    double busy[TL_KINDS] = {}, span = 0, tail = 0, lead = 0, span_max = 0;
} tls;
constexpr double TICK_MS = 1000.0 / SYSCLOCK_ARM11;
// The previous frame's timeline into the window's sums (at frame begin: the queue is idle).
void tl_fold() {
    const uint32_t n = tl_n.load(std::memory_order_acquire);
    const uint64_t fin = tl_fin.load(std::memory_order_relaxed);
    if (tl_start && fin > tl_start) {
        uint64_t prev = tl_start;
        for (uint32_t i = 0; i < n; i++) {
            const uint64_t t = tl_t[i] > prev ? tl_t[i] : prev;
            tls.busy[tl_k[i]] += (t - prev) * TICK_MS;
            tls.ev[tl_k[i]]++;
            prev = t;
        }
        const double span = (fin - tl_start) * TICK_MS;
        tls.span += span;
        if (span > tls.span_max) tls.span_max = span;
        if (tl_end_call && fin > tl_end_call) tls.tail += (fin - tl_end_call) * TICK_MS;
        if (tl_end_call > tl_start) tls.lead += (tl_end_call - tl_start) * TICK_MS;
        tls.frames++;
    }
    tl_n.store(0, std::memory_order_release);
    tl_start = tl_end_call = 0;
}
void tl_init() {
    tl_on = getenv("MOTORACER_GPU_STATS") || getenv("MOTORACER_PROF");
    if (!tl_on) return;
    gspSetEventCallback(GSPGPU_EVENT_PSC0, tl_event, reinterpret_cast<void *>(TL_FILL), false);
    gspSetEventCallback(GSPGPU_EVENT_PSC1, tl_event, reinterpret_cast<void *>(TL_FILL1), false);
    gspSetEventCallback(GSPGPU_EVENT_PPF, tl_event, reinterpret_cast<void *>(TL_XFER), false);
    gspSetEventCallback(GSPGPU_EVENT_P3D, tl_event, reinterpret_cast<void *>(TL_LIST), false);
}

// Early submission (MOTORACER_3DS_EARLY): the queue runs during the frame (kick()), so the GPU draws
// what was built so far while the CPU builds the rest. q_started: the queue was run in this frame.
bool q_started = false;
size_t quad_flushed = 0;
void quad_flush();   // below: draw_quad's vertices written since the last flush, out of the CPU caches

// Waits until the queue has run everything queued and citro3d's callback has run for it.
// (Bounded: a callback that never comes must not hang the game; 20 ms is far beyond the few
// instructions between libctru's isRunning = false and the callback.)
void queue_wait_idle() {
    gxCmdQueue_s *q = gxq();
    gxCmdQueueWait(q, -1);   // (libctru 2.7.0 waits on its own isRunning flag; the argument is unused)
    if (!queue_ok) return;
    if (q->lastEntry != q->numEntries) return;   // not run (nothing to wait for)
    for (int i = 0; i < 1000 && cb_last.load(std::memory_order_acquire) != q->numEntries; i++) svcSleepThread(20000);
}
// Mid-frame: runs and empties the queue (room for more entries, or before C3D_FrameEnd, whose screen
// swap flags must not meet a completion of this frame's earlier entries: the flags are set after its
// transfers are queued, and a queue that finishes in between would swap before the transfer or never).
void queue_drain_midframe() {
    if (!queue_ok) return;
    gxCmdQueue_s *q = gxq();
    if (q->lastEntry == q->numEntries && !q_started) return;
    if (!tl_start) tl_start = svcGetSystemTick();
    gxCmdQueueRun(q);
    queue_wait_idle();
    gxCmdQueueStop(q);
    gxCmdQueueClear(q);
    cb_last.store(0, std::memory_order_release);
    q_started = false;
}
// Before queueing n more entries in a frame: C3D_FrameEnd needs 4 more (its command list, three
// transfers); libctru panics when the 32 entries are full.
void queue_room(uint32_t n) {
    if (!queue_ok) return;
    gxCmdQueue_s *q = gxq();
    if (q->numEntries + n + 4 > q->maxEntries) queue_drain_midframe();
}

// Hang watchdog (hardware debugging): each thread notes the step it is in; if no frame is presented for 10 s
// (loads stall ~3-5 s), sdmc:/3ds/MotoRacer/hang.txt gets both threads' steps (written directly: the log may be stuck).
// Not while the system has the application suspended (HOME Menu, software keyboard, sleep: see the APT
// hook below). A hang inside the render thread's job also writes RENDER_HANG: the next start replays on
// the game thread (sync), as a fallback, until the file is deleted or MOTORACER_3DS_ASYNC=1 forces it on.
volatile const char *stage_game = "start";
volatile const char *stage_render = "idle";
volatile uint32_t frames_out = 0;
volatile bool apt_suspended = false;
#define STAGE(s) (in_render_thread ? stage_render : stage_game) = (s)
thread_local bool in_render_thread = false;
constexpr const char *RENDER_HANG = "sdmc:/3ds/MotoRacer/render_thread_hang.txt";
bool render_hang_seen = false;   // RENDER_HANG exists: the fallback start (no render thread, no early submission)

void watchdog_main(void *) {
    uint32_t last = frames_out;
    int still = 0;
    bool written = false;
    while (!watchdog_stop) {
        svcSleepThread(500000000LL);
        if (watchdog_stop) break;
        if (frames_out != last || apt_suspended) { last = frames_out; still = 0; written = false; continue; }
        if (++still < 20 || written) continue;
        written = true;
        const bool render_stuck = async_on && strcmp(const_cast<const char *>(stage_render), "idle") != 0;
        if (FILE *f = fopen("sdmc:/3ds/MotoRacer/hang.txt", "a")) {
            fprintf(f, "no frame for 10 s after %lu frames: game thread at \"%s\", render thread at \"%s\", async %d, "
                   "job queued %d running %d, lost wakeups %lu\n",
                    static_cast<unsigned long>(frames_out), stage_game, stage_render, async_on ? 1 : 0,
                    job_fn != nullptr, job_running ? 1 : 0, static_cast<unsigned long>(lost_wakeups));
            fclose(f);
        }
        if (render_stuck) {
            if (FILE *f = fopen(RENDER_HANG, "w")) {
                fprintf(f, "the render thread hung at \"%s\" after %lu frames; the next start replays on the game "
                           "thread. Delete this file to try the render thread again.\n",
                        stage_render, static_cast<unsigned long>(frames_out));
                fclose(f);
            }
        }
    }
}

void render_main(void *) {
    in_render_thread = true;
    for (;;) {
        LightLock_Lock(&job_lock);
        while (!job_fn && !render_stop)
            if (CondVar_WaitTimeout(&job_cv, &job_lock, JOB_WAIT_NS) && job_fn) lost_wakeups++;
        if (!job_fn) {   // render_stop
            LightLock_Unlock(&job_lock);
            break;
        }
        void (*fn)(void *) = job_fn;
        void *arg = job_arg;
        job_fn = nullptr;
        job_running = true;
        running_arg = arg;
        CondVar_Broadcast(&job_cv);
        LightLock_Unlock(&job_lock);
        stage_render = "job";
        fn(arg);
        stage_render = "idle";
        LightLock_Lock(&job_lock);
        job_running = false;
        running_arg = nullptr;
        CondVar_Broadcast(&job_cv);
        LightLock_Unlock(&job_lock);
    }
}

// The system suspends the application (HOME Menu, a library applet such as the software keyboard,
// sleep) inside aptMainLoop on the game thread, and citro3d's own APT hook then waits for and clears the
// GPU queue (suspend) and marks all its state dirty (restore): neither may run while the render thread is
// inside citro3d. This hook is registered after citro3d's, so it runs first (libctru calls the newest
// hook first): it lets the render thread finish its frame; nothing new is posted until aptMainLoop
// returns (the game thread is the only poster).
// Bounded (500 ms): a render thread stuck in its frame must not hang the console at HOME / sleep / close.
aptHookCookie apt_cookie;
bool drain_for(uint64_t max_us);
void apt_hook(APT_HookType t, void *) {
    switch (t) {
    case APTHOOK_ONSUSPEND:
    case APTHOOK_ONSLEEP:
    case APTHOOK_ONEXIT:
        apt_suspended = true;
        if (!drain_for(500000))
            log("3ds gfx: apt hook %d: the render thread is still busy after 500 ms (at %s); going on\n", static_cast<int>(t),
                stage_render);
        break;
    case APTHOOK_ONRESTORE:
        after_applet();   // the render thread is idle (drained at suspend)
        apt_suspended = false;
        break;
    case APTHOOK_ONWAKEUP:
        apt_suspended = false;
        break;
    default:
        break;
    }
}

void start_render_thread() {
    LightLock_Init(&job_lock);
    CondVar_Init(&job_cv);
    aptHook(&apt_cookie, apt_hook, nullptr);
    watchdog_thread = threadCreate(watchdog_main, nullptr, 8 * 1024, 0x19, -2, false);
    // New 3DS: on by default. MOTORACER_3DS_SYNC=1 replays on the game thread; so does a start after the
    // watchdog saw the render thread hang (RENDER_HANG), unless MOTORACER_3DS_ASYNC=1 forces it on.
    // (The render thread was off for one build after a GPU hang at the first frame on a New 3DS; that hang
    // came with the RGB565 targets, and the thread then had a race: a frame slot rewritten while its
    // replay still ran, see d3d_c3d.cpp render().)
    const bool force = getenv("MOTORACER_3DS_ASYNC") && *getenv("MOTORACER_3DS_ASYNC") != '0';
    if (getenv("MOTORACER_3DS_SYNC") && *getenv("MOTORACER_3DS_SYNC") != '0') {
        log("3ds gfx: render thread off (MOTORACER_3DS_SYNC)\n");
        return;
    }
    if (!force) {
        if (FILE *f = fopen(RENDER_HANG, "r")) {
            fclose(f);
            render_hang_seen = true;
            log("3ds gfx: render thread off: it hung in an earlier run (%s; delete it to retry)\n", RENDER_HANG);
            return;
        }
    }
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    if (!n3ds) { log("3ds gfx: old 3DS: replay on the game thread\n"); return; }
    // Core 2, priority 0x18 (the highest an application thread may take; 0x17 fails), above the audio
    // threads there (0x19, sdl_3ds.cpp): the CD stream's thread takes up to ~13 ms for a block (hardware
    // log: Ogg decoding, SD reads; 75-80 ms when a track opens), which at a higher priority would push a
    // frame's replay past its vblank; the audio queues 100-240 ms, so the render thread's ~4 ms of work
    // per frame (it blocks for the vblank / GPU otherwise) cannot starve it.
    // MOTORACER_3DS_RENDER_PRIO (dev): another priority (0x20 was the first one: below the audio).
    const char *pe = getenv("MOTORACER_3DS_RENDER_PRIO");
    const int prio = pe ? static_cast<int>(strtol(pe, nullptr, 0)) : 0x18;
    render_thread = threadCreate(render_main, nullptr, 32 * 1024, prio, 2, false);
    async_on = render_thread != nullptr;
    log("3ds gfx: render thread %s (priority 0x%x)\n", async_on ? "on core 2 (MOTORACER_3DS_SYNC=1 turns it off)" : "failed: replay on the game thread", prio);
}

// At exit (atexit, registered at init): libctru frees the application and linear heaps and returns to
// the Homebrew Launcher. Our threads' stacks are in that heap, and the GPU must not be reading the arenas
// or writing the framebuffers then: the render thread finishes and ends, the watchdog ends, then citro3d
// and gfx shut down (gfxExit also ends GSP's event thread, which runs the timeline callbacks).
// Bounded: if the render thread or the GPU is stuck after 2 s, shutting citro3d / gfx down would wait
// for it forever: the process ends at once instead (svcExitProcess; the log flushed first).
[[noreturn]] void exit_now(const char *what) {
    log("3ds gfx: exit: %s after 2 s (render thread at %s): ending the process without shutting citro3d down\n", what,
        stage_render);
    fflush(nullptr);
    svcExitProcess();
    for (;;) {}
}
void shutdown() {
    watchdog_stop = true;
    if (async_on && render_thread) {
        if (!drain_for(2000000)) exit_now("the render thread is still busy");
        LightLock_Lock(&job_lock);
        render_stop = true;
        CondVar_Broadcast(&job_cv);
        LightLock_Unlock(&job_lock);
        if (R_SUCCEEDED(threadJoin(render_thread, 2000000000ULL))) threadFree(render_thread);
        render_thread = nullptr;
        async_on = false;
    }
    if (watchdog_thread && R_SUCCEEDED(threadJoin(watchdog_thread, 1000000000ULL))) threadFree(watchdog_thread);
    watchdog_thread = nullptr;
    if (framing) return;   // exit inside a frame on this thread: leave citro3d as it is
    if (!gxCmdQueueWait(gxq(), 2000000000LL)) exit_now("the GPU queue is still running");
    C3Di_RenderQueueWaitDone();
    C3D_Fini();
    gfxExit();
}

uint32_t spread3(uint32_t v) { return (v & 1) | ((v & 2) << 1) | ((v & 4) << 2); }

}  // namespace

void init() {
    if (ready) return;
    ready = true;
    fb565 = env_on("MOTORACER_3DS_FB565");
    const bool vram_fb = env_on("MOTORACER_3DS_VRAM_FB");
    const GSPGPU_FramebufferFormat ff = fb565 ? GSP_RGB565_OES : GSP_BGR8_OES;
    gfxInit(ff, ff, vram_fb);
    log("3ds gfx: framebuffers %s in %s\n", fb565 ? "RGB565" : "BGR8", vram_fb ? "VRAM (MOTORACER_3DS_VRAM_FB)" : "linear memory");
    if (!C3D_Init(CMDBUF_BYTES)) fatal("citro3d: C3D_Init failed");
    check_queue();
    hook_queue_cb();
    tl_init();
    // RGBA8 + D24S8, as the first build that ran on hardware. RGB565 + D24 (less GPU bandwidth) went
    // with a GPU hang at the first frame on a real New 3DS (2026-12-19; fine in Azahar): opt-in only,
    // MOTORACER_3DS_RGB565=1, until a hardware test clears it.
    rgba8_targets = getenv("MOTORACER_3DS_RGB565") == nullptr;
    const GPU_COLORBUF cf = rgba8_targets ? GPU_RB_RGBA8 : GPU_RB_RGB565;
    const GPU_DEPTHBUF df = rgba8_targets ? GPU_RB_DEPTH24_STENCIL8 : GPU_RB_DEPTH24;
    log("3ds gfx: targets %s\n", rgba8_targets ? "RGBA8 + D24S8" : "RGB565 + D24 (MOTORACER_3DS_RGB565)");
    targets[TOP_LEFT] = C3D_RenderTargetCreate(TOP_H, TOP_W, cf, df);
    targets[TOP_RIGHT] = C3D_RenderTargetCreate(TOP_H, TOP_W, cf, df);
    targets[BOTTOM] = C3D_RenderTargetCreate(BOT_H, BOT_W, cf, df);
    if (!targets[0] || !targets[1] || !targets[2]) fatal("citro3d: render targets (VRAM) failed");
    C3D_RenderTargetSetOutput(targets[TOP_LEFT], GFX_TOP, GFX_LEFT, transfer_flags());
    C3D_RenderTargetSetOutput(targets[TOP_RIGHT], GFX_TOP, GFX_RIGHT, transfer_flags());
    C3D_RenderTargetSetOutput(targets[BOTTOM], GFX_BOTTOM, GFX_LEFT, transfer_flags());
    // VRAM is not cleared on hardware (MOTORACER_3DS_GARBAGE: magenta, to see what is shown unwritten)
    const u32 fill = getenv("MOTORACER_3DS_GARBAGE") ? 0xFF00FFFFu : 0x000000FFu;
    C3D_FrameBegin(0);
    for (int s = 0; s < 3; s++) clear(static_cast<Screen>(s), C3D_CLEAR_ALL, fill, 0xFFFFFF);
    C3D_FrameEnd(0);
    for (C3D_RenderTarget *t : targets) t->used = false;

    dvlb = DVLB_ParseFile(reinterpret_cast<u32 *>(const_cast<uint8_t *>(n3ds_shaders_shbin)), n3ds_shaders_shbin_size);
    shaderProgramInit(&program);
    shaderProgramSetVsh(&program, &dvlb->DVLE[0]);
    C3D_BindProgram(&program);
    u_mapx = shaderInstanceGetUniformLocation(program.vertexShader, "mapx");
    u_mapy = shaderInstanceGetUniformLocation(program.vertexShader, "mapy");
    u_eye = shaderInstanceGetUniformLocation(program.vertexShader, "eye");
    u_eyc = shaderInstanceGetUniformLocation(program.vertexShader, "eyc");
    u_texm = shaderInstanceGetUniformLocation(program.vertexShader, "texm");
    u_dep = shaderInstanceGetUniformLocation(program.vertexShader, "dep");
    // depth squeezed into [e, 1 - e] (e = 2^-20: HUD depths 0 and 1/65536 stay apart in 24 bits)
    const float e = 1.f / 1048576.f;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_dep, e, 1.f - 2.f * e, 1.f, 0.f);
    cur_persp = 1;
    set_eye(0, 0, 0, 0);
    set_eye_const(0);
    set_texm(1, 1, 0, 0);

    // The game's D3DTLVERTEX records as they are: (sx, sy, sz, rhw), colour, [specular], (tu, tv)
    C3D_AttrInfo *ai = C3D_GetAttrInfo();
    AttrInfo_Init(ai);
    AttrInfo_AddLoader(ai, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(ai, 1, GPU_UNSIGNED_BYTE, 4);
    AttrInfo_AddLoader(ai, 2, GPU_FLOAT, 2);
    C3D_DepthMap(true, -1.f, 0.f);   // depth buffer = -z / w = d

    for (Arena &a : arenas) {
        a.base = static_cast<uint8_t *>(linearAlloc(ARENA_BYTES));
        if (!a.base) fatal("citro3d: vertex arena (linear memory) failed");
    }
    for (uint8_t *&q : quad_mem) {
        q = static_cast<uint8_t *>(linearAlloc(QUAD_BYTES));
        if (!q) fatal("citro3d: quad arena (linear memory) failed");
    }
    start_render_thread();
    atexit(shutdown);
    if (early_chunk()) log("3ds gfx: early submission: a command list to the GPU every %d draws (MOTORACER_3DS_EARLY=0 turns it off)\n", early_chunk());
    else log("3ds gfx: early submission off\n");
    for (uint32_t i = 0; i < 1024; i++) {
        morton_x[i] = static_cast<uint16_t>((i >> 3) * 64 + spread3(i & 7));
        morton_y[i] = static_cast<uint16_t>(spread3(i & 7) << 1);
    }
    log("3ds gfx: citro3d ready (linear free %u KB, VRAM free %u KB)\n", static_cast<unsigned>(linearSpaceFree() >> 10),
        static_cast<unsigned>(vramSpaceFree() >> 10));
}

C3D_RenderTarget *target(Screen s) { return targets[s]; }

bool targets_rgba8() { return rgba8_targets; }

void clear(Screen s, C3D_ClearBits bits, uint32_t rgba, uint32_t depth) {
    // memory fills write the buffer's own format: RGBA8 words, or 16-bit 565 values
    uint32_t v = rgba;
    if (!rgba8_targets)
        v = ((rgba >> 27) & 0x1F) << 11 | ((rgba >> 18) & 0x3F) << 5 | ((rgba >> 11) & 0x1F);
    queue_room(1);
    C3D_RenderTargetClear(targets[s], bits, v, depth);
}

uint32_t issue() { return ++issued_v; }
uint32_t issued() { return issued_v; }
uint32_t done() { return done_v.load(std::memory_order_acquire); }

void all_done() { done_v.store(issued_v, std::memory_order_release); }

void transfer_begin() {
    STAGE("transfer: waiting for the queue");
    queue_wait_idle();
    cb_last.store(0, std::memory_order_release);   // (C3D_SyncDisplayTransfer clears the finished queue)
}

void transfer_wait() {
    STAGE("transfer: waiting for it to run");
    queue_wait_idle();
    STAGE(in_render_thread ? "transfer: done" : "game code (after a transfer)");
}

void wait_done(uint32_t t) {
    if (t > issued_v || done() >= t) return;
    const uint64_t t0 = now_us();
    for (;;) {
        if (done() >= t) break;
        LightLock_Lock(&job_lock);
        const bool idle = !job_fn && !job_running;
        LightLock_Unlock(&job_lock);
        if (idle) {   // nothing left to start: the GPU only has to finish what was submitted
            STAGE("wait_done: C3Di_RenderQueueWaitDone");
            C3Di_RenderQueueWaitDone();
            STAGE("wait_done: done");
            all_done();
            break;
        }
        svcSleepThread(100000);
    }
    game_wait_us += now_us() - t0;
}

bool async() { return async_on; }

void post(void (*fn)(void *), void *arg) {
    const uint64_t t0 = now_us();
    STAGE("post: waiting for the render thread");
    LightLock_Lock(&job_lock);
    while (job_fn) CondVar_WaitTimeout(&job_cv, &job_lock, JOB_WAIT_NS);
    job_fn = fn;
    job_arg = arg;
    CondVar_Broadcast(&job_cv);
    LightLock_Unlock(&job_lock);
    STAGE("game code (after post)");   // (a stage left at "post: waiting" read as a hang inside post)
    game_wait_us += now_us() - t0;
}

void wait_job(void *arg) {
    if (!async_on) return;
    const uint64_t t0 = now_us();
    STAGE("wait_job");
    LightLock_Lock(&job_lock);
    while ((job_fn && job_arg == arg) || (job_running && running_arg == arg)) CondVar_WaitTimeout(&job_cv, &job_lock, JOB_WAIT_NS);
    LightLock_Unlock(&job_lock);
    STAGE("game code (after wait_job)");
    game_wait_us += now_us() - t0;
}

namespace {
// max_us 0: no limit. false: still busy after max_us.
bool drain_for(uint64_t max_us) {
    if (!async_on) return true;
    const uint64_t t0 = now_us();
    STAGE("drain");
    LightLock_Lock(&job_lock);
    bool idle;
    while (!(idle = !job_fn && !job_running) && (!max_us || now_us() - t0 < max_us))
        CondVar_WaitTimeout(&job_cv, &job_lock, JOB_WAIT_NS);
    LightLock_Unlock(&job_lock);
    STAGE(idle ? "drain: done" : "drain: timed out");
    game_wait_us += now_us() - t0;
    return idle;
}
}  // namespace

void drain() { drain_for(0); }

// MOTORACER_3DS_SHOT=<ms> [<ms> ...] (dev): at the first frame begun after each time (since start), the
// targets as the previous frame left them (the GPU has finished it) are written to
// sdmc:/3ds/MotoRacer/shot_<ms>_<target>.raw: "W H BPP\n" then the de-tiled colour buffer (rows of the
// portrait buffer, RGBA8 as stored / RGB565). Exact pixels, unlike the emulator window (scaled).
// request_shot(tag): the same at the next frame begun, named by the tag (MOTORACER_3DS_SHOT_RACE in
// d3d_c3d.cpp: race frames). scripts/3ds/shot2png.py turns them into PNGs as seen on the screens.
std::atomic<uint32_t> shot_requested{0};
void request_shot(uint32_t tag) { shot_requested = tag; }

void dev_shots() {
    static std::vector<uint32_t> times;
    static size_t next = 0;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (const char *e = getenv("MOTORACER_3DS_SHOT"))
            for (char *end; *e; e = end) {
                const unsigned long v = strtoul(e, &end, 10);
                if (end == e) { end = const_cast<char *>(e) + 1; continue; }
                times.push_back(static_cast<uint32_t>(v));
            }
    }
    uint32_t t;
    if (shot_requested) {
        t = shot_requested;
        shot_requested = 0;
    } else {
        if (next >= times.size()) return;
        const uint64_t ms = svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
        if (ms < times[next]) return;
        t = times[next++];
    }
    static const char *names[3] = {"topl", "topr", "bot"};
    for (int s = 0; s < 3; s++) {
        const C3D_FrameBuf &fb = targets[s]->frameBuf;
        const uint32_t w = fb.width, h = fb.height, bpp = rgba8_targets ? 4 : 2;
        GSPGPU_InvalidateDataCache(fb.colorBuf, w * h * bpp);
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * bpp);
        const uint8_t *src = static_cast<const uint8_t *>(fb.colorBuf);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                memcpy(&out[(static_cast<size_t>(y) * w + x) * bpp], src + static_cast<size_t>(tile_offset(x, y, w)) * bpp, bpp);
        char path[96];
        snprintf(path, sizeof path, "sdmc:/3ds/MotoRacer/shot_%lu_%s.raw", static_cast<unsigned long>(t), names[s]);
        if (FILE *f = fopen(path, "wb")) {
            fprintf(f, "%lu %lu %lu\n", static_cast<unsigned long>(w), static_cast<unsigned long>(h), static_cast<unsigned long>(bpp));
            fwrite(out.data(), 1, out.size(), f);
            fclose(f);
        }
    }
}

void frame_begin(bool sync, uint32_t ticket) {
    init();
    if (framing) return;
    // Vsync pacing only when ahead of the display: a frame that took longer than a refresh goes out at
    // once (C3D_FRAME_SYNCDRAW would always wait for the next vblank, turning 25 fps into 20).
    const uint64_t t0 = now_us();
    static u32 last_vblank = 0;
    STAGE("frame_begin: C3D_FrameSync");
    if (sync && last_vblank && C3D_FrameCounter(0) - last_vblank >= 2) rstats.late++;   // a refresh showed no new frame
    if (sync && C3D_FrameCounter(0) == last_vblank) C3D_FrameSync();
    if (sync) last_vblank = C3D_FrameCounter(0);
    STAGE("frame_begin: C3D_FrameBegin");
    C3D_FrameBegin(0);   // waits for the GPU to finish the previous frame
    hook_queue_cb();     // (once; again if anything replaced it)
    cb_last.store(0, std::memory_order_release);   // the queue is empty now (C3D_FrameBegin cleared it)
    q_started = false;
    if (tl_on) tl_fold();
    {   // the previous frame's citro3d CPU time (begin .. end) and GPU time (submission .. queue finished)
        static bool any = false;
        if (any) {
            const float g = C3D_GetDrawingTime(), c = C3D_GetProcessingTime();
            rstats.gpu_ms += g; rstats.cpu_ms += c; rstats.timed++;
            if (g > rstats.gpu_max) rstats.gpu_max = g;
            if (c > rstats.cpu_max) rstats.cpu_max = c;
        }
        any = true;
    }
    dev_shots();
    STAGE("frame: recording GPU commands");
    if (ticket > 0 && done() < ticket - 1) done_v.store(ticket - 1, std::memory_order_release);
    rstats.sync_wait_us += now_us() - t0;
    framing = true;
    cmdbuf_dropping = false;
    cur_map_set = cur_eye_set = cur_texm_set = cur_eyc_set = false;
    cur_persp = -1;
    quad_cur = (quad_cur + 1) % NARENAS;
    quad_used = 0;
    quad_flushed = 0;
}

// C3D_FrameEnd(0) flushes the CPU data caches over the WHOLE linear heap (40 MB on New 3DS) at every
// frame: a kernel cache operation on every core (it interrupts the game thread too) that also evicts the
// shared L2. Everything the CPU writes for the GPU is flushed where it is written (arenas at hand-over,
// textures after conversion, upload / menu textures, the quad arena below, the readback before its
// transfer; ndsp buffers by DSP_FlushDataCache), so only the command lists are left: GX_CMDLIST_FLUSH
// on every split and at frame end. MOTORACER_3DS_FULL_FLUSH=1 (dev): citro3d's whole-heap flush again.
u8 cmdlist_flags() {
    static const u8 f = getenv("MOTORACER_3DS_FULL_FLUSH") ? 0 : GX_CMDLIST_FLUSH;
    return f;
}

namespace {
void quad_flush() {
    if (quad_used > quad_flushed) GSPGPU_FlushDataCache(quad_mem[quad_cur] + quad_flushed, quad_used - quad_flushed);
    quad_flushed = quad_used;
}
}  // namespace

// MOTORACER_3DS_EARLY (docs/notes/30-3ds-port.md, Pipeline): 0 off; 1 on (a command list every 96
// draws); N > 1: every N draws. Default on, except after a render thread hang (RENDER_HANG: the fallback
// start turns off both; MOTORACER_3DS_EARLY=1 forces it).
int early_chunk() {
    static const int v = [] {
        const char *e = getenv("MOTORACER_3DS_EARLY");
        if (!queue_ok) return 0;   // (check_queue: needs the queue's internals)
        if (!e && render_hang_seen) return 0;
        const int n = e ? atoi(e) : 1;
        return n <= 0 ? 0 : n == 1 ? 96 : n;
    }();
    return v;
}

void split() {
    if (!framing) return;
    queue_room(2);   // this list and a memory fill after it
    quad_flush();
    C3D_FrameSplit(cmdlist_flags());
}

void copy_to_vram(const void *src, void *dst, uint32_t size) {
    if (!framing) return;
    split();   // (room for the copy too)
    GX_TextureCopy(static_cast<u32 *>(const_cast<void *>(src)), 0, static_cast<u32 *>(dst), 0, size, GX_TRANSFER_RAW_COPY(1));
}

void kick() {
    if (!framing || !early_chunk()) return;
    split();
    if (!q_started) {
        q_started = true;
        if (!tl_start) tl_start = svcGetSystemTick();
    }
    // runs what is queued; while the queue is active, libctru starts each later entry as it is added
    gxCmdQueueRun(gxq());
}

namespace {
uint64_t early_wait_us = 0;   // render side: frame end waiting for the early entries
}

void frame_end() {
    if (!framing) return;
    quad_flush();
    if (q_started) {   // early submission: let the queue finish and empty it (see queue_drain_midframe)
        STAGE("frame_end: waiting for the early command lists");
        const uint64_t w0 = now_us();
        queue_drain_midframe();
        early_wait_us += now_us() - w0;
    }
    STAGE("frame_end: C3D_FrameEnd");
    const uint64_t t0 = now_us();
    if (!tl_start) tl_start = svcGetSystemTick();
    tl_end_call = svcGetSystemTick();
    C3D_FrameEnd(cmdlist_flags());
    rstats.frame_end_us += now_us() - t0;
    STAGE(in_render_thread ? "frame_end: done" : "game code (after a synchronous frame)");
    frames_out = frames_out + 1;
    framing = false;
}

bool in_frame() { return framing; }

// libctru's GPUCMD_Add calls svcBreak when the command buffer is full. citro3d's C3D_GetCmdBufUsage is
// only updated at each split; libctru's gpuCmdBufSize - gpuCmdBufOffset is the room left now (words;
// every split moves gpuCmdBuf on and shrinks gpuCmdBufSize). Above 90% the rest of the frame's draws are
// dropped (the remaining few quads, clears and frame end fit easily in the 200 KB left).
namespace {
uint32_t cmdbuf_drop_frames = 0;   // since the last log line
uint64_t cmdbuf_logged_us = 0;
}  // namespace
bool cmdbuf_full() {
    if (!framing) return false;
    if (cmdbuf_dropping) return true;
    const float live = 1.f - static_cast<float>(gpuCmdBufSize - gpuCmdBufOffset) / (CMDBUF_BYTES / 4);
    const float used = std::max(live, C3D_GetCmdBufUsage());
    static const float limit = [] {   // MOTORACER_3DS_CMDBUF_LIMIT (dev): another fraction, to see the drop path
        const char *e = getenv("MOTORACER_3DS_CMDBUF_LIMIT");
        const float v = e ? static_cast<float>(atof(e)) : 0.9f;
        return v > 0.f && v <= 0.9f ? v : 0.9f;
    }();
    if (used <= limit) return false;
    cmdbuf_dropping = true;
    cmdbuf_drop_frames++;
    const uint64_t now = now_us();
    if (!cmdbuf_logged_us || now - cmdbuf_logged_us >= 5000000) {
        cmdbuf_logged_us = now;
        if (in_render_thread)
            rt::log_queued("3ds gfx: command buffer %.0f%% full: the rest of the frame's draws dropped (%u frames since the last report)\n",
                           used * 100.f, static_cast<unsigned>(cmdbuf_drop_frames));
        else
            log("3ds gfx: command buffer %.0f%% full: the rest of the frame's draws dropped (%u frames since the last report)\n",
                used * 100.f, static_cast<unsigned>(cmdbuf_drop_frames));
        cmdbuf_drop_frames = 0;
    }
    return true;
}

void draw_on(Screen s, bool clear_first, uint32_t rgba, bool colour) {
    if (clear_first) {
        split();   // memory fills run in the GPU queue, after the draws submitted so far
        clear(s, colour ? C3D_CLEAR_ALL : C3D_CLEAR_DEPTH, rgba, 0xFFFFFFu);
    }
    C3D_FrameDrawOn(targets[s]);
    // Scissor = the whole target. In stereo the overscan and the eye shift put vertices past the screen's
    // left / right edges (the game's own geometry never leaves the screen in mono). The PICA clips
    // against w and z only (a guard band for x / y); with the scissor off, pixels outside the target are
    // not guaranteed to be dropped and can land in the next buffer in VRAM (this target's depth, the
    // right eye's colour): the hardware-only "garbled edges" and "top-left corner" in 3D. Azahar clips
    // to the framebuffer, so it never showed there.
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, targets[s]->frameBuf.width, targets[s]->frameBuf.height);
}

void hide_targets() {
    for (C3D_RenderTarget *t : targets) t->used = false;
}

dx::gpu::TLVertex *alloc_vertices(uint32_t n) {
    Arena &a = arenas[cur_arena];
    const size_t bytes = static_cast<size_t>(n) * sizeof(dx::gpu::TLVertex);
    if (a.vtx + bytes > ARENA_VTX) {
        if (!arena_warned) { arena_warned = true; log("3ds gfx: vertex arena full (%u vertices dropped)\n", n); }
        return nullptr;
    }
    auto *p = reinterpret_cast<dx::gpu::TLVertex *>(a.base + a.vtx);
    a.vtx += bytes;
    return p;
}

// The current arena's vertex region: all of it is addressable by 16-bit indices (49152 vertices), so
// every draw of a frame can use it as the one vertex buffer (draws merge across vertex batches).
dx::gpu::TLVertex *vertex_base() { return reinterpret_cast<dx::gpu::TLVertex *>(arenas[cur_arena].base); }
static_assert(ARENA_VTX / sizeof(dx::gpu::TLVertex) <= 65536, "vertex arena beyond 16-bit indices");

uint16_t *alloc_indices(uint32_t n) {
    Arena &a = arenas[cur_arena];
    const size_t bytes = static_cast<size_t>(n) * 2;
    if (a.idx + bytes > ARENA_BYTES) {
        if (!arena_warned) { arena_warned = true; log("3ds gfx: index arena full\n"); }
        return nullptr;
    }
    auto *p = reinterpret_cast<uint16_t *>(a.base + a.idx);
    a.idx += bytes;
    return p;
}

void arena_flush() {
    const Arena &a = arenas[cur_arena];
    if (a.vtx) GSPGPU_FlushDataCache(a.base, a.vtx);
    if (a.idx > ARENA_VTX) GSPGPU_FlushDataCache(a.base + ARENA_VTX, a.idx - ARENA_VTX);
}

void arena_flip(uint32_t ticket) {
    arenas[cur_arena].ticket = ticket;
    cur_arena = (cur_arena + 1) % NARENAS;
    wait_done(arenas[cur_arena].ticket);   // the GPU is done with the frame that used it
    arena_reset_current();
}

void arena_reset_current() {
    arenas[cur_arena].vtx = 0;
    arenas[cur_arena].idx = ARENA_VTX;
}

void set_map(const float mx[3], const float my[3]) {
    const float m[6] = {mx[0], mx[1], mx[2], my[0], my[1], my[2]};
    if (cur_map_set && !memcmp(m, cur_map, sizeof m)) return;
    memcpy(cur_map, m, sizeof m);
    cur_map_set = true;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_mapx, mx[0], mx[1], mx[2], 0.f);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_mapy, my[0], my[1], my[2], 0.f);
    mirror = (mx[0] * my[1] - mx[1] * my[0]) < 0.f;
}

void set_screen_map(Screen s, float scale, float ox, float oy, bool d3d_centres, float kx) {
    // The screens are portrait framebuffers: clip x runs down the visible picture (top = +1), clip y
    // runs right to left (left = +1) — the layout Mtx_OrthoTilt produces.
    const float W = s == BOTTOM ? static_cast<float>(BOT_W) : static_cast<float>(TOP_W);
    const float H = static_cast<float>(TOP_H);
    // Direct3D 5 pixel centres are at integer coordinates: game (gx, gy) -> screen o + (g + 0.5) * scale,
    // less 1/16 pixel so that at 1:1 no edge of the game's integer-cornered quads falls exactly on a pixel
    // centre. Which pixels such an edge keeps then no longer depends on the rasteriser's fill rule (the
    // rotated framebuffers turn the game's bottom / right edges into the GPU's left / top ones, which a
    // top-left rule includes): a quad [x0, x1) covers pixels x0 .. x1 - 1 as in Direct3D, and a HUD
    // glyph never samples the atlas row / column past its own (the dotted lines under the HUD text).
    const float c = d3d_centres ? 0.5f * scale - 0.0625f : 0.f;
    const float mx[3] = {0.f, -2.f * scale / H, 1.f - 2.f * (oy + c) / H};
    // kx: horizontal enlargement about the screen's centre (stereo overscan): X' = W/2 + (X - W/2) * kx
    const float my[3] = {-2.f * scale * kx / W, 0.f, kx * (1.f - 2.f * (ox + c) / W)};
    set_map(mx, my);
}

bool map_mirrors() { return mirror; }

void set_eye(float ex, float ey, float conv, float gamma) {
    const float e[4] = {ex, ey, conv, gamma};
    if (cur_eye_set && !memcmp(e, cur_eye, sizeof e)) return;
    memcpy(cur_eye, e, sizeof e);
    cur_eye_set = true;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_eye, ex, ey, conv, gamma);
}

void set_eye_const(float cy, float rmin) {
    if (cur_eyc_set && cur_eyc == cy && cur_eyc_min == rmin) return;
    cur_eyc = cy;
    cur_eyc_min = rmin;
    cur_eyc_set = true;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_eyc, 0.f, cy, rmin, 0.f);
}

void set_texm(float su, float sv, float ou, float ov) {
    const float t[4] = {su, sv, ou, ov};
    if (cur_texm_set && !memcmp(t, cur_texm, sizeof t)) return;
    memcpy(cur_texm, t, sizeof t);
    cur_texm_set = true;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_texm, su, sv, ou, ov);
}

void set_perspective(bool on) {
    if (cur_persp == static_cast<int>(on)) return;
    cur_persp = on;
    const float e = 1.f / 1048576.f;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_dep, e, 1.f - 2.f * e, on ? 1.f : 0.f, on ? 0.f : 1.f);
}

namespace {
uint32_t state_epoch_v = 1;
}
void state_dirty() { state_epoch_v++; }

void draw_quad(float x0, float y0, float x1, float y1, uint32_t c_tl, uint32_t c_tr, uint32_t c_bl, uint32_t c_br,
               C3D_Tex *tex, float u0, float v0, float u1, float v1, float shift, bool far_depth) {
    constexpr size_t QB = 4 * sizeof(dx::gpu::TLVertex) + 16;
    if (quad_used + QB > QUAD_BYTES) return;
    auto *v = reinterpret_cast<dx::gpu::TLVertex *>(quad_mem[quad_cur] + quad_used);
    auto *idx = reinterpret_cast<uint16_t *>(quad_mem[quad_cur] + quad_used + 4 * sizeof(dx::gpu::TLVertex));
    quad_used += QB;
    const float z = far_depth ? 1.f : 0.f;
    v[0] = {x0, y0, z, 1.f, c_tl, 0, u0, v0};
    v[1] = {x1, y0, z, 1.f, c_tr, 0, u1, v0};
    v[2] = {x0, y1, z, 1.f, c_bl, 0, u0, v1};
    v[3] = {x1, y1, z, 1.f, c_br, 0, u1, v1};
    const uint16_t q[6] = {0, 1, 2, 2, 1, 3};
    memcpy(idx, q, sizeof q);
    C3D_BufInfo *bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, v, sizeof(dx::gpu::TLVertex), 4, 0x2C10);
    // far_depth: the quad also writes the far depth everywhere (a screen background that replaces the
    // target's memory-fill clear)
    if (far_depth) C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
    else C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    if (tex) {
        C3D_TexBind(0, tex);
        C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
    } else {
        C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
    for (int i = 1; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    set_eye(0, 0, 0, 0);
    set_eye_const(shift);
    set_texm(1, 1, 0, 0);
    C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, idx);
    set_eye_const(0);
    state_dirty();
}

void draw_picture(float ox, float oy, float dw, float dh, C3D_Tex *tex, float shift, float scale, const Card *cards, int n,
                  float card_shift) {
    draw_quad(ox, oy, ox + dw, oy + dh, ~0u, ~0u, ~0u, ~0u, tex, 0.f, 1.f, dw / 512.f, 1.f - dh / 256.f, shift);   // t = 1: first row
    if (card_shift == shift) return;
    for (int i = 0; i < n; i++) {
        // on whole texels of the scaled picture, inside it
        const float x0 = std::max(0.f, std::round(cards[i].x0 * scale)), x1 = std::min(dw, std::round(cards[i].x1 * scale));
        const float y0 = std::max(0.f, std::round(cards[i].y0 * scale)), y1 = std::min(dh, std::round(cards[i].y1 * scale));
        if (x1 <= x0 || y1 <= y0) continue;
        draw_quad(ox + x0, oy + y0, ox + x1, oy + y1, ~0u, ~0u, ~0u, ~0u, tex, x0 / 512.f, 1.f - y0 / 256.f, x1 / 512.f,
                  1.f - y1 / 256.f, card_shift);
    }
}

namespace {
float env_f(const char *k, float d) {
    const char *v = getenv(k);
    return v ? static_cast<float>(atof(v)) : d;
}
}  // namespace

// Measured sz (MOTORACER_3DS_DUMP_EVERY): the player's bike 0.006-0.0096, the track and scenery
// 0.01-1 (median ~0.16); menu / intro models 0.014-0.09. The screen plane goes just in front of the
// bike (it sits slightly behind the screen), nothing comes out; gamma 0.5 keeps distances apart.
float stereo_sep() { static const float v = env_f("MOTORACER_3D_SEP", 20.f); return v; }
float stereo_conv(bool race) {
    static const float r = env_f("MOTORACER_3D_CONV", 0.0045f), m = env_f("MOTORACER_3D_CONV_MENU", 0.012f);
    return race ? r : m;
}
float stereo_gamma() { static const float v = env_f("MOTORACER_3D_GAMMA", 0.5f); return v; }
float stereo_flat_depth() { static const float v = env_f("MOTORACER_3D_FLAT", 0.25f); return v; }
// Outside races (docs/notes/30-3ds-port.md, Stereo 3D, "Menus: one depth scheme"): one fixed scheme for
// every menu frame, CPU-drawn or Direct3D, so nothing changes depth between pages, transitions and the
// bike page. The page pictures at stereo_menu_bg() of the separation; the menus' buttons / cards
// (sprite items) at stereo_menu_card(), in front of them; page meshes (a transition's shards) by a fixed
// curve that puts a page at rest (sz 0.0287, where every transition starts) on the backdrop's depth and
// brings the shards to the screen as they fly at the viewer; models by the same curve with a screen
// plane per page (stereo_menu_model_conv); nothing 3D deeper than the backdrop.
float stereo_menu_bg() { static const float v = std::clamp(env_f("MOTORACER_3D_MENU_BG", 0.4f), 0.f, 1.f); return v; }
float stereo_menu_card() {
    static const float v = std::clamp(env_f("MOTORACER_3D_MENU_CARD", 0.2f), 0.f, 1.f);
    return v;
}
float stereo_menu_conv() { static const float v = std::max(env_f("MOTORACER_3D_MENU_CONV", 0.0207f), 1e-4f); return v; }
// The models' screen plane by page: each page's 3D scene has its own scale. The bike page's rider rests
// at sz 0.0214-0.0248 (front ~1 px behind the screen, back ~5 px); the name page's letters fly in from
// ~0.09 (on the backdrop) to 0.036-0.0375 (conv 0.035: 1-2 px); elsewhere (the title's light sweep at
// 0.081) models stay on the backdrop.
float stereo_menu_model_conv(int page) {
    static const float name = std::max(env_f("MOTORACER_3D_MENU_CONV_NAME", 0.035f), 1e-4f);
    return page == 15 ? name : stereo_menu_conv();
}
float stereo_menu_model_gamma() {
    // f(sz) = 1 - (conv / sz)^gamma: the page mesh at rest (sz 0.0287) -> 0.4, the rider's front (0.0214)
    // -> 0.05, its back (0.0248) -> 0.25
    static const float v = std::clamp(env_f("MOTORACER_3D_MENU_MODEL_GAMMA", 1.57f), 0.1f, 16.f);
    return v;
}
float stereo_menu_floor() {
    // the ratio conv / sz whose shift is the backdrop's: 1 - r^gamma = bg
    static const float v = std::pow(1.f - stereo_menu_bg(), 1.f / stereo_menu_model_gamma());
    return v;
}
bool menus_seen = false;

float slider() {
    static const char *force = getenv("MOTORACER_3D_FORCE");   // dev: a fixed slider position (emulator tests)
    return force ? static_cast<float>(atof(force)) : osGet3DSliderState();
}

namespace {
int stereo_cur = -1;
}
void set_stereo(bool on) {
    if (stereo_cur == static_cast<int>(on)) return;
    stereo_cur = on;
    gfxSet3D(on);
}

namespace {
bool bottom_black = false;   // the bottom screen shows a black picture (no transfer needed for another)
}
bool bottom_skip_black() {
    static const bool on = !(getenv("MOTORACER_3DS_BOTTOM_SKIP") && *getenv("MOTORACER_3DS_BOTTOM_SKIP") == '0');
    return on && bottom_black;
}
void note_bottom(bool black) { bottom_black = black; }
bool race_depth_only() {
    static const bool on = [] {
        const char *e = getenv("MOTORACER_3DS_RACE_CLEAR");
        return !(e && (*e == 'c' || *e == 'C'));
    }();
    return on;
}
bool bottom_fill() {
    static const bool on = getenv("MOTORACER_3DS_BOTTOM_FILL") && *getenv("MOTORACER_3DS_BOTTOM_FILL") != '0';
    return on;
}

void after_applet() {
    bottom_black = false;   // an applet drew on the screens: show ours again
    // citro3d's own APT hook restores its GPU state; drop this file's shortcuts to it as well (the next
    // frame resends every uniform and the 3D mode)
    cur_map_set = cur_eye_set = cur_texm_set = cur_eyc_set = false;
    cur_persp = -1;
    stereo_cur = -1;
    state_dirty();
}

uint32_t tile_offset(uint32_t x, uint32_t y, uint32_t w) {
    return ((y >> 3) * (w >> 3)) * 64 + morton_x[x] + morton_y[y & 7];
}

void stats_tick() {
    static const bool on = getenv("MOTORACER_GPU_STATS") || getenv("MOTORACER_PROF");
    static uint64_t last = 0;
    static RStats prev{};
    static uint64_t prev_wait = 0;
    if (!on) return;
    const uint64_t now = svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
    if (!last) last = now;
    if (now - last < 5000) return;
    const double secs = static_cast<double>(now - last) / 1000.0;
    last = now;
    const RStats r = rstats;   // the render thread's counters (approximate snapshot)
    const uint32_t frames = r.frames - prev.frames;
    const double per = frames ? 1.0 / 1000.0 / frames : 0.0;
    // c3d cpu / gpu: citro3d's per-frame times (frame begin .. end; submission .. GPU queue finished),
    // averaged over the window, with the window's maximum; late: presents a refresh or more after the
    // previous one (a refresh showed the same picture again)
    const uint32_t timed = r.timed - prev.timed;
    const float tdiv = timed ? static_cast<float>(timed) : 1.f;
    char mode[48];
    if (!async_on) snprintf(mode, sizeof mode, "sync");
    else if (lost_wakeups) snprintf(mode, sizeof mode, "render thread (lost wakeups %lu)", static_cast<unsigned long>(lost_wakeups));
    else snprintf(mode, sizeof mode, "render thread");
    log("3ds gpu: %.1f fps, late %u | draws %u (merged %u) tris %u clears %u flushes %u texconv %u | replay %.2f ms/frame "
        "(vsync/gpu wait %.2f, frame end %.2f), game: hand-over %.2f ms/frame (waiting %.2f) | c3d cpu %.2f ms (max %.2f) "
        "gpu %.2f ms (max %.2f) | %s | linear free %u KB\n",
        frames / secs, r.late - prev.late, r.draws - prev.draws, stats.merged, r.tris - prev.tris, r.clears - prev.clears,
        stats.flushes, stats.tex_converts, (r.cpu_present_us - prev.cpu_present_us) * per,
        (r.sync_wait_us - prev.sync_wait_us) * per, (r.frame_end_us - prev.frame_end_us) * per,
        stats.record_present_us * per, (game_wait_us - prev_wait) * per, (r.cpu_ms - prev.cpu_ms) / tdiv, r.cpu_max,
        (r.gpu_ms - prev.gpu_ms) / tdiv, r.gpu_max, mode,
        static_cast<unsigned>(linearSpaceFree() >> 10));
    // The GPU timeline (approximate snapshot of the render side's sums): per frame, the queue's span from
    // its first run to its last completion (citro3d's "gpu" counts from C3D_FrameEnd only: "after end"),
    // how long the frame's entries had run before C3D_FrameEnd (early submission), and the time up to each
    // completion since the previous one, by kind: memory fills (PSC0; PSC1 = their second buffer),
    // command lists (P3D: the draws), display transfers (PPF). Gaps (GSP / event-thread latency) are in
    // the entry that follows them.
    static TlStats tprev;
    const TlStats t = tls;
    if (const uint32_t tf = t.frames - tprev.frames) {
        const double d = tf;
        log("3ds gpu timeline: %u frames | span %.2f ms (max %.2f), after frame end %.2f, before %.2f, early wait %.2f "
            "| fills %.1f/frame %.2f ms (2nd buffer %.1f %.2f), lists %.1f %.2f ms, transfers %.1f %.2f ms\n",
            tf, (t.span - tprev.span) / d, t.span_max, (t.tail - tprev.tail) / d, (t.lead - tprev.lead) / d,
            early_wait_us * per, (t.ev[TL_FILL] - tprev.ev[TL_FILL]) / d, (t.busy[TL_FILL] - tprev.busy[TL_FILL]) / d,
            (t.ev[TL_FILL1] - tprev.ev[TL_FILL1]) / d, (t.busy[TL_FILL1] - tprev.busy[TL_FILL1]) / d,
            (t.ev[TL_LIST] - tprev.ev[TL_LIST]) / d, (t.busy[TL_LIST] - tprev.busy[TL_LIST]) / d,
            (t.ev[TL_XFER] - tprev.ev[TL_XFER]) / d, (t.busy[TL_XFER] - tprev.busy[TL_XFER]) / d);
        tls.span_max = 0;
        tprev = tls;
        tprev.span_max = 0;
    }
    early_wait_us = 0;
    rstats.cpu_max = rstats.gpu_max = 0.f;   // (the render thread may race this reset: a window's max is approximate)
    prev = r;
    prev_wait = game_wait_us;
    stats = Stats{};
}

}  // namespace n3ds_gfx
