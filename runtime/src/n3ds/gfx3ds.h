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

// Frame: begin (waits for vblank pacing when `sync`, and for the GPU to finish the previous frame),
// end (submits; linked targets drawn on are shown).
void frame_begin(bool sync);
void frame_end();
bool in_frame();
// Start drawing on a screen target; `clear`: fill colour (0xRRGGBBAA) and depth first.
void draw_on(Screen s, bool clear, uint32_t rgba = 0x000000FF);
// An empty frame that is not shown (for flushes): the targets drawn on are not transferred.
void hide_targets();

// Vertex / index arena of the frame being recorded (linear memory).
dx::gpu::TLVertex *alloc_vertices(uint32_t n);   // nullptr when full
uint16_t *alloc_indices(uint32_t n);
dx::gpu::TLVertex *vertex_base();
void arena_flip();                                 // after a frame's GPU work was submitted
void arena_reset_current();                        // reuse the current arena (after a synchronous flush)

// Shader uniforms. map: clip.x = mx[0]*sx + mx[1]*sy + mx[2], clip.y likewise with my.
void set_map(const float mx[3], const float my[3]);
// Maps game pixels (gx, gy) -> screen pixels (ox + gx * s, oy + gy * s) on a screen target (with the
// Direct3D half-pixel shift: pixel centres at integers).
void set_screen_map(Screen s, float scale, float ox, float oy, bool d3d_centres = true);
// Whether the current map mirrors the winding (for cull mode translation).
bool map_mirrors();
void set_eye(float ex, float ey, float conv, float pop);
void set_texm(float su, float sv, float ou, float ov);
void state_dirty();                                // forget cached GPU state (other code changed it)

// Untextured / textured screen-space quad in pixels of the current map (draws immediately).
void draw_quad(float x0, float y0, float x1, float y1, uint32_t argb_tl, uint32_t argb_tr, uint32_t argb_bl,
               uint32_t argb_br, C3D_Tex *tex = nullptr, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1);

// Stereo: the 3D slider (0..1) read once per presented frame.
float slider();
void set_stereo(bool on);                           // top screen 3D mode for the next frames

// Per-texture tiling helpers: offset (in pixels) of (x, y) in an 8x8-tiled texture of width w.
uint32_t tile_offset(uint32_t x, uint32_t y, uint32_t w);
extern uint16_t morton_x[1024], morton_y[1024];    // set by init: x / y parts of the in-tile Morton index

// A 16-bit picture (565, or 555) into an RGB565 tiled texture of width tw at dw x dh (top-left): 2x2
// averages for an exact half (the menus' 1-pixel checker transparency blends as on a CRT), else nearest.
void downscale_to_tex(const uint8_t *px, uint32_t w, uint32_t h, uint32_t pitch, bool rgb555, uint16_t *tex,
                      uint32_t tw, uint32_t dw, uint32_t dh);

extern bool cpu_frame_presented;   // set by the CPU-frame presenter (the race HUD layout starts over)

// Profiling / stats
struct Stats {
    uint32_t frames, draws, tris, tex_converts, flushes, clears, merged;
    uint64_t cpu_present_us;
};
extern Stats stats;
void stats_tick();   // logs every 5 s with MOTORACER_GPU_STATS (or MOTORACER_PROF)

}  // namespace n3ds_gfx
