// The SDL3 subset the runtime uses, on libctru (docs/notes/30-3ds-port.md, "Platform"). As on the PSP
// (sdl_psp.cpp) there is no SDL port: the runtime keeps calling the SDL functions it uses (SDL's own
// headers), this file defines them:
//   - entry: SDL_RunApp, init / errors / message boxes;
//   - time: ticks from svcGetSystemTick (268 MHz), delays;
//   - window / display: a fixed 400x240 screen (the citro3d backend presents);
//   - events: a queue fed by SDL_PushEvent and by polling HID as one gamepad ("Nintendo 3DS"), by the
//     buttons' labels as SDL does for Nintendo pads with labels honoured: A south, B east, X west,
//     Y north (so the runtime's "south confirms, east goes back" is A / B as on every 3DS menu),
//     L / R shoulders, ZL / ZR (New 3DS, digital) the triggers as 0 / 32767, Start, Select = back,
//     D-pad, Circle Pad = left stick, C-stick (New 3DS) = right stick. Every poll also runs
//     aptMainLoop: the HOME menu and sleep happen inside it; false (closed from HOME, power off)
//     ends the process;
//   - audio: ndsp (DSP), one channel per bound stream, S16 or F32 mono / stereo at any rate in (the
//     DSP resamples); one thread per stream pulls through the stream's get callback, on another CPU
//     core than the game where possible (New 3DS: core 2; old 3DS: the system core, time-limited,
//     for the game's sounds);
//   - surfaces: SDL_CreateSurfaceFrom + SDL_SaveBMP for the dev snapshots.
// MOTORACER_FAKE_HID (dev, E2E tests): a script of 3DS button presses replacing the real ones, see
// fake_hid below.
#ifdef __3DS__
#include <SDL3/SDL.h>
#define SDL_MAIN_NOIMPL   // declarations only (SDL_main_func, SDL_RunApp)
#include <SDL3/SDL_main.h>

#include <3ds.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "runtime.h"
#include "n3ds/gfx3ds.h"
#include "n3ds/menu_screen.h"
#include "host/host_video.h"

namespace n3ds { void audio_report(); void log_memory(const char *when); }

namespace {

char g_error[256] = "";

// ---------- time ----------
const uint64_t t0 = svcGetSystemTick();
uint64_t now_us() {
    const uint64_t d = svcGetSystemTick() - t0;
    constexpr uint64_t f = static_cast<uint64_t>(SYSCLOCK_ARM11);
    return d / f * 1000000ull + d % f * 1000000ull / f;
}

// ---------- events ----------
std::mutex ev_mutex;
std::deque<SDL_Event> events;
bool pad_announced = false;
bool hid_ready = false, irrst_ready = false;
u32 keys_now = 0, keys_prev = 0;
int16_t axes_now[SDL_GAMEPAD_AXIS_COUNT] = {}, axes_prev[SDL_GAMEPAD_AXIS_COUNT] = {};
constexpr SDL_JoystickID kPadId = 1;

struct PadButton { u32 mask; SDL_GamepadButton button; const char *name; };
constexpr PadButton kButtons[] = {
    {KEY_A, SDL_GAMEPAD_BUTTON_SOUTH, "A"},          {KEY_B, SDL_GAMEPAD_BUTTON_EAST, "B"},
    {KEY_X, SDL_GAMEPAD_BUTTON_WEST, "X"},           {KEY_Y, SDL_GAMEPAD_BUTTON_NORTH, "Y"},
    {KEY_L, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "L"},  {KEY_R, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "R"},
    {KEY_SELECT, SDL_GAMEPAD_BUTTON_BACK, "SELECT"}, {KEY_START, SDL_GAMEPAD_BUTTON_START, "START"},
    {KEY_DUP, SDL_GAMEPAD_BUTTON_DPAD_UP, "UP"},     {KEY_DDOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN, "DOWN"},
    {KEY_DLEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT, "LEFT"}, {KEY_DRIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "RIGHT"},
};

void push(const SDL_Event &e) {
    std::lock_guard<std::mutex> lock(ev_mutex);
    events.push_back(e);
}

void hid_init() {
    if (hid_ready) return;
    hid_ready = true;
    // ir:rst gives the C-stick's analog position on a New 3DS (ZL / ZR and the C-stick directions
    // also come through HID itself); on an old 3DS it serves the Circle Pad Pro, if any
    irrst_ready = R_SUCCEEDED(irrstInit());
    rt::log("input: HID ready (ir:rst %s)\n", irrst_ready ? "on" : "unavailable");
}

// Circle Pad / C-stick: about +-150 at full deflection (156 the hardware's maximum), up positive
// -> SDL's -32768..32767, down positive
int16_t stick(int v) { return static_cast<int16_t>(std::clamp(v * 32767 / 150, -32768, 32767)); }

// MOTORACER_FAKE_HID="3000 A 500 +ZR 2000 -ZR CL 400 START": waits (numbers, ms), taps (80 ms),
// presses (+) and releases (-) of 3DS buttons, replacing the real HID state while the script runs
// (it then gives the buttons back; a script that ends with buttons held keeps holding them). Names: A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT, and CL
// / CR / CU / CD for the Circle Pad held fully left / right / up / down. Touch: T:x,y taps the bottom screen
// at (x, y) (pixels, 0-319 / 0-239; held 80 ms), +T:x,y touches (or drags to) it, -T lets go.
struct FakeHid {
    const char *spec = nullptr;
    size_t pos = 0;
    uint64_t next = 0, tap_until = 0;
    u32 held = 0, tapped = 0;
    bool active = false, done = false, holding = false;
    int cx = 0, cy = 0, tap_cx = 0, tap_cy = 0;
    bool touch = false, touch_tap = false;   // touching (held / a tap until tap_until)
    int tx = 0, ty = 0;
};
FakeHid fake;

bool fake_key(const std::string &n, u32 *mask, int *cx, int *cy) {
    static const std::pair<const char *, u32> names[] = {
        {"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R}, {"ZL", KEY_ZL},
        {"ZR", KEY_ZR}, {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
        {"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT}};
    *mask = 0;
    *cx = *cy = 0;
    if (n == "CL") { *cx = -150; return true; }
    if (n == "CR") { *cx = 150; return true; }
    if (n == "CU") { *cy = 150; return true; }
    if (n == "CD") { *cy = -150; return true; }
    for (auto &[name, m] : names)
        if (n == name) { *mask = m; return true; }
    return false;
}

// true while the script runs (keys / circle then come from it)
bool fake_hid_step(u32 *keys, circlePosition *circle) {
    if (fake.done) return false;
    if (!fake.spec) {
        fake.spec = getenv("MOTORACER_FAKE_HID");
        if (!fake.spec || !*fake.spec) { fake.done = true; return false; }
        fake.active = true;
        rt::log("input: MOTORACER_FAKE_HID script running\n");
    }
    const uint64_t now = now_us() / 1000;
    if (!fake.next) fake.next = now;
    if (fake.tapped && now >= fake.tap_until) fake.tapped = 0;
    if (fake.tap_cx || fake.tap_cy) {
        if (now >= fake.tap_until) fake.tap_cx = fake.tap_cy = 0;
    }
    if (fake.touch_tap && now >= fake.tap_until) fake.touch_tap = fake.touch = false;
    while (now >= fake.next) {
        const char *s = fake.spec;
        while (s[fake.pos] == ' ') fake.pos++;
        if (!s[fake.pos]) {
            if (!fake.tapped && !fake.tap_cx && !fake.tap_cy && !fake.touch_tap) {
                // a script that ends with buttons held ("... +ZR") keeps holding them: giving the real
                // HID back released them at once (QA's Play Link race ran with the throttle let go)
                if (fake.held || fake.cx || fake.cy) {
                    if (!fake.holding) rt::log("input: MOTORACER_FAKE_HID script done, buttons held to the end\n");
                    fake.holding = true;
                    break;
                }
                fake.done = true;
                rt::log("input: MOTORACER_FAKE_HID script done\n");
                return false;
            }
            break;
        }
        size_t end = fake.pos;
        while (s[end] && s[end] != ' ') end++;
        std::string tok(s + fake.pos, end - fake.pos);
        fake.pos = end;
        if (isdigit(static_cast<unsigned char>(tok[0]))) { fake.next = now + strtoull(tok.c_str(), nullptr, 10); break; }
        const char op = tok[0] == '+' || tok[0] == '-' ? tok[0] : 0;
        if (tok.compare(op ? 1 : 0, 1, "T") == 0 && (tok.size() == (op ? 2u : 1u) || tok[op ? 2 : 1] == ':')) {   // touch
            int x = 0, y = 0;
            if (op != '-' && sscanf(tok.c_str() + (op ? 3 : 2), "%d,%d", &x, &y) != 2) { rt::log("input: fake HID: bad %s\n", tok.c_str()); continue; }
            rt::log("input: fake HID %s\n", tok.c_str());
            if (op == '-') { fake.touch = false; continue; }
            fake.touch = true, fake.tx = x, fake.ty = y;
            if (!op) {
                fake.touch_tap = true;
                fake.tap_until = now + 80;
                fake.next = now + 80;
                break;
            }
            continue;
        }
        u32 m;
        int cx, cy;
        if (!fake_key(op ? tok.substr(1) : tok, &m, &cx, &cy)) { rt::log("input: fake HID: unknown %s\n", tok.c_str()); continue; }
        rt::log("input: fake HID %s\n", tok.c_str());
        if (op == '+') { fake.held |= m; if (cx || cy) fake.cx = cx, fake.cy = cy; }
        else if (op == '-') { fake.held &= ~m; if (cx || cy) fake.cx = fake.cy = 0; }
        else {
            fake.tapped |= m;
            if (cx || cy) fake.tap_cx = cx, fake.tap_cy = cy;
            fake.tap_until = now + 80;
            fake.next = now + 80;
            break;
        }
    }
    *keys = fake.held | fake.tapped;
    circle->dx = static_cast<s16>(fake.tap_cx ? fake.tap_cx : fake.cx);
    circle->dy = static_cast<s16>(fake.tap_cy ? fake.tap_cy : fake.cy);
    return true;
}

// The touch screen as the mouse, in bottom-screen pixels (host::window_to_game -> n3ds_menu::touch_to_game
// maps them to the menu page; races and the BUTTONS style ignore them): a touch moves the pointer there,
// then presses the left button, a drag moves it, lifting the stylus lets go. The button goes down only two
// frames after the move: the game clicks the item its per-frame hover test last put the cursor on, so a move
// and a press in the same frame clicked the item the cursor was on before (a tap on Link opened Solo). A tap
// shorter than that is pressed and let go late. A touch on a text field (the Play Link lobby's Messages panel)
// opens the keyboard instead (as Y there).
void touch_events(bool touching, int x, int y, uint64_t ns) {
    static bool was = false, field = false, down_sent = false, up_due = false;
    static int lx = -1, ly = -1;
    static uint64_t move_frame = 0, move_ms = 0;
    static const bool log_input = getenv("MOTORACER_INPUT_LOG") != nullptr;
    const uint64_t frame = host::frame_count(), ms = ns / 1000000;
    auto motion = [&](int px, int py) {
        SDL_Event e{};
        e.motion.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.timestamp = ns;
        e.motion.windowID = 1;
        e.motion.x = static_cast<float>(px), e.motion.y = static_cast<float>(py);
        push(e);
    };
    auto button = [&](bool down, int px, int py) {
        SDL_Event e{};
        e.button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.timestamp = ns;
        e.button.windowID = 1;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = down;
        e.button.clicks = 1;
        e.button.x = static_cast<float>(px), e.button.y = static_cast<float>(py);
        push(e);
        if (log_input) rt::log("input: touch -> mouse button %s at %d,%d\n", down ? "down" : "up", px, py);
    };
    const bool settled = frame >= move_frame + 2 && ms >= move_ms + 40;   // the hover test has run since the move
    if (touching && !was) {
        field = n3ds_menu::touch_text_field(static_cast<float>(x), static_cast<float>(y));
        if (log_input) rt::log("input: touch %d,%d%s\n", x, y, field ? " (text field: keyboard)" : "");
        if (field) {   // as Y on that page (host_window.cpp: the chat keyboard)
            SDL_Event e{};
            e.gbutton.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            e.gbutton.timestamp = ns;
            e.gbutton.which = kPadId;
            e.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
            e.gbutton.down = true;
            push(e);
            e.gbutton.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
            e.gbutton.down = false;
            push(e);
        } else {
            if (up_due) button(false, lx, ly);   // (the last tap's late release)
            motion(x, y);
            move_frame = frame, move_ms = ms;
        }
        down_sent = up_due = false;
        lx = x, ly = y;
    } else if (touching) {
        if (!field && !down_sent && settled) button(true, lx, ly), down_sent = true;
        if (!field && (x != lx || y != ly)) motion(x, y);
        lx = x, ly = y;
    } else if (was) {
        if (log_input) rt::log("input: touch released at %d,%d\n", lx, ly);
        if (!field) {
            if (down_sent) button(false, lx, ly);
            else up_due = true;   // a short tap: pressed once the hover has run, let go after
        }
        field = false;
    } else if (up_due) {
        if (!down_sent && settled) button(true, lx, ly), down_sent = true, move_frame = frame, move_ms = ms;
        else if (down_sent && settled) button(false, lx, ly), up_due = false;
    }
    was = touching;
}

[[noreturn]] void apt_quit() {
    rt::log("apt: the system asked the application to close\n");
    rt::exit_process(0);
}

void poll_pad() {
    // the HOME menu, sleep and power off: suspended in here; false = close the application
    static bool in_apt = false;
    if (!in_apt) {
        in_apt = true;
        const bool run = aptMainLoop();
        in_apt = false;
        if (!run) apt_quit();
    }
    hid_init();
    const uint64_t ns = now_us() * 1000;
    static uint64_t next_report = 0;
    if (ns / 1000000 >= next_report) {   // the audio thread's statistics, every 10 s
        if (next_report) n3ds::audio_report();
        next_report = ns / 1000000 + 10000;
    }
    if (!pad_announced) {
        pad_announced = true;
        SDL_Event e{};
        e.gdevice.type = SDL_EVENT_GAMEPAD_ADDED;
        e.gdevice.timestamp = ns;
        e.gdevice.which = kPadId;
        push(e);
    }
    hidScanInput();
    keys_prev = keys_now;
    std::copy(std::begin(axes_now), std::end(axes_now), axes_prev);
    circlePosition circle{}, cstick{};
    u32 keys = hidKeysHeld();
    hidCircleRead(&circle);
    if (irrst_ready) {
        irrstScanInput();
        irrstCstickRead(&cstick);
    }
    touchPosition touch{};
    if (keys & KEY_TOUCH) hidTouchRead(&touch);
    if (fake_hid_step(&keys, &circle)) {
        cstick = {};
        keys = (keys & ~KEY_TOUCH) | (fake.touch ? KEY_TOUCH : 0);
        touch.px = static_cast<u16>(fake.tx), touch.py = static_cast<u16>(fake.ty);
    }
    touch_events((keys & KEY_TOUCH) != 0, touch.px, touch.py, ns);
    keys_now = keys;
    axes_now[SDL_GAMEPAD_AXIS_LEFTX] = stick(circle.dx);
    axes_now[SDL_GAMEPAD_AXIS_LEFTY] = stick(-circle.dy);
    int rx = cstick.dx, ry = cstick.dy;
    if (!rx && !ry) {   // no ir:rst: the C-stick's digital directions
        rx = keys & KEY_CSTICK_RIGHT ? 150 : keys & KEY_CSTICK_LEFT ? -150 : 0;
        ry = keys & KEY_CSTICK_UP ? 150 : keys & KEY_CSTICK_DOWN ? -150 : 0;
    }
    axes_now[SDL_GAMEPAD_AXIS_RIGHTX] = stick(rx);
    axes_now[SDL_GAMEPAD_AXIS_RIGHTY] = stick(-ry);
    axes_now[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = keys & KEY_ZL ? 32767 : 0;
    axes_now[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = keys & KEY_ZR ? 32767 : 0;
    static const bool log_input = getenv("MOTORACER_INPUT_LOG") != nullptr;
    for (const PadButton &b : kButtons) {
        const bool was = keys_prev & b.mask, is = keys_now & b.mask;
        if (was == is) continue;
        if (log_input) rt::log("input: %s %s\n", b.name, is ? "down" : "up");
        SDL_Event e{};
        e.gbutton.type = is ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        e.gbutton.timestamp = ns;
        e.gbutton.which = kPadId;
        e.gbutton.button = static_cast<Uint8>(b.button);
        e.gbutton.down = is;
        push(e);
    }
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++) {
        if (axes_now[a] == axes_prev[a]) continue;
        if (log_input) rt::log("input: axis %d = %d\n", a, axes_now[a]);
        SDL_Event e{};
        e.gaxis.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        e.gaxis.timestamp = ns;
        e.gaxis.which = kPadId;
        e.gaxis.axis = static_cast<Uint8>(a);
        e.gaxis.value = axes_now[a];
        push(e);
    }
}

// ---------- audio ----------
// Output blocks per stream, kBlockMs of audio each, queued on the DSP; each stream's thread refills a
// block as soon as the DSP is done with it. The DirectSound mixer (22050 Hz) keeps 7 queued (140 ms:
// the latency of the game's sounds; 5, 100 ms, ran dry on hardware when a wake-up came late); the CD
// music (44.1 kHz, SD reads and Ogg decoding, ~90 ms to open a track) 12 (240 ms).
constexpr int kBlockMs = 20;
constexpr int kMaxBlocks = 12;
bool is_cd_rate(const SDL_AudioSpec &s) { return s.freq >= 44100; }
int blocks_for(const SDL_AudioSpec &s) { return is_cd_rate(s) ? 12 : 7; }
SDL_AudioSpec device_spec{SDL_AUDIO_S16LE, 2, 44100};
float device_gain = 1.f;
bool ndsp_ready = false, ndsp_tried = false;
int next_channel = 0;

}  // namespace

struct SDL_AudioStream {
    SDL_AudioSpec src{};
    SDL_AudioStreamCallback get = nullptr;
    void *user = nullptr;
    std::vector<uint8_t> data;   // queued input (src format), consumed from `head`
    size_t head = 0;
    int channel = -1;
    std::atomic<bool> running{false};   // bound: the audio thread serves it
    int16_t *pcm = nullptr;      // nblocks blocks in linear memory (the DSP reads them)
    int block_frames = 0, nblocks = 0;
    ndspWaveBuf wave[kMaxBlocks]{};
    Thread thread = nullptr;
    int core = -2;
    // statistics (the stream's thread writes, the game thread reads)
    std::atomic<uint32_t> blocks{0}, dry{0}, worst_us{0};
    // wake-ups: from the DSP frame that woke the thread to its pass (sum / count / worst), and the
    // longest time between two passes
    std::atomic<uint32_t> wake_sum_us{0}, wakes{0}, wake_worst_us{0}, gap_worst_us{0};
};

namespace {

std::mutex streams_mu;

int bytes_per_frame(const SDL_AudioSpec &s) { return SDL_AUDIO_BYTESIZE(s.format) * s.channels; }

// one block: the stream's queued data (the get callback asked for the rest), S16 stereo
void produce(SDL_AudioStream *s, int16_t *out) {
    const int frames = s->block_frames, bpf = bytes_per_frame(s->src), need = frames * bpf;
    int have = static_cast<int>(s->data.size() - s->head);
    if (have < need && s->get) {
        if (s->head) {
            s->data.erase(s->data.begin(), s->data.begin() + static_cast<std::ptrdiff_t>(s->head));
            s->head = 0;
        }
        s->get(s->user, s, need - have, need);
        have = static_cast<int>(s->data.size() - s->head);
    }
    const int n = std::min(have, need) / bpf;   // frames available
    const uint8_t *in = s->data.data() + s->head;
    const bool f32 = s->src.format == SDL_AUDIO_F32, stereo = s->src.channels == 2;
    for (int i = 0; i < n; i++) {
        int16_t l, r;
        if (f32) {
            const float *f = reinterpret_cast<const float *>(in) + i * s->src.channels;
            l = static_cast<int16_t>(std::clamp(f[0] * 32767.f, -32768.f, 32767.f));
            r = stereo ? static_cast<int16_t>(std::clamp(f[1] * 32767.f, -32768.f, 32767.f)) : l;
        } else {
            const int16_t *p = reinterpret_cast<const int16_t *>(in) + i * s->src.channels;
            l = p[0];
            r = stereo ? p[1] : l;
        }
        out[2 * i] = l;
        out[2 * i + 1] = r;
    }
    std::memset(out + 2 * n, 0, static_cast<size_t>(frames - n) * 4);
    s->head += static_cast<size_t>(n * bpf);
    if (s->head == s->data.size()) {
        s->data.clear();
        s->head = 0;
    }
}

// one pass over a stream: every block the DSP is done with is produced and queued again
bool service(SDL_AudioStream *s) {
    const uint32_t budget_us = static_cast<uint32_t>(kBlockMs * 1000);
    int queued = 0;
    for (int i = 0; i < s->nblocks; i++)
        if (s->wave[i].status == NDSP_WBUF_QUEUED || s->wave[i].status == NDSP_WBUF_PLAYING) queued++;
    bool any = false;
    for (int i = 0; i < s->nblocks && s->running; i++) {
        ndspWaveBuf &w = s->wave[i];
        if (w.status == NDSP_WBUF_QUEUED || w.status == NDSP_WBUF_PLAYING) continue;
        const uint64_t t = now_us();
        const bool was_dry = queued == 0 && s->blocks > 0;
        int16_t *out = s->pcm + static_cast<size_t>(i) * s->block_frames * 2;
        produce(s, out);
        DSP_FlushDataCache(out, static_cast<u32>(s->block_frames * 4));
        w.status = NDSP_WBUF_FREE;
        ndspChnWaveBufAdd(s->channel, &w);
        queued++;
        any = true;
        const uint32_t us = static_cast<uint32_t>(now_us() - t);
        s->blocks++;
        if (was_dry) s->dry++;
        if (us > s->worst_us) s->worst_us = us;
        // "late" in the profiler = the DSP had nothing left to play on this channel
        prof::audio_block(us, was_dry ? 0 : budget_us, budget_us);
    }
    return any;
}

// One thread per stream, so that a CD track's SD reads and decoding never hold up the game's
// sounds. Threads never write the log file themselves (an SD write would hold up the next block):
// see n3ds::audio_report.
std::vector<SDL_AudioStream *> bound;      // under streams_mu
bool is_new3ds = false;
bool syscore_ok = false;                   // old 3DS: one application thread allowed on core 1

// Wake-ups: ndsp calls frame_callback on its own thread after every DSP frame (~4.9 ms), once the
// wave buffers' states are read back; it wakes every stream thread (a pulse: all waiters, then reset).
// The timeout keeps a stream going if the callbacks stop (sleep, the DSP taken by an applet).
LightEvent dsp_frame;
std::atomic<uint64_t> dsp_frame_us{0};
void frame_callback(void *) {
    dsp_frame_us.store(now_us(), std::memory_order_relaxed);
    LightEvent_Signal(&dsp_frame);
}

void max_into(std::atomic<uint32_t> &m, uint32_t v) {
    if (v > m.load(std::memory_order_relaxed)) m.store(v, std::memory_order_relaxed);
}

void stream_thread(void *arg) {
    auto *s = static_cast<SDL_AudioStream *>(arg);
    uint64_t last = now_us();
    while (s->running) {
        service(s);
        const bool woken = LightEvent_WaitTimeout(&dsp_frame, 10000000ll) == 0;
        const uint64_t now = now_us();
        if (woken) {
            const uint64_t f = dsp_frame_us.load(std::memory_order_relaxed);
            const uint32_t lat = static_cast<uint32_t>(now > f ? std::min<uint64_t>(now - f, UINT32_MAX) : 0);
            s->wake_sum_us += lat;
            s->wakes++;
            max_into(s->wake_worst_us, lat);
        }
        max_into(s->gap_worst_us, static_cast<uint32_t>(std::min<uint64_t>(now - last, UINT32_MAX)));
        last = now;
    }
}

void stop_stream(SDL_AudioStream *s) {
    if (!s->thread) return;
    s->running = false;
    threadJoin(s->thread, U64_MAX);
    threadFree(s->thread);
    s->thread = nullptr;
    if (s->core == 1) syscore_ok = true;
    ndspChnReset(s->channel);
}

void stop_all_streams() {
    std::lock_guard<std::mutex> lock(streams_mu);
    for (SDL_AudioStream *s : bound) stop_stream(s);
    bound.clear();
}

bool ndsp_init() {
    if (ndsp_tried) return ndsp_ready;
    ndsp_tried = true;
    const Result r = ndspInit();
    if (R_FAILED(r)) {
        // real hardware needs sdmc:/3ds/dspfirm.cdc (dumped with DSP1); emulators have an HLE DSP
        rt::log("audio: ndspInit failed (%08lx): no DSP firmware? Dump it with DSP1 to sdmc:/3ds/dspfirm.cdc; "
                "the game runs silent\n", static_cast<unsigned long>(r));
        return false;
    }
    ndsp_ready = true;
    LightEvent_Init(&dsp_frame, RESET_PULSE);
    ndspSetCallback(frame_callback, nullptr);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspSetOutputCount(1);
    ndspSetMasterVol(device_gain);
    atexit([] {
        stop_all_streams();
        ndspSetCallback(nullptr, nullptr);
        ndspExit();
    });
    APT_CheckNew3DS(&is_new3ds);
    // old 3DS: the system core for one thread (the game's sounds), up to 30% of its time
    if (!is_new3ds) syscore_ok = R_SUCCEEDED(APT_SetAppCpuTimeLimit(30));
    rt::log("audio: ndsp ready (%s 3DS%s)\n", is_new3ds ? "New" : "old",
            is_new3ds ? "" : syscore_ok ? ", system core available" : ", no system core");
    return true;
}

// ---------- surfaces ----------
uint32_t read_pixel(const SDL_Surface *s, int x, int y) {   // -> 0xRRGGBB
    const uint8_t *row = static_cast<const uint8_t *>(s->pixels) + static_cast<size_t>(y) * s->pitch;
    auto x5 = [](unsigned v) { return (v << 3) | (v >> 2); };
    auto x6 = [](unsigned v) { return (v << 2) | (v >> 4); };
    auto x4 = [](unsigned v) { return v * 17; };
    if (SDL_BYTESPERPIXEL(s->format) == 4) {
        const uint8_t *p = row + x * 4;
        if (s->format == SDL_PIXELFORMAT_ABGR8888) return p[0] << 16 | p[1] << 8 | p[2];   // bytes R G B A
        if (s->format == SDL_PIXELFORMAT_RGBA8888) return p[3] << 16 | p[2] << 8 | p[1];   // bytes A B G R
        return p[2] << 16 | p[1] << 8 | p[0];                                               // bytes B G R A
    }
    if (SDL_BYTESPERPIXEL(s->format) == 3) {
        const uint8_t *p = row + x * 3;
        if (s->format == SDL_PIXELFORMAT_RGB24) return p[0] << 16 | p[1] << 8 | p[2];
        return p[2] << 16 | p[1] << 8 | p[0];   // BGR24 (bytes B G R)
    }
    const unsigned v = reinterpret_cast<const uint16_t *>(row)[x];
    switch (s->format) {
    case SDL_PIXELFORMAT_RGB565: return x5(v >> 11) << 16 | x6((v >> 5) & 63) << 8 | x5(v & 31);
    case SDL_PIXELFORMAT_BGR565: return x5(v & 31) << 16 | x6((v >> 5) & 63) << 8 | x5(v >> 11);
    case SDL_PIXELFORMAT_ARGB1555: return x5((v >> 10) & 31) << 16 | x5((v >> 5) & 31) << 8 | x5(v & 31);
    case SDL_PIXELFORMAT_ABGR1555: return x5(v & 31) << 16 | x5((v >> 5) & 31) << 8 | x5((v >> 10) & 31);
    case SDL_PIXELFORMAT_RGBA5551: return x5(v >> 11) << 16 | x5((v >> 6) & 31) << 8 | x5((v >> 1) & 31);
    case SDL_PIXELFORMAT_ARGB4444: return x4((v >> 8) & 15) << 16 | x4((v >> 4) & 15) << 8 | x4(v & 15);
    case SDL_PIXELFORMAT_ABGR4444: return x4(v & 15) << 16 | x4((v >> 4) & 15) << 8 | x4((v >> 8) & 15);
    case SDL_PIXELFORMAT_RGBA4444: return x4(v >> 12) << 16 | x4((v >> 8) & 15) << 8 | x4((v >> 4) & 15);
    default: return 0;
    }
}

void put16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }
void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }

SDL_DisplayMode g_mode = [] {
    SDL_DisplayMode m{};
    m.displayID = 1;
    m.format = SDL_PIXELFORMAT_BGR565;
    m.w = 400;
    m.h = 240;
    m.pixel_density = 1.f;
    m.refresh_rate = 60.f;
    return m;
}();
int g_window_tag, g_pad_tag;

}  // namespace

// Audio statistics for the log (n3ds_audio_report, every few seconds from the game thread)
namespace n3ds {
void audio_report() {
    static int calls = 0;
    const bool summary = calls++ % 6 == 0;   // every minute (every 10 s when a channel ran dry)
    if (summary) log_memory("running");
    std::lock_guard<std::mutex> lock(streams_mu);
    for (SDL_AudioStream *s : bound) {
        const uint32_t blocks = s->blocks;
        if (!s->dry && !summary) continue;
        const uint32_t dry = s->dry.exchange(0), worst = s->worst_us.exchange(0);
        const uint32_t wakes = s->wakes.exchange(0), wake_sum = s->wake_sum_us.exchange(0);
        const uint32_t wake_worst = s->wake_worst_us.exchange(0), gap = s->gap_worst_us.exchange(0);
        rt::log("audio: channel %d: %u blocks, ran dry %u times since the last report, slowest block %.1f ms of %d; "
                "wake-up after a DSP frame %.2f ms (worst %.1f), longest gap %.1f ms (%d x %d ms queued)\n",
                s->channel, blocks, dry, worst / 1000.0, kBlockMs, wakes ? wake_sum / 1000.0 / wakes : 0.0,
                wake_worst / 1000.0, gap / 1000.0, s->nblocks, kBlockMs);
    }
    if (ndsp_ready && (summary || !bound.empty())) {
        static u32 last_dropped = 0;
        const u32 dropped = ndspGetDroppedFrames();
        if (dropped != last_dropped || summary)
            rt::log("audio: DSP dropped %lu frames since the last report (%lu frames played)\n",
                    static_cast<unsigned long>(dropped - last_dropped), static_cast<unsigned long>(ndspGetFrameCount()));
        last_dropped = dropped;
    }
}
}  // namespace n3ds

extern "C" {

// ---------- entry, init, errors ----------
int SDL_RunApp(int argc, char *argv[], SDL_main_func mainFunction, void *) {
    static char name[] = "motoracer";
    static char *default_argv[] = {name, nullptr};
    if (argc <= 0 || !argv) { argc = 1; argv = default_argv; }
    return mainFunction(argc, argv);
}

bool SDL_Init(SDL_InitFlags flags) { return SDL_InitSubSystem(flags); }
bool SDL_InitSubSystem(SDL_InitFlags flags) {
    if (flags & (SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK)) hid_init();
    return true;
}
const char *SDL_GetError(void) { return g_error; }
bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof g_error, fmt, ap);
    va_end(ap);
    return false;
}
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags, const char *title, const char *message, SDL_Window *) {
    rt::log("%s: %s\n", title ? title : "", message ? message : "");
    return true;
}
void SDL_free(void *p) { free(p); }

// ---------- time ----------
Uint64 SDL_GetTicks(void) { return now_us() / 1000; }
Uint64 SDL_GetTicksNS(void) { return now_us() * 1000; }
void SDL_Delay(Uint32 ms) { svcSleepThread(static_cast<s64>(ms) * 1000000); }
void SDL_DelayPrecise(Uint64 ns) { svcSleepThread(static_cast<s64>(ns)); }
Uint64 SDL_GetPerformanceCounter(void) { return svcGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return static_cast<Uint64>(SYSCLOCK_ARM11); }

// ---------- window / display ----------
SDL_DisplayID SDL_GetPrimaryDisplay(void) { return 1; }
SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window *) { return 1; }
const SDL_DisplayMode *SDL_GetCurrentDisplayMode(SDL_DisplayID) { return &g_mode; }
SDL_Window *SDL_CreateWindow(const char *, int, int, SDL_WindowFlags) { return reinterpret_cast<SDL_Window *>(&g_window_tag); }
void SDL_DestroyWindow(SDL_Window *) {}
bool SDL_SetWindowFullscreen(SDL_Window *, bool) { return true; }
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *) { return SDL_WINDOW_FULLSCREEN; }
SDL_WindowID SDL_GetWindowID(SDL_Window *) { return 1; }
bool SDL_GetWindowSize(SDL_Window *, int *w, int *h) {
    if (w) *w = 400;
    if (h) *h = 240;
    return true;
}

// ---------- keyboard (none: the runtime only names scancodes for its logs) ----------
const char *SDL_GetScancodeName(SDL_Scancode) { return ""; }

// ---------- events ----------
void SDL_PumpEvents(void) { poll_pad(); }
bool SDL_PollEvent(SDL_Event *event) {
    // the runtime drains the queue in a loop: HID once per drain (an empty queue ends it)
    {
        std::lock_guard<std::mutex> lock(ev_mutex);
        if (!events.empty()) {
            if (event) *event = events.front();
            events.pop_front();
            return true;
        }
    }
    poll_pad();
    std::lock_guard<std::mutex> lock(ev_mutex);
    if (events.empty()) return false;
    if (event) *event = events.front();
    events.pop_front();
    return true;
}
bool SDL_PushEvent(SDL_Event *event) {
    if (!event) return false;
    push(*event);
    return true;
}

// ---------- gamepad (the built-in controls) ----------
bool SDL_HasGamepad(void) { return true; }
SDL_JoystickID *SDL_GetGamepads(int *count) {
    auto *ids = static_cast<SDL_JoystickID *>(malloc(2 * sizeof(SDL_JoystickID)));
    ids[0] = kPadId;
    ids[1] = 0;
    if (count) *count = 1;
    return ids;
}
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id) {
    hid_init();
    return id == kPadId ? reinterpret_cast<SDL_Gamepad *>(&g_pad_tag) : nullptr;
}
void SDL_CloseGamepad(SDL_Gamepad *) {}
bool SDL_GamepadConnected(SDL_Gamepad *g) { return g != nullptr; }
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *g) { return g ? kPadId : 0; }
const char *SDL_GetGamepadName(SDL_Gamepad *) { return "Nintendo 3DS"; }
bool SDL_GetGamepadButton(SDL_Gamepad *, SDL_GamepadButton button) {
    for (const PadButton &b : kButtons)
        if (b.button == button) return keys_now & b.mask;
    return false;
}
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *, SDL_GamepadAxis axis) {
    return axis >= 0 && axis < SDL_GAMEPAD_AXIS_COUNT ? axes_now[axis] : 0;
}

// ---------- audio ----------
SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID, const SDL_AudioSpec *) {
    if (!ndsp_init()) {
        SDL_SetError("ndsp unavailable");
        return 0;
    }
    return 2;
}
const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID) { return "3DS DSP"; }
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID, SDL_AudioSpec *spec, int *sample_frames) {
    if (spec) *spec = device_spec;
    if (sample_frames) *sample_frames = device_spec.freq * kBlockMs / 1000;
    return true;
}
// The post-mix callback marks the end of mixing for the desktop profiler; the 3DS mixes on another
// core (prof.cpp ignores it there).
bool SDL_SetAudioPostmixCallback(SDL_AudioDeviceID, SDL_AudioPostmixCallback, void *) { return true; }
bool SDL_SetAudioDeviceGain(SDL_AudioDeviceID, float gain) {
    device_gain = std::clamp(gain, 0.f, 1.f);
    if (ndsp_ready) ndspSetMasterVol(device_gain);
    return true;
}
SDL_AudioStream *SDL_CreateAudioStream(const SDL_AudioSpec *src, const SDL_AudioSpec *) {
    if (!src || (src->channels != 1 && src->channels != 2) || src->freq < 4000 || src->freq > 96000 ||
        (src->format != SDL_AUDIO_S16LE && src->format != SDL_AUDIO_F32)) {
        SDL_SetError("3DS audio: unsupported stream format %x/%d/%d", src ? src->format : 0,
                     src ? src->channels : 0, src ? src->freq : 0);
        return nullptr;
    }
    auto *s = new SDL_AudioStream;
    s->src = *src;
    return s;
}
bool SDL_SetAudioStreamGetCallback(SDL_AudioStream *s, SDL_AudioStreamCallback cb, void *user) {
    s->get = cb;
    s->user = user;
    return true;
}
bool SDL_PutAudioStreamData(SDL_AudioStream *s, const void *buf, int len) {
    const auto *p = static_cast<const uint8_t *>(buf);
    s->data.insert(s->data.end(), p, p + len);
    return true;
}
bool SDL_BindAudioStream(SDL_AudioDeviceID, SDL_AudioStream *s) {
    if (!ndsp_init()) return SDL_SetError("ndsp unavailable");
    if (s->running) return true;
    if (s->channel < 0) {
        if (next_channel >= 24) return SDL_SetError("no DSP channel left");
        s->channel = next_channel++;
        s->block_frames = (s->src.freq * kBlockMs / 1000 + 7) & ~7;
        s->nblocks = blocks_for(s->src);
        const size_t bytes = static_cast<size_t>(s->nblocks) * s->block_frames * 4;
        s->pcm = static_cast<int16_t *>(linearAlloc(bytes));
        if (!s->pcm) return SDL_SetError("audio: no linear memory for the wave buffers");
        std::memset(s->pcm, 0, bytes);
    }
    ndspChnReset(s->channel);
    ndspChnSetInterp(s->channel, NDSP_INTERP_POLYPHASE);
    ndspChnSetRate(s->channel, static_cast<float>(s->src.freq));
    ndspChnSetFormat(s->channel, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {1.f, 1.f};   // front left / right at full volume
    ndspChnSetMix(s->channel, mix);
    for (int i = 0; i < s->nblocks; i++) {
        s->wave[i] = ndspWaveBuf{};
        s->wave[i].data_vaddr = s->pcm + static_cast<size_t>(i) * s->block_frames * 2;
        s->wave[i].nsamples = static_cast<u32>(s->block_frames);
        s->wave[i].status = NDSP_WBUF_DONE;
    }
    // Core: New 3DS, the third core (all streams); old 3DS, the system core for the first stream (the
    // game's sounds, which open first) and the application core for the rest (the CD music: it
    // mostly waits for the SD card). Priority: above the game thread (0x2f), below the graphics
    // render thread on core 2 (0x18, the highest an application thread may take: its ~4 ms of replay
    // per frame must not wait behind a CD block's decoding; the queued audio covers 140-240 ms). The
    // game's sounds (0x19) above the CD music (0x1a): threads of one priority never preempt each other,
    // and a CD block (Ogg decoding, SD reads) can take 10-90 ms. On the application core (old 3DS: core
    // 0, shared with the game) both two lower, 0x1b / 0x1c: below libctru's GSP event thread there
    // (0x1a), which hands the GX queue's next entries to the GPU and signals the vblanks (an Ogg block's
    // decoding must not hold those up); still above the game thread. 32 KB of stack.
    const bool cd = is_cd_rate(s->src);
    auto prio_on = [cd](int core) { return (core == -2 ? 0x1b : 0x19) + (cd ? 1 : 0); };
    s->core = is_new3ds ? 2 : syscore_ok ? 1 : -2;
    s->running = true;
    s->thread = threadCreate(stream_thread, s, 32 * 1024, prio_on(s->core), s->core, false);
    if (!s->thread && s->core != -2) s->thread = threadCreate(stream_thread, s, 32 * 1024, prio_on(-2), s->core = -2, false);
    const int prio = prio_on(s->core);
    if (!s->thread) {
        s->running = false;
        return SDL_SetError("audio: cannot create the stream's thread");
    }
    if (s->core == 1) syscore_ok = false;
    {
        std::lock_guard<std::mutex> lock(streams_mu);
        bound.push_back(s);
    }
    rt::log("audio: stream on DSP channel %d (%s %d ch %d Hz, %d x %d frames, thread on core %d, priority 0x%x, "
            "woken by DSP frames)\n", s->channel, s->src.format == SDL_AUDIO_F32 ? "f32" : "s16", s->src.channels,
            s->src.freq, s->nblocks, s->block_frames, s->core, prio);
    return true;
}
void SDL_UnbindAudioStream(SDL_AudioStream *s) {
    if (!s) return;
    std::lock_guard<std::mutex> lock(streams_mu);
    stop_stream(s);
    bound.erase(std::remove(bound.begin(), bound.end(), s), bound.end());
}
void SDL_DestroyAudioStream(SDL_AudioStream *s) {
    if (!s) return;
    SDL_UnbindAudioStream(s);
    if (s->pcm) linearFree(s->pcm);
    delete s;
}

// ---------- surfaces (dev snapshots) ----------
SDL_Surface *SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format, void *pixels, int pitch) {
    auto *s = static_cast<SDL_Surface *>(calloc(1, sizeof(SDL_Surface)));
    s->format = format;
    s->w = width;
    s->h = height;
    s->pitch = pitch;
    s->pixels = pixels;
    s->refcount = 1;
    return s;
}
void SDL_DestroySurface(SDL_Surface *s) { free(s); }
bool SDL_SaveBMP(SDL_Surface *s, const char *file) {   // 24-bit bottom-up BMP
    FILE *f = fopen(file, "wb");
    if (!f) return SDL_SetError("cannot write %s", file);
    const uint32_t row = static_cast<uint32_t>((s->w * 3 + 3) & ~3), size = row * static_cast<uint32_t>(s->h);
    fwrite("BM", 1, 2, f);
    put32(f, 54 + size); put32(f, 0); put32(f, 54);
    put32(f, 40); put32(f, static_cast<uint32_t>(s->w)); put32(f, static_cast<uint32_t>(s->h));
    put16(f, 1); put16(f, 24); put32(f, 0); put32(f, size); put32(f, 2835); put32(f, 2835); put32(f, 0); put32(f, 0);
    std::vector<uint8_t> line(row, 0);
    for (int y = s->h - 1; y >= 0; y--) {
        for (int x = 0; x < s->w; x++) {
            const uint32_t c = read_pixel(s, x, y);
            line[x * 3] = c & 255;
            line[x * 3 + 1] = (c >> 8) & 255;
            line[x * 3 + 2] = (c >> 16) & 255;
        }
        fwrite(line.data(), 1, row, f);
    }
    fclose(f);
    return true;
}

}  // extern "C"

// System software keyboard (swkbd applet) for the game's text entry (host_window.cpp, "system
// keyboard"). Called on the game thread between frames. The applet takes the GPU and both screens
// while it runs, so the render thread must be idle and no citro3d frame open: drain() first, and
// "busy" (try again at the next pump) if a frame is still open. citro3d's and ndsp's own APT hooks
// handle the GPU state and the sound around the applet, as for the HOME Menu.
// MOTORACER_SWKBD_TEXT (dev): returns that text without the applet (scripted tests cannot type into
// it); "MOTORACER_SWKBD_TEXT=!CANCEL" acts as a cancelled keyboard.
namespace n3ds {
enum class TextInput { Ok, Cancelled, Busy };
TextInput text_input(const char *hint, const std::string &initial, int max_chars, std::string &out) {
    if (const char *fake = getenv("MOTORACER_SWKBD_TEXT")) {
        rt::log("swkbd: dev text \"%s\" (no applet)\n", fake);
        if (!strcmp(fake, "!CANCEL")) return TextInput::Cancelled;
        out = fake;
        return TextInput::Ok;
    }
    n3ds_gfx::drain();
    if (n3ds_gfx::in_frame()) return TextInput::Busy;
    SwkbdState kbd;
    swkbdInit(&kbd, SWKBD_TYPE_QWERTY, 2, max_chars);
    swkbdSetHintText(&kbd, hint);
    swkbdSetInitialText(&kbd, initial.c_str());
    swkbdSetValidation(&kbd, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    swkbdSetFeatures(&kbd, SWKBD_FIXED_WIDTH);
    std::vector<char> buf(static_cast<size_t>(max_chars) * 4 + 1);
    rt::log("swkbd: open (%s, up to %d)\n", hint, max_chars);
    const SwkbdButton b = swkbdInputText(&kbd, buf.data(), buf.size());
    n3ds_gfx::after_applet();
    if (b != SWKBD_BUTTON_CONFIRM) {
        rt::log("swkbd: closed without text (button %d, result %d)\n", static_cast<int>(b),
                static_cast<int>(swkbdGetResult(&kbd)));
        return TextInput::Cancelled;
    }
    out = buf.data();
    rt::log("swkbd: \"%s\"\n", out.c_str());
    return TextInput::Ok;
}
}  // namespace n3ds
#endif
