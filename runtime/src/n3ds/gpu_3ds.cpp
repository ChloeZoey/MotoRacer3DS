// host::gpu on the 3DS (docs/notes/30-3ds-port.md, Graphics): CPU-drawn frames (the 640x480 menus) go
// to the top screen as one textured quad — the CPU halves the picture with 2x2 averages straight into a
// tiled RGB565 texture (320x240 of the 400x240 screen, black bars at the sides); the bottom screen is
// cleared. There is no SDL_GPU device.
#include <algorithm>
#include <cstring>
#include <vector>

#include "host/host_gpu.h"
#include "runtime.h"
#include "gfx3ds.h"
#include "menu_screen.h"

namespace n3ds_gfx {

namespace {
inline uint32_t to565(uint16_t p, bool rgb555) {
    return rgb555 ? ((p & 0x7FE0u) << 1) | ((p & 0x0200u) >> 4) | (p & 0x1Fu) : p;
}
}  // namespace

void downscale_to_tex(const uint8_t *px, uint32_t w, uint32_t h, uint32_t pitch, bool rgb555, uint16_t *tex,
                      uint32_t tw, uint32_t dw, uint32_t dh) {
    if (!dw || !dh) return;
    const bool half = dw * 2 == w && dh * 2 == h;
    for (uint32_t oy = 0; oy < dh; oy++) {
        uint16_t *o = tex + (oy >> 3) * (tw >> 3) * 64 + morton_y[oy & 7];
        if (half) {
            const uint16_t *r0 = reinterpret_cast<const uint16_t *>(px + static_cast<size_t>(2 * oy) * pitch);
            const uint16_t *r1 = reinterpret_cast<const uint16_t *>(px + static_cast<size_t>(2 * oy + 1) * pitch);
            if (!rgb555) {
                for (uint32_t ox = 0; ox < dw; ox++) {
                    // the three 565 channels spread apart in one word: four pixels summed, divided by 4
                    uint32_t a = r0[2 * ox], b = r0[2 * ox + 1], c = r1[2 * ox], d = r1[2 * ox + 1];
                    a = (a | a << 16) & 0x07E0F81Fu;
                    b = (b | b << 16) & 0x07E0F81Fu;
                    c = (c | c << 16) & 0x07E0F81Fu;
                    d = (d | d << 16) & 0x07E0F81Fu;
                    uint32_t s = ((a + b + c + d) >> 2) & 0x07E0F81Fu;
                    o[morton_x[ox]] = static_cast<uint16_t>(s | s >> 16);
                }
            } else {
                for (uint32_t ox = 0; ox < dw; ox++) {
                    uint32_t a = to565(r0[2 * ox], true), b = to565(r0[2 * ox + 1], true);
                    uint32_t c = to565(r1[2 * ox], true), d = to565(r1[2 * ox + 1], true);
                    a = (a | a << 16) & 0x07E0F81Fu;
                    b = (b | b << 16) & 0x07E0F81Fu;
                    c = (c | c << 16) & 0x07E0F81Fu;
                    d = (d | d << 16) & 0x07E0F81Fu;
                    uint32_t s = ((a + b + c + d) >> 2) & 0x07E0F81Fu;
                    o[morton_x[ox]] = static_cast<uint16_t>(s | s >> 16);
                }
            }
        } else {
            const uint32_t sy = std::min(h - 1, static_cast<uint32_t>((oy + 0.5f) * h / dh));
            const uint16_t *r = reinterpret_cast<const uint16_t *>(px + static_cast<size_t>(sy) * pitch);
            for (uint32_t ox = 0; ox < dw; ox++) {
                const uint32_t sx = std::min(w - 1, static_cast<uint32_t>((ox + 0.5f) * w / dw));
                o[morton_x[ox]] = static_cast<uint16_t>(to565(r[sx], rgb555));
            }
        }
    }
}

}  // namespace n3ds_gfx

namespace host::gpu {

namespace g = n3ds_gfx;

namespace {

C3D_Tex frame_tex;
bool frame_tex_ready = false;

// Presents a 16-bit picture on the top screen, scaled to fit (never enlarged), black elsewhere.
void present16(const uint8_t *px, uint32_t w, uint32_t h, uint32_t pitch, bool rgb555) {
    g::init();
    if (!frame_tex_ready) {
        if (!C3D_TexInit(&frame_tex, 512, 256, GPU_RGB565) || !frame_tex.data) {   // out of linear memory: not shown
            static uint32_t failed = 0;
            if (failed++ % 600 == 0)
                rt::log("3ds gfx: no linear memory for the menu picture's texture (%u KB free): frame skipped (%u times)\n",
                        static_cast<unsigned>(linearSpaceFree() >> 10), static_cast<unsigned>(failed));
            return;
        }
        frame_tex_ready = true;
        memset(frame_tex.data, 0, frame_tex.size);
        C3D_TexSetFilter(&frame_tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&frame_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }
    const uint64_t t0 = svcGetSystemTick();
    const float scale = std::min(1.f, std::min(static_cast<float>(g::TOP_W) / w, static_cast<float>(g::TOP_H) / h));
    const uint32_t dw = std::min<uint32_t>(512, static_cast<uint32_t>(w * scale + 0.5f));
    const uint32_t dh = std::min<uint32_t>(256, static_cast<uint32_t>(h * scale + 0.5f));
    const float ox = static_cast<float>((g::TOP_W - static_cast<int>(dw)) / 2);
    const float oy = static_cast<float>((g::TOP_H - static_cast<int>(dh)) / 2);
    g::drain();   // citro3d on this thread: the render thread must be idle
    const uint32_t ticket = g::issue();
    g::frame_begin(true, ticket);   // the GPU is done with the previous frame (and the texture)
    g::downscale_to_tex(px, w, h, pitch, rgb555, static_cast<uint16_t *>(frame_tex.data), 512, dw, dh);
    GSPGPU_FlushDataCache(frame_tex.data, frame_tex.size);
    // stereo: the picture behind the screen at the menus' backdrop depth, its buttons / cards in front of
    // it (one scheme with the Direct3D menu frames: d3d_c3d.cpp render())
    const float sl = g::slider();
    const bool stereo = sl > 0.02f;
    const float sep = stereo ? g::stereo_sep() * sl : 0.f;
    g::Card cards[g::MAX_CARDS];
    float card = g::stereo_menu_bg();
    const int ncards = g::menu_cards(cards, g::MAX_CARDS, &card);
    g::menus_seen = true;
    g::set_stereo(stereo);
    // the menus' bottom screen / touch and the D-pad's focus box (menu_screen.h)
    static n3ds_menu::Snap menu;
    n3ds_menu::snapshot(menu, false, scale, ox, oy, dw, dh);
    for (int eye = 0; eye < (stereo ? 2 : 1); eye++) {
        const g::Screen scr = eye ? g::TOP_RIGHT : g::TOP_LEFT;
        const float px = eye ? 0.5f * sep : -0.5f * sep;   // this eye's offset at infinity: left eye's to the left
        g::draw_on(scr, true, 0x000000FF);
        g::set_screen_map(scr, 1.f, 0.f, 0.f, false);
        g::draw_picture(ox, oy, static_cast<float>(dw), static_cast<float>(dh), &frame_tex, -2.f * px * g::stereo_menu_bg() / g::TOP_W,
                        scale, cards, ncards, -2.f * px * card / g::TOP_W);
        n3ds_menu::draw_focus_top(menu, -2.f * px * card / g::TOP_W);
    }
    if (n3ds_menu::wants_bottom(menu)) {
        g::draw_on(g::BOTTOM, true, 0x000000FF);
        n3ds_menu::draw_bottom(menu, &frame_tex, nullptr, nullptr);
        g::note_bottom(false);
    } else {
        if (!g::bottom_skip_black()) g::draw_on(g::BOTTOM, true, 0x000000FF);   // black, unless it shows black already
        g::note_bottom(true);
    }
    // (no arena_flip: this frame's vertices are draw_quad's; the vertex arena holds the Direct3D recording,
    // which may have draws pending for its own hand-over)
    g::frame_end();
    g::rstats.frames++;
    g::cpu_frame_presented = true;
    g::rstats.cpu_present_us += (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000);
    g::stats_tick();
}

}  // namespace

SDL_GPUDevice *device() { return nullptr; }
void apply_vsync() {}
void present(SDL_GPUCommandBuffer *, SDL_GPUTexture *, uint32_t, uint32_t, const Crop &) {}
void present_placed(SDL_GPUCommandBuffer *, SDL_GPUTexture *, uint32_t, uint32_t, const Crop &, const Crop &) {}

void present_rgba(const uint32_t *px, uint32_t w, uint32_t h, const Crop &) {
    if (w > 2048 || h > 2048) return;
    static std::vector<uint16_t> tmp;
    tmp.resize(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < tmp.size(); i++) {   // RGBA8 (R in the low byte) -> 565
        const uint32_t p = px[i];
        tmp[i] = static_cast<uint16_t>(((p >> 3) & 0x1F) << 11 | ((p >> 10) & 0x3F) << 5 | ((p >> 19) & 0x1F));
    }
    present16(reinterpret_cast<const uint8_t *>(tmp.data()), w, h, w * 2, false);
}

void present_rgb16(const uint8_t *px, uint32_t w, uint32_t h, uint32_t pitch, bool rgb555) {
    if (w > 2048 || h > 2048) return;
    present16(px, w, h, pitch, rgb555);
}

Crop widescreen_vote(bool, uint32_t game_w, uint32_t game_h) { return Crop{0, 0, game_w, game_h}; }
void set_game_size(uint32_t, uint32_t) {}
// touch on the bottom screen (sdl_3ds.cpp sends it as the mouse, in bottom-screen pixels) -> the menu page
bool window_to_game(float x, float y, int *gx, int *gy) { return n3ds_menu::touch_to_game(x, y, gx, gy); }
uint32_t render_scale(uint32_t, uint32_t) { return 1; }

}  // namespace host::gpu
