// dx::gpu on the 3DS (docs/notes/30-3ds-port.md, Graphics): the game's Direct3D triangles drawn by the
// PICA200 through citro3d.
//
// Recording: every draw of a frame is recorded (state, texture, vertex batch, indices in the frame's
// linear-memory arena) and replayed when the frame is presented — once per eye in stereoscopic 3D, and
// with the race HUD's corner elements moved to the bottom screen. The vertices are the game's
// D3DTLVERTEX records, copied as they are; the vertex shader maps them (d3d.v.pica).
// The guest back buffer and the GPU picture are kept in step as on the PSP: a Clear with nothing drawn
// yet stays pending (a CPU-drawn menu frame applies it in guest memory and is presented as a CPU frame),
// CPU drawing before GPU drawing is uploaded as a textured quad, and GPU drawing the CPU wants to read is
// rendered and copied back (display transfer).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "dx/d3d_gpu.h"
#include "dx/ddraw_internal.h"
#include "game/game_hooks.h"
#include "host/host_video.h"
#include "runtime.h"
#include "gfx3ds.h"
#include "menu_screen.h"
#include "race_map.h"

namespace dx::gpu {

using namespace rt;
namespace g = n3ds_gfx;

namespace {

enum {
    RS_TEXTUREADDRESS = 3, RS_ZENABLE = 7, RS_SHADEMODE = 9, RS_ZWRITEENABLE = 14, RS_ALPHATESTENABLE = 15,
    RS_TEXTUREMAG = 17, RS_TEXTUREMIN = 18, RS_SRCBLEND = 19, RS_DESTBLEND = 20, RS_TEXTUREMAPBLEND = 21,
    RS_CULLMODE = 22, RS_ZFUNC = 23, RS_ALPHAREF = 24, RS_ALPHABLENDENABLE = 27, RS_COLORKEYENABLE = 41,
};

// ---------- textures ----------
// A converted texture: its own C3D_Tex (linear memory). A new conversion makes a new one; the old one
// is freed only when the GPU can no longer be reading it (frames are recorded while the GPU still draws
// the previous one).
struct TexData {
    C3D_Tex tex;
    float su = 1, sv = 1;        // surface size / texture size
    float nu = 0, nv = 0;        // 1/16 texel
    uint32_t w = 0, h = 0;       // the surface's size (texels)
    bool alpha = false;          // Direct3D: the format has alpha (or a colour key)
    bool keyed = false;
    bool alpha_binary = false;   // every texel's alpha is 0 or full (keys, 1-bit alpha, RGBA4 with 0 / 15 only)
    uint8_t filt = 0xFF;         // filter / wrap last set on tex (bit0 mag, bit1 min, bit2 clamp)
};
struct Texture {
    TexData *data = nullptr;
    uint32_t version = ~0u, pal_version = ~0u;
};
std::vector<std::pair<TexData *, uint32_t>> graveyard;   // (data, ticket of the frame being recorded then)

// Textures in VRAM (MOTORACER_3DS_TEX_VRAM): the GPU samples VRAM much faster than FCRAM (the linear heap,
// shared with all four CPU cores). The CPU cannot write VRAM: a texture is converted into linear memory
// as before (the staging copy) and the replay of the frame that first uses it copies it into VRAM with a
// GX texture copy (in the frame's GPU queue, before its draws). The staging copy is freed once the GPU
// finished that frame. Textures go to VRAM while it has room (a reserve is kept), else stay in linear memory.
struct VramUpload { void *src, *dst; uint32_t size; };
std::vector<VramUpload> vram_pending;                        // converted since the last hand-over
std::vector<std::pair<void *, uint32_t>> staging_graveyard;  // (staging copy, ticket of its upload's frame)
bool tex_vram() {
    static const bool on = [] {
        const char *e = getenv("MOTORACER_3DS_TEX_VRAM");
        return e ? *e != '0' : true;
    }();
    return on;
}
// 8-bit paletted textures as 16-bit (RGB565, or RGBA5551 when colour-keyed) instead of RGBA8: half the
// memory and the GPU's texture bandwidth; the game draws a 16-bit 565 picture (MOTORACER_3DS_TEX16=0: RGBA8).
bool tex16() {
    static const bool on = [] {
        const char *e = getenv("MOTORACER_3DS_TEX16");
        return e ? *e != '0' : true;
    }();
    return on;
}

// Retired while recording: the frame that carries the recording (its ticket is issued at the hand-over,
// render()) may still draw it, and tickets issued in between (a CPU-drawn present16 frame) say nothing
// about that frame. So retirements wait here until render() tags them with the recording's own ticket.
std::vector<TexData *> retired_recording;
void retire(TexData *d) {
    if (d) retired_recording.push_back(d);
}
// Frees what the GPU can no longer read: retired while recording a frame the GPU has finished (earlier
// commands of that frame may still use it). all: everything (nothing is in flight).
void bury(bool all) {
    size_t k = 0;
    const uint32_t done = g::done();
    {
        size_t j = 0;
        for (auto &e : staging_graveyard) {
            if (all || e.second <= done) linearFree(e.first);
            else staging_graveyard[j++] = e;
        }
        staging_graveyard.resize(j);
    }
    for (auto &e : graveyard) {
        if (all || e.second <= done) {
            C3D_TexDelete(&e.first->tex);
            delete e.first;
        } else {
            graveyard[k++] = e;
        }
    }
    graveyard.resize(k);
}

uint32_t pot(uint32_t v) {
    uint32_t p = 8;
    while (p < v) p <<= 1;
    return p;
}

// MOTORACER_3DS_GARBAGE (dev): fill new textures / targets with magenta before use, as uninitialised
// memory on hardware would be (the emulator zeroes it): any magenta on screen is a texel or pixel that
// is shown without being written.
bool garbage_fill() {
    static const bool on = getenv("MOTORACER_3DS_GARBAGE") != nullptr;
    return on;
}

// Texel helpers per format: the alpha bits and the colour bits.
template <typename T> struct Fmt { T amask, cmask; };

// The average colour of n texels (alpha bits 0), for the three channel layouts with alpha: RGBA5551,
// RGBA4, RGBA8 (cmask 0xFFFE / 0xFFF0 / 0xFFFFFF00: three equal channels above the alpha bits).
template <typename T>
T average_colour(const T *c, int n, T cmask) {
    const int lo = __builtin_ctz(static_cast<uint32_t>(cmask));
    const int bits = __builtin_popcount(static_cast<uint32_t>(cmask)) / 3;
    const uint32_t m = (1u << bits) - 1;
    uint32_t out = 0;
    for (int ch = 0; ch < 3; ch++) {
        const int sh = lo + ch * bits;
        uint32_t sum = 0;
        for (int i = 0; i < n; i++) sum += (static_cast<uint32_t>(c[i]) >> sh) & m;
        out |= ((sum + static_cast<uint32_t>(n) / 2) / static_cast<uint32_t>(n)) << sh;
    }
    return static_cast<T>(out);
}

// Fills the padding of a power-of-two texture (x >= w, y >= h) with the edge texels, and gives fully
// transparent texels (colour-keyed or alpha 0) a visible colour, alpha kept 0, so that bilinear filtering
// at a sprite's edge blends towards the sprite's own colours instead of the key colour / garbage (a
// fringe that the alpha test or alpha blending lets through):
// - next to visible texels (the only transparent texels a bilinear sample mixes with a visible one): the
//   average of the visible ones among their 4 direct neighbours, else among the 4 diagonal ones;
// - the rest: the nearest visible texel in the row, else the nearest filled row of the column.
// (Before 2026-12-22 every transparent texel took its row's nearest visible texel: the one above or below
// a sprite's edge then took a colour from far along its row, e.g. Speed Bay's trees: the blue-tinted
// edge texels of the palms next to them in the atlas, blended in as blue lines along the trees' edges.)
template <typename T>
void finish_texels(T *px, uint32_t w, uint32_t h, uint32_t tw, uint32_t th, Fmt<T> f) {
    if (f.amask) {
        std::vector<uint8_t> vis(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) vis[y * w + x] = (px[y * tw + x] & f.amask) != 0;
        std::vector<uint8_t> got(vis);
        // MOTORACER_3DS_EDGE_FILL=row (dev): the row fill alone, as before 2026-12-22 (A/B)
        static const bool ring_on = [] { const char *e = getenv("MOTORACER_3DS_EDGE_FILL"); return !e || strcmp(e, "row") != 0; }();
        if (ring_on) {   // the ring next to visible texels (from visible texels only: computed before any is written)
            std::vector<std::pair<uint32_t, T>> ring;
            static const int d4[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            static const int dd[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
            for (uint32_t y = 0; y < h; y++)
                for (uint32_t x = 0; x < w; x++) {
                    if (vis[y * w + x]) continue;
                    T c[4];
                    int n = 0;
                    for (const auto *d : {d4, dd}) {
                        for (int k = 0; k < 4; k++) {
                            const int nx = static_cast<int>(x) + d[k][0], ny = static_cast<int>(y) + d[k][1];
                            if (nx < 0 || ny < 0 || nx >= static_cast<int>(w) || ny >= static_cast<int>(h)) continue;
                            if (vis[ny * w + nx]) c[n++] = static_cast<T>(px[ny * tw + nx] & f.cmask);
                        }
                        if (n) break;
                    }
                    if (n) ring.push_back({y * tw + x, average_colour<T>(c, n, f.cmask)});
                }
            for (const auto &r : ring) {
                px[r.first] = static_cast<T>((px[r.first] & f.amask) | r.second);
                got[(r.first / tw) * w + r.first % tw] = 1;
            }
        }
        for (uint32_t y = 0; y < h; y++) {   // rows: carry the last visible colour right, then left
            T *row = px + y * tw;
            const uint8_t *v = &vis[y * w];
            int last = -1;
            std::vector<int> left(w, -1);
            for (uint32_t x = 0; x < w; x++) { if (v[x]) last = static_cast<int>(x); left[x] = last; }
            int next = -1;
            for (int x = static_cast<int>(w) - 1; x >= 0; x--) {
                if (v[x]) { next = x; continue; }
                if (got[y * w + x]) continue;   // the ring above
                const int l = left[x];
                const int src = l < 0 ? next : next < 0 ? l : (x - l <= next - x ? l : next);
                if (src >= 0) {
                    row[x] = static_cast<T>((row[x] & f.amask) | (row[src] & f.cmask));
                    got[y * w + x] = 1;
                }
            }
        }
        for (uint32_t x = 0; x < w; x++) {   // rows with nothing visible: from the nearest row that got a colour
            int last = -1;
            for (uint32_t y = 0; y < h; y++) {
                if (got[y * w + x]) { last = static_cast<int>(y); continue; }
                if (last >= 0) px[y * tw + x] = static_cast<T>((px[y * tw + x] & f.amask) | (px[last * tw + x] & f.cmask));
            }
        }
    }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = w; x < tw; x++) px[y * tw + x] = px[y * tw + w - 1];
    for (uint32_t y = h; y < th; y++) memcpy(px + y * tw, px + (h - 1) * tw, sizeof(T) * tw);
}

// MOTORACER_3DS_TEX_DUMP=1 (dev): every converted texture, as converted (before tiling), to
// sdmc:/3ds/MotoRacer/tex_<n>.raw: "W H TW TH FMT KEYED CKEY_LO CKEY_HI\n" then TW x TH texels (2 or 4 bytes).
template <typename T>
void dump_texels(const void *id, const Surface *s, const T *px, uint32_t tw, uint32_t th, int fmt) {
    static const bool on = getenv("MOTORACER_3DS_TEX_DUMP") != nullptr;
    if (!on) return;
    static uint32_t n = 0;
    char path[64];
    snprintf(path, sizeof path, "sdmc:/3ds/MotoRacer/tex_%04lu.raw", static_cast<unsigned long>(n++));
    if (FILE *f = fopen(path, "wb")) {
        fprintf(f, "%u %u %u %u %d %d %u %u\n", s->w, s->h, tw, th, fmt, s->ckey_src ? 1 : 0, s->ckey_lo, s->ckey_hi);
        fwrite(px, sizeof(T), static_cast<size_t>(tw) * th, f);
        fclose(f);
        log("3ds d3d: texture %p dumped to %s\n", id, path);
    }
}

template <typename T>
void tile_into(const T *px, uint32_t tw, uint32_t th, T *out) {
    for (uint32_t y = 0; y < th; y++) {
        const uint32_t rb = (y >> 3) * (tw >> 3) * 64 + g::morton_y[y & 7];
        const T *row = px + y * tw;
        for (uint32_t x = 0; x < tw; x++) out[rb + g::morton_x[x]] = row[x];
    }
}

// A converted texture (in linear memory) out of the CPU caches, and into VRAM when that is on and has room:
// the linear copy becomes the staging copy of an upload done by the replay (see vram_pending).
constexpr uint32_t VRAM_RESERVE = 256u << 10;
TexData *to_vram(TexData *d) {
    GSPGPU_FlushDataCache(d->tex.data, d->tex.size);
    if (!tex_vram()) return d;
    void *v = vramSpaceFree() < d->tex.size + VRAM_RESERVE ? nullptr : vramAlloc(d->tex.size);
    if (!v) {
        static uint32_t full = 0;
        if (full++ < 4) log("3ds d3d: VRAM full (%u KB free): a %ux%u texture stays in linear memory\n",
                            static_cast<unsigned>(vramSpaceFree() >> 10), d->tex.width, d->tex.height);
        return d;
    }
    vram_pending.push_back({d->tex.data, v, d->tex.size});
    d->tex.data = v;   // C3D_TexDelete frees VRAM by address
    return d;
}

// Converts the surface into a new tiled PICA texture: guest row y at tiled row y from the start of
// memory, which the PICA samples at t = 1 - (y + 0.5) / th (its t = 1 is the first row in memory), so
// draws use t = 1 - v * h / th (set_texm). Every texel is written (hardware does not zero memory).
TexData *convert(Surface *s) {
    const uint32_t tw = pot(s->w), th = pot(s->h);
    if (tw > 1024 || th > 1024) return nullptr;
    const bool keyed = s->ckey_src;
    const bool is1555 = s->gmask == 0x03E0, is4444 = s->gmask == 0x00F0;
    GPU_TEXCOLOR fmt;
    const bool pal16 = s->bpp == 8 && tex16();
    if (s->bpp == 8 && !pal16) fmt = GPU_RGBA8;
    else if (pal16) fmt = keyed ? GPU_RGBA5551 : GPU_RGB565;
    else if (is4444) fmt = GPU_RGBA4;
    else if (is1555 || keyed) fmt = GPU_RGBA5551;
    else fmt = GPU_RGB565;
    auto *d = new TexData;
    if (!C3D_TexInit(&d->tex, static_cast<u16>(tw), static_cast<u16>(th), fmt)) {
        delete d;
        log("3ds d3d: texture %ux%u: out of linear memory\n", s->w, s->h);
        return nullptr;
    }
    d->su = static_cast<float>(s->w) / tw;
    d->sv = static_cast<float>(s->h) / th;
    d->nu = 0.0625f / tw;
    d->w = s->w;
    d->h = s->h;
    d->nv = 0.0625f / th;
    d->keyed = keyed;
    d->alpha = s->bpp == 8 ? keyed : (is4444 || keyed || (is1555 && s->amask));
    d->alpha_binary = d->alpha && !is4444;   // RGBA4: from its texels below
    g::stats.tex_converts++;
    if (garbage_fill()) {
        auto *o = static_cast<uint16_t *>(d->tex.data);
        for (size_t i = 0; i < d->tex.size / 2; i++) o[i] = 0xF81F;
    }
    if (pal16) {
        uint16_t pal[256];
        for (int i = 0; i < 256; i++) {
            const uint32_t e = s->palette ? s->palette->entries[i] : static_cast<uint32_t>(i * 0x010101);
            const uint32_t r = e & 0xFF, gg = (e >> 8) & 0xFF, b = (e >> 16) & 0xFF;   // PALETTEENTRY R, G, B
            pal[i] = keyed ? static_cast<uint16_t>((r >> 3) << 11 | (gg >> 3) << 6 | (b >> 3) << 1 | 1)
                           : static_cast<uint16_t>((r >> 3) << 11 | (gg >> 2) << 5 | (b >> 3));
        }
        if (keyed)
            for (uint32_t i = s->ckey_lo; i <= s->ckey_hi && i < 256; i++) pal[i] &= 0xFFFEu;
        static std::vector<uint16_t> px;
        px.resize(static_cast<size_t>(tw) * th);
        for (uint32_t y = 0; y < s->h; y++) {
            const uint8_t *row = M + s->mem + y * s->pitch;
            uint16_t *o = &px[static_cast<size_t>(y) * tw];
            for (uint32_t x = 0; x < s->w; x++) o[x] = pal[row[x]];
        }
        finish_texels<uint16_t>(px.data(), s->w, s->h, tw, th,
                                keyed ? Fmt<uint16_t>{1, 0xFFFE} : Fmt<uint16_t>{0, 0xFFFF});
        dump_texels<uint16_t>(d, s, px.data(), tw, th, fmt);
        tile_into<uint16_t>(px.data(), tw, th, static_cast<uint16_t *>(d->tex.data));
        return to_vram(d);
    }
    if (s->bpp == 8) {
        uint32_t pal[256];
        for (int i = 0; i < 256; i++) {
            const uint32_t e = s->palette ? s->palette->entries[i] : static_cast<uint32_t>(i * 0x010101);
            // PALETTEENTRY bytes R, G, B -> PICA RGBA8 word R:G:B:A (high to low)
            pal[i] = (e & 0xFF) << 24 | ((e >> 8) & 0xFF) << 16 | ((e >> 16) & 0xFF) << 8 | 0xFF;
        }
        if (keyed)
            for (uint32_t i = s->ckey_lo; i <= s->ckey_hi && i < 256; i++) pal[i] &= 0xFFFFFF00u;
        static std::vector<uint32_t> px;
        px.resize(static_cast<size_t>(tw) * th);
        for (uint32_t y = 0; y < s->h; y++) {
            const uint8_t *row = M + s->mem + y * s->pitch;
            uint32_t *o = &px[static_cast<size_t>(y) * tw];
            for (uint32_t x = 0; x < s->w; x++) o[x] = pal[row[x]];
        }
        finish_texels<uint32_t>(px.data(), s->w, s->h, tw, th, {keyed ? 0xFFu : 0u, 0xFFFFFF00u});
        dump_texels<uint32_t>(d, s, px.data(), tw, th, fmt);
        tile_into<uint32_t>(px.data(), tw, th, static_cast<uint32_t *>(d->tex.data));
        return to_vram(d);
    }
    static std::vector<uint16_t> px;
    px.resize(static_cast<size_t>(tw) * th);
    const uint16_t klo = static_cast<uint16_t>(s->ckey_lo), khi = static_cast<uint16_t>(s->ckey_hi);
    bool partial = false;   // RGBA4: an alpha between 0 and 15
    for (uint32_t y = 0; y < s->h; y++) {
        const uint8_t *row = M + s->mem + y * s->pitch;
        uint16_t *out = &px[static_cast<size_t>(y) * tw];
        for (uint32_t x = 0; x < s->w; x++) {
            uint16_t p;
            memcpy(&p, row + 2 * x, 2);
            uint16_t o;
            const bool key = keyed && p >= klo && p <= khi;
            if (is4444) {
                o = static_cast<uint16_t>(p << 4 | p >> 12);                       // ARGB -> RGBA
                partial |= (o & 0xF) != 0 && (o & 0xF) != 0xF;
            } else if (is1555) {
                const uint16_t a = key ? 0 : s->amask ? (p >> 15) : 1;
                o = static_cast<uint16_t>((p & 0x7FFF) << 1 | a);                    // ARGB1555 -> RGBA5551
            } else if (keyed) {
                o = static_cast<uint16_t>((p & 0xFFC0) | (p & 0x1F) << 1 | (key ? 0 : 1));   // 565 -> 5551
            } else {
                o = p;                                                               // 565 = 565
            }
            out[x] = o;
        }
    }
    if (is4444) d->alpha_binary = !partial;
    const Fmt<uint16_t> f = is4444 ? Fmt<uint16_t>{0x000F, 0xFFF0}
                          : fmt == GPU_RGBA5551 ? Fmt<uint16_t>{static_cast<uint16_t>(d->alpha ? 1 : 0), 0xFFFE}
                                                : Fmt<uint16_t>{0, 0xFFFF};
    finish_texels<uint16_t>(px.data(), s->w, s->h, tw, th, f);
    dump_texels<uint16_t>(d, s, px.data(), tw, th, fmt);
    tile_into<uint16_t>(px.data(), tw, th, static_cast<uint16_t *>(d->tex.data));
    return to_vram(d);
}

TexData *texture_for(Surface *s) {
    if (!s || !s->mem || !s->w || !s->h || (s->bpp != 8 && s->bpp != 16)) return nullptr;
    if (!s->gpu_texture) s->gpu_texture = new Texture;
    auto &t = *static_cast<Texture *>(s->gpu_texture);
    const uint32_t pv = s->palette ? s->palette->version : 0;
    if (t.data && t.version == s->version && t.pal_version == pv) return t.data;
    retire(t.data);
    t.data = convert(s);
    t.version = s->version;
    t.pal_version = pv;
    return t.data;
}

// ---------- recorded frame ----------
struct State {   // the render states that matter here, packed
    uint8_t zen, zwrite, zfunc, blend, src, dst, atest, aref, cull, tmb, mag, min, clamp, ckey;
    bool operator==(const State &o) const { return !memcmp(this, &o, sizeof *this); }
};

struct Cmd {
    enum Kind : uint8_t { Draw, Clear, Upload } kind = Draw;
    bool hud = false;        // all vertices at the HUD depths (sz 0 or 1/65536)
    bool screen = false;     // and rhw = 1 (a 2D sprite, not a projected model)
    bool bottom = false;     // drawn on the bottom screen (race HUD corner element)
    bool page = false;       // menus: a whole page as a 3D mesh (a page transition's shards), not a model
    uint8_t grow = 0;        // race 3D draw whose seams grow_frame overlaps: 1 opaque, 2 cut-out
    int elem = -1;           // HUD element
    State st{};
    TexData *tex = nullptr;
    TLVertex *verts = nullptr;
    uint16_t *idx = nullptr;
    uint32_t count = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // HUD draws: bounding box (game pixels)
    // Clear
    uint32_t flags = 0, argb = 0;
    float depth = 1.f;
    // Upload
    C3D_Tex *up = nullptr;
};

Surface *target = nullptr;
uint32_t g_w = 0, g_h = 0;
float scale = 1.f, off_x = 0.f, off_y = 0.f;   // target -> top screen
uint32_t s_w = 0, s_h = 0;                    // its size on the screen
std::vector<Cmd> cmds;
TLVertex *batch = nullptr;                    // the latest PROCESSVERTICES' vertices (in the arena)
uint32_t batch_n = 0;
bool frame_used = false;                      // GPU drawing since the last present / download
uint32_t pending_flags = 0, pending_argb = 0;
float pending_depth = 1.f;
bool cpu_dirty = false;                       // the guest back buffer is newer than the GPU picture

// Upload textures: the guest picture scaled to its screen size (512x256 RGB565), a ring; a slot is
// reused once the GPU is done with the frame that used it.
constexpr int NUPLOAD = 6;
C3D_Tex upload_tex[NUPLOAD];
uint32_t upload_ticket[NUPLOAD] = {};
std::vector<int> upload_recording;   // upload slots used by the recording: tagged with its ticket in render()
int upload_next = 0;
bool upload_ready = false;

// Element placement on the bottom screen: screen = game * s + (tx, ty).
struct Place { float s, tx, ty; };

// A frame handed to the replay (render thread, or this thread when synchronous): everything the replay
// reads, so the game thread can record the next frame meanwhile.
struct Frame {
    std::vector<Cmd> cmds;
    std::vector<Place> place;
    float scale = 1.f, off_x = 0.f, off_y = 0.f;
    uint32_t s_w = 0, s_h = 0;
    bool present = false, race = false, stereo = false;
    bool clear_first = false;   // clear the top targets first (nothing rendered into them since the last present)
    bool grow = false;          // overlap the seams of the draws marked Cmd::grow (grow_frame)
    float sep = 0.f;          // stereo: total separation at infinity (pixels, slider applied)
    float conv = 0.f, gamma = 1.f, kx = 1.f, flat = 0.f;   // screen plane sz, depth curve, overscan, flat picture depth
    float rmin = 0.f;         // floor of conv / sz (menus: no 3D draw deeper than the pictures; 0: none)
    float conv_page = 0.f;    // menus: the screen plane sz for page meshes (Cmd::page)
    float card = 0.f;         // menus: the depth of the page's buttons / cards in the pictures
    g::Card cards[g::MAX_CARDS];
    int ncards = 0;
    uint32_t ticket = 0;
    std::vector<VramUpload> uploads;   // textures to copy into VRAM before the draws
    n3ds_map::Snap map;       // race: the track map behind the bottom-screen HUD (race_map.cpp)
    n3ds_menu::Snap menu;     // menus: the bottom screen / touch, the focus box (menu_screen.cpp)
};
Frame frames[2];       // posted to the render thread, in turn (one queued while the other replays)
int frame_slot = 0;
Frame sync_frame;      // replayed on this thread

}  // namespace

void grow_frame(Frame &f);   // seams (with the draws below)
bool seam_grow_sync();

namespace {

// false: no linear memory for it (data stays null; tried again at its next use)
bool init_upload_tex(C3D_Tex &t) {
    if (!C3D_TexInit(&t, 512, 256, GPU_RGB565) || !t.data) {
        t.data = nullptr;
        return false;
    }
    memset(t.data, 0, t.size);   // the part outside the picture is never sampled, but keep it defined
    GSPGPU_FlushDataCache(t.data, t.size);
    C3D_TexSetFilter(&t, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&t, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    return true;
}

void make_upload_textures() {
    if (upload_ready) return;
    upload_ready = true;
    for (C3D_Tex &t : upload_tex) init_upload_tex(t);
}

// The guest back buffer as it is now, into an upload texture, recorded as the next command.
void record_upload() {
    make_upload_textures();
    const int k = upload_next;
    upload_next = (upload_next + 1) % NUPLOAD;
    C3D_Tex *t = &upload_tex[k];
    if (!t->data && !init_upload_tex(*t)) {   // out of linear memory: this CPU drawing is not shown
        static uint32_t failed = 0;
        if (failed++ % 600 == 0)
            log("3ds d3d: no linear memory for an upload texture (%u KB free): CPU drawing skipped (%u times)\n",
                static_cast<unsigned>(linearSpaceFree() >> 10), static_cast<unsigned>(failed));
        cpu_dirty = false;
        return;
    }
    g::wait_done(upload_ticket[k]);
    upload_ticket[k] = ~0u;   // in use by the recording (render() sets its ticket)
    upload_recording.push_back(k);
    g::downscale_to_tex(M + target->mem, g_w, g_h, target->pitch, false, static_cast<uint16_t *>(t->data), 512, s_w,
                          s_h);
    GSPGPU_FlushDataCache(t->data, t->size);
    Cmd c;
    c.kind = Cmd::Upload;
    c.up = t;
    cmds.push_back(c);
    cpu_dirty = false;
}

void clear_guest() {
    if (!(pending_flags & 1) || !target) return;
    const uint32_t a = pending_argb;
    const uint16_t c = static_cast<uint16_t>(((a >> 8) & 0xF800) | ((a >> 5) & 0x07E0) | ((a >> 3) & 0x001F));
    for (uint32_t y = 0; y < g_h; y++) {
        uint8_t *row = M + target->mem + y * target->pitch;
        for (uint32_t x = 0; x < g_w; x++) memcpy(row + 2 * x, &c, 2);
    }
    pending_flags &= ~1u;
    cpu_dirty = true;
}

void record_pending_clear() {
    if (!pending_flags) return;
    Cmd c;
    c.kind = Cmd::Clear;
    c.flags = pending_flags;
    c.argb = pending_argb;
    c.depth = pending_depth;
    cmds.push_back(c);
    pending_flags = 0;
}

void prepare() {
    if (!frame_used) {
        // the frame starts: CPU drawing so far is the background (unless a clear covers it)
        if (cpu_dirty && !(pending_flags & 1)) record_upload();
        cpu_dirty = false;
    } else if (cpu_dirty) {
        record_upload();
    }
    record_pending_clear();
    frame_used = true;
}

// The latest vertex batch again at the start of the (new / reset) arena: a later Execute may draw from it
// without processing vertices again.
void rebase_batch() {
    if (!batch || !batch_n) return;
    std::vector<TLVertex> keep(batch, batch + batch_n);
    batch = g::alloc_vertices(batch_n);
    if (batch) memcpy(batch, keep.data(), sizeof(TLVertex) * batch_n);
    else batch_n = 0;
}

// ---------- replay ----------
GPU_TESTFUNC test_func(uint32_t d3d) {
    switch (d3d) {
    case 1: return GPU_NEVER;
    case 2: return GPU_LESS;
    case 3: return GPU_EQUAL;
    case 5: return GPU_GREATER;
    case 6: return GPU_NOTEQUAL;
    case 7: return GPU_GEQUAL;
    case 8: return GPU_ALWAYS;
    default: return GPU_LEQUAL;
    }
}

GPU_BLENDFACTOR blend_factor(uint32_t d3d) {
    switch (d3d) {
    case 1: return GPU_ZERO;
    case 2: return GPU_ONE;
    case 3: return GPU_SRC_COLOR;
    case 4: return GPU_ONE_MINUS_SRC_COLOR;
    case 5: case 12: return GPU_SRC_ALPHA;
    case 6: case 13: return GPU_ONE_MINUS_SRC_ALPHA;
    case 7: return GPU_DST_ALPHA;
    case 8: return GPU_ONE_MINUS_DST_ALPHA;
    case 9: return GPU_DST_COLOR;
    case 10: return GPU_ONE_MINUS_DST_COLOR;
    case 11: return GPU_SRC_ALPHA_SATURATE;
    default: return GPU_ONE;
    }
}

struct Replay {
    bool have_state = false;
    State st{};
    bool mirror = false;
    int tev = -1;
    TexData *tex = nullptr;
    TLVertex *verts = nullptr;
};

void apply_tev(Replay &r, bool textured, uint32_t tmb, bool talpha, bool half) {
    const int key = (textured ? 1 : 0) | (static_cast<int>(tmb & 15) << 1) | (talpha ? 32 : 0) | (half ? 64 : 0);
    if (key == r.tev) return;
    r.tev = key;
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    if (!textured) {
        C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    } else {
        switch (tmb) {
        case 1: case 7:   // DECAL / COPY
            C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
            break;
        case 3:           // DECALALPHA: rgb = lerp(vertex, texture, texture alpha), alpha = vertex
            C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_TEXTURE0);
            C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
            C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
            C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
            break;
        case 4:           // MODULATEALPHA
            C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
            break;
        case 8:           // ADD
            C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_RGB, GPU_ADD);
            C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
            break;
        default:          // MODULATE: alpha from the texture when its format has alpha, else the vertex
            C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
            C3D_TexEnvSrc(env, C3D_Alpha, talpha ? GPU_TEXTURE0 : GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
            break;
        }
    }
    if (half) {   // the game's 50% blend (see draw): alpha 0.5, times the texture's alpha
        C3D_TexEnvColor(env, 0x80FFFFFFu);
        if (textured && talpha) {
            C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_CONSTANT, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
        } else {
            C3D_TexEnvSrc(env, C3D_Alpha, GPU_CONSTANT, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
        }
    }
}

void apply_state(Replay &r, const Cmd &c) {
    const State &s = c.st;
    const bool mirror = g::map_mirrors();
    const bool half = s.blend && s.src == 6 && s.dst == 6;
    if (!r.have_state || !(s == r.st) || mirror != r.mirror) {
        const bool first = !r.have_state;
        const State o = r.st;
        r.have_state = true;
        r.st = s;
        r.mirror = mirror;
        if (first || s.zen != o.zen || s.zwrite != o.zwrite || s.zfunc != o.zfunc)
            C3D_DepthTest(s.zen != 0, s.zen ? test_func(s.zfunc) : GPU_ALWAYS,
                          static_cast<GPU_WRITEMASK>(GPU_WRITE_COLOR | (s.zen && s.zwrite ? GPU_WRITE_DEPTH : 0)));
        if (first || s.blend != o.blend || s.src != o.src || s.dst != o.dst) {
            if (s.blend) {
                GPU_BLENDFACTOR sf = blend_factor(s.src), df = blend_factor(s.dst);
                if (half) sf = GPU_SRC_ALPHA;   // SRCBLEND = DESTBLEND = INVSRCALPHA: the 50% mix (desktop d3d_gpu.cpp)
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, sf, df, sf, df);
            } else {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            }
        }
        if (first || s.atest != o.atest || s.aref != o.aref || s.ckey != o.ckey) {
            const bool at = s.atest || s.ckey;
            C3D_AlphaTest(at, GPU_GREATER, s.atest ? s.aref : 0);
        }
        if (first || s.cull != o.cull || mirror != r.mirror || first) {
            // Direct3D culls by screen winding (CW = 2, CCW = 3); a mirroring map flips it
            static const bool flip = getenv("MOTORACER_3DS_CULL_FLIP") != nullptr;
            GPU_CULLMODE m = GPU_CULL_NONE;
            if (s.cull == 2 || s.cull == 3) {
                const bool cull_ccw_screen = s.cull == 3;
                // screen (y down) CCW = clip-space CW for a map that keeps orientation, CCW for one that mirrors
                const bool cull_clip_ccw = cull_ccw_screen == (mirror != flip);
                m = cull_clip_ccw ? GPU_CULL_FRONT_CCW : GPU_CULL_BACK_CCW;
            }
            C3D_CullFace(m);
        }
    }
    apply_tev(r, c.tex != nullptr, s.tmb, c.tex && c.tex->alpha, half);
    g::set_perspective(c.tex != nullptr);
    if (c.tex) {
        TexData *t = c.tex;
        const uint8_t filt = static_cast<uint8_t>((s.mag ? 1 : 0) | (s.min ? 2 : 0) | (s.clamp ? 4 : 0));
        if (t != r.tex || filt != t->filt) {
            if (filt != t->filt) {
                C3D_TexSetFilter(&t->tex, s.mag ? GPU_LINEAR : GPU_NEAREST, s.min ? GPU_LINEAR : GPU_NEAREST);
                C3D_TexSetWrap(&t->tex, s.clamp ? GPU_CLAMP_TO_EDGE : GPU_REPEAT, s.clamp ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
                t->filt = filt;
            }
            C3D_TexBind(0, &t->tex);
            r.tex = t;
        }
        g::set_texm(t->su, -t->sv, t->nu, 1.f - t->nv);   // PICA t = 1 is the first row in memory
    }
}

void bind_vertices(Replay &r, TLVertex *v) {
    if (v == r.verts) return;
    r.verts = v;
    C3D_BufInfo *bi = C3D_GetBufInfo();
    BufInfo_Init(bi);
    BufInfo_Add(bi, v, sizeof(TLVertex), 4, 0x2C10);   // (sx sy sz rhw), colour, 4 bytes skipped (specular), (tu tv)
}

bool race_reset = true;   // a menu frame was presented: the next race starts a new HUD layout
bool race_reset_conv = true;   // the same for the race's stereo screen plane (race_conv)
uint32_t race_frames = 0;   // race frames presented (MOTORACER_3DS_SHOT_RACE, dumps)
bool last_present_race = false;   // the last presented frame was a race frame

std::vector<Place> elem_place;
std::vector<n3ds_map::Rect> hud_rects;   // the HUD groups' boxes as placed on the bottom screen (the track map avoids them)

enum class Pass { Top, Bottom, Mirror };   // Mirror: the top's commands again on the bottom screen (menus)

// Replays the recorded commands on screen `scr` (the current draw target).
void replay(const Frame &f, g::Screen scr, Pass pass, float eye_px) {
    Replay r;
    const bool top = pass != Pass::Bottom, mirror = pass == Pass::Mirror;
    const float W = scr == g::BOTTOM ? static_cast<float>(g::BOT_W) : static_cast<float>(g::TOP_W);
    const float scale = mirror ? f.scale * f.menu.mk : f.scale, off_x = mirror ? f.menu.mox : f.off_x, off_y = mirror ? f.menu.moy : f.off_y;
    const uint32_t s_w = f.s_w, s_h = f.s_h;
    const std::vector<Place> &elem_place = f.place;
    int cur_elem = -2;
    bool fresh = top && (f.clear_first || scr == g::TOP_RIGHT || mirror);   // just cleared to black, depth 1
    const int chunk = g::early_chunk();   // early submission: a command list to the GPU every `chunk` draws
    int since = 0;
    for (const Cmd &c : f.cmds) {
        if (g::cmdbuf_full()) break;   // (the rest of the frame's draws: libctru would panic on overflow)
        if (c.kind == Cmd::Clear) {
            if (!top) continue;
            C3D_ClearBits bits = static_cast<C3D_ClearBits>(((c.flags & 1) ? C3D_CLEAR_COLOR : 0) | ((c.flags & 2) ? C3D_CLEAR_DEPTH : 0));
            if (!bits) continue;
            float d = c.depth < 0.f ? 0.f : c.depth > 1.f ? 1.f : c.depth;
            // the race's depth-only clear at the start of a frame that was just cleared: nothing to do
            if (fresh && !(c.flags & 1) && d >= 1.f) continue;
            g::split();
            g::clear(scr, bits, (c.argb << 8) | 0xFF, static_cast<uint32_t>(d * 16777215.f));
            g::rstats.clears++;
            continue;
        }
        fresh = false;
        if (c.kind == Cmd::Upload) {
            if (!top) continue;
            g::set_screen_map(scr, 1.f, 0.f, 0.f, false);
            if (mirror) {   // (flat, scaled to the bottom screen)
                const float mk = f.menu.mk;
                g::draw_quad(off_x, off_y, off_x + s_w * mk, off_y + s_h * mk, ~0u, ~0u, ~0u, ~0u, c.up, 0.f, 1.f, s_w / 512.f,
                             1.f - s_h / 256.f);
                r = Replay{};
                cur_elem = -2;
                continue;
            }
            // a CPU-drawn picture: flat, a little behind the screen in stereo
            g::draw_picture(off_x, off_y, static_cast<float>(s_w), static_cast<float>(s_h), c.up, -2.f * eye_px * f.flat / W, scale,
                            f.cards, f.ncards, -2.f * eye_px * f.card / W);
            r = Replay{};
            cur_elem = -2;
            continue;
        }
        if (c.bottom == top) continue;
        if (top) {
            // 3D draws in stereo: enlarged horizontally by the separation so the shifted picture still
            // covers the screen's edges; screen-depth (HUD) draws as they are
            const bool deep = !c.hud && eye_px != 0.f;
            const int want = deep ? -3 : -1;
            if (cur_elem != want) {
                g::set_screen_map(scr, scale, off_x, off_y, true, deep ? f.kx : 1.f);
                cur_elem = want;
            }
            if (!deep) g::set_eye(0, 0, 0, 0);
            else g::set_eye(0.f, -2.f * eye_px / W, c.page ? f.conv_page : f.conv, f.gamma), g::set_eye_const(0.f, f.rmin);
        } else if (c.elem != cur_elem) {
            const Place &p = elem_place[static_cast<size_t>(c.elem)];
            g::set_screen_map(scr, p.s, p.tx, p.ty);
            g::set_eye(0, 0, 0, 0);
            cur_elem = c.elem;
        }
        apply_state(r, c);   // the game's own filter: the HUD is point-sampled, at integer scales only
        bind_vertices(r, c.verts);
        C3D_DrawElements(GPU_TRIANGLES, static_cast<int>(c.count), C3D_UNSIGNED_SHORT, c.idx);
        g::rstats.draws++;
        g::rstats.tris += c.count / 3;
        if (chunk && ++since >= chunk) {
            g::kick();
            since = 0;
        }
    }
}

// Black side bars when the picture does not cover the screen (4:3 menus: 320x240 of 400x240).
void bars(const Frame &f, g::Screen scr) {
    const uint32_t s_w = f.s_w, s_h = f.s_h;
    const float off_x = f.off_x, off_y = f.off_y;
    if (s_w >= static_cast<uint32_t>(g::TOP_W) && s_h >= static_cast<uint32_t>(g::TOP_H)) return;
    g::set_screen_map(scr, 1.f, 0.f, 0.f, false);
    const uint32_t k = 0xFF000000u;
    if (off_x > 0) {
        g::draw_quad(0, 0, off_x, g::TOP_H, k, k, k, k);
        g::draw_quad(off_x + s_w, 0, g::TOP_W, g::TOP_H, k, k, k, k);
    }
    if (off_y > 0) {
        g::draw_quad(0, 0, g::TOP_W, off_y, k, k, k, k);
        g::draw_quad(0, off_y + s_h, g::TOP_W, g::TOP_H, k, k, k, k);
    }
}

// ---------- race HUD -> bottom screen ----------
// The race HUD is drawn as screen-space quads at depth exactly 0 (text) or 1/65536 (gauges) with rhw = 1;
// the gauge needles are small models at those depths inside their dials (desktop hud_record / hud_apply).
// Elements in the left / right thirds (speed and rev gauges, lap / time / position) move to the bottom
// screen; centred messages (countdown, GET READY, lap banners, the race-end place) stay on the top.
// The gauges' scale on the bottom screen: 1.5 by default (2x took 190x136 of the 320x240 screen: the
// owner's "a bit too big"), MOTORACER_3DS_GAUGES=1|1.5|2. Point-sampled like the rest of the HUD: at
// 1.5 game pixels alternate 2 and 1 screen pixels; the texel rewrite (snap_sprite_texels) keeps every
// sample inside its own texel, so nothing of the neighbours shows.
float gauge_scale() {
    static const float k = [] {
        const char *e = getenv("MOTORACER_3DS_GAUGES");
        const float v = e ? static_cast<float>(atof(e)) : 1.5f;
        return v == 1.f || v == 2.f ? v : 1.5f;
    }();
    return k;
}

void hud_layout() {
    elem_place.clear();
    const float W = static_cast<float>(g_w), H = static_cast<float>(g_h);
    std::vector<size_t> hud;
    for (size_t i = 0; i < cmds.size(); i++)
        if (cmds[i].kind == Cmd::Draw && cmds[i].hud) hud.push_back(i);
    if (hud.empty()) return;
    const size_t n = hud.size();
    std::vector<size_t> parent(n);
    for (size_t i = 0; i < n; i++) parent[i] = i;
    auto root = [&](size_t i) { while (parent[i] != i) i = parent[i] = parent[parent[i]]; return i; };
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            const Cmd &a = cmds[hud[i]], &b = cmds[hud[j]];
            if (!a.screen || !b.screen) continue;
            const float e = 0.5f * std::min(a.y1 - a.y0, b.y1 - b.y0);
            if (a.x0 - e <= b.x1 && b.x0 - e <= a.x1 && a.y0 - e <= b.y1 && b.y0 - e <= a.y1) parent[root(i)] = root(j);
        }
    struct Box { float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f; };
    std::vector<Box> box(n);
    for (size_t i = 0; i < n; i++) {
        const Cmd &c = cmds[hud[i]];
        if (!c.screen) continue;
        Box &b = box[root(i)];
        b.x0 = std::min(b.x0, c.x0); b.y0 = std::min(b.y0, c.y0);
        b.x1 = std::max(b.x1, c.x1); b.y1 = std::max(b.y1, c.y1);
    }
    std::vector<bool> member(n, false);
    for (size_t i = 0; i < n; i++) {
        const Cmd &c = cmds[hud[i]];
        if (c.screen) { member[i] = true; continue; }
        for (size_t r = 0; r < n; r++) {   // a model inside a sprite element (a needle in its dial)
            const Box &b = box[r];
            if (b.x1 < b.x0) continue;
            if (c.x0 >= b.x0 - 1 && c.x1 <= b.x1 + 1 && c.y0 >= b.y0 - 1 && c.y1 <= b.y1 + 1) {
                parent[i] = r;
                member[i] = true;
                break;
            }
        }
    }
    // Corner elements, grouped by screen region (left / right column x top / middle / bottom row): a
    // group keeps its own layout and is scaled about its corner of the bottom screen. The largest scale of
    // 2, 1 that overlaps nothing placed so far (nor the 1:1 boxes of the groups still to place) is
    // taken, in the order: gauges (bottom right), bottom left, top left, top right, the middle rows.
    struct Group { Box b; bool used = false; Place p{1.f, 0.f, 0.f}; };
    Group groups[6];
    // The groups' boxes are kept over the race (sticky_box, reset by a menu frame) so the layout does
    // not jump as elements come and go (the best lap appears after a lap, messages blink).
    static Box sticky[6];
    static bool sticky_used[6];
    static std::vector<const TexData *> gauge_tex;   // the textures the gauges' sprites used this race
    static std::vector<const TexData *> group_tex[6];   // the textures each group's sprites used this race
    struct Quad { Box b; float u, v; const TexData *t; };   // a sprite quad: where, and which texels
    static std::vector<Quad> prev_quads;   // the previous race frame's sprite quads and elements (motion)
    static std::vector<Box> prev_elems;
    static uint32_t layout_frames = 0;   // HUD layouts since the race's own start (race_frames counts every race)
    static float start_y0 = 1e9f;        // the race start's information lines: their top (first frame)
    if (race_reset || g::cpu_frame_presented) {
        race_reset = g::cpu_frame_presented = false;
        layout_frames = 0;
        start_y0 = 1e9f;
        prev_quads.clear(), prev_elems.clear();
        for (int k = 0; k < 6; k++) sticky[k] = Box{}, sticky_used[k] = false, group_tex[k].clear();
        gauge_tex.clear();
    }
    // An in-race window (the pause menu, the race-end prompts: the game's window slots 0x4e8904..0x4e8910,
    // which 0x4126a0 runs; non-zero while one is up) is drawn in the HUD's screen-space font while the HUD
    // goes on: its lines slide in / out across the screen as it opens and closes, and a line passing a
    // corner region was taken for a corner element (owner: the pause menu "briefly shows on the bottom
    // screen" when it opens and closes). While a window is up, and for 700 ms after it went (its closing
    // animation outlives the slot), the layout is frozen: a draw stays on the bottom screen only inside its
    // group's box from before, with a texture that group drew before; everything else stays on top.
    static uint64_t window_ms = 0;
    bool window = false;
    for (uint32_t w = 0x4e8904; w <= 0x4e8910; w += 4) window |= RD32(w) != 0;
    const uint64_t now_ms = SDL_GetTicks();
    if (window) window_ms = now_ms;
    const bool frozen = window || (window_ms && now_ms - window_ms < 700);
    // group index: column (0 left, 1 right) * 3 + row (0 top, 1 middle, 2 bottom)
    // An element merged with a message passing it (boxes touching within half a text height) is too big or
    // central and stays on the top screen whole for those frames (the gauges at the GAME OVER logo; the
    // speedometer flash in the game's windowed mode). Only the gauges (group 5) are kept: their draws
    // inside the gauges' box from earlier frames of this race, with a texture the gauges drew (or a
    // needle). A rule for every group (dfefdff) also pulled the pause menu's text, in the same font as the
    // corner texts, into groups 0 / 3: the menu split between the screens (owner, hardware).
    constexpr int GAUGES = 5;
    constexpr int START_LINES = 6, HIDDEN = 7;   // group_of beyond the six groups: placed apart (below)
    // Elements on the move stay on the top screen (owner: menu elements "on the bottom screen moving away
    // at the start of the race"). At a race start the game slides its two information lines (8x8 font, y
    // 206 / 230) out to the left at ~10 px a frame; once past the left third they were taken for a
    // corner element (group 2) and slid across the bottom screen for ~12 frames, and they also grew group
    // 2's box (the track map then shrank). The HUD's own text never moves: digits change in place, so most
    // of an element's glyph quads are where they were in the previous frame, showing the same glyph. An
    // element that overlaps one of the previous frame but has fewer than half of its sprite quads equal to
    // one of the previous frame (place, texture and texel coordinates: the sliding lines move 7-11 px a
    // frame with 8-px glyphs, so places alone often coincide) is on the move — unless it lies inside a
    // group's box from before (the gauges' moving parts).
    std::vector<Quad> cur_quads;
    std::vector<Box> cur_elems;
    std::vector<int> moving(n, -1);   // by root: -1 unknown, 0 still, 1 moving
    auto same = [](const Box &a, const Box &b) {
        return std::fabs(a.x0 - b.x0) <= 0.5f && std::fabs(a.y0 - b.y0) <= 0.5f && std::fabs(a.x1 - b.x1) <= 0.5f &&
               std::fabs(a.y1 - b.y1) <= 0.5f;
    };
    for (size_t r = 0; r < n; r++) {
        if (root(r) != r || box[r].x1 < box[r].x0) continue;
        const Box &b = box[r];
        cur_elems.push_back(b);
        bool inside = false;
        for (int k = 0; k < 6 && !inside; k++)
            inside = sticky_used[k] && b.x0 >= sticky[k].x0 - 1 && b.x1 <= sticky[k].x1 + 1 && b.y0 >= sticky[k].y0 - 1 &&
                     b.y1 <= sticky[k].y1 + 1;
        bool existed = false;
        for (const Box &o : prev_elems) existed |= b.x0 < o.x1 && o.x0 < b.x1 && b.y0 < o.y1 && o.y0 < b.y1;
        if (inside || !existed) { moving[r] = 0; continue; }
        int quads = 0, kept = 0;
        for (size_t i = 0; i < n; i++) {
            const Cmd &c = cmds[hud[i]];
            if (!c.screen || root(i) != r) continue;
            const Box q{c.x0, c.y0, c.x1, c.y1};
            const TLVertex &v0 = c.verts[c.idx[0]];
            quads++;
            for (const Quad &o : prev_quads)
                if (o.t == c.tex && o.u == v0.tu && o.v == v0.tv && same(q, o.b)) { kept++; break; }
        }
        moving[r] = quads > 0 && 2 * kept < quads ? 1 : 0;
    }
    for (size_t i = 0; i < n; i++)
        if (const Cmd &c = cmds[hud[i]]; c.screen)
            cur_quads.push_back({{c.x0, c.y0, c.x1, c.y1}, c.verts[c.idx[0]].tu, c.verts[c.idx[0]].tv, c.tex});
    // Per sprite quad: unchanged (the same glyph at the same place as in the previous frame), placed
    // (some quad was at that place in the previous frame: a digit changing in place, a blinking tag) or
    // shifted (the same glyph, same size, that left its old place, displaced by a vector at least 3 quads
    // of this frame share: a rigidly moving piece of text). At each lap the game pops the lap time out of
    // the corner lists in big glyphs (25x17) and flies it to the middle of the screen; its first frames
    // touched the lap / lap-time and TIME / best-lap elements, which are mostly still, so the element
    // test above took it for still: the glyphs were drawn in groups 0 / 3 for a frame or two and grew
    // their boxes for the rest of the race (group 0 to x 131-149, group 3 to x 221-239; the two then
    // overlapped on the bottom screen and group 3 slid 28 px down: the owner's misaligned best lap /
    // timer, hardware 2026-12-22). The same for the LAST LAP banner leaving to the right (group 4).
    std::vector<char> unchanged(n, 0), shifted(n, 0), placed_before(n, 0);
    {
        std::vector<char> prev_still(prev_quads.size(), 0);   // still there, unchanged, in this frame
        for (size_t j = 0; j < prev_quads.size(); j++)
            for (size_t i = 0; i < n && !prev_still[j]; i++) {
                const Cmd &c = cmds[hud[i]];
                if (!c.screen) continue;
                const Quad &o = prev_quads[j];
                const TLVertex &v0 = c.verts[c.idx[0]];
                prev_still[j] = o.t == c.tex && o.u == v0.tu && o.v == v0.tv && same({c.x0, c.y0, c.x1, c.y1}, o.b);
            }
        struct Vote { int dx, dy, count; };
        std::vector<Vote> votes;
        std::vector<std::vector<std::pair<int, int>>> cand(n);
        for (size_t i = 0; i < n; i++) {
            const Cmd &c = cmds[hud[i]];
            if (!c.screen) continue;
            const Box q{c.x0, c.y0, c.x1, c.y1};
            const TLVertex &v0 = c.verts[c.idx[0]];
            for (size_t j = 0; j < prev_quads.size(); j++) {
                const Quad &o = prev_quads[j];
                if (same(q, o.b)) placed_before[i] = 1;
                if (o.t != c.tex || o.u != v0.tu || o.v != v0.tv) continue;
                if (same(q, o.b)) { unchanged[i] = 1; break; }
                if (prev_still[j]) continue;   // a copy (a blinking tag like the one on the next row), not a move
                if (std::fabs((q.x1 - q.x0) - (o.b.x1 - o.b.x0)) > 0.5f || std::fabs((q.y1 - q.y0) - (o.b.y1 - o.b.y0)) > 0.5f) continue;
                const int dx = static_cast<int>(std::lround(q.x0 - o.b.x0)), dy = static_cast<int>(std::lround(q.y0 - o.b.y0));
                if ((dx || dy) && std::abs(dx) <= 64 && std::abs(dy) <= 64) cand[i].push_back({dx, dy});
            }
            if (unchanged[i]) { cand[i].clear(); continue; }
            std::sort(cand[i].begin(), cand[i].end());
            cand[i].erase(std::unique(cand[i].begin(), cand[i].end()), cand[i].end());
            for (const auto &d : cand[i]) {
                auto it = std::find_if(votes.begin(), votes.end(), [&](const Vote &v) { return v.dx == d.first && v.dy == d.second; });
                if (it == votes.end()) votes.push_back({d.first, d.second, 1});
                else it->count++;
            }
        }
        for (size_t i = 0; i < n; i++)
            for (const auto &d : cand[i])
                if (std::find_if(votes.begin(), votes.end(), [&](const Vote &v) {
                        return v.dx == d.first && v.dy == d.second && v.count >= 3;
                    }) != votes.end()) { shifted[i] = 1; break; }
    }
    prev_quads.swap(cur_quads);
    prev_elems.swap(cur_elems);
    auto in_box = [](const Cmd &c, const Box &sb) {
        return c.x0 >= sb.x0 - 1 && c.x1 <= sb.x1 + 1 && c.y0 >= sb.y0 - 1 && c.y1 <= sb.y1 + 1;
    };
    // The race start's information lines (video mode, 8x8 glyphs on red bars at y 206..238, 5 lines
    // sliding out to the left over the first ~17 frames; the game draws them in every race, the desktop
    // too): drawn on the bottom screen, 1:1, as one piece with its slide, so the race-start information
    // is with the rest of the HUD (owner: "red HUD elements quickly move off of the top screen"). At the
    // top left: nothing else is there then (the lap group comes after the countdown, the track map is
    // fitted 45 frames in, below it); at the bottom left, the game's own place, the longest line ran
    // over the small dial. They neither join nor grow a group (the map's free boxes ignore them).
    std::vector<char> start_line(n, 0);
    bool any_start_line = false;
    if (layout_frames++ < 90)
        for (size_t r = 0; r < n; r++) {
            if (root(r) != r || box[r].x1 < box[r].x0) continue;
            const Box &b = box[r];
            if (b.x0 > 1.f || b.y0 < H * 0.8f || b.y1 > H + 1.f || b.x1 > W * 0.75f) continue;
            bool small = true;
            for (size_t i = 0; i < n && small; i++)
                if (root(i) == r && cmds[hud[i]].screen) small = cmds[hud[i]].y1 - cmds[hud[i]].y0 <= 8.5f;
            if (!small) continue;
            for (size_t i = 0; i < n; i++)
                if (root(i) == r && cmds[hud[i]].screen) start_line[i] = 1, any_start_line = true;
            start_y0 = std::min(start_y0, b.y0);   // anchored by the first frame's top: lines leave one by one
        }
    // elements with a new quad outside every group's box: their new quads inside a box are new as well
    // (the popping lap time's glyphs over the TIME / best-lap element in its first frame)
    std::vector<char> new_out(n, 0);
    for (size_t i = 0; i < n; i++) {
        const Cmd &c = cmds[hud[i]];
        if (!c.screen || placed_before[i] || start_line[i]) continue;
        bool in = false;
        for (int k = 0; k < 6 && !in; k++) in = sticky_used[k] && in_box(c, sticky[k]);
        if (!in) new_out[root(i)] = 1;
    }
    std::vector<int> group_of(n, -1);
    for (size_t i = 0; i < n; i++) {
        if (!member[i]) continue;
        const Cmd &c = cmds[hud[i]];
        const Box &b = box[root(i)];
        int gi = -1;
        if (start_line[i]) { group_of[i] = START_LINES; continue; }
        if (!c.screen) continue;   // models (needles): with their element's sprites, below
        if (c.screen && shifted[i] && !frozen) continue;   // a rigidly moving piece of text: top screen, as it flies
        if (moving[root(i)] == 1) gi = -2;   // on the move: top screen (unless kept, below)
        const bool too_big = b.x1 - b.x0 > W * 0.5f || b.y1 - b.y0 > H * 0.5f;   // fades, backdrops, the race-end place
        const float cx = (b.x0 + b.x1) * 0.5f, cy = (b.y0 + b.y1) * 0.5f;
        if (gi == -1 && !too_big && (cx < W / 3.f || cx > W * 2.f / 3.f))             // the middle column stays on top
            gi = (cx > W / 2.f ? 3 : 0) + (cy < H / 3.f ? 0 : cy > H * 2.f / 3.f ? 2 : 1);
        // An element inside a group's box from earlier frames stays in that group, wherever its own centre
        // is: when the remaining time blinks (its digits at 356..399, 57..74 drawn every other moment), the
        // TIME / POS element splits, and POS alone (332..400, 75..94) has its centre in the middle row:
        // it went to group 4, placed elsewhere, and back (the owner's timer "hopping" on the bottom screen).
        if (gi >= 0 && !(sticky_used[gi] && b.x0 >= sticky[gi].x0 - 1 && b.x1 <= sticky[gi].x1 + 1 &&
                         b.y0 >= sticky[gi].y0 - 1 && b.y1 <= sticky[gi].y1 + 1))
            for (int k = 0; k < 6; k++)
                if (sticky_used[k] && b.x0 >= sticky[k].x0 - 1 && b.x1 <= sticky[k].x1 + 1 && b.y0 >= sticky[k].y0 - 1 &&
                    b.y1 <= sticky[k].y1 + 1) {
                    gi = k;
                    break;
                }
        if (frozen && gi == -2) continue;   // on the move while a window is up: top screen
        if (frozen) {   // a window is up (above): each draw by itself, only inside a group's box from before
            gi = -1;
            for (int k = 0; k < 6 && gi < 0; k++) {
                const Box &sb = sticky[k];
                const std::vector<const TexData *> &gt = group_tex[k];
                if (sticky_used[k] && c.x0 >= sb.x0 - 1 && c.x1 <= sb.x1 + 1 && c.y0 >= sb.y0 - 1 && c.y1 <= sb.y1 + 1 &&
                    (!c.screen || std::find(gt.begin(), gt.end(), c.tex) != gt.end()))
                    gi = k;
            }
        } else if (gi >= 0 && c.screen && !placed_before[i] && (new_out[root(i)] || !(sticky_used[gi] && in_box(c, sticky[gi])))) {
            // new outside its group's box (nothing was at its place in the previous frame): the group grows
            // only by what has stood still for a frame, so drawn on neither screen this once (a new
            // best-lap row or a group's first frame: one frame late; the lap time popping out of a corner
            // list or the LAST LAP banner on their way: then on the top screen, shifted / moving)
            group_of[i] = HIDDEN;
            continue;
        }
        if (!frozen && gi >= 0 && c.screen && std::find(group_tex[gi].begin(), group_tex[gi].end(), c.tex) == group_tex[gi].end()) {
            group_tex[gi].push_back(c.tex);
        }
        if (gi < 0 && frozen) continue;
        if (gi < 0 && c.screen && unchanged[i]) {
            // kept: a sprite of a group, unchanged since the previous frame, inside that group's box and
            // with a texture it drew, stays with it while its element is merged with a message passing
            // by (too big, central or moving: the lap group went to the top screen for a frame when the
            // flying lap time touched it). Unchanged rules out the pause menu's sliding lines (the
            // window freeze above covers the open menu).
            for (int k = 0; k < 6 && gi < 0; k++)
                if (sticky_used[k] && in_box(c, sticky[k]) &&
                    std::find(group_tex[k].begin(), group_tex[k].end(), c.tex) != group_tex[k].end())
                    gi = k;
            if (gi >= 0) {
                group_of[i] = gi;
                continue;   // inside the box already: no growth
            }
        }
        if (gi < 0) {
            const Box &sb = sticky[GAUGES];
            if (!sticky_used[GAUGES] || c.x0 < sb.x0 - 1 || c.x1 > sb.x1 + 1 || c.y0 < sb.y0 - 1 || c.y1 > sb.y1 + 1) continue;
            if (c.screen && std::find(gauge_tex.begin(), gauge_tex.end(), c.tex) == gauge_tex.end()) continue;
            gi = GAUGES;
            static uint32_t kept = 0;
            if (kept++ < 8) log("3ds hud: a gauge draw kept on the bottom screen (its element merged with a message)\n");
        } else if (gi == GAUGES && c.screen && std::find(gauge_tex.begin(), gauge_tex.end(), c.tex) == gauge_tex.end()) {
            gauge_tex.push_back(c.tex);
        }
        Group &gr = groups[gi];
        gr.used = true;
        gr.b.x0 = std::min(gr.b.x0, c.x0); gr.b.y0 = std::min(gr.b.y0, c.y0);
        gr.b.x1 = std::max(gr.b.x1, c.x1); gr.b.y1 = std::max(gr.b.y1, c.y1);
        group_of[i] = gi;
    }
    // A model (a needle) goes where its element's sprites went: a group (none hidden at the race start
    // would have made the needle alone the gauges' first box, then the dial moved the group), drawn
    // nowhere with them, else as before: inside the gauges' box (or, a window up, any group's box) kept.
    for (size_t i = 0; i < n; i++) {
        const Cmd &c = cmds[hud[i]];
        if (!member[i] || c.screen) continue;
        int g = -1;
        bool hidden = false;
        for (size_t j = 0; j < n && g < 0; j++) {
            if (j == i || root(j) != root(i) || !cmds[hud[j]].screen) continue;
            if (group_of[j] >= 0 && group_of[j] < 6) g = group_of[j];
            hidden |= group_of[j] == HIDDEN;
        }
        if (g < 0 && hidden) g = HIDDEN;
        for (int k = frozen ? 0 : GAUGES; k <= GAUGES && g < 0; k++)
            if (sticky_used[k] && in_box(c, sticky[k])) g = k;
        group_of[i] = g;
    }
    bool changed = false;
    for (int k = 0; k < 6; k++) {
        if (!groups[k].used) continue;
        Box &sb = sticky[k];
        const Box o = sb;
        sb.x0 = std::min(sb.x0, groups[k].b.x0); sb.y0 = std::min(sb.y0, groups[k].b.y0);
        sb.x1 = std::max(sb.x1, groups[k].b.x1); sb.y1 = std::max(sb.y1, groups[k].b.y1);
        changed |= !sticky_used[k] || memcmp(&o, &sb, sizeof sb);
        sticky_used[k] = true;
    }
    for (int k = 0; k < 6; k++) {
        groups[k].b = sticky[k];
        groups[k].used = sticky_used[k];
    }
    // M: margin to the screen edges (every scale, so the groups line up)
    const float BW = static_cast<float>(g::BOT_W), BH = static_cast<float>(g::BOT_H), M = 4.f;
    auto place = [&](int gi, float k, Box *out) {
        const Group &gr = groups[gi];
        const bool right = gi >= 3;
        const int row = gi % 3;
        Place p{k, 0.f, 0.f};
        // anchors: the band's corner / edge -> the bottom screen's (with a small margin when enlarged)
        // anchored by the group's own box (not the band's edge: the gauges' box does not reach it), whole
        // pixels so every texel stays k x k pixels
        // (left groups by the band's edge: their boxes start at x 0 or 1 as elements come and go)
        const float ax = right ? gr.b.x1 : 0.f, bx = right ? BW - M : M;
        // (top-row groups by the band's top edge, the game's own rows 1:1 two pixels down — the HUD's top
        // line is at y 2, so the screen margin stays 4: on a track without a record the top-right group is
        // TIME / POS alone at first (y 45..94) and was anchored by that box, at the top of the screen; at
        // the end of the first lap the best lap (y 2..) joined, the box grew upwards and TIME / POS moved
        // down 43 px. Now they keep the game's place from the start, below the empty best-lap rows.)
        const float ay = row == 0 ? 0.f : row == 2 ? gr.b.y1 : (gr.b.y0 + gr.b.y1) * 0.5f;
        const float by = row == 0 ? M - 2.f : row == 2 ? BH - M : ay * BH / H;
        p.tx = std::round(bx - ax * k);
        p.ty = std::round(by - ay * k);
        out->x0 = gr.b.x0 * k + p.tx; out->x1 = gr.b.x1 * k + p.tx;
        out->y0 = gr.b.y0 * k + p.ty; out->y1 = gr.b.y1 * k + p.ty;
        return p;
    };
    auto overlap = [](const Box &a, const Box &b) {
        return a.x0 < b.x1 + 2 && b.x0 < a.x1 + 2 && a.y0 < b.y1 + 2 && b.y0 < a.y1 + 2;
    };
    static const int order[6] = {5, 2, 0, 3, 4, 1};
    std::vector<Box> placed;
    for (int oi = 0; oi < 6; oi++) {
        const int gi = order[oi];
        if (!groups[gi].used) continue;
        // One fixed scale per group for the whole race, whatever else is on screen (the owner saw the
        // top-right group at 2x for the first frames, until the TIME / POS lines below it appeared):
        // the gauges (bottom right) at gauge_scale(), everything else 1:1.
        const float k = gi == 5 ? gauge_scale() : 1.f;
        Box bb;
        Place p = place(gi, k, &bb);
        // in the way of a group placed before (the transient start list next to the gauges): slid
        // towards the middle row until it is free, if it can be
        auto hits = [&](const Box &b) {
            for (const Box &o : placed) if (overlap(b, o)) return true;
            return false;
        };
        const int row = gi % 3;
        const float dir = row == 2 ? -2.f : 2.f;
        for (float dy = dir; hits(bb) && std::fabs(dy) < BH; dy += dir) {
            Box t = bb;
            t.y0 += dy; t.y1 += dy;
            if (t.y0 < 0 || t.y1 > BH) break;
            if (!hits(t)) { bb = t; p.ty += dy; }
        }
        groups[gi].p = p;
        placed.push_back(bb);
        if (changed)
            log("3ds hud: group %d box %.0f,%.0f..%.0f,%.0f -> scale %.1f at %.0f,%.0f\n", gi, groups[gi].b.x0, groups[gi].b.y0,
                groups[gi].b.x1, groups[gi].b.y1, groups[gi].p.s, groups[gi].p.tx, groups[gi].p.ty);
        elem_place.push_back(groups[gi].p);
        groups[gi].p.s = -static_cast<float>(elem_place.size() - 1) - 1.f;   // remember the index (negative)
    }
    hud_rects.clear();
    for (const Box &b : placed) hud_rects.push_back({b.x0, b.y0, b.x1, b.y1});
    int start_elem = -1, hidden_elem = -1;
    if (any_start_line) {   // 1:1, top left, the lines' left edge on the screen's (they slide out across it)
        start_elem = static_cast<int>(elem_place.size());
        elem_place.push_back({1.f, 0.f, std::round(M - start_y0)});
    }
    for (size_t i = 0; i < n; i++)
        if (group_of[i] == HIDDEN) {   // off the bottom screen: drawn nowhere
            hidden_elem = static_cast<int>(elem_place.size());
            elem_place.push_back({1.f, -4096.f, 0.f});
            break;
        }
    for (size_t i = 0; i < n; i++) {
        if (group_of[i] < 0) continue;
        Cmd &c = cmds[hud[i]];
        c.bottom = true;
        c.elem = group_of[i] == START_LINES ? start_elem
               : group_of[i] == HIDDEN      ? hidden_elem
                                            : static_cast<int>(-groups[group_of[i]].p.s - 1.f);
    }
    // MOTORACER_3DS_HUD_TRACE=1 (dev): per race frame, every HUD draw: B / T (bottom / top), group, box
    static const bool trace = getenv("MOTORACER_3DS_HUD_TRACE") != nullptr;   // =2: the bottom screen's draws only
    static const bool trace_bottom = trace && strcmp(getenv("MOTORACER_3DS_HUD_TRACE"), "2") == 0;
    if (trace) {
        char line[1024];
        int len = snprintf(line, sizeof line, "hud trace %u:", race_frames);
        len += snprintf(line + len, sizeof line - len, " window %d frozen %d", window, frozen);
        for (size_t i = 0; i < n && len < 900; i++) {
            const Cmd &c = cmds[hud[i]];
            if (trace_bottom && !c.bottom) continue;
            len += snprintf(line + len, sizeof line - len, " %c%d[%.0f,%.0f %.0fx%.0f]", c.bottom ? 'B' : 'T', group_of[i], c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0);
        }
        log("%s\n", line);
    }
}

// MOTORACER_3DS_DUMP=<n>: log every command of the n-th race frame (HUD layout work).
// MOTORACER_3DS_DUMP_EVERY=<n>: the same for every n-th presented frame, races or not (depth tuning).
uint32_t all_frames = 0;
void dump_cmds(bool race) {
    static const long want = getenv("MOTORACER_3DS_DUMP") ? atol(getenv("MOTORACER_3DS_DUMP")) : -1;
    static const long every = getenv("MOTORACER_3DS_DUMP_EVERY") ? atol(getenv("MOTORACER_3DS_DUMP_EVERY")) : 0;
    const bool by_race = race && want >= 0 && race_frames == static_cast<uint32_t>(want);
    const bool by_every = every > 0 && all_frames % static_cast<uint32_t>(every) == 0;
    if (!by_race && !by_every) return;
    log("3ds dump: %s frame %u (presented %u) at %llu ms, page %d, %zu commands\n", race ? "race" : "menu", race_frames, all_frames,
        (unsigned long long)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000)), game::menu_page(), cmds.size());
    for (size_t i = 0; i < cmds.size(); i++) {
        const Cmd &c = cmds[i];
        if (c.kind != Cmd::Draw) { log("  %3zu %s flags %u argb %08x depth %g\n", i, c.kind == Cmd::Clear ? "CLEAR" : "UPLOAD", c.flags, c.argb, c.depth); continue; }
        float sz0 = 1e9f, sz1 = -1e9f, r0 = 1e9f, r1 = -1e9f, bx0 = 1e9f, bx1 = -1e9f, by0 = 1e9f, by1 = -1e9f;
        float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
        for (uint32_t k = 0; k < c.count; k++) {
            const TLVertex &v = c.verts[c.idx[k]];
            sz0 = std::min(sz0, v.sz); sz1 = std::max(sz1, v.sz); r0 = std::min(r0, v.rhw); r1 = std::max(r1, v.rhw);
            bx0 = std::min(bx0, v.sx); bx1 = std::max(bx1, v.sx); by0 = std::min(by0, v.sy); by1 = std::max(by1, v.sy);
            u0 = std::min(u0, v.tu); u1 = std::max(u1, v.tu); v0 = std::min(v0, v.tv); v1 = std::max(v1, v.tv);
        }
        log("  %3zu tri %3u box %5.1f..%5.1f x %5.1f..%5.1f sz %.6f..%.6f rhw %.4f..%.4f hud %d scr %d bot %d el %d tex %p",
            i, c.count / 3, bx0, bx1, by0, by1, sz0, sz1, r0, r1, c.hud, c.screen, c.bottom, c.elem, (void *)c.tex);
        if (c.tex) log(" %ux%u fmt %d uv %.3f..%.3f x %.3f..%.3f", c.tex->w, c.tex->h, static_cast<int>(c.tex->tex.fmt), u0, u1, v0, v1);
        log(" | z %u%u f%u bl %u %u/%u at %u/%u cull %u tmb %u ck %u filt %u%u cl %u\n",
            c.st.zen, c.st.zwrite, c.st.zfunc, c.st.blend, c.st.src, c.st.dst, c.st.atest, c.st.aref, c.st.cull, c.st.tmb, c.st.ckey, c.st.mag, c.st.min, c.st.clamp);
        // MOTORACER_3DS_DUMP_VERTS=1: every draw's vertices; =2: only the HUD-depth draws'
        static const int verts = getenv("MOTORACER_3DS_DUMP_VERTS") ? atoi(getenv("MOTORACER_3DS_DUMP_VERTS")) : 0;
        const bool show = verts == 1 || (verts == 2 && c.hud);
        for (uint32_t k = 0; show && k < c.count && k < 120; k++) {
            const TLVertex &v = c.verts[c.idx[k]];
            log("      v %.2f %.2f sz %.6f rhw %.8f c %08x uv %.4f %.4f\n", v.sx, v.sy, v.sz, v.rhw, v.color, v.tu, v.tv);
        }
    }
}

// MOTORACER_3DS_VERT_DUMP=<n> [<n> ...] (dev): the n-th race frame's draws with their vertices as the game
// sent them (before grow_frame), binary, to sdmc:/3ds/MotoRacer/verts_<n>.bin, for an offline rasteriser
// (scripts/3ds/seams.py): "MRVD" u32 version 1, g_w g_h (u32), scale off_x off_y (f32), u32 draw count;
// per draw: u32 vertex count, u8 hud screen, State (14 bytes), u32 texture w h, f32 su sv nu nv, u64 tex
// pointer, then the vertices in index order (32-byte TLVERTEX each).
void dump_verts() {
    static const std::vector<uint32_t> want = [] {
        std::vector<uint32_t> v;
        if (const char *e = getenv("MOTORACER_3DS_VERT_DUMP"))
            for (char *end; *e; e = end) {
                const unsigned long n = strtoul(e, &end, 10);
                if (end == e) { end = const_cast<char *>(e) + 1; continue; }
                v.push_back(static_cast<uint32_t>(n));
            }
        return v;
    }();
    if (want.empty() || std::find(want.begin(), want.end(), race_frames) == want.end()) return;
    char path[64];
    snprintf(path, sizeof path, "sdmc:/3ds/MotoRacer/verts_%lu.bin", static_cast<unsigned long>(race_frames));
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t nd = 0;
    for (const Cmd &c : cmds) nd += c.kind == Cmd::Draw;
    const uint32_t hdr[4] = {0x4456524Du, 1u, g_w, g_h};
    const float m[3] = {scale, off_x, off_y};
    fwrite(hdr, 4, 4, f); fwrite(m, 4, 3, f); fwrite(&nd, 4, 1, f);
    for (const Cmd &c : cmds) {
        if (c.kind != Cmd::Draw) continue;
        const uint8_t fl[2] = {c.hud, c.screen};
        const uint32_t wh[2] = {c.tex ? c.tex->w : 0u, c.tex ? c.tex->h : 0u};
        const float t[4] = {c.tex ? c.tex->su : 0.f, c.tex ? c.tex->sv : 0.f, c.tex ? c.tex->nu : 0.f, c.tex ? c.tex->nv : 0.f};
        const uint64_t id = reinterpret_cast<uintptr_t>(c.tex);
        fwrite(&c.count, 4, 1, f); fwrite(fl, 1, 2, f); fwrite(&c.st, sizeof c.st, 1, f);
        fwrite(wh, 4, 2, f); fwrite(t, 4, 4, f); fwrite(&id, 8, 1, f);
        for (uint32_t k = 0; k < c.count; k++) fwrite(&c.verts[c.idx[k]], sizeof(TLVertex), 1, f);
    }
    fclose(f);
    log("3ds d3d: race frame %u vertices dumped to %s (%u draws)\n", race_frames, path, nd);
}

// The bottom screen of a presented frame: race: the HUD's background (it covers the screen and writes the
// far depth, so no memory fill is needed first unless MOTORACER_3DS_BOTTOM_FILL=1) and the HUD elements;
// otherwise black, drawn only when the screen does not show black already.
void mirror_pass(void *arg) { replay(*static_cast<const Frame *>(arg), g::BOTTOM, Pass::Mirror, 0.f); }

void bottom_screen(const Frame &f) {
    if (!f.race && n3ds_menu::wants_bottom(f.menu)) {   // menus: the page mirrored / its tiles / its buttons
        g::draw_on(g::BOTTOM, true, 0x000000FF);
        C3D_Tex *picture = nullptr;   // the frame's CPU-drawn picture (the page behind its 3D models)
        for (const Cmd &c : f.cmds)
            if (c.kind == Cmd::Upload) { picture = c.up; break; }
        n3ds_menu::draw_bottom(f.menu, picture, mirror_pass, const_cast<Frame *>(&f));
        g::note_bottom(false);
        return;
    }
    if (!f.race) {
        if (!g::bottom_skip_black()) g::draw_on(g::BOTTOM, true, 0x000000FF);
        g::note_bottom(true);
        return;
    }
    g::draw_on(g::BOTTOM, g::bottom_fill(), 0x000000FF);
    g::set_screen_map(g::BOTTOM, 1.f, 0.f, 0.f, false);
    const uint32_t t = 0xFF203048u, b = 0xFF080C14u;   // dark blue-grey gradient (ARGB)
    g::draw_quad(0, 0, g::BOT_W, g::BOT_H, t, t, b, b, nullptr, 0, 0, 1, 1, 0.f, true);
    n3ds_map::draw(f.map);   // the track map: over the gradient, under the HUD
    replay(f, g::BOTTOM, Pass::Bottom, 0.f);
    g::note_bottom(false);
}

// Replays a recorded frame (render thread, or the game thread when synchronous). present: show it (race:
// stereo + HUD on the bottom screen); otherwise only bring the top-left target up to date (for a
// download), nothing shown.
void replay_frame(Frame &f) {
    const uint64_t t0 = svcGetSystemTick();
    if (f.grow) grow_frame(f);   // before frame_begin: alongside the GPU's previous frame / the vsync wait
    g::frame_begin(f.present, f.ticket);
    for (const VramUpload &u : f.uploads) g::copy_to_vram(u.src, u.dst, u.size);
    f.uploads.clear();
    if (f.present) {
        g::rstats.frames++;
        g::set_stereo(f.stereo);
    }
    // Early submission: the bottom screen first (small), so the GPU starts on it while the CPU builds the
    // top screen; command lists go to the GPU every few draws and after each screen.
    const bool early = g::early_chunk() != 0;
    if (early && f.present) {
        bottom_screen(f);
        g::kick();
    }
    // every pixel shown is written each frame (VRAM is not cleared on hardware; the stereo shift and
    // the 4:3 pictures leave parts of the target undrawn by the game)
    // race: depth only (see g::race_depth_only); MOTORACER_3DS_GARBAGE: magenta, to see what the game leaves undrawn
    const bool keep_colour = f.race && g::race_depth_only() && !garbage_fill();
    const uint32_t fill = f.race && g::race_depth_only() && garbage_fill() ? 0xFF00FFFFu : 0x000000FFu;
    g::draw_on(g::TOP_LEFT, f.clear_first, fill, !keep_colour);
    replay(f, g::TOP_LEFT, Pass::Top, f.stereo ? -0.5f * f.sep : 0.f);
    if (f.present) bars(f, g::TOP_LEFT);
    if (f.present) n3ds_menu::draw_focus_top(f.menu, f.stereo ? f.sep * f.card / g::TOP_W : 0.f);   // (-2 * eye_px * card / W)
    if (f.stereo) {
        g::kick();
        g::draw_on(g::TOP_RIGHT, true, fill, !keep_colour);
        replay(f, g::TOP_RIGHT, Pass::Top, 0.5f * f.sep);
        bars(f, g::TOP_RIGHT);
        n3ds_menu::draw_focus_top(f.menu, -f.sep * f.card / g::TOP_W);
    }
    if (f.present) {
        if (!early) bottom_screen(f);
    } else {
        g::hide_targets();
    }
    g::frame_end();
    f.cmds.clear();
    g::rstats.cpu_present_us += (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000);
}

bool flushed_since_present = false;   // the top-left target holds drawing of the frame being recorded

void replay_job(void *arg) { replay_frame(*static_cast<Frame *>(arg)); }

// Replay cameras (docs/notes/30-3ds-port.md, Stereo 3D, "Replay cameras"). The chase camera keeps the
// player's bike ~460-600 units ahead (sz = camera z / 65536: 0.006-0.0096) and the fixed screen plane
// 0.0045 sits just in front of it. Replays and the attract-mode demos also use trackside cameras 1000-15000
// units from the bike: with the fixed plane everything they show lay at sz 0.01-1, i.e. in the far part of
// the curve (measured: 7-19 px of the 20, or 5-11 px), the owner's "very flat" replay angles. When the
// bike is farther than the chase distance, the plane moves out to min(the bike's depth, the scene's near
// depth): conv = race conv * z / 600 (the bike keeps the depth it has in the chase view), but never past
// the depth nearer than which 3% of the frame's 3D triangle area lies (a low camera's road in front of a
// far bike stays out of the screen plane). The chase view and the cockpit view (z ~ 0) keep the fixed plane
// (the scene scan is skipped there). A camera with the bike well behind it (z < -600: the race-end shots
// of the scenery, e.g. Speed Bay's sail close-up, QA E3) shows no bike to place: the plane goes to the
// scene's near depth alone, nearer than the chase plane if need be (the fixed plane put that sail, sz
// ~0.005, on or in front of the screen: 0 px everywhere but the sky). The bike's depth: camera [0x4dc0f8] of
// the table 0x5161c0 (0x238 bytes; the one the bike draw loop 0x458b80 culls with), position +0x98, view
// matrix +0x68 (row-major 3x3, column 2 = the view axis); the player's bike 0x581218 + 0x3209 *
// [0x508834], position +0x30 (both as the last logic step left them). Smoothed in log space (time
// constant 0.25 s); a camera cut (the bike's depth changes more than 1.6x in a frame) takes the new plane
// at once, as the picture changes anyway. MOTORACER_3D_CONV_FOLLOW=<z> (dev; 0: the fixed plane),
// MOTORACER_3D_CONV_LOG=1 (dev): every 10th race frame's numbers.
float scene_near(const std::vector<Cmd> &cmds) {
    constexpr int NB = 64;   // log buckets of sz from 2^-10 to 1
    float area[NB] = {};
    float total = 0.f;
    for (const Cmd &c : cmds) {
        if (c.kind != Cmd::Draw || c.hud) continue;
        for (uint32_t k = 0; k + 2 < c.count; k += 3) {
            const TLVertex &a = c.verts[c.idx[k]], &b = c.verts[c.idx[k + 1]], &d = c.verts[c.idx[k + 2]];
            const float ar = std::fabs((b.sx - a.sx) * (d.sy - a.sy) - (d.sx - a.sx) * (b.sy - a.sy));
            const float sz = std::min(a.sz, std::min(b.sz, d.sz));
            if (!(ar > 0.f) || !(sz > 0.f)) continue;
            const int bi = std::clamp(static_cast<int>((std::log2(sz) + 10.f) * (NB / 10.f)), 0, NB - 1);
            area[bi] += ar;
            total += ar;
        }
    }
    if (total <= 0.f) return 1.f;
    float acc = 0.f;
    for (int bi = 0; bi < NB; bi++) {
        acc += area[bi];
        if (acc >= 0.03f * total) return std::exp2(static_cast<float>(bi) * (10.f / NB) - 10.f);
    }
    return 1.f;
}

float race_conv(const std::vector<Cmd> &cmds) {
    static const float base = g::stereo_conv(true);
    static const float follow = [] {
        const char *e = getenv("MOTORACER_3D_CONV_FOLLOW");
        return e ? static_cast<float>(atof(e)) : 600.f;
    }();
    static float cur = 0.f, last_z = 0.f;   // last_z: the last frame's |bike z| (its side: last_away)
    static bool last_away = false;
    static uint64_t last_ms = 0;
    if (follow <= 0.f) return base;
    const uint32_t cam = 0x5161c0 + (RD32(0x4dc0f8) & 15) * 0x238u;
    const uint32_t player = RD32(0x508834);
    if (player > 40) return base;
    const uint32_t bike = 0x581218 + 0x3209u * player;
    const float dx = RDF32(bike + 0x30) - RDF32(cam + 0x98), dy = RDF32(bike + 0x34) - RDF32(cam + 0x9c),
                dz = RDF32(bike + 0x38) - RDF32(cam + 0xa0);
    float z = RDF32(cam + 0x70) * dx + RDF32(cam + 0x7c) * dy + RDF32(cam + 0x88) * dz;
    if (!std::isfinite(z)) z = 0.f;
    const bool away = z < -follow;   // the bike behind the camera: a view of the scenery
    float target = base * std::clamp(z / follow, 1.f, 40.f);
    float near = 0.f;
    uint64_t near_us = 0;
    if (target > base || away) {
        const uint64_t t0 = svcGetSystemTick();
        near = scene_near(cmds);
        near_us = (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000);
        target = away ? std::clamp(near, base * 0.25f, base * 40.f) : std::max(base, std::min(target, near));
    }
    const uint64_t now = SDL_GetTicks();
    // a camera cut: the bike's distance along the view axis jumps (x1.6), or it changes side
    const float k = away ? -z : z;
    const bool cut = race_reset_conv || cur <= 0.f || away != last_away || last_z <= 0.f || k <= 0.f || k > 1.6f * last_z ||
                     k * 1.6f < last_z;
    if (cut) {
        cur = target;
    } else {
        const float dt = static_cast<float>(std::min<uint64_t>(now - last_ms, 100)) * 0.001f;
        cur = std::exp(std::log(cur) + (std::log(target) - std::log(cur)) * (1.f - std::exp(-dt / 0.25f)));
    }
    race_reset_conv = false;
    last_z = k;
    last_away = away;
    last_ms = now;
    static const bool trace = getenv("MOTORACER_3D_CONV_LOG") != nullptr;
    if (trace && race_frames % 10 == 0)
        log("3ds stereo: race frame %u bike z %.0f%s, scene near %.4f (%llu us) -> conv %.4f (target %.4f%s)\n", race_frames, z,
            away ? " (behind)" : "", near, (unsigned long long)near_us, cur, target, cut ? ", cut" : "");
    return cur;
}

// Hands the recorded commands to the replay: posted to the render thread when presenting with one,
// else replayed here (after the render thread, if any, is idle).
void render(bool present, bool race) {
    const uint64_t t0 = svcGetSystemTick();
    // MOTORACER_3DS_HUD=0 (dev): the race HUD stays on the top screen where the game draws it (the
    // original arrangement, for comparisons with the bottom-screen layout)
    static const bool hud_bottom = [] { const char *e = getenv("MOTORACER_3DS_HUD"); return !e || strcmp(e, "0") != 0; }();
    if (race && hud_bottom) hud_layout();
    if (present) {
        dump_cmds(race);
        if (race) dump_verts();
        all_frames++;
        last_present_race = race;
    }
    if (race) {
        race_frames++;
        // MOTORACER_3DS_SHOT_RACE=<n> [<n> ...] (dev): screenshot after the n-th race frame (shot_<1000000 + n>_*):
        // the same moments of a race whatever the emulator's speed
        static std::vector<uint32_t> shots = [] {
            std::vector<uint32_t> v;
            if (const char *e = getenv("MOTORACER_3DS_SHOT_RACE"))
                for (char *end; *e; e = end) {
                    const unsigned long n = strtoul(e, &end, 10);
                    if (end == e) { end = const_cast<char *>(e) + 1; continue; }
                    v.push_back(static_cast<uint32_t>(n));
                }
            return v;
        }();
        for (uint32_t n : shots)
            if (n == race_frames) g::request_shot(1000000 + n);
    }
    // MOTORACER_3DS_SHOT_PAGE=<page> <first> <every> <count> (dev): screenshots of a menu page's presented
    // frames (shot_<2000000 + i>_*): the <first>-th frame shown on that page, then every <every>-th
    if (present && !race) {
        static long sp[4] = {-1, 0, 1, 0};
        static bool sp_read = false;
        if (!sp_read) {
            sp_read = true;
            if (const char *e = getenv("MOTORACER_3DS_SHOT_PAGE")) sscanf(e, "%ld %ld %ld %ld", &sp[0], &sp[1], &sp[2], &sp[3]);
        }
        static long seen = 0, taken = 0;
        if (sp[0] >= 0 && game::menu_page() == sp[0] && taken < sp[3]) {
            if (seen >= sp[1] && (seen - sp[1]) % std::max(sp[2], 1L) == 0) g::request_shot(static_cast<uint32_t>(2000000 + taken++));
            seen++;
        }
    }
    const float sl = g::slider();   // stereo everywhere: races, intro, menus
    const bool async = present && g::async();
    Frame *f = &sync_frame;
    if (async) {
        f = &frames[frame_slot];
        frame_slot ^= 1;
    } else {
        g::drain();
    }
    // The frame posted two before used this slot. The previous post() returning only means that frame was
    // taken: its replay may still run (waiting for the vblank or the GPU, then drawing) while the next one
    // is queued, and rewriting the slot under it (commands, placements) made it draw garbage. Wait for it.
    if (async) g::wait_job(f);
    f->cmds.swap(cmds);
    cmds.clear();
    f->place = elem_place;
    f->scale = scale; f->off_x = off_x; f->off_y = off_y; f->s_w = s_w; f->s_h = s_h;
    f->present = present;
    f->clear_first = present && !flushed_since_present;
    flushed_since_present = !present;
    f->race = race;
    f->grow = async || seam_grow_sync();
    f->stereo = present && sl > 0.02f;
    f->sep = g::stereo_sep() * sl;
    // Outside races one fixed scheme for every frame (gfx3ds.cpp, stereo_menu_*): the pictures at the
    // backdrop depth, the page's buttons / cards in front of them, 3D models (the bike page's rider, the
    // shards of a page transition) by a fixed curve, never behind the pictures. Before the first CPU-drawn
    // menu frame (the intro's 3D scenes) the models keep the scene curve.
    f->conv = race && present ? race_conv(f->cmds) : g::stereo_conv(race);
    f->gamma = g::stereo_gamma();
    f->flat = g::stereo_flat_depth();
    f->rmin = 0.f;
    f->conv_page = f->conv;
    f->card = f->flat;
    f->ncards = 0;
    if (!race) {
        f->flat = f->card = g::stereo_menu_bg();
        if (g::menus_seen) {
            f->conv_page = g::stereo_menu_conv();
            f->conv = g::stereo_menu_model_conv(game::menu_page());
            f->gamma = g::stereo_menu_model_gamma();
            f->rmin = g::stereo_menu_floor();
            if (present) {
                bool shatter = false;   // a page transition: the new page's picture shows under the old one's shards
                for (const Cmd &c : f->cmds) shatter |= c.kind == Cmd::Draw && c.page;
                f->ncards = g::menu_cards(f->cards, g::MAX_CARDS, &f->card, shatter);
            }
        }
    }
    // overscan only for full-screen pictures (the 4:3 ones have black bars to shift into)
    f->kx = s_w >= static_cast<uint32_t>(g::TOP_W) ? 1.f + f->sep / g::TOP_W : 1.f;
    if (present && race) n3ds_map::snapshot(f->map, hud_rects.data(), static_cast<int>(hud_rects.size()));   // its dots go into the arena flushed below
    else f->map = n3ds_map::Snap{};
    if (present) n3ds_menu::snapshot(f->menu, race, scale, off_x, off_y, s_w, s_h);
    else f->menu = n3ds_menu::Snap{};
    f->ticket = g::issue();
    for (TexData *d : retired_recording) graveyard.push_back({d, f->ticket});
    retired_recording.clear();
    for (int k : upload_recording) upload_ticket[k] = f->ticket;
    upload_recording.clear();
    f->uploads.swap(vram_pending);
    vram_pending.clear();
    for (const VramUpload &u : f->uploads) staging_graveyard.push_back({u.src, f->ticket});
    g::arena_flush();
    if (async) g::post(replay_job, f);
    else replay_frame(*f);
    if (present) {
        g::arena_flip(f->ticket);
        rebase_batch();
    } else {
        g::stats.flushes++;
    }
    bury(false);
    g::stats.record_present_us += (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000);
    g::stats_tick();
}

// Linear copy of the top-left target for downloads (RGB565, the screen's portrait layout).
uint16_t *readback = nullptr;

void download_target() {
    render(false, false);
    if (!readback) readback = static_cast<uint16_t *>(linearAlloc(g::TOP_W * g::TOP_H * 2));
    if (!readback) {   // out of linear memory: the guest buffer keeps what the CPU drew; the GPU's drawing still shows
        static uint32_t failed = 0;
        if (failed++ % 600 == 0)
            log("3ds d3d: no linear memory for the read-back (%u KB free): skipped (%u times)\n",
                static_cast<unsigned>(linearSpaceFree() >> 10), static_cast<unsigned>(failed));
        g::wait_done(g::issued());
        g::arena_reset_current();
        rebase_batch();
        bury(true);
        return;
    }
    // no dirty CPU cache line of the buffer may be written back over the transfer, and the CPU must not
    // read stale lines after it (hardware; the emulator has no caches)
    GSPGPU_FlushDataCache(readback, g::TOP_W * g::TOP_H * 2);
    C3D_FrameBuf &fb = g::target(g::TOP_LEFT)->frameBuf;
    g::transfer_begin();
    C3D_SyncDisplayTransfer(static_cast<u32 *>(fb.colorBuf), GX_BUFFER_DIM(g::TOP_H, g::TOP_W),
                            reinterpret_cast<u32 *>(readback), GX_BUFFER_DIM(g::TOP_H, g::TOP_W),
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
                                GX_TRANSFER_IN_FORMAT(g::targets_rgba8() ? GX_TRANSFER_FMT_RGBA8 : GX_TRANSFER_FMT_RGB565) |
                                GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |
                                GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    g::transfer_wait();   // (its own PPF wait returns at once: the event is sticky)
    GSPGPU_InvalidateDataCache(readback, g::TOP_W * g::TOP_H * 2);
    // everything submitted so far is done: arena and retired textures are free
    g::all_done();
    g::arena_reset_current();
    rebase_batch();
    bury(true);
    // screen pixel (X, Y) is readback[X * 240 + 239 - Y]
    const float inv = 1.f / scale;
    (void)inv;
    std::vector<uint32_t> col(g_w);
    for (uint32_t x = 0; x < g_w; x++) col[x] = static_cast<uint32_t>(off_x + (x + 0.5f) * scale) * g::TOP_H;
    for (uint32_t y = 0; y < g_h; y++) {
        const uint32_t sy = static_cast<uint32_t>(off_y + (y + 0.5f) * scale);
        uint8_t *row = M + target->mem + y * target->pitch;
        const uint32_t ro = g::TOP_H - 1 - std::min<uint32_t>(sy, g::TOP_H - 1);
        for (uint32_t x = 0; x < g_w; x++) memcpy(row + 2 * x, &readback[col[x] + ro], 2);
    }
}

}  // namespace

// ---------- dx::gpu ----------
bool init() {
    g::init();
    static bool logged = false;
    if (!logged) {
        logged = true;
        log("3ds d3d: paletted textures %s, textures in %s\n", tex16() ? "16-bit (MOTORACER_3DS_TEX16=0: RGBA8)" : "RGBA8",
            tex_vram() ? "VRAM while it has room (MOTORACER_3DS_TEX_VRAM=0: linear memory)" : "linear memory");
    }
    return true;
}

void set_target(Surface *s) {
    init();
    if (target == s && g_w == s->w && g_h == s->h) return;
    if (target && target != s && frame_used && !cmds.empty()) render(false, false);
    target = s;
    g_w = s->w;
    g_h = s->h;
    scale = std::min(1.f, std::min(static_cast<float>(g::TOP_W) / g_w, static_cast<float>(g::TOP_H) / g_h));
    s_w = static_cast<uint32_t>(g_w * scale + 0.5f);
    s_h = static_cast<uint32_t>(g_h * scale + 0.5f);
    off_x = std::floor((g::TOP_W - static_cast<float>(s_w)) * 0.5f);
    off_y = std::floor((g::TOP_H - static_cast<float>(s_h)) * 0.5f);
    log("3ds d3d: render target %ux%u -> %ux%u at %.0f,%.0f (scale %.3f)\n", g_w, g_h, s_w, s_h, off_x, off_y, scale);
}

void execute_buffer_locked(uint32_t, uint32_t) {}
bool direct_span(uint32_t, uint32_t, DirectSpan *) { return false; }
bool direct_process(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) { return false; }
void execute_done(uint32_t) {}

uint32_t add_vertices(const TLVertex *verts, uint32_t n) {
    batch = g::alloc_vertices(n);
    batch_n = batch ? n : 0;
    if (batch) memcpy(batch, verts, sizeof(TLVertex) * n);
    return 0;
}

// Point-sampled screen sprites (HUD text, buttons) with one texel per pixel: their texture coordinates
// are rewritten to exact texel edges, choosing the texels Direct3D picks at 1:1 (it samples at the
// pixel centre, x integer). Many of the game's sprites use u = texel / (width - 1) (the REPLAY YES / NO
// buttons: 5 pixels for 5 / 127 of a 128-texel atlas), so the sampled position drifts by 1/127 texel a
// pixel and sits 0.88 texel into the first one: our 1/16-pixel shift (pixel centres, gfx3ds
// set_screen_map) plus the 1/16-texel nudge then cross into the next texel on some sprites (the extra
// column of the atlas neighbour at the buttons' right ends, and glyph columns shifted by one), and a 2x
// or 1.5x scale samples further into the texel still. After the rewrite every screen pixel of a game
// pixel samples well inside the same texel at any scale. Sprites that stretch or shrink their texture
// are left alone. Each triangle of a quad spans the quad's whole extent, so both compute the same
// coordinates; the second triangle (in the same draw or the next: the best-lap bars' ends come as two
// one-triangle draws) may see vertices the first one already rewrote, so values on one side may differ
// by less than a texel: both versions lie in the texel they stand for and give the same result (the
// strict test left half of such quads unrewritten: names on the best-lap bars cut diagonally).
void snap_axis(TLVertex *const v[3], bool horizontal, uint32_t size) {
    auto pos = [&](const TLVertex *p) { return horizontal ? p->sx : p->sy; };
    auto tc = [&](TLVertex *p) -> float & { return horizontal ? p->tu : p->tv; };
    float a = pos(v[0]), b = a;
    for (int k = 1; k < 3; k++) { a = std::min(a, pos(v[k])); b = std::max(b, pos(v[k])); }
    if (a != std::floor(a) || b != std::floor(b) || b - a < 1.f || b - a > 1024.f) return;
    const float W = static_cast<float>(size);
    float ua = 0, ub = 0;
    bool have_a = false, have_b = false;
    for (int k = 0; k < 3; k++) {   // the coordinate must depend on this axis only
        const float p = pos(v[k]), u = tc(v[k]);
        if (p == a) { if (have_a && std::fabs(u - ua) * W >= 1.f) return; if (!have_a) ua = u; have_a = true; }
        else if (p == b) { if (have_b && std::fabs(u - ub) * W >= 1.f) return; if (!have_b) ub = u; have_b = true; }
        else return;
    }
    if (!have_a || !have_b) return;
    const int n = static_cast<int>(b - a);
    const float slope = std::fabs(ub - ua) * W / static_cast<float>(n);   // texels per pixel
    if (slope < 0.75f || slope > 1.34f) return;
    // Direct3D's texels at the first and the last pixel (centres at a and b - 1)
    const float e = 1.f / 512.f;
    const int t0 = static_cast<int>(std::floor(ua * W + e));
    const int tl = static_cast<int>(std::floor((ua + (ub - ua) * (n - 1) / n) * W + e));
    float na, nb;
    if (tl - t0 == n - 1 && ub > ua) {
        na = static_cast<float>(t0) / W;
        nb = static_cast<float>(t0 + n) / W;
    } else if (t0 - tl == n - 1 && ub < ua) {   // mirrored: 7/8 into the first texel, the scales' sample points stay inside
        na = (static_cast<float>(t0) + 0.875f) / W;
        nb = (static_cast<float>(t0 - n) + 0.875f) / W;
    } else {
        return;
    }
    for (int k = 0; k < 3; k++) tc(v[k]) = pos(v[k]) == a ? na : nb;
}

void snap_sprite_texels(const Cmd &c) {
    for (uint32_t t = 0; t + 2 < c.count; t += 3) {
        TLVertex *const v[3] = {&c.verts[c.idx[t]], &c.verts[c.idx[t + 1]], &c.verts[c.idx[t + 2]]};
        snap_axis(v, true, c.tex->w);
        snap_axis(v, false, c.tex->h);
    }
}

// Seams between polygons (docs/notes/30-3ds-port.md, "Seams"): on the owner's New 3DS the sky showed through
// the seams of Speed Bay's forest walls as blue lines; Azahar draws them closed. The game's meshes are
// watertight on paper: polygons that share an edge get bit-identical vertices, every corner on a whole pixel
// (verts dumps of the forest, scripts/3ds/seams.py: no gap with exact 1/16-pixel fixed-point rasterising,
// nor with the shader's float24 maths rounded or truncated). So the hardware rasteriser itself loses pixel
// centres on (or within a hair of) a shared edge. The race's opaque 3D triangles (and the cut-out ones:
// SRCALPHA blending of a texture whose alpha is 0 or full, vertex alpha full: point-sampled, every pixel
// either replaces or keeps, so drawing it twice changes nothing; bilinear, only the fringe pixels of a
// sprite's outline that fall in the overlap get a little more opaque) are drawn with every edge moved out
// by a fraction of a pixel: neighbours overlap along their shared edge instead of meeting exactly on it.
// The game thread only marks the draws (Cmd::grow); the replaying thread gives each triangle its own three
// vertices (grow_frame), each moved along the mitre of its two edges' outward normals (the mitre capped
// at 4x). The texture coordinates stay: the texture is squeezed by d / size, nothing is sampled past the
// triangle's own texels.
// MOTORACER_3DS_SEAM_GROW=<game pixels> [0.125; 0: off, the game's vertices as they come] (hardware A/B).
float seam_grow() {
    static const float d = [] {
        const char *e = getenv("MOTORACER_3DS_SEAM_GROW");
        return e ? std::max(0.f, std::min(1.f, static_cast<float>(atof(e)))) : 0.125f;
    }();
    return d;
}

inline float fast_rsqrt(float x) {   // 1 / sqrt(x) within 0.2% (one Newton step): no VFP square root
    uint32_t i;
    memcpy(&i, &x, 4);
    i = 0x5F375A86u - (i >> 1);
    float y;
    memcpy(&y, &i, 4);
    return y * (1.5f - 0.5f * x * y * y);
}

void grow_triangle(TLVertex *v, float d) {
    const float px[3] = {v[0].sx, v[1].sx, v[2].sx}, py[3] = {v[0].sy, v[1].sy, v[2].sy};
    const float a2 = (px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0]);
    if (!(std::fabs(a2) > 1e-6f)) return;   // degenerate (or NaN): as it is
    const float s = a2 > 0.f ? 1.f : -1.f;
    float nx[3], ny[3];   // outward unit normal of edge k (vertex k -> k + 1)
    for (int k = 0; k < 3; k++) {
        const int j = k == 2 ? 0 : k + 1;
        const float dx = px[j] - px[k], dy = py[j] - py[k];
        const float r = s * fast_rsqrt(dx * dx + dy * dy);
        nx[k] = dy * r;
        ny[k] = -dx * r;
    }
    for (int k = 0; k < 3; k++) {
        const int i = k == 0 ? 2 : k - 1;   // the edge into vertex k
        const float c = 1.f + nx[i] * nx[k] + ny[i] * ny[k];   // 1 - cos(vertex angle)
        const float f = d / std::max(c, 0.125f);
        v[k].sx = px[k] + (nx[i] + nx[k]) * f;
        v[k].sy = py[k] + (ny[i] + ny[k]) * f;
    }
}

// The grown copies: a ring of buffers in linear memory, one per replayed frame (a frame's slot is reused
// three frames later, when the GPU is done with it: g::done() is checked, never waited for), indexed in
// order through one shared index list 0, 1, 2, ... (the draw's own indices stay as the game thread wrote
// them). Allocated by the game thread at its first race draw (linear memory comes from that thread).
constexpr uint32_t GROW_SLOTS = 3, GROW_VTX = 12288;   // 384 KB a slot: 4096 triangles (a race frame: ~300-2000)
struct GrowSlot { TLVertex *v = nullptr; uint32_t ticket = 0; };
GrowSlot grow_slot[GROW_SLOTS];
uint16_t *grow_iota = nullptr;
uint32_t grow_next = 0;
bool grow_alloc_failed = false;

void grow_alloc() {
    if (grow_iota || grow_alloc_failed) return;
    auto *iota = static_cast<uint16_t *>(linearAlloc(GROW_VTX * sizeof(uint16_t)));
    bool ok = iota != nullptr;
    for (GrowSlot &g : grow_slot) ok = ok && (g.v = static_cast<TLVertex *>(linearAlloc(GROW_VTX * sizeof(TLVertex)))) != nullptr;
    if (!ok) {
        grow_alloc_failed = true;
        if (iota) linearFree(iota);
        for (GrowSlot &g : grow_slot) if (g.v) { linearFree(g.v); g.v = nullptr; }
        log("3ds d3d: no linear memory for the seam overlap (%u KB free): seams as the game draws them\n",
            static_cast<unsigned>(linearSpaceFree() >> 10));
        return;
    }
    for (uint32_t i = 0; i < GROW_VTX; i++) iota[i] = static_cast<uint16_t>(i);
    GSPGPU_FlushDataCache(iota, GROW_VTX * sizeof(uint16_t));
    grow_iota = iota;
}

// Without the render thread (old 3DS, or after a render-thread hang) the replay runs on the game thread,
// which has no time to spare: no overlap there unless MOTORACER_3DS_SEAM_GROW is set explicitly.
bool seam_grow_sync() {
    static const bool forced = getenv("MOTORACER_3DS_SEAM_GROW") != nullptr;
    return forced;
}

void grow_frame(Frame &f) {
    if (!grow_iota) return;
    static const bool stats = getenv("MOTORACER_GPU_STATS") || getenv("MOTORACER_PROF");
    static uint64_t ticks = 0;
    static uint32_t tris = 0, frames = 0;
    const uint64_t t0 = svcGetSystemTick();
    GrowSlot &slot = grow_slot[grow_next];
    if (slot.ticket && g::done() < slot.ticket) return;   // (not expected: three frames back is finished)
    grow_next = (grow_next + 1) % GROW_SLOTS;
    slot.ticket = f.ticket;
    const float d = seam_grow();
    uint32_t used = 0;
    for (Cmd &c : f.cmds) {
        if (c.kind != Cmd::Draw || !c.grow || used + c.count > GROW_VTX) continue;
        TLVertex *o = slot.v + used;
        const TLVertex *vb = c.verts;
        const uint16_t *ix = c.idx;
        const bool cutout = c.grow == 2;
        for (uint32_t k = 0; k + 2 < c.count; k += 3, o += 3) {
            o[0] = vb[ix[k]];
            o[1] = vb[ix[k + 1]];
            o[2] = vb[ix[k + 2]];
            if (!cutout || (o[0].color & o[1].color & o[2].color) >> 24 == 0xFFu) grow_triangle(o, d);
        }
        c.verts = slot.v;
        c.idx = grow_iota + used;
        used += c.count;
    }
    if (used) GSPGPU_FlushDataCache(slot.v, used * sizeof(TLVertex));
    if (!stats) return;
    ticks += svcGetSystemTick() - t0;
    tris += used / 3;
    if (++frames == 600) {
        rt::log_queued("3ds seams: overlap %.1f us per race frame (replaying thread), %u triangles per frame, %.2f us per 100\n",
                       static_cast<double>(ticks) / (SYSCLOCK_ARM11 / 1000000.0) / frames, tris / frames,
                       tris ? static_cast<double>(ticks) / (SYSCLOCK_ARM11 / 1000000.0) / tris * 100.0 : 0.0);
        ticks = 0;
        tris = frames = 0;
    }
}

void draw(const uint32_t *rs, Surface *texture, uint32_t base, uint32_t nverts, const uint16_t *indices, uint32_t ntri) {
    if (!target || !ntri || !batch) return;
    prepare();
    uint16_t *idx = g::alloc_indices(3 * ntri);
    if (!idx) return;
    Cmd c;
    TLVertex *const vb = g::vertex_base();
    const uint32_t rel = static_cast<uint32_t>(batch - vb);   // the batch within the arena's vertex region
    c.verts = vb;
    c.idx = idx;
    c.count = 3 * ntri;
    c.tex = texture ? texture_for(texture) : nullptr;
    State &s = c.st;
    s.zen = rs[RS_ZENABLE] ? 1 : 0;
    s.zwrite = rs[RS_ZWRITEENABLE] ? 1 : 0;
    s.zfunc = static_cast<uint8_t>(rs[RS_ZFUNC]);
    s.blend = rs[RS_ALPHABLENDENABLE] ? 1 : 0;
    s.src = static_cast<uint8_t>(rs[RS_SRCBLEND]);
    s.dst = static_cast<uint8_t>(rs[RS_DESTBLEND]);
    s.atest = rs[RS_ALPHATESTENABLE] ? 1 : 0;
    s.aref = static_cast<uint8_t>(rs[RS_ALPHAREF]);
    s.cull = static_cast<uint8_t>(rs[RS_CULLMODE]);
    s.tmb = static_cast<uint8_t>(rs[RS_TEXTUREMAPBLEND]);
    s.mag = rs[RS_TEXTUREMAG] >= 2;
    s.min = rs[RS_TEXTUREMIN] >= 2;
    s.clamp = rs[RS_TEXTUREADDRESS] == 3;
    s.ckey = rs[RS_COLORKEYENABLE] && c.tex && c.tex->keyed;
    // states without effect compare equal (more draws merge)
    if (!s.zen) s.zwrite = s.zfunc = 0;
    if (!s.blend) s.src = s.dst = 0;
    if (!s.atest) s.aref = 0;
    if (!c.tex) s.tmb = s.mag = s.min = s.clamp = 0;
    // indices (relative to the batch) and the HUD test: every vertex at depth 0 or 1/65536
    bool hud = true, screen = true;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    const uint32_t lim = std::min(nverts, batch_n);
    for (uint32_t t = 0; t < 3 * ntri; t++) {
        uint32_t i = base + indices[t];
        if (indices[t] >= nverts || i >= lim) i = 0;
        idx[t] = static_cast<uint16_t>(rel + i);
        if (hud) {
            const TLVertex &v = batch[i];
            if (v.sz != 0.f && std::fabs(v.sz - 1.f / 65536.f) > 1e-9f) {
                hud = false;
                continue;
            }
            if (v.rhw != 1.f) screen = false;
            x0 = std::min(x0, v.sx); x1 = std::max(x1, v.sx);
            y0 = std::min(y0, v.sy); y1 = std::max(y1, v.sy);
        }
    }
    c.hud = hud;
    c.screen = hud && screen;
    // The game's 50% blend (SRCBLEND = DESTBLEND = INVSRCALPHA) in the 3D view: the bike shadows (and the
    // smoke). A shadow lies on the ground with depth writes on, and the game sometimes draws the ground
    // polygon under it afterwards (the start grid, the dirt / snow tracks): that ground then failed the
    // depth test where the shadow was, and the shadow stayed blended over whatever the colour buffer held
    // (the previous frame, or black): white or black squares under the bikes. Without its depth write the
    // ground drawn later covers it, as the ground drawn earlier is shaded by it.
    // MOTORACER_3DS_SHADOW_ZWRITE=1 (dev): the game's depth write.
    static const bool shadow_zwrite = getenv("MOTORACER_3DS_SHADOW_ZWRITE") != nullptr;
    if (!hud && !shadow_zwrite && s.blend && s.src == 6 && s.dst == 6) s.zwrite = 0;
    c.x0 = x0; c.y0 = y0; c.x1 = x1; c.y1 = y1;
    if (c.screen && c.tex && !s.mag) snap_sprite_texels(c);
    // race 3D draws: their seams overlapped by the replaying thread (grow_frame); opaque, or cut-out
    // (without the render thread only when forced: no buffers taken from an old 3DS's linear memory)
    if (!hud && last_present_race && seam_grow() > 0.f && (g::async() || seam_grow_sync()))
        c.grow = !s.blend ? 1 : s.src == 5 && s.dst == 6 && c.tex && c.tex->alpha_binary ? 2 : 0;
    if (c.grow) grow_alloc();
    // menus (the last presented frame was not a race's): a textured draw spanning most of the picture is a
    // page as a 3D mesh (the page transitions shatter the old page, its picture as the texture, towards the
    // viewer); its depth curve has the page at rest on the backdrop's depth, whatever the models of that
    // page use (gfx3ds.cpp). Untextured: never a page. The ENTER YOUR NAME letters are one untextured draw
    // of 0..598 x 102..456 at rest; as they turn its height crossed 3/4 of the picture (360) every ~15
    // frames, and the letters jumped between their own depth (0-2 px) and the backdrop's (8 px) — the
    // owner's letters "shaking" in 3D (Azahar exact shots: 11 of 40 frames at 8 px before, none after).
    if (!hud && !last_present_race && ntri >= 8 && c.tex) {
        float a0 = 1e9f, a1 = -1e9f, b0 = 1e9f, b1 = -1e9f;
        for (uint32_t t = 0; t < 3 * ntri; t++) {
            const TLVertex &v = vb[idx[t]];
            a0 = std::min(a0, v.sx); a1 = std::max(a1, v.sx);
            b0 = std::min(b0, v.sy); b1 = std::max(b1, v.sy);
        }
        c.page = a1 - a0 >= 0.75f * static_cast<float>(g_w) && b1 - b0 >= 0.75f * static_cast<float>(g_h);
    }
    if (!hud && !cmds.empty()) {
        // the same state, texture and vertices right after the previous draw: one GPU draw (the game
        // issues many small ones; citro3d's per-draw cost is what limits the frame rate)
        Cmd &p = cmds.back();
        if (p.kind == Cmd::Draw && !p.hud && p.verts == c.verts && p.tex == c.tex && p.idx + p.count == c.idx &&
            p.st == c.st && p.page == c.page && p.grow == c.grow) {
            p.count += c.count;
            g::stats.merged++;
            return;
        }
        static const bool why = getenv("MOTORACER_3DS_MERGE_LOG") != nullptr;
        if (why && p.kind == Cmd::Draw && !p.hud) {
            static uint32_t n[4];
            n[p.tex != c.tex ? 0 : !(p.st == c.st) ? 1 : p.idx + p.count != c.idx ? 2 : 3]++;
            if ((n[0] + n[1] + n[2] + n[3]) % 20000 == 0)
                rt::log("3ds merge: breaks tex %u state %u idx %u other %u\n", n[0], n[1], n[2], n[3]);
        }
    }
    cmds.push_back(c);
}

void clear(uint32_t flags, uint32_t argb, float depth) {
    if (!target) return;
    if (flags & 1) pending_argb = argb;
    if (flags & 2) pending_depth = depth;
    pending_flags |= flags & 3;
    if (frame_used) record_pending_clear();
}

void sync_to_cpu(Surface *s) {
    if (!s || s != target) return;
    if (frame_used) {
        download_target();
        frame_used = false;
        cpu_dirty = false;   // the GPU picture and the guest buffer agree now
    } else {
        clear_guest();
    }
}

void cpu_wrote(Surface *s) {
    if (s && s == target) cpu_dirty = true;
}

void surface_destroyed(Surface *s) {
    if (s->gpu_texture) {
        auto *t = static_cast<Texture *>(s->gpu_texture);
        retire(t->data);
        delete t;
        s->gpu_texture = nullptr;
    }
    if (s == target) {
        target = nullptr;
        cmds.clear();
        frame_used = false;
    }
}

bool present_flip(Surface *back) {
    if (back != target || !frame_used || !target) {
        if (back == target && target) clear_guest();   // CPU frame: presented from guest memory
        return false;
    }
    if (cpu_dirty) record_upload();
    race_reset = race_reset_conv = true;
    render(true, false);
    frame_used = false;
    host::count_frame();
    return true;
}

bool present_blt(Surface *src, Surface *, int32_t, int32_t, uint32_t, uint32_t) {
    if (src != target || !frame_used || !target) {
        if (src == target && target) clear_guest();
        return false;
    }
    if (cpu_dirty) record_upload();
    static bool first = true;
    if (first) { first = false; log("3ds d3d: first Blt present (race) at %llu ms\n", (unsigned long long)SDL_GetTicks()); }
    render(true, true);
    frame_used = false;
    host::count_frame();
    return true;
}

// The game set up a new race (game_hooks.cpp, 0x410120): its HUD layout starts over (also after a restart
// that shows no menu frame in between).
void new_race() { race_reset = race_reset_conv = true; }

}  // namespace dx::gpu

// The menu page's sprite buttons / cards for the stereo card depth (gfx3ds.h). The game's item list (as
// game/menu_nav.cpp reads it): menu object [0x4dc0c4], count at +0x40, 0x58-byte items from +0x44; a
// sprite button (type +0x58 == 2, sprite +0x64) sits at its x, y (+0x78, +0x7c; -1: the sprite's own,
// sprite +0 / +4, which the page moves as the buttons slide in) with the sprite's size (+8 / +0xc). Only
// boxes of a sane size. The list is rebuilt by the next page's set-up (0x40bd40 empties it) as soon as a
// button is pressed, while the old page's picture stays a few frames before the transition shatters it
// over the new page: the old boxes are kept for those frames and eased back to the backdrop's depth
// (150 ms), the new page's eased forward (300 ms) from the transition's first frame, so no card snaps
// between depths (the transition's shards carry the old page flat at the backdrop's depth).
namespace n3ds_gfx {
namespace {
int read_cards(Card *out, int max) {
    const uint32_t menu = RD32(0x4dc0c4);
    auto ok = [](uint32_t a, uint32_t n) { return a >= rt::GUEST_LO && static_cast<uint64_t>(a) + n <= rt::GUEST_HI; };
    if (!menu || !ok(menu, 0x44 + 32 * 0x58)) return 0;
    const uint32_t count = RD32(menu + 0x40);
    if (count > 32) return 0;
    int n = 0;
    for (uint32_t i = 0; i < count && n < max; i++) {
        const uint32_t b = menu + i * 0x58;
        if (RD32(b + 0x58) != 2) continue;
        const uint32_t sp = RD32(b + 0x64);
        if (!sp || !ok(sp, 16)) continue;
        int32_t x = static_cast<int32_t>(RD32(b + 0x78)), y = static_cast<int32_t>(RD32(b + 0x7c));
        if (x == -1 || y == -1) x = static_cast<int32_t>(RD32(sp)), y = static_cast<int32_t>(RD32(sp + 4));
        const int32_t w = static_cast<int32_t>(RD32(sp + 8)), h = static_cast<int32_t>(RD32(sp + 0xc));
        if (w < 8 || h < 8 || w > 400 || h > 360 || x < -w || y < -h || x > 640 || y > 480) continue;
        out[n++] = Card{static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h)};
    }
    return n;
}
}  // namespace

int menu_cards(Card *out, int max, float *depth, bool new_page_shown) {
    static const bool on = !getenv("MOTORACER_3D_MENU_CARDS") || atoi(getenv("MOTORACER_3D_MENU_CARDS")) != 0;
    static Card shown[MAX_CARDS];    // the boxes of the page on screen
    static int nshown = 0, shown_page = -2;
    static float k = 0.f;            // 0: at the backdrop's depth .. 1: at the card depth
    static uint64_t prev_ms = 0;
    const uint64_t now = SDL_GetTicks();
    const float dt = prev_ms && now > prev_ms ? static_cast<float>(std::min<uint64_t>(now - prev_ms, 100)) : 0.f;
    prev_ms = now;
    Card cur[MAX_CARDS];
    const int n = on ? read_cards(cur, std::min(max, MAX_CARDS)) : 0;
    const int page = game::menu_page();
    // A new page sets up its items at once, while the old page's picture stays a few frames more (then
    // shatters over the new one): its boxes are kept and eased back, and the new page's are taken when its
    // picture shows (the transition's first frame) or the old ones are down.
    if (page != shown_page && (new_page_shown || k <= 0.f || !nshown)) {
        shown_page = page;
        nshown = 0;
        k = 0.f;
    }
    const bool same = page == shown_page;
    if (same && n) {
        memcpy(shown, cur, sizeof(Card) * static_cast<size_t>(n));
        nshown = n;
    }
    static const float in_ms = 300.f, out_ms = 150.f;
    k = same && n ? std::min(1.f, k + dt / in_ms) : std::max(0.f, k - dt / out_ms);
    const float bg = stereo_menu_bg(), card = stereo_menu_card();
    *depth = bg + (card - bg) * k;
    const int m = std::min(nshown, max);
    memcpy(out, shown, sizeof(Card) * static_cast<size_t>(m));
    return m;
}
}  // namespace n3ds_gfx
