// D-pad / arrow-key navigation and typed chat for the Play Link pages (docs/notes/31-link-multiplayer.md).
//
// The game's menus keep a list of items (menu object [0x4dc0c4], count at +0x40, 0x58 bytes each from
// +0x44) rebuilt by the page on every frame with 0x40bef0 (sprite buttons) / 0x40bd60 (text). The key
// handler 0x40a0f0 moves the cursor (+0x10) along each item's nav mask (+0x84: up << 24 | down << 16 |
// right << 8 | left, 0xff = stay; with no cursor any arrow picks item 0), Enter / Space activates the
// cursor's item (+0x18) like a click, and an item's shortcut key (+0x54) activates it at once. The
// session page (7) and the lobby (8) were made for the mouse: most items have no links (0xffffffff),
// the Join button and the games list point at each other only, the Up / Down keys are the shortcuts of
// the list's scroll arrows, and every arrow from no cursor lands on Back / Disconnect.
//
// game_hook_link_menu_nav runs on both pages after every item is registered (before the hover hit test):
// it gives each item the nearest item on screen in each direction as its link, so the D-pad / arrows /
// stick reach everything and A / Enter clicks it. On the session page the empty rows of the games list
// are skipped, the arrows are no longer the scroll arrows' shortcuts, and moving onto a row selects that
// game (its riders show on the right), as a click on it does. With no cursor yet (keyboard mode), the
// cursor starts on Join (or New game with no game listed) and, in the lobby, on Start / a client's ready
// button (Validate), else on the player's own rider row (A there switches the rider's ready light, as a
// click does), never on Back / Disconnect, which A would activate; when Start appears for the host it
// takes the cursor from the host's own row. The lobby chat typed on the 3DS keyboard: chat_feed, lobby_chat_send.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "runtime.h"
#include "game/game_hooks.h"

using namespace rt;

namespace {
constexpr uint32_t MENU = 0x4dc0c4;   // the page manager / menu object
constexpr uint32_t ITEM_SIZE = 0x58;
constexpr uint32_t COUNT = 0x40, CURSOR = 0x10, ACTIVATED = 0x18, MOUSE_MODE = 4;
constexpr uint32_t NONE = 0xff;
constexpr int kSessionPage = 7, kLobbyPage = 8;
// session page
constexpr uint32_t SESSIONS = 0x53f784, SELECTED = 0x4e9104, LIST_TOP = 0x5409b8;
constexpr uint32_t NEW_GAME_SPRITE = 0x5048c4, JOIN_SPRITE = 0x5049a8;
constexpr uint32_t VK_UP = 0x26, VK_DOWN = 0x28, VK_NUMPAD1 = 0x61, VK_NUMPAD8 = 0x68;
// lobby
constexpr uint32_t START_SPRITE = 0x5049b0;                          // host, once every rider is ready
constexpr uint32_t VALIDATE_SPRITE = 0x5049cc, UNVALIDATE_SPRITE = 0x5049d0;   // a client's ready button

int opened = -1;            // the Link page open at the last call of the hook
uint64_t last_call_ms = 0;  // ... and when (a gap: the page was left and opened again)

// Lobby chat typed through the system keyboard (lobby_chat_send): fed to the game one character per
// frame, as if typed (see chat_feed).
std::string chat_pending;
size_t chat_pos = 0;
bool chat_mouse_saved = false;
uint32_t chat_mouse = 0;
constexpr uint32_t LAST_CHAR = 0x51be90, MOUSE_XY = 0x519fe8;   // WM_CHAR kept by the window procedure; pointer x, y (int16)

uint32_t item_base(uint32_t menu, int i) { return menu + static_cast<uint32_t>(i) * ITEM_SIZE; }

struct Item {
    int type;
    uint32_t sprite, shortcut, nav;
    int x0, y0, x1, y1;
    bool usable;
    int cx() const { return (x0 + x1) / 2; }
    int cy() const { return (y0 + y1) / 2; }
};

Item read_item(uint32_t menu, int i) {
    const uint32_t b = item_base(menu, i);
    Item it{};
    it.type = static_cast<int>(RD32(b + 0x58));
    it.shortcut = RD32(b + 0x54);
    it.nav = RD32(b + 0x84);
    it.sprite = RD32(b + 0x64);
    if (it.type == 2 && it.sprite) {   // sprite button: at its x, y (+0x78, +0x7c) or where the sprite is
        int x = static_cast<int32_t>(RD32(b + 0x78)), y = static_cast<int32_t>(RD32(b + 0x7c));
        if (x == -1 || y == -1) x = static_cast<int32_t>(RD32(it.sprite)), y = static_cast<int32_t>(RD32(it.sprite + 4));
        it.x0 = x, it.y0 = y;
        it.x1 = x + static_cast<int32_t>(RD32(it.sprite + 8));
        it.y1 = y + static_cast<int32_t>(RD32(it.sprite + 0xc));
    } else {   // text item: its box
        it.x0 = static_cast<int32_t>(RD32(b + 0x44)), it.y0 = static_cast<int32_t>(RD32(b + 0x48));
        it.x1 = static_cast<int32_t>(RD32(b + 0x4c)), it.y1 = static_cast<int32_t>(RD32(b + 0x50));
    }
    it.usable = it.x1 > it.x0 && it.y1 > it.y0;
    return it;
}

bool is_session_row(const Item &it) { return it.shortcut >= VK_NUMPAD1 && it.shortcut <= VK_NUMPAD8; }
int row_session(const Item &it) { return static_cast<int32_t>(RD32(LIST_TOP)) + static_cast<int>(it.shortcut - VK_NUMPAD1); }

// The best item from `from` in direction dir (0 up, 1 down, 2 right, 3 left), NONE if there is none.
// Only items whose centre lies clearly that way count; the score is the distance that way plus three times the
// gap across (0 when the boxes overlap across), plus a little of the centre offset across.
uint32_t nearest(const Item *items, int n, int from, int dir) {
    const Item &a = items[from];
    uint32_t best = NONE;
    long best_score = 0;
    for (int i = 0; i < n; i++) {
        const Item &b = items[i];
        if (i == from || !b.usable) continue;
        const bool vertical = dir < 2;
        const int along = vertical ? b.cy() - a.cy() : b.cx() - a.cx();
        const int sign = (dir == 0 || dir == 3) ? -1 : 1;
        // clearly that way: the centres at least half the smaller box apart (New game and Back sit
        // side by side 1-2 px apart in height)
        const int half = vertical ? std::min(a.y1 - a.y0, b.y1 - b.y0) / 2 : std::min(a.x1 - a.x0, b.x1 - b.x0) / 2;
        if (along * sign < std::max(half, 1)) continue;
        int edge_gap = vertical ? (sign > 0 ? b.y0 - a.y1 : a.y0 - b.y1) : (sign > 0 ? b.x0 - a.x1 : a.x0 - b.x1);
        if (edge_gap < 0) edge_gap = 0;
        const int lo_a = vertical ? a.x0 : a.y0, hi_a = vertical ? a.x1 : a.y1;
        const int lo_b = vertical ? b.x0 : b.y0, hi_b = vertical ? b.x1 : b.y1;
        int across_gap = lo_b > hi_a ? lo_b - hi_a : lo_a > hi_b ? lo_a - hi_b : 0;
        const int across_centre = std::abs(vertical ? b.cx() - a.cx() : b.cy() - a.cy());
        const long score = static_cast<long>(edge_gap) + 3L * across_gap + across_centre / 4 + std::abs(along) / 8;
        if (best == NONE || score < best_score) best = static_cast<uint32_t>(i), best_score = score;
    }
    return best;
}

int find_sprite(const Item *items, int n, uint32_t sprite_global) {
    const uint32_t sprite = RD32(sprite_global);
    for (int i = 0; i < n; i++)
        if (items[i].usable && items[i].sprite == sprite && sprite) return i;
    return -1;
}

// The player's own rider row in the lobby: rows 1-8 are the player table 0x508030 (0x24 bytes each,
// DPID at +0x24 from the table, the machine's own DPID at [network object 0x50dbdc] + 0x400).
int own_rider_row(const Item *items, int n) {
    const uint32_t net = RD32(0x50dbdc);
    if (!net) return -1;
    const uint32_t me = RD32(net + 0x400);
    for (uint32_t p = 0; p < 8; p++) {
        if (RD32(0x508054 + p * 0x24) != me) continue;
        for (int i = 0; i < n; i++)
            if (items[i].usable && items[i].shortcut == VK_NUMPAD1 + p) return i;
    }
    return -1;
}
}  // namespace

// The lobby's chat line (per frame 0x44aee0, at 0x44c4fc) takes the last WM_CHAR (0x51be90) only while
// the pointer (0x519fe8 / 0x519fea) is over the Messages panel (x 47-606, y 41-225) and the menu is in
// keyboard mode. It is a live line per rider, shown in that rider's row on every machine as it is typed:
// every character goes out to the others at once, Backspace deletes one, Enter (13) clears the line. The
// text replaces the player's line (Enter, then the characters) and stays until the next. The 3DS has no pointer and no keys to type with: the
// text from the system keyboard is fed here, one character per frame (this hook runs before that code
// in the same frame), with the pointer parked over the panel and put back afterwards.
void chat_feed(uint32_t menu) {
    if (chat_pending.empty()) return;
    if (!chat_mouse_saved) chat_mouse = RD32(MOUSE_XY), chat_mouse_saved = true;
    if (chat_pos >= chat_pending.size()) {
        WR32(MOUSE_XY, chat_mouse);
        chat_mouse_saved = false;
        chat_pending.clear();
        chat_pos = 0;
        return;
    }
    WR32(MOUSE_XY, 320u | 130u << 16);
    WR32(menu + MOUSE_MODE, 0);
    M[LAST_CHAR] = static_cast<uint8_t>(chat_pending[chat_pos++]);
}

extern "C" void game_hook_link_menu_nav(void) {
    const uint32_t menu = RD32(MENU);
    if (!menu) return;
    const int page = game::menu_page();
    if (page != kSessionPage && page != kLobbyPage) return;
    if (page == kLobbyPage) chat_feed(menu);
    else if (!chat_pending.empty()) chat_pending.clear(), chat_pos = 0;
    int n = static_cast<int>(RD32(menu + COUNT));
    if (n <= 0) return;
    if (n > 32) n = 32;
    Item items[32];
    for (int i = 0; i < n; i++) items[i] = read_item(menu, i);
    if (page == kSessionPage) {
        const int sessions = static_cast<int32_t>(RD32(SESSIONS));
        for (int i = 0; i < n; i++) {
            Item &it = items[i];
            if (is_session_row(it) && row_session(it) >= sessions) it.usable = false;   // an empty row
            if (it.shortcut == VK_UP || it.shortcut == VK_DOWN) WR32(item_base(menu, i) + 0x54, 0xffffffffu);
        }
    }
    for (int i = 0; i < n; i++) {
        uint32_t nav = 0xffffffffu;
        if (items[i].usable)
            nav = nearest(items, n, i, 0) << 24 | nearest(items, n, i, 1) << 16 | nearest(items, n, i, 2) << 8 |
                  nearest(items, n, i, 3);
        WR32(item_base(menu, i) + 0x84, nav);
    }
    // A page opens in mouse mode (+4: the hover hit test sets the cursor, -1 off the items), so the first
    // D-pad press only switched to the keyboard and landed on item 0 (Back / Disconnect), and the first A
    // did nothing. Each of these pages starts in keyboard mode with no cursor (then the default below);
    // moving the mouse goes back to mouse mode (the window procedure's WM_MOUSEMOVE).
    const uint64_t now = SDL_GetTicks();
    if (now - last_call_ms > 300) opened = -1;
    last_call_ms = now;
    if (page != opened) {
        opened = page;
        WR32(menu + MOUSE_MODE, 0);
        WR32(menu + CURSOR, 0xffffffffu);
    }
    // keyboard mode (no mouse pointer in charge): a cursor on a sensible item
    if (RD32(menu + MOUSE_MODE)) return;
    int cursor = static_cast<int32_t>(RD32(menu + CURSOR));
    if (cursor < 0 || cursor >= n || !items[cursor].usable) {
        int want = -1;
        if (page == kSessionPage) {
            want = find_sprite(items, n, JOIN_SPRITE);
            if (want < 0) want = find_sprite(items, n, NEW_GAME_SPRITE);
        } else {
            want = find_sprite(items, n, START_SPRITE);
            if (want < 0) want = find_sprite(items, n, VALIDATE_SPRITE);
            if (want < 0) want = find_sprite(items, n, UNVALIDATE_SPRITE);
            if (want < 0) want = own_rider_row(items, n);
        }
        if (want >= 0) WR32(menu + CURSOR, static_cast<uint32_t>(want)), cursor = want;
    }
    // lobby, host: Start appears once every rider is ready; a cursor resting on the host's own row
    // (where it starts) moves to it
    static bool had_start = false;
    if (page == kLobbyPage) {
        const int start = find_sprite(items, n, START_SPRITE);
        if (start >= 0 && !had_start && cursor == own_rider_row(items, n)) WR32(menu + CURSOR, static_cast<uint32_t>(start)), cursor = start;
        had_start = start >= 0;
    }
    // session page: the cursor on a game in the list selects it (as a click on the row does)
    if (page == kSessionPage && cursor >= 0 && cursor < n && is_session_row(items[cursor]) && items[cursor].usable &&
        static_cast<int32_t>(RD32(menu + ACTIVATED)) == -1) {
        const int s = row_session(items[cursor]);
        if (static_cast<int32_t>(RD32(SELECTED)) != s) WR32(SELECTED, static_cast<uint32_t>(s));
    }
}

namespace game {
bool lobby_chat_available() { return menu_page() == kLobbyPage && RD32(0x50dbdc) && chat_pending.empty(); }

void lobby_chat_send(const std::string &text) {
    if (menu_page() != kLobbyPage) return;
    std::string line;
    for (char c : text)
        if (c >= 0x20 && c < 0x7f) line.push_back(c);   // what the game's font and the chat take
    if (line.empty()) return;
    log("lobby chat: \"%s\"\n", line.c_str());
    chat_pending = '\r' + line;   // Enter first: the new line replaces the one shown
    chat_pos = 0;
}

// Once per presented frame. MOTORACER_MENU_DUMP=1 (dev) logs the menu's items whenever they change,
// and the cursor.
void menu_tick() {
    static const bool on = getenv("MOTORACER_MENU_DUMP") != nullptr;
    if (!on) return;
    const uint32_t menu = RD32(MENU);
    if (!menu) return;
    const int n = static_cast<int>(RD32(menu + COUNT));
    std::string s;
    char line[200];
    snprintf(line, sizeof line, "menu dump: page %d, %d items, cursor %d, activated %d, mouse mode %u\n", menu_page(), n,
             static_cast<int32_t>(RD32(menu + CURSOR)), static_cast<int32_t>(RD32(menu + ACTIVATED)), RD32(menu + MOUSE_MODE));
    s += line;
    for (int i = 0; i < n && i < 32; i++) {
        Item it = read_item(menu, i);
        snprintf(line, sizeof line, "  %2d type %d sprite %08x key %02x nav %08x  %d,%d - %d,%d\n", i, it.type, it.sprite,
                 it.shortcut & 0xff, it.nav, it.x0, it.y0, it.x1, it.y1);
        s += line;
    }
    static int last_cursor = -2, last_page = -2;
    const int cursor = static_cast<int32_t>(RD32(menu + CURSOR));
    if (cursor != last_cursor || menu_page() != last_page) {
        last_cursor = cursor, last_page = menu_page();
        log("menu dump: page %d cursor %d (mouse mode %u)\n", last_page, cursor, RD32(menu + MOUSE_MODE));
    }
    static std::string last;
    // the cursor / activation change often: compare the item list only
    std::string body = s.substr(s.find('\n'));
    if (body == last) return;
    last = body;
    log("%s", s.c_str());
}
}  // namespace game
