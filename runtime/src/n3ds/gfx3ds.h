// citro3d context shared by the frame presenter (gpu_3ds.cpp) and the Direct3D backend (d3d_c3d.cpp)
// (docs/notes/30-3ds-port.md, Graphics).
//
// Render targets (VRAM): the top screen's left and right images (240x400 rotated, RGBA8 + D24S8) and the
// bottom screen (240x320, RGBA8 + D24S8). Every draw goes through one vertex shader (d3d.v.pica) that
// takes the game's D3DTLVERTEX records as they are; vertices and indices live in a per-frame linear
// memory arena (two, alternating: the GPU reads one frame's while the game fills the next one's).
#pragma once
#include <3ds.h>
#include <citro3d.h>

#include <cstddef>
#include <cstdint>

#include "dx/d3d_gpu.h"

namespace n3ds_gfx {

constexpr int TOP_W = 400, TOP_H = 240, BOT_W = 320, BOT_H = 240;

enum Screen { TOP_LEFT = 0, TOP_RIGHT = 1, BOTTOM = 2 };

void init();                                   // gfx + citro3d + targets + shader (once)
C3D_RenderTarget *target(Screen s);
bool targets_rgba8();   // colour buffers RGBA8 (else RGB565)
// Memory-fill clear of a target (colour 0xRRGGBBAA, converted to the buffer's format; depth 24-bit).
void clear(Screen s, C3D_ClearBits bits, uint32_t rgba, uint32_t depth);

// GPU frames are numbered by tickets in submission order (issue() on the recording thread, for every
// frame handed to citro3d: presented, flushed or CPU-drawn). done() is the newest ticket the GPU has
// finished with (its vertices, textures may be reused / freed).
uint32_t issue();
uint32_t issued();
uint32_t done();
void wait_done(uint32_t ticket);    // blocks until done() >= ticket (never for a ticket not issued yet)
void all_done();                    // after a synchronous transfer: everything issued is finished
// Around C3D_SyncDisplayTransfer outside a frame (read-backs): citro3d waits for the transfer with
// gspWaitForEvent(PPF, false), but libctru's PPF event is sticky (every frame's screen transfers set it),
// so that wait returns at once. transfer_begin() before it: the previous frame's queue and citro3d's
// callback are done; transfer_wait() after it: the transfer has run and the callback with it.
void transfer_begin();
void transfer_wait();

// Render thread (New 3DS: core 2): the game thread records a frame and posts its replay; the replay's
// citro3d work (frame begin / vsync wait, commands, frame end) runs there while the game goes on with
// the next frame. citro3d is never used by two threads at once: every direct use on the game thread
// (CPU-drawn frames, flushes for downloads) drains the render thread first.
bool async();                                   // the render thread runs (else everything is synchronous)
void post(void (*job)(void *), void *arg);      // waits until the previous job was taken, then queues this one
void drain();                                   // waits until no job is queued or running
void wait_job(void *arg);                       // waits until no job with this argument is queued or running
extern uint64_t game_wait_us;                   // time the game thread spent waiting for the render thread

// Frame: begin (waits for vblank pacing when `sync`, and for the GPU to finish the previous frame),
// end (submits; linked targets drawn on are shown). ticket: from issue().
void frame_begin(bool sync, uint32_t ticket);
void frame_end();
void split();   // C3D_FrameSplit with this backend's command-list flush (before a memory fill in the frame)
// Early submission (MOTORACER_3DS_EARLY, on by default): kick() ends the current command list and runs
// the GPU queue at once, so the GPU draws it while the CPU builds the rest of the frame (citro3d alone
// starts the GPU at frame end). early_chunk(): draws per command list (0: off, kick() does nothing).
void kick();
int early_chunk();
// In a frame, before its draws: a GX texture copy of a converted texture (linear memory, flushed) into
// its VRAM block (MOTORACER_3DS_TEX_VRAM, d3d_c3d.cpp).
void copy_to_vram(const void *src, void *dst, uint32_t size);
bool in_frame();
// The frame's command buffer is over 90% full (libctru panics when it overflows): the caller drops the
// rest of the frame's draws (logged at most every 5 s). Stays true until the next frame begins.
bool cmdbuf_full();
// Start drawing on a screen target; `clear`: fill colour (0xRRGGBBAA) and depth first.
void draw_on(Screen s, bool clear, uint32_t rgba = 0x000000FF, bool colour = true);   // colour false: depth only
// An empty frame that is not shown (for flushes): the targets drawn on are not transferred.
void hide_targets();

// Vertex / index arena of the frame being recorded (linear memory; three, in turn).
dx::gpu::TLVertex *alloc_vertices(uint32_t n);   // nullptr when full
uint16_t *alloc_indices(uint32_t n);
dx::gpu::TLVertex *vertex_base();
void arena_flush();                                // the current arena's data out of the CPU caches (before the GPU reads it)
void arena_flip(uint32_t ticket);                  // the current arena belongs to frame `ticket`; the next one (waits until free)
void arena_reset_current();                        // reuse the current arena (after a synchronous flush)

// Shader uniforms. map: clip.x = mx[0]*sx + mx[1]*sy + mx[2], clip.y likewise with my.
void set_map(const float mx[3], const float my[3]);
// Maps game pixels (gx, gy) -> screen pixels (ox + gx * s, oy + gy * s) on a screen target (with the
// Direct3D half-pixel shift: pixel centres at integers).
// kx: horizontal enlargement about the screen's centre (stereo overscan).
void set_screen_map(Screen s, float scale, float ox, float oy, bool d3d_centres = true, float kx = 1.f);
// Whether the current map mirrors the winding (for cull mode translation).
bool map_mirrors();
// Stereo: this eye's clip offset at infinity (ey: screen x), the screen plane's sz and the depth curve
// (d3d.v.pica); set_eye_const: a constant clip offset (screen x) for flat pictures, and rmin > 0 a floor on
// conv / sz (the deepest a 3D draw goes: 1 - rmin^gamma of the separation).
void set_eye(float ex, float ey, float conv, float gamma);
void set_eye_const(float cy, float rmin = 0.f);
void set_texm(float su, float sv, float ou, float ov);
// w from the game's rhw (perspective-correct: textured draws) or w = 1 (untextured draws: the game leaves
// rhw unset there; Direct3D 5 interpolates their colours in screen space).
void set_perspective(bool on);
void state_dirty();                                // forget cached GPU state (other code changed it)

// Untextured / textured screen-space quad in pixels of the current map (draws immediately; its vertices
// are in a small arena of the executing frame, not the recording arena).
void draw_quad(float x0, float y0, float x1, float y1, uint32_t argb_tl, uint32_t argb_tr, uint32_t argb_bl,
               uint32_t argb_br, C3D_Tex *tex = nullptr, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1,
               float shift = 0.f,    // shift: constant clip offset in screen x (stereo depth of a flat picture)
               bool far_depth = false);   // also write the far depth (a background replacing a clear)

// A CPU-drawn picture (dw x dh texels at the top-left of a 512x256 texture) at (ox, oy) on the current
// screen, flat at clip shift `shift`; then each of the n card boxes (game pixels of a picture drawn at
// `scale` screen pixels per game pixel) again over it at `card_shift` (the menus' raised buttons).
struct Card { float x0, y0, x1, y1; };
void draw_picture(float ox, float oy, float dw, float dh, C3D_Tex *tex, float shift, float scale = 1.f,
                  const Card *cards = nullptr, int n = 0, float card_shift = 0.f);

// Stereo settings (env overrides, docs/notes/30-3ds-port.md): total separation in pixels at infinity at
// full slider; the screen plane's sz and the depth curve in races and elsewhere; the depth of flat
// pictures (fraction of the separation).
float stereo_sep();
float stereo_conv(bool race);
float stereo_gamma();
float stereo_flat_depth();
// Outside races (menus, one fixed scheme; gfx3ds.cpp): the pictures' depth, the menu cards' depth, the 3D
// models' screen plane sz and depth curve, and the floor that keeps them in front of the pictures.
// menus_seen: a CPU-drawn menu frame was presented (before it: the intro, which keeps the scene curve).
float stereo_menu_bg();
float stereo_menu_card();
float stereo_menu_conv();
float stereo_menu_model_conv(int page);
float stereo_menu_model_gamma();
float stereo_menu_floor();
extern bool menus_seen;
// The menu page's sprite buttons / cards (the game's item list) in 640x480 game pixels, for the card depth:
// at most `max` boxes (x0, y0, x1, y1) into `out`; 0 outside the menus. Game thread.
constexpr int MAX_CARDS = 12;
int menu_cards(Card *out, int max, float *depth, bool new_page_shown = false);

// Stereo: the 3D slider (0..1) read once per presented frame.
float slider();
void set_stereo(bool on);                           // top screen 3D mode for the next frames
// The bottom screen when it only shows black (menus): bottom_skip_black() = it shows a black picture
// already (no clear / transfer needed; MOTORACER_3DS_BOTTOM_SKIP=0 draws it every frame); note_bottom()
// after a presented frame drew it (black or not). Applets reset it.
bool bottom_skip_black();
void note_bottom(bool black);
// Race frames: the bottom's gradient background writes colour and far depth instead of a memory fill
// first; MOTORACER_3DS_BOTTOM_FILL=1 fills it as well (A/B).
bool bottom_fill();
// Race frames: the top targets' clear fills depth only (the game draws the whole 3D view itself and
// clears only depth; seams between polygons then show the previous frame instead of black);
// MOTORACER_3DS_RACE_CLEAR=colour fills black as well (A/B).
bool race_depth_only();
// After a system applet (software keyboard) ran between frames: forget cached GPU / display state.
void after_applet();

// Per-texture tiling helpers: offset (in pixels) of (x, y) in an 8x8-tiled texture of width w.
uint32_t tile_offset(uint32_t x, uint32_t y, uint32_t w);
extern uint16_t morton_x[1024], morton_y[1024];    // set by init: x / y parts of the in-tile Morton index

// A 16-bit picture (565, or 555) into an RGB565 tiled texture of width tw at dw x dh (top-left): 2x2
// averages for an exact half (the menus' 1-pixel checker transparency blends as on a CRT), else nearest.
void downscale_to_tex(const uint8_t *px, uint32_t w, uint32_t h, uint32_t pitch, bool rgb555, uint16_t *tex,
                      uint32_t tw, uint32_t dw, uint32_t dh);

extern bool cpu_frame_presented;   // set by the CPU-frame presenter (the race HUD layout starts over)

// Dev screenshots (MOTORACER_3DS_SHOT, gfx3ds.cpp): the targets as the frame before the next one begun
// left them, to sdmc:/3ds/MotoRacer/shot_<tag>_<target>.raw.
void request_shot(uint32_t tag);

// Profiling / stats
// Recording-side counters (game thread) and replay-side ones (the thread that replays: never reset by
// the game thread; stats_tick reports the difference).
struct Stats {
    uint32_t tex_converts, flushes, merged;
    uint64_t record_present_us;   // game thread: handing frames over (with its waits)
};
struct RStats {
    uint32_t frames, draws, tris, clears;
    uint64_t cpu_present_us;      // replay: frame begin .. frame end (with the vsync / GPU wait)
    uint64_t sync_wait_us;        // of which waiting in frame begin
    uint64_t frame_end_us;        // of which in C3D_FrameEnd (submission, cache flush)
    uint32_t late, timed;         // presents after a missed refresh; frames with citro3d times
    float cpu_ms, gpu_ms, cpu_max, gpu_max;   // citro3d's per-frame CPU / GPU times: sums, window maxima
};
extern Stats stats;
extern RStats rstats;
void stats_tick();   // logs every 5 s with MOTORACER_GPU_STATS (or MOTORACER_PROF)

}  // namespace n3ds_gfx
