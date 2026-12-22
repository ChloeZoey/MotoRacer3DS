// Fixed 30 Hz race logic (desktop; MOTORACER_FIXED_STEP=0 turns it off; docs/notes/16-frame-rate.md).
//
// The game's race frame (0x47d660) runs its logic once per drawn frame with a variable timestep, and
// several of its rules act per frame (takeoffs, grip, lean, walls...): the game behaves differently at
// every frame rate. The owner's reference is the game's own 30 fps (its limiter's default; the PSP's
// pace). Here the logic runs at exactly 30 steps a second with the frame times of a 30 fps race
// (33 / 33 / 34 ms), whatever the display's rate, and the frames in between only draw:
//   - jump hook 0x47d781 (the race is on: past the clock 0x4120e0, the in-race windows 0x4126a0 and the
//     replay checks 0x4121e0, which still run every frame): no step due -> straight to the draw call at
//     0x47da4e (the replay record / playback [vtable + 0x10] = 0x4116f0, the logic, the race-end gate
//     0x412a50 and the commentator 0x407420 are skipped); a step due -> the frame times become the 30 fps
//     tick and the frame runs as the game wrote it;
//   - hooks 0x47da4e / 0x47da5d around the draw ([vtable + 0x20](frame time, -2)): the draw gets the
//     real time since the last draw (in hundredths of a second, as the bike loop 0x47df40 leaves the
//     frame time for the rest of the frame), so what it animates by time (the race-end place number,
//     0x47b7a0) runs at real speed.
// Replays: 0x4116f0 records one entry per call (the frame time 0x4e980c, the player's inputs, the stick),
// and plays one back per call in a replay (the frame time, inputs), which the logic then re-simulates.
// It runs only in logic steps, after the gate has set the tick: a race records exactly its steps and
// their 33 / 34 ms, and a replay steps at those recorded times. (Until 2026-12-19 the gate came after it:
// a race recorded an entry per drawn frame with the clock's 16-17 ms, and a replay threw away the
// entries of its draw-only frames and simulated the rest at 60 Hz: the player rode into walls.)
// The runtime state the simulation reads starts over with the race and with the replay
// (game_hook_sim_start): this file's smoothed frame time, the AI level of detail, the AI speed carry.
// Interpolation (step 2; MOTORACER_INTERP=0 turns it off): the draw only reads the game's state, so each
// draw shows it blended between the last two logic steps (one step, 33 ms, behind): listed fields of
// the bikes and the cameras (positions, orientations, lean, rider angles, the view) are copied at every
// logic frame's draw; before a draw each one that changed gets prev + (curr - prev) * alpha (angles the
// short way round), alpha = the time since the step / 33.3 ms; after the draw the current values go
// back. A bike that jumped (respawn, warp) and a camera cut are not blended. A bike the AI level of
// detail updates only every few steps is blended between its own last two updates instead (it would
// stand still and jump where a replay's or the demo's trackside camera sees it).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "runtime.h"

using namespace rt;

uint32_t rand_seed_addr();   // native_race_c.cpp: rand()'s seed, [_getptd() + 0x14]
namespace game { void pitch_redraw(); }   // pitch_smooth.cpp: the smoothed view again for a draw-only frame

namespace {

#ifndef __PSP__
constexpr uint32_t FRAME_MS = 0x4e980c, FRAME_F = 0x4e9808, SMOOTHED = 0x4dc150, REPLAY = 0x4e9834;
// the replay: entries of 8 bytes (dt << 24 | inputs, stick X << 16 | Y), recorded count, played count
constexpr uint32_t REPLAY_ENTRIES = 0x558aa8, REPLAY_COUNT = 0x4e9838, REPLAY_PLAYED = 0x4e983c, REPLAY_MAX = 0x4fb0;
constexpr double TICK_MS = 1000.0 / 30;

bool enabled() {
    static const bool on = [] {
        const char *e = getenv("MOTORACER_FIXED_STEP");
        const bool v = !(e && *e == '0');
        log("fixed step: race logic at %s\n", v ? "30 Hz, drawing every frame" : "the frame rate (off)");
        return v;
    }();
    return on;
}

double now_ms() { return static_cast<double>(SDL_GetPerformanceCounter()) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency()); }

struct State {
    double last_call = 0, last_step = 0, last_draw = 0;   // host times (ms)
    double acc = 0;                                       // real time not yet covered by logic steps
    bool drew = false;          // the last logic frame reached the draw (draw-only frames need one)
    uint64_t steps = 0;         // logic steps since the tick pattern started
    uint64_t emitted = 0;       // ms of frame time given to them (steps * 33.33, rounded)
    float smoothed = 0;         // the smoothed frame time 0x4dc150 as a 30 fps race has it
    bool smoothed_init = false;
    uint32_t saved_f = 0;       // the game's float frame time around the draw
    bool swapped = false;
    uint64_t draw_only = 0, logic = 0;
    bool this_draw_only = false;   // the current frame skipped the logic
} st;

// With MOTORACER_PROF: the cost of a logic step and of the draws (logic frames' and draw-only
// frames'), averages and worst per 5 s. At 60 fps a logic frame does both within one display frame,
// so its sum is what has to fit 16.7 ms.
struct StepTiming {
    bool on = false;
    double gate = 0, draw0 = 0;
    double logic_sum = 0, logic_max = 0, dl_sum = 0, dl_max = 0, dd_sum = 0, dd_max = 0, both_max = 0;
    uint32_t logic_n = 0, dd_n = 0;
    double next_log = 0;
} stt;

// MOTORACER_DRAW_DIFF=1 (dev): what the draw call itself changes in the game's static data (.data),
// on draw-only frames; every 5 s the small runs of dwords changed in most of them, with their values
// (state the draw advances per call, which a draw-only frame advances too often).
constexpr uint32_t DATA_LO = 0x4db000, DATA_HI = 0x70c568;
struct DrawDiff {
    bool on = false;
    bool logic = false;   // MOTORACER_LOGIC_DIFF=1: what a logic step changes (gate -> its draw) instead
    std::vector<uint8_t> before;
    std::vector<uint32_t> count;   // per dword: draw-only frames that changed it
    uint32_t frames = 0;
    double next_dump = 0;
} dd;

// logic mode: the player's bike record, by offset (fields the step changes that are not blended)
std::vector<uint8_t> bike_before;
std::vector<uint32_t> bike_count;
uint32_t bike_steps = 0;
uint32_t player_record() { return 0x581218 + 0x3209 * RD32(0x508834); }

void diff_snapshot_bike();
void diff_snapshot() {
    diff_snapshot_bike();
    if (dd.before.empty()) dd.before.resize(DATA_HI - DATA_LO), dd.count.assign((DATA_HI - DATA_LO) / 4, 0);
    for (uint32_t a = DATA_LO; a + 4 <= DATA_HI; a += 4) memcpy(&dd.before[a - DATA_LO], &M[a], 4);
}

void diff_snapshot_bike() {
    if (!dd.logic) return;
    bike_before.resize(0x3209);
    memcpy(bike_before.data(), &M[player_record()], 0x3209);
}

void draw_diff_begin() {
    if (dd.on && !dd.logic && st.this_draw_only) diff_snapshot();
}

void diff_compare(double now);
void draw_diff_end(double now) {
    if (dd.on && !dd.logic && st.this_draw_only && !dd.before.empty()) diff_compare(now);
}

bool blended_camera_dword(uint32_t a);
void diff_compare(double now) {
    if (dd.logic && bike_before.size() == 0x3209) {
        if (bike_count.empty()) bike_count.assign(0x3209 / 4, 0);
        const uint32_t b = player_record();
        for (uint32_t o = 0; o + 4 <= 0x3209; o += 4)
            if (memcmp(&bike_before[o], &M[b + o], 4)) bike_count[o / 4]++;
        bike_steps++;
    }
    dd.frames++;
    for (uint32_t i = 0; i < dd.count.size(); i++)
        if (memcmp(&dd.before[i * 4], &M[DATA_LO + i * 4], 4)) dd.count[i]++;
    if (now < dd.next_dump) return;
    dd.next_dump = now + 5000;
    if (dd.frames >= 20) {
        log("draw diff: %u %s\n", dd.frames, dd.logic ? "logic steps" : "draw-only frames");
        int lines = 0;
        for (uint32_t i = 0; i < dd.count.size() && lines < 120;) {
            const uint32_t ai = DATA_LO + i * 4;   // logic mode: the bikes are blended already, and the
            // cameras' blended fields (their other fields are reported: a camera that keeps its view elsewhere)
            const bool known = dd.logic && ((ai >= 0x581218 && ai < 0x581218 + 41 * 0x3209) || blended_camera_dword(ai));
            if (known || dd.count[i] * 2 < dd.frames) { i++; continue; }
            uint32_t j = i;
            while (j < dd.count.size() && dd.count[j] * 2 >= dd.frames) j++;
            if (j - i > 6) {   // long runs: their float share, to tell vertex / particle arrays from tables
                uint32_t fl = 0;
                for (uint32_t k = i; k < j; k++) {
                    const uint32_t v = RD32(DATA_LO + k * 4), e = (v >> 23) & 0xff;
                    fl += (v & 0x7fffffff) == 0 || (e >= 100 && e <= 170);
                }
                log("draw diff:   %08x..%08x  %u dwords, %u float-like\n", DATA_LO + i * 4, DATA_LO + j * 4, j - i, fl);
                lines++;
                i = j;
                continue;
            }
            const uint32_t a = DATA_LO + i * 4, n = j - i;
            if (n <= 6) {
                for (uint32_t k = i; k < j; k++) {
                    const uint32_t ad = DATA_LO + k * 4, v = RD32(ad);
                    float f;
                    memcpy(&f, &v, 4);
                    log("draw diff:   %08x  %u/%u  = %08x (%g)\n", ad, dd.count[k], dd.frames, v, static_cast<double>(f));
                }
            } else {
                log("draw diff:   %08x..%08x  %u dwords\n", a, a + n * 4, n);
            }
            lines++;
            i = j;
        }
    }
    if (dd.logic && bike_steps >= 100) {
        const uint32_t b = player_record();
        for (uint32_t i = 0; i < bike_count.size(); i++) {
            if (bike_count[i] * 2 < bike_steps) continue;
            const uint32_t v = RD32(b + i * 4);
            float f;
            memcpy(&f, &v, 4);
            log("bike diff: +%04x %u/%u = %08x (%g)\n", i * 4, bike_count[i], bike_steps, v, static_cast<double>(f));
        }
        bike_steps = 0;
        std::fill(bike_count.begin(), bike_count.end(), 0);
    }
    dd.frames = 0;
    std::fill(dd.count.begin(), dd.count.end(), 0);
}

// The smoothed frame time 0x4dc150 of a race's logic steps (the game's own average, [0x4d0380]); the
// clock 0x4120e0 averages every drawn frame into it. Starts at one tick with each race and each replay,
// so a replay gets the race's values.
void step_smoothed(uint32_t ms) {
    if (!st.smoothed_init) st.smoothed = static_cast<float>(TICK_MS), st.smoothed_init = true;
    st.smoothed += (static_cast<float>(ms) - st.smoothed) * 0.125f;
    WRF32(SMOOTHED, st.smoothed);
}

void set_frame_ms(uint32_t ms) {
    WR32(FRAME_MS, ms);
    WRF32(FRAME_F, static_cast<float>(ms));
    step_smoothed(ms);
}
// ---------- interpolation between logic steps ----------
// Only listed fields are blended: the guest heap lives at 0x40000000, so a heap pointer also reads as a
// float of 2..8, and blending "anything float-like" turned a bike's model pointer into garbage (crash in
// node_matrices).
constexpr uint32_t BIKES = 0x581218, BIKE_SIZE = 0x3209, BIKE_COUNT = 0x509bac;
constexpr uint32_t CAMERAS = 0x5161c0, CAMERA_SIZE = 0x238, CAMERA_COUNT = 16, CAMERA_POS = 0x98;
enum Kind : uint8_t { FLOAT, ANGLE, INT_ANGLE };   // ANGLE: float, wraps at 2 pi; INT_ANGLE: sine-table units
struct Field { uint16_t off, count; Kind kind; };
const Field kBikeFields[] = {
    {0x30, 3, FLOAT}, {0x3c, 3, FLOAT},          // position (two copies)
    {0xbc, 9, FLOAT},                            // orientation rows (right, up, forward)
    {0x18c, 3, FLOAT}, {0x198, 3, FLOAT},        // heading, forward vector
    {0x1b4, 3, FLOAT}, {0x338, 3, FLOAT},        // front / back points
    {0x2e1d, 2, FLOAT},                          // lean, previous lean
    {0x2e3d, 3, ANGLE}, {0x2e49, 3, ANGLE},        // rider / body angles
    {0x2e55, 12, FLOAT},                         // frame from the back to the front point
    {0x2e8d, 2, FLOAT},                          // roll lag, bob
    {0x2ea1, 1, ANGLE},                           // lean angle
    {0x2ea9, 18, FLOAT},                         // contact points
    {0x307d, 1, FLOAT}, {0x30b5, 3, FLOAT}, {0x30dd, 1, FLOAT}, {0x30ed, 12, FLOAT},   // crash
    // the bike / rider model's node angles (0x464190 turns each node by the angles at its +0xc): the
    // rider's animation, set once per logic step (found with MOTORACER_LOGIC_DIFF on the player's record)
    {0x6b0, 2, ANGLE},
    {0x774, 3, ANGLE}, {0x7d8, 3, ANGLE}, {0x83c, 3, ANGLE}, {0x8a0, 3, ANGLE}, {0x904, 3, ANGLE}, {0x968, 3, ANGLE},
    {0x9cc, 3, ANGLE}, {0xa30, 3, ANGLE}, {0xa94, 3, ANGLE}, {0xaf8, 3, ANGLE}, {0xb5c, 3, ANGLE}, {0xbc0, 3, ANGLE},
};
// camera record (0x238 bytes; dumped at two steps of a race): +0x10..+0x1c four angles in sine-table
// units, +0x68 the view rows (3 x 3), +0x98 the position, +0xa4 the point looked at, +0xc0 a slowly
// changing float, +0xc8..+0x114 a point and the view's planes (normal + distance); the rest constant
const Field kCameraFields[] = {
    {0x10, 4, INT_ANGLE}, {0x68, 9, FLOAT}, {CAMERA_POS, 3, FLOAT}, {0xa4, 3, FLOAT}, {0xc0, 1, FLOAT},
    {0xc8, 20, FLOAT},
};

bool blended_camera_dword(uint32_t a) {
    if (a < CAMERAS || a >= CAMERAS + CAMERA_COUNT * CAMERA_SIZE) return false;
    const uint32_t o = (a - CAMERAS) % CAMERA_SIZE;
    for (const Field &f : kCameraFields)
        if (o >= f.off && o < f.off + 4u * f.count) return true;
    return false;
}

struct Interp {
    std::vector<uint32_t> addr;            // the blended dwords (fixed at the step that made the copies)
    std::vector<uint8_t> kind;
    std::vector<uint32_t> prev, curr;
    std::vector<uint32_t> group;           // per dword: its bike (0..) or 1000 + camera
    bool have_prev = false;
    uint32_t layout_bikes = ~0u;          // the bike count the layout was built for
    std::vector<uint32_t> written;         // indices blended for this draw (restored after it)
    double step_time = 0;
    // per group (bike 0.., camera 1000 + c), contiguous in addr: [first, end), and the logic steps at
    // which its position last changed and changed before that. A bike the AI level of detail updates
    // only every few steps (game_hooks.cpp) holds still in between: it is blended between its last two
    // updates over their spacing, not between the last two steps (it moved in 100-200 ms jumps
    // wherever a camera saw it: replays' and demos' trackside cameras).
    struct Group { uint32_t id, first, end, pos; uint64_t last = 0, before = 0; };
    std::vector<Group> groups;
    uint64_t step = 0;   // logic steps captured
} ip;
constexpr uint64_t HOLD_MAX = 8;   // steps: a longer hold is a bike that stood still, blended over one step

bool plausible_float(uint32_t u) {
    if ((u & 0x7fffffff) == 0) return true;
    const uint32_t e = (u >> 23) & 0xff;
    return e >= 100 && e <= 170;
}

void interp_layout(std::vector<uint32_t> &addr, std::vector<uint8_t> &kind, std::vector<uint32_t> &group) {
    uint32_t n = RD32(BIKE_COUNT);
    if (n > 40) n = 40;
    static const char *only = getenv("MOTORACER_INTERP");   // dev: "bikes" / "camera" only
    const bool bikes = !(only && !strcmp(only, "camera")), cams = !(only && !strcmp(only, "bikes"));
    for (uint32_t b = 1; bikes && b <= n; b++)
        for (const Field &f : kBikeFields)
            for (uint32_t i = 0; i < f.count; i++)
                addr.push_back(BIKES + b * BIKE_SIZE + f.off + i * 4), kind.push_back(f.kind), group.push_back(b);
    for (uint32_t c = 0; cams && c < CAMERA_COUNT; c++)
        for (const Field &f : kCameraFields)
            for (uint32_t i = 0; i < f.count; i++)
                addr.push_back(CAMERAS + c * CAMERA_SIZE + f.off + i * 4), kind.push_back(f.kind), group.push_back(1000 + c);
}

void interp_capture(double now) {   // at a logic frame's draw: the state this step produced
    // the layout depends on the bike count only: built again when that changes (a new race with
    // another field; the same count keeps the previous step, as comparing the lists did)
    const uint32_t n = std::min<uint32_t>(RD32(BIKE_COUNT), 40);
    if (n != ip.layout_bikes || ip.addr.empty()) {
        std::vector<uint32_t> addr, group;
        std::vector<uint8_t> kind;
        interp_layout(addr, kind, group);
        ip.have_prev = addr == ip.addr;   // a new race / another bike count: no previous step to blend from
        ip.addr = std::move(addr), ip.kind = std::move(kind), ip.group = std::move(group);
        ip.layout_bikes = n;
        ip.groups.clear();
        for (uint32_t k = 0; k < ip.addr.size(); k++) {
            if (ip.groups.empty() || ip.groups.back().id != ip.group[k])
                ip.groups.push_back({ip.group[k], k, k, k});
            ip.groups.back().end = k + 1;
            const uint32_t g = ip.group[k];
            const uint32_t pos = g < 1000 ? BIKES + g * BIKE_SIZE + 0x30 : CAMERAS + (g - 1000) * CAMERA_SIZE + CAMERA_POS;
            if (ip.addr[k] == pos) ip.groups.back().pos = k;
        }
    } else {
        ip.have_prev = true;
    }
    ip.step++;
    if (!ip.have_prev || ip.curr.size() != ip.addr.size()) {
        ip.curr.resize(ip.addr.size());
        for (size_t k = 0; k < ip.addr.size(); k++) ip.curr[k] = RD32(ip.addr[k]);
        ip.prev = ip.curr;
        for (Interp::Group &g : ip.groups) g.last = g.before = ip.step;
        ip.have_prev = false;
    } else {
        ip.prev.resize(ip.addr.size());
        for (Interp::Group &g : ip.groups) {
            // a group whose position did not change this step (a bike the AI LOD skipped, or one
            // standing still) keeps its last two states; cameras move on every step
            static const bool hold = [] { const char *e = getenv("MOTORACER_INTERP_HOLD"); return !(e && *e == '0'); }();   // dev A/B
            bool moved = g.id >= 1000 || !hold;
            for (uint32_t c = 0; !moved && c < 3; c++) moved = RD32(ip.addr[g.pos + c]) != ip.curr[g.pos + c];
            if (!moved) continue;
            for (uint32_t k = g.first; k < g.end; k++) ip.prev[k] = ip.curr[k], ip.curr[k] = RD32(ip.addr[k]);
            g.before = g.last, g.last = ip.step;
        }
    }
    ip.step_time = now;
}

void interp_apply(double alpha) {
    ip.written.clear();
    if (!ip.have_prev || ip.prev.size() != ip.curr.size()) return;
    alpha = std::max(0.0, alpha);
    auto f = [](uint32_t u) { float x; memcpy(&x, &u, 4); return static_cast<double>(x); };
    for (const Interp::Group &g : ip.groups) {
        // this group's alpha: over the spacing of its last two updates (one step for every bike the
        // AI LOD does not thin, and for the cameras: then the same as the step's alpha)
        const uint64_t spacing = g.last - g.before;
        if (spacing == 0) continue;   // no second state yet
        const uint64_t held = ip.step - g.last;
        double a_g = alpha;
        double limit = g.id < 1000 ? 1500 : 3000;   // a bike / camera that jumped (respawn, warp, cut) is shown as it is
        if (spacing > 1 && spacing <= HOLD_MAX) a_g = (alpha + static_cast<double>(held)) / static_cast<double>(spacing), limit *= static_cast<double>(spacing);
        else if (held > 0) continue;   // standing still since (or held longer than any AI LOD period): as it is
        if (a_g >= 1.0) continue;
        double d2 = 0;
        for (uint32_t c = 0; c < 3; c++) { const double d = f(ip.curr[g.pos + c]) - f(ip.prev[g.pos + c]); d2 += d * d; }
        if (!(d2 < limit * limit)) continue;
        for (uint32_t k = g.first; k < g.end; k++) {
            const uint32_t p = ip.prev[k], c = ip.curr[k], a = ip.addr[k];
            if (p == c || RD32(a) != c) continue;
            if (ip.kind[k] == INT_ANGLE) {
                const int32_t d = static_cast<int32_t>(c - p);
                if (d > 0x2000 || d < -0x2000) continue;   // a wrap or a cut: as it is
                WR32(a, p + static_cast<uint32_t>(static_cast<int32_t>(std::lround(d * a_g))));
                ip.written.push_back(k);
                continue;
            }
            if (!plausible_float(p) || !plausible_float(c)) continue;
            const double x0 = f(p), x1 = f(c);
            double d = x1 - x0;
            if (ip.kind[k] == ANGLE && std::fabs(d) > M_PI) d -= std::copysign(2 * M_PI, d);   // the short way round
            WRF32(a, static_cast<float>(x0 + d * a_g));
            ip.written.push_back(k);
        }
    }
}

// MOTORACER_INTERP_JERK=1 (dev): how evenly the bikes near the drawing camera move on screen. Per draw
// and bike within 20000 of the camera the player's bike is viewed by: its drawn position's change since
// the last draw (step) and the change of that change (jerk); every 5 s the means, their ratio, and the
// draws where a moving bike stood still (stalls: a step under a quarter of the bike's previous one).
struct Jerk {
    float last[41][3] = {}, step[41][3] = {};
    bool have[41] = {};
    double step_sum = 0, jerk_sum = 0, next = 0;
    uint32_t n = 0, stalls = 0;
} jk;

void jerk_sample(double now) {
    const uint32_t pb = BIKES + BIKE_SIZE * RD32(0x508834), ci = RD32(pb + 0x31dd);
    const uint32_t cam = CAMERAS + (ci < CAMERA_COUNT ? ci : 0) * CAMERA_SIZE + CAMERA_POS;
    const uint32_t nb = std::min<uint32_t>(RD32(BIKE_COUNT), 40);
    for (uint32_t b = 1; b <= nb; b++) {
        const uint32_t a = BIKES + b * BIKE_SIZE + 0x30;
        float p[3], d[3];
        double dc = 0, s2 = 0, j2 = 0, ps2 = 0;
        for (int c = 0; c < 3; c++) {
            p[c] = RDF32(a + 4 * c);
            const double e = p[c] - RDF32(cam + 4 * c);
            dc += e * e;
            d[c] = p[c] - jk.last[b][c];
        }
        const bool near = dc < 20000.0 * 20000.0;
        if (near && jk.have[b]) {
            for (int c = 0; c < 3; c++) s2 += d[c] * d[c], j2 += (d[c] - jk.step[b][c]) * (d[c] - jk.step[b][c]), ps2 += jk.step[b][c] * jk.step[b][c];
            if (s2 < 1500.0 * 1500.0 && ps2 < 1500.0 * 1500.0 && ps2 > 1.0) {   // no respawn / warp
                jk.step_sum += std::sqrt(s2), jk.jerk_sum += std::sqrt(j2), jk.n++;
                if (s2 * 16 < ps2) jk.stalls++;
            }
        }
        for (int c = 0; c < 3; c++) jk.step[b][c] = jk.have[b] ? d[c] : 0.f, jk.last[b][c] = p[c];
        jk.have[b] = true;
    }
    if (now >= jk.next) {
        if (jk.n) log("jerk: %u bike draws near the camera, step %.1f, jerk %.1f (%.3f), stalls %u\n", jk.n, jk.step_sum / jk.n,
                      jk.jerk_sum / jk.n, jk.jerk_sum / jk.step_sum, jk.stalls);
        jk.step_sum = jk.jerk_sum = 0, jk.n = jk.stalls = 0, jk.next = now + 5000;
    }
}

void interp_restore() {
    for (uint32_t k : ip.written) WR32(ip.addr[k], ip.curr[k]);
    ip.written.clear();
}
#endif

}  // namespace

// The host time until the next logic step is due: a tick, or in a replay the next entry's recorded
// frame time (top 8 bits of 0x558aa8 + 8 n), which is what it re-simulates.
#ifndef __PSP__
namespace {
double step_period() {
    if (RD32(REPLAY) != 1) return TICK_MS;
    const uint32_t next = RD32(REPLAY_PLAYED), count = RD32(REPLAY_COUNT);
    const uint32_t ms = next < count && next < REPLAY_MAX ? RD32(REPLAY_ENTRIES + 8 * next) >> 24 : RD32(FRAME_MS);
    return std::max(1.0, static_cast<double>(ms));
}
}  // namespace
#endif

// Jump hook at 0x47d781: 1 = draw only this frame (continue at 0x47da4e).
extern "C" int game_hook_step_gate(void) {
#ifndef __PSP__
    if (!enabled()) return 0;
    static const bool diff_init = [] {
        stt.on = getenv("MOTORACER_PROF") && *getenv("MOTORACER_PROF") && *getenv("MOTORACER_PROF") != '0';
        dd.logic = getenv("MOTORACER_LOGIC_DIFF") != nullptr;
        dd.on = dd.logic || getenv("MOTORACER_DRAW_DIFF") != nullptr;
        return true;
    }();
    (void)diff_init;
    const double now = now_ms();
    const double elapsed = st.last_call > 0 ? now - st.last_call : 1e9;
    st.last_call = now;
    const bool replay = RD32(REPLAY) == 1;
    // a replay steps at its recorded frame times: the next entry's (top 8 bits of 0x558aa8 + 8 n)
    const double period = step_period();
    if (elapsed > 250) st.acc = period, st.drew = false;   // after loading / a pause: no catch-up burst
    else st.acc += elapsed;
    if (st.acc < period && st.drew) {
        st.draw_only++;
        st.this_draw_only = true;
        game::pitch_redraw();
        return 1;
    }
    // a logic step
    st.this_draw_only = false;
    stt.gate = now;
    if (dd.on && dd.logic) diff_snapshot();
    st.acc = std::max(0.0, st.acc - period);
    if (st.acc > period) st.acc = 0;   // more than a step behind: dropped (no burst of steps)
    st.drew = false;
    st.logic++;
    const double since = st.last_step > 0 ? now - st.last_step : TICK_MS;
    st.last_step = now;
    if (!replay) {
        if (since > 3 * TICK_MS) {
            // the host is slower than 30 fps: the game's variable timestep, as the original does
            set_frame_ms(static_cast<uint32_t>(std::clamp(std::lround(since), 1L, 200L)));
            st.steps = st.emitted = 0;
        } else {
            st.steps++;
            const uint64_t target = (st.steps * 1000 + 15) / 30;   // 33, 67, 100, ...: 33 / 34 / 33
            const uint32_t ms = static_cast<uint32_t>(target - st.emitted);
            st.emitted = target;
            if (st.steps >= 3000) st.steps = st.emitted = 0;   // every 100 s, exact multiple
            set_frame_ms(ms);
        }
    }
    static uint64_t next_log = 0;
    if (st.logic >= next_log) {
        next_log = st.logic + 1800;   // once a minute of logic
        log("fixed step: %llu logic steps, %llu draw-only frames\n", static_cast<unsigned long long>(st.logic),
            static_cast<unsigned long long>(st.draw_only));
    }
#endif
    return 0;
}

// GAME_HOOKs at 0x47da4e (before the draw call pushes the frame time) and 0x47da5d (after it).
extern "C" void game_hook_draw_begin(void) {
#ifndef __PSP__
    if (!enabled()) return;
    const double now = now_ms();
    draw_diff_begin();
    if (dd.on && dd.logic && !st.this_draw_only && !dd.before.empty()) diff_compare(now);
    const double real = st.last_draw > 0 ? std::clamp(now - st.last_draw, 1.0, 200.0) : TICK_MS;
    st.last_draw = now;
    st.drew = true;
    // MOTORACER_REPLAY_LOG=1 (dev): per logic step (at its draw) the replay state, the frame time, the
    // player's position, a checksum of every bike's position and rand()'s seed: a race's lines and its
    // replay's (same entry number) must be equal
    static const bool rlog = getenv("MOTORACER_REPLAY_LOG") != nullptr;
    if (rlog && !st.this_draw_only) {
        const uint32_t p = BIKES + BIKE_SIZE * RD32(0x508834);
        uint32_t sum = 0;
        for (uint32_t b = 1, n = std::min<uint32_t>(RD32(BIKE_COUNT), 32); b <= n; b++)
            for (uint32_t k = 0; k < 3; k++) sum = sum * 31 + RD32(BIKES + b * BIKE_SIZE + 0x30 + 4 * k);
        log("RP %u n %u ms %u pos %.3f %.3f %.3f bikes %08x seed %08x\n", RD32(REPLAY),
            RD32(REPLAY) == 1 ? RD32(REPLAY_PLAYED) : RD32(REPLAY_COUNT), RD32(FRAME_MS), RDF32(p + 0x30), RDF32(p + 0x34),
            RDF32(p + 0x38), sum, RD32(rand_seed_addr()));
    }
    static const bool interp = [] {
        const char *e = getenv("MOTORACER_INTERP");
        return !(e && *e == '0');
    }();
    if (interp) {
        if (!st.this_draw_only) interp_capture(now);
        // alpha: the gate's own clock, the time it has banked toward the next step over that step's
        // period, so alpha reaches 1 just as the next step comes. (It was the time since the step over a
        // tick: a replay's 34 ms entries let it pass 1 first, and that frame showed the new state, the
        // next step's frame the same again: a stall on screen.)
        interp_apply((st.acc + (now - st.last_call)) / step_period());
    }
    static const bool jerk = getenv("MOTORACER_INTERP_JERK") != nullptr;
    if (jerk) jerk_sample(now);
    static const bool trace = getenv("MOTORACER_INTERP_LOG") != nullptr;   // dev: per draw, what is shown
    if (trace) {   // the camera the player's bike is viewed by ([bike + 0x31dd], as 0x45f160 reads it)
        const uint32_t pb = BIKES + BIKE_SIZE * RD32(0x508834), ci = RD32(pb + 0x31dd);
        const uint32_t cam = CAMERAS + (ci < CAMERA_COUNT ? ci : 0) * CAMERA_SIZE;
        log("I %.2f %c a %.3f cam %u %.2f %.2f %.2f fwd %.4f %.4f bike %.2f %.2f\n", now, st.this_draw_only ? 'd' : 'L',
            (st.acc + (now - st.last_call)) / step_period(), ci, RDF32(cam + 0x98), RDF32(cam + 0x9c), RDF32(cam + 0xa0), RDF32(cam + 0x80),
            RDF32(cam + 0x88), RDF32(pb + 0x30), RDF32(pb + 0x38));
    }
    stt.draw0 = now_ms();
    st.saved_f = RD32(FRAME_F), st.swapped = true;
    // in hundredths of a second, as the draw gets it: the bike loop 0x47df40 has scaled the frame time
    // by [0x4d1970] (0.1) for everything after it (in ms, the race-end place number spun 10 times as fast)
    WRF32(FRAME_F, static_cast<float>(real * RDF32(0x4d1970)));
#endif
}

extern "C" void game_hook_draw_end(void) {
#ifndef __PSP__
    if (st.swapped) WR32(FRAME_F, st.saved_f), st.swapped = false;
    interp_restore();
    if (stt.on && stt.draw0 > 0) {
        const double t = now_ms(), d = t - stt.draw0;
        if (st.this_draw_only) {
            stt.dd_sum += d, stt.dd_max = std::max(stt.dd_max, d), stt.dd_n++;
        } else if (stt.gate > 0) {
            const double l = stt.draw0 - stt.gate;
            stt.logic_sum += l, stt.logic_max = std::max(stt.logic_max, l), stt.logic_n++;
            stt.dl_sum += d, stt.dl_max = std::max(stt.dl_max, d), stt.both_max = std::max(stt.both_max, l + d);
        }
        stt.draw0 = 0;
        if (t >= stt.next_log) {
            if (stt.logic_n && stt.next_log > 0)
                log("fixed step: logic %.2f ms (max %.2f), its draw %.2f (max %.2f), both max %.2f; draw-only %.2f (max %.2f) "
                    "[%u logic, %u draw-only]\n", stt.logic_sum / stt.logic_n, stt.logic_max, stt.dl_sum / stt.logic_n, stt.dl_max,
                    stt.both_max, stt.dd_n ? stt.dd_sum / stt.dd_n : 0.0, stt.dd_max, stt.logic_n, stt.dd_n);
            const double next = t + 5000;
            stt = StepTiming{};
            stt.on = true, stt.next_log = next;
        }
    }
    draw_diff_end(now_ms());
    st.this_draw_only = false;
#endif
}

namespace game {
// A race or a replay starts (game_hook_sim_start, game_hooks.cpp).
void fixed_step_sim_start() {
#ifndef __PSP__
    st.smoothed_init = false;
#endif
}
}  // namespace game

// GAME_HOOK at 0x411827: a replay entry's frame time was just played (0x4e980c / 0x4e9808) and the game
// averaged it into 0x4dc150 from that value's last state: the race's own average replaces it.
extern "C" void game_hook_replay_frame_time(void) {
#ifndef __PSP__
    if (enabled()) step_smoothed(RD32(FRAME_MS));
#endif
}
