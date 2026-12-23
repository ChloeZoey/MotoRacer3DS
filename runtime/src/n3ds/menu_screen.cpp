// The bottom screen and touch in the menus: see menu_screen.h and docs/notes/30-3ds-port.md ("Menus: every
// page by button, the bottom screen and touch").
#include "menu_screen.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "game/game_hooks.h"
#include "game/settings.h"
#include "runtime.h"

namespace n3ds_menu {
namespace g = n3ds_gfx;

namespace {

constexpr int kSessionPage = 7, kLobbyPage = 8;
// the lobby's Messages panel (the chat line takes typed characters only with the pointer over it)
constexpr Box kMessages{47, 41, 606, 225};
constexpr float kHintH = 12.f;   // the panel's hint line at the bottom

Snap last;   // the latest presented frame's (game thread: touch)

// ---------- text: libctru's console font (8x8, 1 bit, MSB = left), one L8 texture per line ----------
struct TextTex {
    std::string s;
    C3D_Tex tex{};
    bool ready = false;
    uint32_t busy_until = 0;   // a frame up to this ticket may still sample it
    uint64_t used = 0;
};
TextTex text_cache[24];
uint64_t text_clock = 0;

C3D_Tex *text_tex(const std::string &s) {
    const uint32_t busy = g::issued() + 2;   // the frame being recorded is issued after this
    for (TextTex &t : text_cache)
        if (t.ready && t.s == s) {
            t.busy_until = busy;
            t.used = ++text_clock;
            return &t.tex;
        }
    TextTex *pick = nullptr;
    for (TextTex &t : text_cache) {
        if (t.ready && static_cast<int32_t>(g::done() - t.busy_until) < 0) continue;   // still in use by the GPU
        if (!pick || !t.ready || (pick->ready && t.used < pick->used)) pick = &t;
        if (!t.ready) break;
    }
    if (!pick) return nullptr;
    if (!pick->ready) {
        if (!C3D_TexInit(&pick->tex, 512, 8, GPU_L8) || !pick->tex.data) return nullptr;
        C3D_TexSetFilter(&pick->tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&pick->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        pick->ready = true;
    }
    const PrintConsole *con = consoleGetDefault();
    const uint8_t *font = con->font.gfx;
    auto *px = static_cast<uint8_t *>(pick->tex.data);
    memset(px, 0, pick->tex.size);
    const size_t len = std::min<size_t>(s.size(), 64);
    for (size_t i = 0; i < len; i++) {
        const unsigned c = static_cast<unsigned char>(s[i]);
        if (c < con->font.asciiOffset || c - con->font.asciiOffset >= con->font.numChars) continue;
        const uint8_t *glyph = font + 8 * (c - con->font.asciiOffset);
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 8; x++)
                if (glyph[y] & (0x80u >> x)) px[g::tile_offset(static_cast<uint32_t>(8 * i) + x, y, 512)] = 0xFF;
    }
    GSPGPU_FlushDataCache(pick->tex.data, pick->tex.size);
    pick->s = s;
    pick->busy_until = busy;
    pick->used = ++text_clock;
    return &pick->tex;
}

void add_line(Snap &s, const std::string &text, float x, float y, int scale, uint32_t argb) {
    if (s.nlines >= MAX_LINES || text.empty()) return;
    C3D_Tex *t = text_tex(text);
    if (!t) return;
    s.lines[s.nlines++] = Line{t, x, y, static_cast<int>(std::min<size_t>(text.size(), 64)), scale, argb};
}

std::string pad_to(std::string s, size_t n) {
    while (s.size() < n) s.push_back(' ');
    return s;
}

const char *style_name(Style st) { return st == MIRROR ? "MIRROR" : st == PANEL ? "TOUCH PANEL" : "BUTTONS"; }

// ---------- the panel's tiles ----------
// The page's items as tiles in a grid (in the page's reading order), each showing its part of the page with
// some of what is around it (a lone arrow or light says little): the item's box with a margin, at least 64x44
// page pixels, enlarged to fill its tile but never shown smaller than the top screen shows it (half size);
// what does not fit then is cut around the item's centre. Pages of wide rows (the options) get two columns.
void layout_tiles(Snap &s, const game::MenuBox *boxes, int n, int cursor, bool messages) {
    struct T { Box b; int item, gx, gy; };
    T t[MAX_TILES];
    int k = 0, wide = 0;
    for (int i = 0; i < n && k < MAX_TILES; i++) {
        Box b{static_cast<float>(boxes[i].x0), static_cast<float>(boxes[i].y0), static_cast<float>(boxes[i].x1),
              static_cast<float>(boxes[i].y1)};
        // a text item is an option's value (or its - / +): its row's label is left of it, so the crop takes in
        // the row from there (the tap still goes to the item itself)
        if (boxes[i].text) b = Box{std::max(0.f, b.x0 - 280.f), b.y0 - 2.f, std::min(640.f, b.x1 + 24.f), b.y1 + 2.f};
        t[k++] = T{b, i, (boxes[i].x0 + boxes[i].x1) / 2, (boxes[i].y0 + boxes[i].y1) / 2};
        wide += b.x1 - b.x0 > 4 * (b.y1 - b.y0);
    }
    if (messages && k < MAX_TILES) t[k++] = T{kMessages, -1, 0, 0};
    if (!k) return;
    // reading order: rows of items whose centres are within 16 page pixels of each other, left to right
    std::stable_sort(t, t + k, [](const T &a, const T &b) {
        const float ay = (a.b.y0 + a.b.y1) * 0.5f, by = (b.b.y0 + b.b.y1) * 0.5f;
        if (std::fabs(ay - by) > 16.f) return ay < by;
        return a.b.x0 + a.b.x1 < b.b.x0 + b.b.x1;
    });
    const int cols = 2 * wide > k ? std::min(k, 2) : std::clamp(static_cast<int>(std::lround(std::sqrt(k * 1.4))), 1, 6);
    const int rows = (k + cols - 1) / cols;
    const float gap = 3.f, area_w = g::BOT_W, area_h = g::BOT_H - kHintH;
    const float tw = std::floor((area_w - gap * (cols + 1)) / cols), th = std::floor((area_h - gap * (rows + 1)) / rows);
    const float iw = tw - 4.f, ih = th - 4.f;   // inside the tile's frame
    for (int i = 0; i < k; i++) {
        const int r = i / cols, c = i % cols;
        const int in_row = std::min(cols, k - r * cols);   // a short last row is centred
        const float x0 = std::floor((area_w - in_row * tw - (in_row - 1) * gap) * 0.5f) + c * (tw + gap);
        const float y0 = gap + r * (th + gap);
        Tile &tile = s.tiles[s.ntiles];
        tile.dst = Box{x0, y0, x0 + tw, y0 + th};
        tile.item = t[i].item;
        const Box b = t[i].b;
        const float cx = (b.x0 + b.x1) * 0.5f, cy = (b.y0 + b.y1) * 0.5f;
        tile.gx = t[i].gx, tile.gy = t[i].gy;
        const float w = std::max(b.x1 - b.x0 + 12.f, 64.f), h = std::max(b.y1 - b.y0 + 12.f, 44.f);
        const float mag = std::max(std::min(iw / w, ih / h), 0.5f);   // bottom pixels per page pixel
        const float cw = std::min(iw / mag, 640.f), ch = std::min(ih / mag, 480.f);
        const float x = std::clamp(cx - cw * 0.5f, 0.f, 640.f - cw), y = std::clamp(cy - ch * 0.5f, 0.f, 480.f - ch);
        tile.crop = Box{x, y, x + cw, y + ch};
        if (t[i].item >= 0 && t[i].item == cursor) s.focus_tile = s.ntiles;
        s.ntiles++;
    }
}

void outline(float x0, float y0, float x1, float y1, float w, uint32_t argb, float shift = 0.f) {
    g::draw_quad(x0, y0, x1, y0 + w, argb, argb, argb, argb, nullptr, 0, 0, 1, 1, shift);
    g::draw_quad(x0, y1 - w, x1, y1, argb, argb, argb, argb, nullptr, 0, 0, 1, 1, shift);
    g::draw_quad(x0, y0 + w, x0 + w, y1 - w, argb, argb, argb, argb, nullptr, 0, 0, 1, 1, shift);
    g::draw_quad(x1 - w, y0 + w, x1, y1 - w, argb, argb, argb, argb, nullptr, 0, 0, 1, 1, shift);
}

bool focus_on() {
    static const bool on = !getenv("MOTORACER_MENU_FOCUS") || atoi(getenv("MOTORACER_MENU_FOCUS")) != 0;
    return on;
}

constexpr uint32_t kFocus = 0xFFFFE040u, kFocusEdge = 0xFF000000u;

void draw_lines(const Snap &s) {
    for (int i = 0; i < s.nlines; i++) {
        const Line &l = s.lines[i];
        const float w = static_cast<float>(8 * l.chars * l.scale), h = static_cast<float>(8 * l.scale);
        g::draw_quad(l.x, l.y, l.x + w, l.y + h, l.argb, l.argb, l.argb, l.argb, l.tex, 0.f, 1.f, 8.f * l.chars / 512.f, 0.f);
    }
}

}  // namespace

void snapshot(Snap &s, bool race, float scale, float ox, float oy, uint32_t s_w, uint32_t s_h) {
    s = Snap{};
    s.style = static_cast<Style>(std::clamp(settings::get().menu_style, 0, 2));
    s.page = game::menu_page();
    s.menu = !race && !game::in_race() && s.page >= 0 && g::menus_seen;   // (not the intro's 3D scenes)
    s.scale = scale, s.ox = ox, s.oy = oy, s.s_w = s_w, s.s_h = s_h;
    if (s_w && s_h) {
        s.mk = std::min(1.f, std::min(static_cast<float>(g::BOT_W) / s_w, static_cast<float>(g::BOT_H) / s_h));
        s.mox = std::floor((g::BOT_W - s_w * s.mk) * 0.5f);
        s.moy = std::floor((g::BOT_H - s_h * s.mk) * 0.5f);
    }
    // the name page's letters are 3D models (not in the page's picture the tiles are cut from): mirrored
    if (s.style == PANEL && game::name_entry_active()) s.style = MIRROR;
    if (!s.menu) {
        last = s;
        return;
    }
    game::MenuBox boxes[32];
    int cursor = -1;
    const int n = game::menu_boxes(boxes, 32, &cursor);
    if (cursor >= 0 && focus_on()) {
        s.focus = true;
        s.focus_box = Box{static_cast<float>(boxes[cursor].x0), static_cast<float>(boxes[cursor].y0),
                          static_cast<float>(boxes[cursor].x1), static_cast<float>(boxes[cursor].y1)};
    }
    game::MenuHelp help[10];
    const int nh = game::menu_help(help, 10);
    if (s.style == PANEL) {
        layout_tiles(s, boxes, n, cursor, s.page == kLobbyPage && game::lobby_chat_available());
        const char *hint = s.ntiles ? "TAP A BUTTON    SELECT: STYLE" : "SELECT: BOTTOM SCREEN STYLE";
        const float w = 8.f * static_cast<float>(strlen(hint));
        add_line(s, hint, std::floor((g::BOT_W - w) * 0.5f), g::BOT_H - kHintH + 2.f, 1, 0xFF8090A0u);
    } else if (s.style == BUTTONS && (n > 0 || game::name_entry_active() || game::initials_entry_active())) {
        // the page's buttons, one per line, the button names in a column
        float y = 20.f;
        add_line(s, "MENU BUTTONS", std::floor((g::BOT_W - 12 * 16) * 0.5f), y, 2, 0xFFFFE040u);
        y += 36.f;
        for (int i = 0; i < nh && s.nlines < MAX_LINES - 1; i++, y += 18.f)
            add_line(s, pad_to(help[i].button, 9) + help[i].action, 40.f, y, 1, 0xFFE0E8F0u);
        add_line(s, std::string("SELECT   TOUCH SCREEN: ") + style_name(s.style), 40.f, std::max(y + 10.f, 204.f), 1,
                 0xFF8090A0u);
    }
    last = s;
}

void draw_focus_top(const Snap &s, float shift) {
    if (!s.menu || !s.focus) return;
    g::set_screen_map(g::TOP_LEFT, 1.f, 0.f, 0.f, false);   // (pixels; the same map on every top target)
    const float x0 = std::floor(s.ox + s.focus_box.x0 * s.scale) - 1.f, y0 = std::floor(s.oy + s.focus_box.y0 * s.scale) - 1.f;
    const float x1 = std::ceil(s.ox + s.focus_box.x1 * s.scale) + 1.f, y1 = std::ceil(s.oy + s.focus_box.y1 * s.scale) + 1.f;
    outline(x0 - 1.f, y0 - 1.f, x1 + 1.f, y1 + 1.f, 1.f, kFocusEdge, shift);
    outline(x0, y0, x1, y1, 1.f, kFocus, shift);
}

bool wants_bottom(const Snap &s) {
    if (!s.menu) return false;
    if (s.style == MIRROR) return s.s_w && s.s_h;
    return s.nlines > 0 || s.ntiles > 0;
}

bool draw_bottom(const Snap &s, C3D_Tex *picture, void (*mirror)(void *), void *arg) {
    if (!wants_bottom(s)) return false;
    g::set_screen_map(g::BOTTOM, 1.f, 0.f, 0.f, false);
    if (s.style == MIRROR) {
        if (mirror) {
            mirror(arg);
            g::set_screen_map(g::BOTTOM, 1.f, 0.f, 0.f, false);
        } else if (picture) {
            g::draw_quad(s.mox, s.moy, s.mox + s.s_w * s.mk, s.moy + s.s_h * s.mk, ~0u, ~0u, ~0u, ~0u, picture, 0.f, 1.f,
                         s.s_w / 512.f, 1.f - s.s_h / 256.f);
        }
        if (s.focus) {
            const float k = s.scale * s.mk;
            const float x0 = std::floor(s.mox + s.focus_box.x0 * k) - 1.f, y0 = std::floor(s.moy + s.focus_box.y0 * k) - 1.f;
            const float x1 = std::ceil(s.mox + s.focus_box.x1 * k) + 1.f, y1 = std::ceil(s.moy + s.focus_box.y1 * k) + 1.f;
            outline(x0 - 1.f, y0 - 1.f, x1 + 1.f, y1 + 1.f, 1.f, kFocusEdge);
            outline(x0, y0, x1, y1, 1.f, kFocus);
        }
        return true;
    }
    if (s.style == PANEL) {
        const uint32_t frame = 0xFF404858u, bg = 0xFF101418u;
        for (int i = 0; i < s.ntiles; i++) {
            const Tile &t = s.tiles[i];
            const bool f = i == s.focus_tile;
            outline(t.dst.x0, t.dst.y0, t.dst.x1, t.dst.y1, f ? 2.f : 1.f, f ? kFocus : frame);
            const float ix0 = t.dst.x0 + 2.f, iy0 = t.dst.y0 + 2.f, ix1 = t.dst.x1 - 2.f, iy1 = t.dst.y1 - 2.f;
            if (!picture) {
                g::draw_quad(ix0, iy0, ix1, iy1, bg, bg, bg, bg);
                continue;
            }
            // the crop, fitted into the tile (the crop has the tile's shape except at the page's edges)
            const float cw = t.crop.x1 - t.crop.x0, ch = t.crop.y1 - t.crop.y0;
            const float k = std::min((ix1 - ix0) / cw, (iy1 - iy0) / ch);
            const float dw = cw * k, dh = ch * k;
            const float dx = std::floor(ix0 + ((ix1 - ix0) - dw) * 0.5f), dy = std::floor(iy0 + ((iy1 - iy0) - dh) * 0.5f);
            if (dw < ix1 - ix0 || dh < iy1 - iy0) g::draw_quad(ix0, iy0, ix1, iy1, bg, bg, bg, bg);
            g::draw_quad(dx, dy, dx + dw, dy + dh, ~0u, ~0u, ~0u, ~0u, picture, t.crop.x0 * s.scale / 512.f,
                         1.f - t.crop.y0 * s.scale / 256.f, t.crop.x1 * s.scale / 512.f, 1.f - t.crop.y1 * s.scale / 256.f);
        }
        draw_lines(s);
        return true;
    }
    draw_lines(s);
    return true;
}

bool touch_to_game(float x, float y, int *gx, int *gy) {
    const Snap &s = last;
    if (!s.menu || s.style == BUTTONS) return false;
    if (s.style == MIRROR) {
        const float k = s.scale * s.mk;
        if (k <= 0.f || x < s.mox || y < s.moy || x >= s.mox + s.s_w * s.mk || y >= s.moy + s.s_h * s.mk) return false;
        *gx = static_cast<int>((x - s.mox) / k);
        *gy = static_cast<int>((y - s.moy) / k);
        return true;
    }
    for (int i = 0; i < s.ntiles; i++) {
        const Tile &t = s.tiles[i];
        if (x < t.dst.x0 || x >= t.dst.x1 || y < t.dst.y0 || y >= t.dst.y1 || t.item < 0) continue;
        *gx = t.gx, *gy = t.gy;
        return true;
    }
    return false;
}

bool touch_text_field(float x, float y) {
    const Snap &s = last;
    if (!s.menu || s.page != kLobbyPage || !game::lobby_chat_available()) return false;
    if (s.style == MIRROR) {
        const float k = s.scale * s.mk;
        const float px = (x - s.mox) / k, py = (y - s.moy) / k;
        return px >= kMessages.x0 && px < kMessages.x1 && py >= kMessages.y0 && py < kMessages.y1;
    }
    if (s.style == PANEL)
        for (int i = 0; i < s.ntiles; i++) {
            const Tile &t = s.tiles[i];
            if (t.item < 0 && x >= t.dst.x0 && x < t.dst.x1 && y >= t.dst.y0 && y < t.dst.y1) return true;
        }
    return false;
}

}  // namespace n3ds_menu
