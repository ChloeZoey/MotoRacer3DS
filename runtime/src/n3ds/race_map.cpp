// Track map on the bottom screen during races (docs/notes/30-3ds-port.md, "Track map").
//
// Data (guest memory, the same addresses as game/dev_warp.cpp and dev_trace.cpp):
//   track object 0x52c108: [+0] the sector array, [+4] = [0x52c10c] the sector count; sectors are
//     252-byte records, +0 the centre point (x, y, z floats) — the loop the riders and the AI follow;
//   bikes: records 0x581218 + 0x3209 * i for i = 1 .. [0x509bac] - 1 (the draw loop 0x458b80), active
//     when [+0x68] != 0, position +0x30 (x, y, z); the player's index [0x508834].
// The outline is built once per track on the game thread (sector centres projected to the map box,
// simplified to within 0.3 pixel, a ribbon with soft edges) into its own linear buffer, flushed once. Each
// frame only the riders' dots (a few hundred vertices) go into the frame's recording arena, which the
// hand-over flushes with the rest of the frame. One draw for the outline, one for the dots.
#include "race_map.h"

#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "gfx3ds.h"
#include "runtime.h"

using namespace rt;
namespace g = n3ds_gfx;
using dx::gpu::TLVertex;

namespace {

constexpr uint32_t TRACK = 0x52c108, SECTOR = 252;
constexpr uint32_t BIKES = 0x581218, BIKE_SIZE = 0x3209, BIKE_COUNT = 0x509bac, PLAYER = 0x508834;
constexpr uint32_t BIKE_ACTIVE = 0x68, BIKE_POS = 0x30;

// The map's box on the bottom screen (320x240): the largest rectangle the HUD groups leave free (their
// boxes as placed this race, n3ds_map::snapshot's `hud`), whichever shows the track largest. The groups
// sit in the corners and grow during a race (the lap times under the lap counter, the best-lap list): the
// map is fitted again when a group's box reaches into it, or when a fit 15% larger becomes free.
struct Box { float x0, y0, x1, y1; };
constexpr float SCREEN_M = 6.f;   // margin to the screen's edges
constexpr float HUD_GAP = 4.f;    // space kept between the map's box and a HUD group's box
constexpr float PAD = 6.f;        // inside the box: the line's half width and the dots
constexpr Box FALLBACK = {8.f, 30.f, 168.f, 232.f};   // no HUD known yet: the middle left
// Colours (ARGB), picked to sit on the blue-grey gradient (0x203048 -> 0x080c14)
constexpr uint32_t C_LINE = 0xFF7088ACu;     // the track: muted steel blue
constexpr uint32_t C_START = 0xFFF2F6FCu;    // the start / finish tick
constexpr uint32_t C_RIDER = 0xFFF4F8FFu;    // opponents: near white
constexpr uint32_t C_RING = 0xE6080c14u;     // the player's dark ring
constexpr uint32_t C_PLAYER = 0xFFFFB238u;   // the player: warm amber

constexpr int SEG = 6;                       // dot: centre, SEG inner and SEG outer (fringe) vertices
constexpr int DOT_V = 1 + 2 * SEG, DOT_I = 3 * SEG + 6 * SEG;
constexpr int MAX_DOTS = 40;

bool enabled() {
    static const bool on = [] {
        const char *e = getenv("MOTORACER_3DS_MAP");
        return !e || atoi(e) != 0;
    }();
    return on;
}

float rdf(uint32_t a) { return RDF32(a); }

struct Track {
    uint32_t sectors = 0, count = 0;
    float key_x = 0, key_z = 0;                // sector 0's centre (a reload of the same track moves nothing)
    bool ok = false;                           // an outline was built
    // world (x, z) -> screen: sx = ox + ax * x + bx * z, sy = oy + ay * x + by * z
    float ox = 0, oy = 0, ax = 0, bx = 0, ay = 0, by = 0;
    float minx = 0, maxx = 0, minz = 0, maxz = 0;   // the track's extent (riders far outside are not drawn)
    TLVertex *vb = nullptr;                    // outline: vertices then indices, one linear block
    uint16_t *ib = nullptr;
    uint32_t n_idx = 0;
    Box box{};                                 // the box it was fitted into, and its scale
    float scale = 0;
} track;
std::vector<Box> hud_boxes;                     // the HUD groups' boxes (latest)
bool hud_changed_since_fit = false;

struct Retired { void *mem; uint32_t ticket; };
std::vector<Retired> retired;
uint16_t *dot_idx = nullptr;                   // static: the index pattern of MAX_DOTS dots

void free_retired() {
    const uint32_t done = g::done();
    for (size_t i = 0; i < retired.size();) {
        if (static_cast<int32_t>(done - retired[i].ticket) >= 0) {
            linearFree(retired[i].mem);
            retired[i] = retired.back();
            retired.pop_back();
        } else {
            i++;
        }
    }
}

void make_dot_indices() {
    if (dot_idx) return;
    dot_idx = static_cast<uint16_t *>(linearAlloc(MAX_DOTS * DOT_I * sizeof(uint16_t)));
    if (!dot_idx) return;
    uint16_t *p = dot_idx;
    for (int d = 0; d < MAX_DOTS; d++) {
        const int b = d * DOT_V;
        for (int j = 0; j < SEG; j++) {
            const int j1 = (j + 1) % SEG;
            const int i0 = b + 1 + j, i1 = b + 1 + j1, o0 = b + 1 + SEG + j, o1 = b + 1 + SEG + j1;
            *p++ = static_cast<uint16_t>(b); *p++ = static_cast<uint16_t>(i0); *p++ = static_cast<uint16_t>(i1);
            *p++ = static_cast<uint16_t>(i0); *p++ = static_cast<uint16_t>(o0); *p++ = static_cast<uint16_t>(i1);
            *p++ = static_cast<uint16_t>(i1); *p++ = static_cast<uint16_t>(o0); *p++ = static_cast<uint16_t>(o1);
        }
    }
    GSPGPU_FlushDataCache(dot_idx, MAX_DOTS * DOT_I * sizeof(uint16_t));
}

TLVertex vtx(float x, float y, uint32_t argb) { return TLVertex{x, y, 0.f, 1.f, argb, 0, 0.f, 0.f}; }
uint32_t clear_alpha(uint32_t argb) { return argb & 0x00FFFFFFu; }

struct P2 { float x, y; };

// A ribbon along pts (closed: back to the first point): half width w, a soft fringe f on each side
// (alpha to 0: the PICA has no line smoothing), 4 vertices a point, 3 quads a segment.
void ribbon(const std::vector<P2> &pts, bool closed, float w, float f, uint32_t argb, std::vector<TLVertex> &v,
            std::vector<uint16_t> &idx) {
    const size_t n = pts.size();
    if (n < 2) return;
    const uint32_t base = static_cast<uint32_t>(v.size());
    auto dir = [&](size_t a, size_t b) {
        float dx = pts[b].x - pts[a].x, dy = pts[b].y - pts[a].y;
        const float l = std::sqrt(dx * dx + dy * dy);
        return l > 1e-6f ? P2{dx / l, dy / l} : P2{1.f, 0.f};
    };
    for (size_t k = 0; k < n; k++) {
        const bool first = k == 0, last = k == n - 1;
        P2 dp, dn;
        if (closed) dp = dir((k + n - 1) % n, k), dn = dir(k, (k + 1) % n);
        else dp = first ? dir(0, 1) : dir(k - 1, k), dn = last ? dir(n - 2, n - 1) : dir(k, k + 1);
        P2 t{dp.x + dn.x, dp.y + dn.y};
        const float tl = std::sqrt(t.x * t.x + t.y * t.y);
        t = tl > 1e-4f ? P2{t.x / tl, t.y / tl} : dn;
        const P2 nrm{-t.y, t.x};
        // miter: keep the band's width across the corner, capped on hairpins
        const float c = std::max(0.5f, nrm.x * -dn.y + nrm.y * dn.x);
        const float m = 1.f / c;
        const float a = (w + f) * m, b = w * m;
        const P2 p = pts[k];
        v.push_back(vtx(p.x - nrm.x * a, p.y - nrm.y * a, clear_alpha(argb)));
        v.push_back(vtx(p.x - nrm.x * b, p.y - nrm.y * b, argb));
        v.push_back(vtx(p.x + nrm.x * b, p.y + nrm.y * b, argb));
        v.push_back(vtx(p.x + nrm.x * a, p.y + nrm.y * a, clear_alpha(argb)));
    }
    const size_t segs = closed ? n : n - 1;
    for (size_t k = 0; k < segs; k++) {
        const uint32_t a = base + 4 * static_cast<uint32_t>(k), b = base + 4 * static_cast<uint32_t>((k + 1) % n);
        for (uint32_t j = 0; j < 3; j++) {
            const uint16_t q[6] = {static_cast<uint16_t>(a + j), static_cast<uint16_t>(a + j + 1), static_cast<uint16_t>(b + j),
                                   static_cast<uint16_t>(b + j), static_cast<uint16_t>(a + j + 1), static_cast<uint16_t>(b + j + 1)};
            idx.insert(idx.end(), q, q + 6);
        }
    }
}

bool hits(const Box &a, const Box &b) {
    return a.x0 < b.x1 + HUD_GAP && b.x0 < a.x1 + HUD_GAP && a.y0 < b.y1 + HUD_GAP && b.y0 < a.y1 + HUD_GAP;
}

// The HUD boxes the map keeps clear of: the groups' boxes as placed, the groups in the top row extended
// GROW pixels down (the lap times under the lap counter and the best-lap list add a line a lap: fewer
// refits as they grow), and the top-left lap / time group reserved before it first shows (it comes ~5 s
// into the race, after the countdown).
constexpr float GROW = 16.f;
constexpr Box LAP_GROUP = {4.f, 4.f, 102.f, 23.f};   // group 0 (lap / lap time) as placed at 1:1
std::vector<Box> keep_clear(const std::vector<Box> &hud) {
    std::vector<Box> out;
    bool top_left = false;
    for (Box b : hud) {
        if (b.y0 < 0.25f * static_cast<float>(g::BOT_H)) b.y1 += GROW;
        top_left |= b.x0 < 0.25f * static_cast<float>(g::BOT_W) && b.y0 < 0.25f * static_cast<float>(g::BOT_H);
        out.push_back(b);
    }
    if (!top_left) out.push_back({LAP_GROUP.x0, LAP_GROUP.y0, LAP_GROUP.x1, LAP_GROUP.y1 + GROW});
    return out;
}

// The free rectangles: every box whose edges are the screen's (less the margin) or a HUD box's (plus the
// gap) and that overlaps no HUD box; the maximal ones are among them.
std::vector<Box> free_boxes(const std::vector<Box> &hud_placed) {
    if (hud_placed.empty()) return {FALLBACK};
    const std::vector<Box> hud = keep_clear(hud_placed);
    const float W = static_cast<float>(g::BOT_W), H = static_cast<float>(g::BOT_H);
    std::vector<float> xs0{SCREEN_M}, xs1{W - SCREEN_M}, ys0{SCREEN_M}, ys1{H - SCREEN_M};
    for (const Box &b : hud) {
        xs0.push_back(b.x1 + HUD_GAP), xs1.push_back(b.x0 - HUD_GAP);
        ys0.push_back(b.y1 + HUD_GAP), ys1.push_back(b.y0 - HUD_GAP);
    }
    std::vector<Box> out;
    for (float x0 : xs0)
        for (float x1 : xs1)
            for (float y0 : ys0)
                for (float y1 : ys1) {
                    if (x0 < SCREEN_M || x1 > W - SCREEN_M || y0 < SCREEN_M || y1 > H - SCREEN_M) continue;
                    if (x1 - x0 < 24.f + 2 * PAD || y1 - y0 < 24.f + 2 * PAD) continue;
                    const Box c{x0, y0, x1, y1};
                    bool ok = true;
                    for (const Box &b : hud) ok = ok && !(c.x0 < b.x1 + HUD_GAP - 0.01f && b.x0 - HUD_GAP + 0.01f < c.x1 &&
                                                          c.y0 < b.y1 + HUD_GAP - 0.01f && b.y0 - HUD_GAP + 0.01f < c.y1);
                    if (ok) out.push_back(c);
                }
    return out;
}

// Builds the outline of the track in guest memory (game thread). False: no usable track data.
bool build(uint32_t sectors, uint32_t count, const std::vector<Box> &candidates) {
    std::vector<P2> world(count);   // (x, z)
    float minx = 1e30f, maxx = -1e30f, minz = 1e30f, maxz = -1e30f;
    for (uint32_t i = 0; i < count; i++) {
        const float x = rdf(sectors + i * SECTOR), z = rdf(sectors + i * SECTOR + 8);
        if (!std::isfinite(x) || !std::isfinite(z) || std::fabs(x) > 1e7f || std::fabs(z) > 1e7f) return false;
        world[i] = {x, z};
        minx = std::min(minx, x); maxx = std::max(maxx, x);
        minz = std::min(minz, z); maxz = std::max(maxz, z);
    }
    if (maxx - minx < 1.f && maxz - minz < 1.f) return false;
    // The box and the turn of the map that show it largest (15-degree steps; unturned unless a turn
    // gains 10%). World x to the right and z up is the view from above (Direct3D's left-handed axes, y up).
    float ext[12][4];
    for (int step = 0; step < 12; step++) {
        const float ang = static_cast<float>(step) * static_cast<float>(M_PI) / 12.f;
        const float c = std::cos(ang), s = std::sin(ang);
        float a0 = 1e30f, a1 = -1e30f, b0 = 1e30f, b1 = -1e30f;
        for (const P2 &p : world) {
            const float u = p.x * c - p.y * s, v = p.x * s + p.y * c;
            a0 = std::min(a0, u); a1 = std::max(a1, u); b0 = std::min(b0, v); b1 = std::max(b1, v);
        }
        ext[step][0] = a0, ext[step][1] = a1, ext[step][2] = b0, ext[step][3] = b1;
    }
    float best_s = 0, best_a = 0;
    Box B{};
    float u0 = 0, u1 = 0, v0 = 0, v1 = 0;
    for (const Box &cand : candidates) {
        const float bw = cand.x1 - cand.x0 - 2 * PAD, bh = cand.y1 - cand.y0 - 2 * PAD;
        if (bw < 24.f || bh < 24.f) continue;
        float box_s = 0;
        for (int step = 0; step < 12; step++) {
            const float *e = ext[step];
            const float sc = std::min(bw / std::max(e[1] - e[0], 1.f), bh / std::max(e[3] - e[2], 1.f));
            if (step != 0 && sc <= box_s * 1.1f) continue;
            box_s = sc;
            if (sc > best_s * 1.001f)
                best_s = sc, best_a = static_cast<float>(step) * static_cast<float>(M_PI) / 12.f, B = cand, u0 = e[0], u1 = e[1],
                v0 = e[2], v1 = e[3];
        }
    }
    if (best_s <= 0) return false;
    const float c = std::cos(best_a), s = std::sin(best_a), sc = best_s;
    const float cx = (B.x0 + B.x1) * 0.5f, cy = (B.y0 + B.y1) * 0.5f;
    const float mu = (u0 + u1) * 0.5f, mv = (v0 + v1) * 0.5f;
    // sx = cx + sc * (u - mu), sy = cy - sc * (v - mv)
    Track t;
    t.sectors = sectors, t.count = count;
    t.key_x = world[0].x, t.key_z = world[0].y;
    t.ax = sc * c, t.bx = -sc * s, t.ox = cx - sc * mu;
    t.ay = -sc * s, t.by = -sc * c, t.oy = cy + sc * mv;
    t.box = B, t.scale = sc;
    const float mx = 0.05f * (maxx - minx) + 2000.f, mz = 0.05f * (maxz - minz) + 2000.f;
    t.minx = minx - mx, t.maxx = maxx + mx, t.minz = minz - mz, t.maxz = maxz + mz;
    auto proj = [&](P2 p) { return P2{t.ox + t.ax * p.x + t.bx * p.y, t.oy + t.ay * p.x + t.by * p.y}; };
    // The centre line on the screen; a loop unless its ends are far apart (every Moto Racer track is a
    // circuit; kept general).
    std::vector<P2> all(count);
    for (uint32_t i = 0; i < count; i++) all[i] = proj(world[i]);
    std::vector<float> steps;
    for (uint32_t i = 1; i < count; i++) steps.push_back(std::hypot(all[i].x - all[i - 1].x, all[i].y - all[i - 1].y));
    std::nth_element(steps.begin(), steps.begin() + steps.size() / 2, steps.end());
    const float med = steps[steps.size() / 2];
    const bool closed = std::hypot(all.back().x - all[0].x, all.back().y - all[0].y) <= std::max(6.f * med, 12.f);
    // Simplified (GPU vertex work: a few hundred triangles, not one quad per sector): from each kept
    // point, the farthest one whose chord stays within 0.3 pixel of every centre in between (at most 40
    // pixels long, so the miters stay local).
    std::vector<P2> pts;
    if (closed) all.push_back(all[0]);
    for (size_t a = 0; a + 1 < all.size();) {
        pts.push_back(all[a]);
        size_t best = a + 1;
        for (size_t j = a + 2; j < all.size(); j++) {
            const float cx2 = all[j].x - all[a].x, cy2 = all[j].y - all[a].y, l = std::hypot(cx2, cy2);
            if (l > 40.f) break;
            bool ok = true;
            for (size_t k = a + 1; k < j && ok; k++) {
                const float d = l > 1e-4f ? std::fabs((all[k].x - all[a].x) * cy2 - (all[k].y - all[a].y) * cx2) / l
                                          : std::hypot(all[k].x - all[a].x, all[k].y - all[a].y);
                ok = d <= 0.3f;
            }
            if (!ok) break;
            best = j;
        }
        a = best;
    }
    if (!closed) pts.push_back(all.back());
    if (pts.size() < 4) return false;
    std::vector<TLVertex> v;
    std::vector<uint16_t> idx;
    ribbon(pts, closed, 0.9f, 0.7f, C_LINE, v, idx);
    {   // start / finish: a short tick across the line at sector 0
        const P2 a = proj(world[0]), b = proj(world[1 % count]);
        float dx = b.x - a.x, dy = b.y - a.y;
        const float l = std::sqrt(dx * dx + dy * dy);
        if (l > 1e-4f) {
            dx /= l, dy /= l;
            const std::vector<P2> tick = {{a.x - dy * 4.5f, a.y + dx * 4.5f}, {a.x + dy * 4.5f, a.y - dx * 4.5f}};
            ribbon(tick, false, 0.7f, 0.6f, C_START, v, idx);
        }
    }
    if (v.size() > 65535) return false;
    const size_t vbytes = v.size() * sizeof(TLVertex), ibytes = idx.size() * sizeof(uint16_t);
    auto *mem = static_cast<uint8_t *>(linearAlloc(vbytes + ibytes));
    if (!mem) return false;
    memcpy(mem, v.data(), vbytes);
    memcpy(mem + vbytes, idx.data(), ibytes);
    GSPGPU_FlushDataCache(mem, vbytes + ibytes);   // written once: flushed once
    t.vb = reinterpret_cast<TLVertex *>(mem);
    t.ib = reinterpret_cast<uint16_t *>(mem + vbytes);
    t.n_idx = static_cast<uint32_t>(idx.size());
    t.ok = true;
    // the previous outline: freed once the GPU is done with every frame issued so far
    if (track.vb) retired.push_back({track.vb, g::issued()});
    track = t;
    log("3ds map: track of %u sectors at %08x: %zu points (%s), %zu vertices, %u indices; extent x %.0f..%.0f z %.0f..%.0f, "
        "box %.0f,%.0f..%.0f,%.0f (%zu HUD boxes), turned %.0f deg, %.5f px per unit\n",
        count, sectors, pts.size(), closed ? "loop" : "open", v.size(), t.n_idx, minx, maxx, minz, maxz,
        B.x0, B.y0, B.x1, B.y1, hud_boxes.size(), best_a * 180.f / static_cast<float>(M_PI), sc);
    return true;
}

struct Circle {   // the dots' unit circle
    float c[SEG], s[SEG];
    Circle() {
        for (int j = 0; j < SEG; j++) {
            const float a = static_cast<float>(j) * 2.f * static_cast<float>(M_PI) / SEG;
            c[j] = std::cos(a), s[j] = std::sin(a);
        }
    }
};
const Circle circle;

void dot(TLVertex *v, float x, float y, float r, float f, uint32_t argb) {
    const uint32_t clear = clear_alpha(argb);
    const float r2 = r + f;
    v[0] = vtx(x, y, argb);
    for (int j = 0; j < SEG; j++) {
        v[1 + j] = vtx(x + circle.c[j] * r, y + circle.s[j] * r, argb);
        v[1 + SEG + j] = vtx(x + circle.c[j] * r2, y + circle.s[j] * r2, clear);
    }
}

// Cost (MOTORACER_GPU_STATS / MOTORACER_PROF): the game thread's snapshot and the replaying thread's
// draw (citro3d command building), logged every 600 race frames.
uint64_t snap_ticks = 0, snap_n = 0;
volatile uint64_t draw_ticks = 0;   // written by the replaying thread only
volatile uint32_t draw_tris = 0;

bool in_guest(uint32_t a, uint32_t bytes) {
    return a >= GUEST_LO && static_cast<uint64_t>(a) + bytes <= GUEST_HI;
}

}  // namespace

namespace n3ds_map {

void snapshot_inner(Snap &s, const Rect *hud, int nhud);

void snapshot(Snap &s, const Rect *hud, int nhud) {
    s = Snap{};
    if (!enabled()) return;
    const uint64_t t0 = svcGetSystemTick();
    snapshot_inner(s, hud, nhud);
    snap_ticks += svcGetSystemTick() - t0;
    static const bool stats = getenv("MOTORACER_GPU_STATS") || getenv("MOTORACER_PROF");
    if (stats && ++snap_n % 600 == 0) {
        const double us = 1e6 / SYSCLOCK_ARM11;
        log("3ds map: per frame snapshot %.1f us (game thread), draw %.1f us (replay), %u triangles\n", snap_ticks * us / 600,
            draw_ticks * us / 600, draw_tris);
        snap_ticks = 0;
        draw_ticks = 0;
    }
}

void snapshot_inner(Snap &s, const Rect *hud, int nhud) {
    free_retired();
    const uint32_t sectors = RD32(TRACK), count = RD32(TRACK + 4);
    if (count < 8 || count > 20000 || !in_guest(sectors, count * SECTOR)) return;
    const float kx = rdf(sectors), kz = rdf(sectors + 8);
    // The HUD's boxes (bottom screen). At a race start the groups appear over the first second (the
    // gauges, then lap / time, TIME / POS growing as its lines come); the map is fitted once they have
    // stayed the same for SETTLE race frames, and fitted again (same wait) when a group grows into it —
    // hidden meanwhile — or when a fit 15% larger has become free.
    constexpr int SETTLE = 45;
    static int stable = 0;
    std::vector<Box> now;
    for (int i = 0; i < nhud; i++) now.push_back({hud[i].x0, hud[i].y0, hud[i].x1, hud[i].y1});
    const bool hud_changed = now.size() != hud_boxes.size() ||
                             (!now.empty() && memcmp(now.data(), hud_boxes.data(), now.size() * sizeof(Box)) != 0);
    if (hud_changed) hud_boxes = now, stable = 0;
    else if (stable < SETTLE) stable++;
    const bool settled = stable >= SETTLE;
    const bool same_track = track.ok && track.sectors == sectors && track.count == count && track.key_x == kx && track.key_z == kz;
    bool overlap = false;
    if (same_track)
        for (const Box &b : hud_boxes) overlap |= hits(track.box, b);
    if (!settled && (!same_track || overlap)) return;   // waiting for the HUD to settle: no map yet
    bool refit = !same_track || overlap;
    std::vector<Box> cands;
    if (!refit && stable == SETTLE && hud_changed_since_fit) {
        // a larger fit: only the scale matters, so try the free boxes with the current track's extent
        cands = free_boxes(hud_boxes);
        float best = 0;
        const float ew = (track.box.x1 - track.box.x0 - 2 * PAD) / track.scale, eh = (track.box.y1 - track.box.y0 - 2 * PAD) / track.scale;
        for (const Box &c : cands) best = std::max(best, std::min((c.x1 - c.x0 - 2 * PAD) / ew, (c.y1 - c.y0 - 2 * PAD) / eh));
        refit = best > track.scale * 1.15f;
        hud_changed_since_fit = false;
    }
    if (hud_changed) hud_changed_since_fit = true;
    if (refit) {
        static uint32_t failed_sectors = 0, failed_count = 0;
        static float failed_x = 0, failed_z = 0;
        static std::vector<Box> failed_hud;
        if (failed_sectors == sectors && failed_count == count && failed_x == kx && failed_z == kz && failed_hud.size() == hud_boxes.size() &&
            (hud_boxes.empty() || !memcmp(failed_hud.data(), hud_boxes.data(), hud_boxes.size() * sizeof(Box))))
            return;   // tried: unusable (or no room)
        if (cands.empty()) cands = free_boxes(hud_boxes);
        if (!build(sectors, count, cands)) {
            failed_sectors = sectors, failed_count = count, failed_x = kx, failed_z = kz, failed_hud = hud_boxes;
            track.ok = false;
            return;
        }
        failed_sectors = failed_count = 0;
        hud_changed_since_fit = false;
    }
    s.outline = track.vb;
    s.outline_idx = track.ib;
    s.outline_n = track.n_idx;
    // riders: opponents first, the player last (on top)
    make_dot_indices();
    const int32_t bikes = static_cast<int32_t>(RD32(BIKE_COUNT));
    const uint32_t player = RD32(PLAYER);
    if (!dot_idx || bikes < 2 || bikes > MAX_DOTS - 1) return;
    const uint32_t nd = static_cast<uint32_t>(bikes - 1) + 1;   // + the player's ring
    TLVertex *v = g::alloc_vertices(nd * DOT_V);
    if (!v) return;
    uint32_t used = 0;
    float px = 0, py = 0;
    bool have_player = false;
    for (uint32_t i = 1; i < static_cast<uint32_t>(bikes); i++) {
        const uint32_t b = BIKES + BIKE_SIZE * i;
        if (!RD32(b + BIKE_ACTIVE)) continue;
        const float x = rdf(b + BIKE_POS), z = rdf(b + BIKE_POS + 8);
        if (!(x >= track.minx && x <= track.maxx && z >= track.minz && z <= track.maxz)) continue;
        const float sx = track.ox + track.ax * x + track.bx * z, sy = track.oy + track.ay * x + track.by * z;
        if (i == player) { px = sx, py = sy, have_player = true; continue; }
        dot(v + used * DOT_V, sx, sy, 1.9f, 0.9f, C_RIDER);
        used++;
    }
    if (have_player) {
        dot(v + used * DOT_V, px, py, 4.2f, 1.0f, C_RING);
        dot(v + (used + 1) * DOT_V, px, py, 2.8f, 0.8f, C_PLAYER);
        used += 2;
    }
    s.dots = v;
    s.dots_n = used * DOT_I;
}

void draw(const Snap &s) {
    if (!s.outline_n && !s.dots_n) return;
    const uint64_t t0 = svcGetSystemTick();
    g::set_screen_map(g::BOTTOM, 1.f, 0.f, 0.f, false);
    g::set_eye(0, 0, 0, 0);
    g::set_eye_const(0);
    g::set_perspective(false);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ZERO, GPU_ONE);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    for (int i = 1; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));
    auto bind = [](const TLVertex *v) {
        C3D_BufInfo *bi = C3D_GetBufInfo();
        BufInfo_Init(bi);
        BufInfo_Add(bi, v, sizeof(TLVertex), 4, 0x2C10);   // as the backend's: (sx sy sz rhw), colour, skip, (tu tv)
    };
    if (s.outline_n) {
        bind(s.outline);
        C3D_DrawElements(GPU_TRIANGLES, static_cast<int>(s.outline_n), C3D_UNSIGNED_SHORT, s.outline_idx);
    }
    if (s.dots_n) {
        bind(s.dots);
        C3D_DrawElements(GPU_TRIANGLES, static_cast<int>(s.dots_n), C3D_UNSIGNED_SHORT, dot_idx);
    }
    g::state_dirty();
    draw_tris = (s.outline_n + s.dots_n) / 3;
    draw_ticks = draw_ticks + (svcGetSystemTick() - t0);
}

}  // namespace n3ds_map
