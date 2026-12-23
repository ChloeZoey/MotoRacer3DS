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
#include "game/settings.h"
#include "platform/platform.h"
#ifdef MOTORACER_LINK
#include "net/session.h"
#endif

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

// session page: the game's own refresh (per frame 0x449680): EnumSessions every "SESSIONS REFRESH RATE"
// seconds (Options, [0x4dc044], 0..30; the next time in [0x53f550], timeGetTime ms), or with 0 only when
// its Refresh button ([0x504bc0], registered only then) is clicked
constexpr uint32_t REFRESH_RATE = 0x4dc044, NEXT_ENUM = 0x53f550, REFRESH_SPRITE = 0x504bc0;
constexpr uint32_t AUTO_ENUM_MS = 1000;
bool refresh_pending = false;   // X pressed on the session page (game::menu_button)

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

// The session page's list of games. The game asks for it every SESSIONS REFRESH RATE seconds (5 or more
// in a config made on a PC: a host that appears or leaves showed up to that late) and our EnumSessions
// answers from the background scan (net/session.cpp, a scan a second while asked). While the page is
// open the game asks at least every second (AUTO_ENUM_MS) whatever the rate, so new games show and
// closed ones go within ~1-5 s (a game unseen for 4 s is dropped). X (game::menu_button) refreshes at once: a
// new scan whose result replaces the list (games it did not see go now), shown at the next ask, which
// comes right away; with the rate at 0 (manual) X clicks the game's own Refresh button instead.
void session_refresh(uint32_t menu, const Item *items, int n) {
    const uint32_t rate = RD32(REFRESH_RATE), now = static_cast<uint32_t>(SDL_GetTicks());
    if (refresh_pending) {
        refresh_pending = false;
#ifdef MOTORACER_LINK
        net::refresh_sessions();
#endif
        if (rate) {
            WR32(NEXT_ENUM, now + 800);   // (the scan takes ~0.7 s: the next ask gets its result)
        } else {
            const int refresh = find_sprite(items, n, REFRESH_SPRITE);
            if (refresh >= 0) WR32(menu + ACTIVATED, static_cast<uint32_t>(refresh));
        }
    }
    if (rate && static_cast<int32_t>(RD32(NEXT_ENUM) - now) > static_cast<int32_t>(AUTO_ENUM_MS)) WR32(NEXT_ENUM, now + AUTO_ENUM_MS);
    static int listed = -1;
    const int games = static_cast<int32_t>(RD32(SESSIONS));
    if (games != listed) {
        listed = games;
        log("session page: %d game(s) listed (at %u ms)\n", games, now);
    }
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
    // session page: a game that shows up while the cursor rests on New game (where it starts with an
    // empty list) takes the cursor to Join, as when the page opens with a game listed
    static bool had_join = false;
    if (page == kSessionPage) {
        const int join = find_sprite(items, n, JOIN_SPRITE);
        if (join >= 0 && !had_join && cursor == find_sprite(items, n, NEW_GAME_SPRITE)) WR32(menu + CURSOR, static_cast<uint32_t>(join)), cursor = join;
        had_join = join >= 0;
        session_refresh(menu, items, n);
    }
    // session page: the cursor on a game in the list selects it (as a click on the row does)
    if (page == kSessionPage && cursor >= 0 && cursor < n && is_session_row(items[cursor]) && items[cursor].usable &&
        static_cast<int32_t>(RD32(menu + ACTIVATED)) == -1) {
        const int s = row_session(items[cursor]);
        if (static_cast<int32_t>(RD32(SELECTED)) != s) WR32(SELECTED, static_cast<uint32_t>(s));
    }
}

// ---------- 3DS: Play Link opens the session page directly ----------
// The connection page (2: per frame 0x486a60, init 0x486860) lists DirectPlay's service providers; the
// 3DS has one, "Local wireless", so the page only asked for a pointless A. Choosing Link in the main menu
// (0x442e4c: the page change, [esp] = 2) now does what that page does when its only entry is chosen:
// its set-up (0x486860: releases an old DirectPlay object, enumerates the providers once), DirectPlayCreate
// for provider 0 (0x4542c0(entry 0x5f5ac8, &[0x4dc104]); the windowed-mode switch there is skipped on the
// handhelds anyway), [0x4dbcf8] = 1, and goes to the session page (7) instead. With no provider or a
// failure the connection page opens as before. The session page's ways back to it (Back 0x449db8, a
// failed EnumSessions 0x4497a3 / 0x449f5f) go to the main menu (3) instead, releasing the DirectPlay
// object as the connection page's set-up would have.
#ifdef __3DS__
namespace {
constexpr uint32_t DPLAY = 0x4dc104, PROVIDERS = 0x4f1274, PROVIDER0 = 0x5f5ac8;
}
extern "C" void game_hook_main_menu_page(void) {
    if (RD32(R.esp) != 2 || game::menu_page() != 3) return;
    const uint32_t saved[7] = {R.eax, R.ecx, R.edx, R.ebx, R.esi, R.edi, R.ebp};
    guest_call_stdcall(0x486860, {});   // the connection page's set-up
    bool ok = false;
    if (static_cast<int32_t>(RD32(PROVIDERS)) == 1) ok = guest_call_stdcall(0x4542c0, {PROVIDER0, DPLAY}) == 0;
    R.eax = saved[0]; R.ecx = saved[1]; R.edx = saved[2]; R.ebx = saved[3];
    R.esi = saved[4]; R.edi = saved[5]; R.ebp = saved[6];
    if (ok) {
        WR32(0x4dbcf8, 1);
        WR32(R.esp, kSessionPage);
        log("play link: one provider (%s) -> straight to the session page\n", host_ptr(PROVIDER0 + 0x10));
    } else {
        log("play link: %d providers / DirectPlayCreate failed -> the connection page\n", static_cast<int32_t>(RD32(PROVIDERS)));
    }
}
extern "C" void game_hook_session_back(void) {
    if (RD32(R.esp) != 2) return;
    const uint32_t dp = RD32(DPLAY);
    if (dp) {
        const uint32_t saved[7] = {R.eax, R.ecx, R.edx, R.ebx, R.esi, R.edi, R.ebp};
        guest_call_stdcall(RD32(RD32(dp) + 8), {dp});   // Release
        R.eax = saved[0]; R.ecx = saved[1]; R.edx = saved[2]; R.ebx = saved[3];
        R.esi = saved[4]; R.edi = saved[5]; R.ebp = saved[6];
        WR32(DPLAY, 0);
    }
    WR32(0x4dbcf8, 0);
    WR32(R.esp, 3);
    log("play link: session page -> main menu\n");
}
#else
extern "C" void game_hook_main_menu_page(void) {}
extern "C" void game_hook_session_back(void) {}
#endif

// ---------- the race set-up and bike pages with the pad (all platforms; owner, 3DS) ----------
// Select race (page 6, per frame 0x448110; Practice / Single race) has a laps counter with - / + buttons
// (items registered with the shortcut keys numpad - / + and links that all point at Continue) and, in
// Practice, the TIME ATTACK toggle (no links): no pad could reach them. Choose bike (page 10, 0x44ed30)
// has the transmission buttons A-T (item 4, automatic: [0x4dc0a0] = 1) and M-T (item 5) without links.
// On both pages Left / Right are the shortcut keys of the big track / bike arrows (they change the track /
// bike from anywhere), so these items get vertical links into a row of their own:
//   select race: Continue - Top 5 - Back, Down from Back -> TIME ATTACK (or +), and in that row Left /
//   Right go - <-> + <-> TIME ATTACK, Right from the last -> Top 5, Up -> Back;
//   choose bike: Down from Back -> A-T, A-T <-> M-T up / down, Right -> Start / Back.
// While the cursor is in such a row the arrows' shortcuts are taken off (put back when it leaves), so
// Left / Right move the cursor there. Buttons (menu_button): L / R = laps - / +, X = TIME ATTACK on the
// select race page, X = switch A-T / M-T on the bike page (each clicks the game's own item). The 3DS
// shows these buttons in the header (game_hook_menu_hints).
// A page also opens with a cursor on the pad-only hosts (default_cursor): the game opens every page with
// none, and the first D-pad press then put it on item 0, which on most pages is Back (A then left the page).
namespace {
constexpr uint32_t SPR_LEFT = 0x5048e8, SPR_RIGHT = 0x5048f0, SPR_BACK = 0x5049c4, SPR_CONTINUE = 0x5049b4;
constexpr uint32_t SPR_TOP5 = 0x5049d8, SPR_START = 0x5049b0, SPR_TA_A = 0x504b30, SPR_TA_B = 0x504b34;
constexpr uint32_t VK_LEFT = 0x25, VK_RIGHT = 0x27, VK_SUBTRACT = 0x6d, VK_ADD = 0x6b, VK_ESCAPE = 0x1b, VK_RETURN = 0x0d;
constexpr uint32_t AUTOMATIC = 0x4dc0a0;
constexpr int kSelectRacePage = 6, kBikePage = 10;

int find_key(const Item *items, int n, uint32_t key) {
    for (int i = 0; i < n; i++)
        if (items[i].usable && items[i].shortcut == key) return i;
    return -1;
}
void set_nav(uint32_t menu, int i, int up, int down, int right, int left) {
    auto b = [](int v) { return v < 0 ? NONE : static_cast<uint32_t>(v); };
    WR32(item_base(menu, i) + 0x84, b(up) << 24 | b(down) << 16 | b(right) << 8 | b(left));
}
int nav_of(const Item &it, int dir) {   // 0 up, 1 down, 2 right, 3 left
    const uint32_t v = (it.nav >> (24 - 8 * dir)) & 0xff;
    return v == NONE ? -1 : static_cast<int>(v);
}
// the arrows' shortcut keys off (cursor in a row of ours) or back on
void arrow_keys(uint32_t menu, const Item *items, int n, bool on) {
    const int l = find_sprite(items, n, SPR_LEFT), r = find_sprite(items, n, SPR_RIGHT);
    if (l >= 0) WR32(item_base(menu, l) + 0x54, on ? VK_LEFT : 0xffffffffu);
    if (r >= 0) WR32(item_base(menu, r) + 0x54, on ? VK_RIGHT : 0xffffffffu);
}

struct Page6 { int back, cont, top5, minus, plus, ta; };
Page6 page6(const Item *items, int n) {
    Page6 p{find_sprite(items, n, SPR_BACK), find_sprite(items, n, SPR_CONTINUE), find_sprite(items, n, SPR_TOP5),
            find_key(items, n, VK_SUBTRACT), find_key(items, n, VK_ADD), find_sprite(items, n, SPR_TA_A)};
    if (p.ta < 0) p.ta = find_sprite(items, n, SPR_TA_B);
    return p;
}
bool bike_page_ok(const Item *items, int n) {
    return n == 6 && find_sprite(items, n, SPR_START) == 2 && find_sprite(items, n, SPR_BACK) == 3;
}

void select_race_links(uint32_t menu, const Item *items, int n) {
    const Page6 p = page6(items, n);
    if (p.back < 0 || p.minus < 0 || p.plus < 0) return;   // (the championship's page has no laps)
    int row[3], k = 0;
    row[k++] = p.minus, row[k++] = p.plus;
    if (p.ta >= 0) row[k++] = p.ta;
    const int right_end = p.top5 >= 0 ? p.top5 : p.back;
    bool in_row = false;
    const int cursor = static_cast<int32_t>(RD32(menu + CURSOR));
    for (int i = 0; i < k; i++) {
        set_nav(menu, row[i], p.back, -1, i + 1 < k ? row[i + 1] : right_end, i ? row[i - 1] : -1);
        if (cursor == row[i]) in_row = true;
    }
    const Item &b = items[p.back];
    set_nav(menu, p.back, nav_of(b, 0), row[k - 1], nav_of(b, 2), nav_of(b, 3));
    if (in_row && !RD32(menu + MOUSE_MODE)) arrow_keys(menu, items, n, false);   // (registered again every frame)
}

void bike_links(uint32_t menu, const Item *items, int n) {
    if (!bike_page_ok(items, n)) return;
    constexpr int start = 2, back = 3, at = 4, mt = 5;
    set_nav(menu, at, -1, mt, start, -1);
    set_nav(menu, mt, at, -1, back, -1);
    set_nav(menu, back, nav_of(items[back], 0), at, nav_of(items[back], 2), nav_of(items[back], 3));
    const int cursor = static_cast<int32_t>(RD32(menu + CURSOR));
    // this page registers its items only when it opens and at a transmission change: the keys are put back here
    arrow_keys(menu, items, n, !((cursor == at || cursor == mt) && !RD32(menu + MOUSE_MODE)));
}

// The first item to put the cursor on when a page opens whose item 0 is Back (Escape) or the left arrow
// (choose bike): the one Enter clicks, else the top of the up links from item 0, else none.
int default_item(const Item *items, int n) {
    if (n <= 1 || !items[0].usable || (items[0].shortcut != VK_ESCAPE && items[0].shortcut != VK_LEFT)) return -1;
    const int enter = find_key(items, n, VK_RETURN);
    if (enter > 0) return enter;
    int i = 0;
    for (int step = 0; step < 8; step++) {
        const int up = nav_of(items[i], 0);
        if (up < 0 || up >= n || !items[up].usable || up == i) break;
        i = up;
    }
    return i > 0 ? i : -1;
}

void default_cursor(uint32_t menu, int page, const Item *items, int n) {
    static int last_page = -1;
    static bool pending = false;
    if (page != last_page) last_page = page, pending = true;
    if (!pending || n <= 0) return;
    pending = false;
    if (page == kSessionPage || page == kLobbyPage || !plat::host().info.pad_only()) return;
    if (static_cast<int32_t>(RD32(menu + CURSOR)) != -1) return;
    const int want = default_item(items, n);
    if (want < 0) return;
    WR32(menu + MOUSE_MODE, 0);
    WR32(menu + CURSOR, static_cast<uint32_t>(want));
}
}  // namespace

// Called in each page's frame before it reads its activated item (0x448ac6 select race, 0x44f5af choose
// bike, 0x449d86 sessions): after the page registered its items (select race does so every frame) and
// before the frame's present, where the window messages (the pad's keys) are handled, so the links above
// are the ones the keys follow. 3DS: also the page buttons, written in the header's black band right of
// the "Moto Racer" logo (free on these pages) with the game's own menu font; the page's pictures are
// drawn by then, so nothing covers them.
extern "C" void game_hook_menu_hints(void) {
    const uint32_t menu = RD32(MENU);
    if (!menu) return;
    const int page = game::menu_page();
    int n = static_cast<int>(RD32(menu + COUNT));
    if (n <= 0) return;
    if (n > 32) n = 32;
    Item items[32];
    for (int i = 0; i < n; i++) items[i] = read_item(menu, i);
    if (page == kSelectRacePage) select_race_links(menu, items, n);
    if (page == kBikePage) bike_links(menu, items, n);
    if (static const bool dbg = getenv("MOTORACER_MENU_DUMP") != nullptr; dbg && static_cast<int32_t>(RD32(menu + ACTIVATED)) != -1)
        log("menu: page %d activated %d (d48 %u, 504e84 %u, 53f78c %d)\n", page, static_cast<int32_t>(RD32(menu + ACTIVATED)),
            RD32(menu + 0xd48), RD32(0x504e84), static_cast<int32_t>(RD32(0x53f78c)));
#ifdef __3DS__
    std::string hint;
    if (page == kSelectRacePage) {
        const Page6 p = page6(items, n);
        if (p.minus >= 0 && p.plus >= 0) hint = p.ta >= 0 ? "L/R: LAPS  X: TIME ATTACK" : "L/R: LAPS";
    } else if (page == kBikePage) {
        if (bike_page_ok(items, n)) hint = "X: AUTOMATIC / MANUAL";
    } else if (page == kSessionPage) {
        hint = "X: REFRESH";
    }
    if (hint.empty()) return;
    static uint32_t text = 0;
    if (!text) text = heap_alloc(64, true);
    for (size_t i = 0; i < hint.size() && i < 63; i++) WR8(text + static_cast<uint32_t>(i), static_cast<uint8_t>(hint[i]));
    WR8(text + static_cast<uint32_t>(std::min<size_t>(hint.size(), 63)), 0);
    const uint32_t saved[7] = {R.eax, R.ecx, R.edx, R.ebx, R.esi, R.edi, R.ebp};
    const uint32_t font = guest_call_stdcall(0x4903d0, {0xc, 0});   // the menus' font (as the Options rows)
    guest_call_thiscall(RD32(RD32(font)), font, {0x4f0dd4, 0x4f0dd4});   // its normal colour
    // ~9.7 px a character, right-aligned before x 572 (the header clips there; the logo ends near 310)
    const uint32_t x = 570 - 10 * static_cast<uint32_t>(hint.size());
    guest_call_thiscall(0x493ee0, font, {text, x, 16, 0, 0, 0, 0, 0});
    R.eax = saved[0]; R.ecx = saved[1]; R.edx = saved[2]; R.ebx = saved[3];
    R.esi = saved[4]; R.edi = saved[5]; R.ebp = saved[6];
#endif
}

// ---------- every page with the pad: links where the game has none (all platforms) ----------
// The game's key handler (0x40a0f0, thiscall menu, key) follows the cursor item's nav mask for the arrows;
// many items were registered for the mouse only: no link at all (0xffffffff), or links that never lead to
// them (docs/notes/30-3ds-port.md, "Menus: every page by button"). game_hook_menu_key runs at the handler's
// entry, before it reads the mask: for an arrow, a direction without a usable link gets the nearest item on
// screen that way (the Play Link pages' rule), and a link is replaced when the nearest item that way cannot
// be reached at all through the page's links (so an island of mouse-only items gets an entry). Links the
// game has to reachable items stay: pages that already work keep their exact moves. Escape (B / Start) on a
// page whose Back button has no Escape shortcut gets one for this key. An item's shortcut key still wins
// (the track / bike arrows' Left / Right). MOTORACER_MENU_FILL=0 (dev) turns this off (the audit's
// "before"); MOTORACER_MENU_AUDIT=1 (dev) logs, per page, what the pad cannot reach with and without it.
namespace {
constexpr uint32_t SPR_BACK_BUTTON = 0x5049c4;
constexpr int kNamePage = 15, kControlsPage = 12, kOptionsPage = 11, kTitlePage = 14;
constexpr uint32_t SPR_ACCEPT = 0x504998;

bool fill_on() {
    static const bool on = !getenv("MOTORACER_MENU_FILL") || atoi(getenv("MOTORACER_MENU_FILL")) != 0;
    return on;
}

// A usable item on the page (the hidden Options rows' placeholders sit at 2000, 2000; animations slide boxes
// in from outside)
bool on_page(const Item &it) { return it.usable && it.x1 > 0 && it.y1 > 0 && it.x0 < 640 && it.y0 < 480; }

int read_page(uint32_t menu, Item *items) {
    int n = static_cast<int>(RD32(menu + COUNT));
    if (n <= 0) return 0;
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) {
        items[i] = read_item(menu, i);
        items[i].usable = on_page(items[i]);
    }
    return n;
}

int link_of(const Item *items, int n, int i, int dir) {
    const int v = nav_of(items[i], dir);
    return v >= 0 && v < n && v != i && items[v].usable ? v : -1;
}

// Items reached from `from` through the links (with `filled`: the game's usable links, else the nearest)
void reach(const Item *items, int n, int from, bool filled, bool *seen) {
    for (int i = 0; i < n; i++) seen[i] = false;
    if (from < 0 || from >= n || !items[from].usable) return;
    int stack[32], top = 0;
    stack[top++] = from;
    seen[from] = true;
    while (top) {
        const int i = stack[--top];
        for (int d = 0; d < 4; d++) {
            int v = link_of(items, n, i, d);
            if (v < 0 && filled) {
                const uint32_t near = nearest(items, n, i, d);
                v = near == NONE ? -1 : static_cast<int>(near);
            }
            if (v >= 0 && !seen[v]) seen[v] = true, stack[top++] = v;
        }
    }
}

// The link the pad follows from item i in direction dir (-1: stay), given what the links reach from i
int filled_link(const Item *items, int n, int i, int dir, const bool *reached) {
    const int game = link_of(items, n, i, dir);
    const uint32_t nb = nearest(items, n, i, dir);
    const int near = nb == NONE ? -1 : static_cast<int>(nb);
    if (game < 0) return near;
    if (near >= 0 && near != game && !reached[near]) return near;
    return game;
}

// operable without the cursor: a shortcut the pad sends in the menus (Enter = A, Escape = B / Start, the
// arrows), or a page button (menu_button: X / L / R)
bool pad_shortcut(uint32_t key) {
    return key == VK_RETURN || key == VK_ESCAPE || key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN;
}
}  // namespace

extern "C" void game_hook_menu_key(void) {
    if (!fill_on()) return;
    const uint32_t menu = R.ecx, key = RD32(R.esp + 4);
    if (menu != RD32(MENU)) return;   // (in mouse mode the key switches to the keyboard, from the hovered item)
    const int page = game::menu_page();
    // the name page: its own letter grid; Play Link: every item has its nearest links already
    // (game_hook_link_menu_nav), and the empty rows of the games list must stay out of reach; the controls
    // page: its rows only pick the row to rebind, which the 3DS does not do (read-only, Back alone)
    if (page == kNamePage || page == kSessionPage || page == kLobbyPage || page == kControlsPage) return;
    Item items[32];
    const int n = read_page(menu, items);
    if (n <= 0) return;
    for (int i = 0; i < n; i++)
        if (items[i].shortcut == key && items[i].usable) return;   // the game activates that item
    if (key == VK_ESCAPE || key == VK_RETURN) {
        // a page whose one button has no key (the TOP 5 records page's Back): A and B both click it (the game
        // needs an arrow first to put the cursor on it)
        int only = -1, count = 0;
        for (int i = 0; i < n; i++)
            if (items[i].usable) only = i, count++;
        const uint32_t sc = count == 1 ? items[only].shortcut : 0;
        if (count == 1 && page != kTitlePage && (sc == 0xffffffffu || sc == VK_ESCAPE || sc == VK_RETURN) &&
            !(key == VK_RETURN && static_cast<int32_t>(RD32(menu + CURSOR)) == only)) {
            WR32(item_base(menu, only) + 0x54, key);   // for this key press; the next sets its own
            static int logged = -1;
            if (logged != page) logged = page, log("menu: page %d: A / B click its only button\n", page);
            return;
        }
        if (key == VK_RETURN) return;
    }
    if (key == VK_ESCAPE) {
        // Back, or Options' Accept (its only way out; not while it shows the Recomp settings, whose Back is
        // the same sprite and which close on Escape themselves)
        int back = find_sprite(items, n, SPR_BACK_BUTTON);
        if (back < 0 && page == kOptionsPage && !game::recomp_page_open()) back = find_sprite(items, n, SPR_ACCEPT);
        if (back >= 0 && items[back].shortcut == 0xffffffffu) {
            WR32(item_base(menu, back) + 0x54, VK_ESCAPE);
            static int logged = -1;
            if (logged != page) logged = page, log("menu: page %d: B / Escape clicks its %s button\n", page, page == kOptionsPage ? "Accept" : "Back");
        }
        return;
    }
    if (key < VK_LEFT || key > VK_DOWN) return;
    const int cursor = static_cast<int32_t>(RD32(menu + CURSOR));
    if (cursor < 0 || cursor >= n || !items[cursor].usable) return;   // (the game puts it on item 0)
    const int dir = key == VK_UP ? 0 : key == VK_DOWN ? 1 : key == VK_RIGHT ? 2 : 3;
    bool reached[32];
    reach(items, n, cursor, true, reached);
    const int want = filled_link(items, n, cursor, dir, reached);
    if (want == nav_of(items[cursor], dir)) return;
    const uint32_t shift = 24 - 8 * dir;
    const uint32_t nav = (items[cursor].nav & ~(0xffu << shift)) | (static_cast<uint32_t>(want < 0 ? NONE : want) << shift);
    WR32(item_base(menu, cursor) + 0x84, nav);
    static const bool dbg = getenv("MOTORACER_MENU_DUMP") != nullptr;
    if (dbg) log("menu: page %d item %d %c -> %d (the game's link %d)\n", page, cursor, "UDRL"[dir], want, nav_of(items[cursor], dir));
}

namespace {
// MOTORACER_MENU_AUDIT=1: per page, the items the pad cannot reach (no link leads there and no pad key is
// their shortcut), with the game's links alone and with the fill above; logged when it changes.
void menu_audit(uint32_t menu) {
    static const bool on = getenv("MOTORACER_MENU_AUDIT") != nullptr;
    if (!on) return;
    const int page = game::menu_page();
    Item items[32];
    const int n = read_page(menu, items);
    if (n <= 0 || page == kNamePage || page == kSessionPage || page == kLobbyPage) return;   // (see game_hook_menu_key)
    for (int i = 0; i < n; i++)   // a page sliding in: wait until it rests
        if (items[i].type == 2 && (items[i].x0 < 0 || items[i].y0 < 0 || items[i].x1 > 640 || items[i].y1 > 480)) return;
    int start = static_cast<int32_t>(RD32(menu + CURSOR));
    if (start < 0 || start >= n || !items[start].usable) start = 0;   // the first arrow puts the cursor on item 0
    bool game_reach[32], fill_reach[32];
    reach(items, n, start, false, game_reach);
    // with the fill: what the cursor reaches when every step re-plans as game_hook_menu_key does
    for (int i = 0; i < n; i++) fill_reach[i] = false;
    if (items[start].usable) {
        int stack[32], top = 0;
        stack[top++] = start;
        fill_reach[start] = true;
        while (top) {
            const int i = stack[--top];
            bool r[32];
            reach(items, n, i, true, r);
            for (int d = 0; d < 4; d++) {
                const int v = filled_link(items, n, i, d, r);
                if (v >= 0 && !fill_reach[v]) fill_reach[v] = true, stack[top++] = v;
            }
        }
    }
    std::string a, b;
    char buf[96];
    for (int i = 0; i < n; i++) {
        const Item &it = items[i];
        if (!it.usable || pad_shortcut(it.shortcut)) continue;
        snprintf(buf, sizeof buf, " %d[%d,%d-%d,%d key %02x]", i, it.x0, it.y0, it.x1, it.y1, it.shortcut & 0xff);
        if (!game_reach[i]) a += buf;
        if (!fill_reach[i]) b += buf;
    }
    static std::string last[64];
    snprintf(buf, sizeof buf, "%d items, from %d", n, start);
    const std::string line = std::string(buf) + ": the game's links leave" + (a.empty() ? " none" : a) + "; with the fill" +
                             (b.empty() ? " none" : b);
    std::string &prev = last[(page & 63)];
    if (line == prev) return;
    prev = line;
    log("menu audit: page %d, %s\n", page, line.c_str());
}
}  // namespace

namespace game {
// X / L / R in the menus (host_window.cpp): page buttons. True when the page used it.
bool menu_button(char b) {
    const uint32_t menu = RD32(MENU);
    if (!menu) return false;
    const int page = menu_page();
    if (page == kSessionPage && b == 'X') {
        refresh_pending = true;
        log("session page: X -> refresh the list of games\n");
        return true;
    }
    int n = static_cast<int>(RD32(menu + COUNT));
    if (n <= 0 || page != kSelectRacePage && page != kBikePage) return false;
    if (n > 32) n = 32;
    Item items[32];
    for (int i = 0; i < n; i++) items[i] = read_item(menu, i);
    int click = -1;
    if (page == kSelectRacePage) {
        const Page6 p = page6(items, n);
        click = b == 'X' ? p.ta : b == 'L' ? p.minus : b == 'R' ? p.plus : -1;
    } else if (b == 'X' && bike_page_ok(items, n)) {
        click = RD32(AUTOMATIC) ? 5 : 4;   // the other one
    }
    if (click < 0) return false;
    log("menu: page %d button %c -> item %d\n", page, b, click);
    WR32(menu + ACTIVATED, static_cast<uint32_t>(click));
    return true;
}

int menu_boxes(MenuBox *out, int max, int *cursor) {
    *cursor = -1;
    const uint32_t menu = RD32(MENU);
    if (!menu) return 0;
    Item items[32];
    const int n = read_page(menu, items);
    const int page = menu_page();
    const int cur = static_cast<int32_t>(RD32(menu + CURSOR));
    const bool keyboard = !RD32(menu + MOUSE_MODE);
    const int sessions = static_cast<int32_t>(RD32(SESSIONS));
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        const Item &it = items[i];
        if (!it.usable) continue;
        if (page == kSessionPage && is_session_row(it) && row_session(it) >= sessions) continue;   // an empty row
#ifdef __3DS__
        if (page == kControlsPage && it.shortcut != VK_ESCAPE) continue;   // read-only rows (nothing rebinds)
#endif
        if (keyboard && i == cur) *cursor = k;
        out[k++] = MenuBox{it.x0, it.y0, it.x1, it.y1, it.type != 2};
    }
    return k;
}

int menu_help(MenuHelp *out, int max) {
    int n = 0;
    auto add = [&](const char *b, const std::string &a) { if (n < max) out[n++] = MenuHelp{b, a}; };
    const int page = menu_page();
    if (initials_entry_active()) {
        add("UP/DOWN", "CHOOSE A LETTER");
        add("A/RIGHT", "KEEP IT");
        add("B/LEFT", "DELETE");
        add("Y", "KEYBOARD");
        add("START", "OK");
        return n;
    }
    if (page == kNamePage) {
        add("D-PAD", "MOVE");
        add("A", "TYPE THE LETTER");
        add("B", "DELETE");
        add("Y", "KEYBOARD");
        add("START", "OK");
        return n;
    }
    add("D-PAD", "MOVE");
    add("A", "SELECT");
    if (page != 3) add("B", "BACK");
    const uint32_t menu = RD32(MENU);
    Item items[32];
    const int k = menu ? read_page(menu, items) : 0;
    if (page == kSelectRacePage) {
        const Page6 p = page6(items, k);
        if (p.minus >= 0 && p.plus >= 0) add("L/R", "LAPS");
        if (p.ta >= 0) add("X", "TIME ATTACK");
    } else if (page == kBikePage) {
        if (bike_page_ok(items, k)) add("X", "AUTOMATIC / MANUAL");
    } else if (page == kSessionPage) {
        add("X", "REFRESH THE GAMES");
    } else if (page == kLobbyPage) {
        add("Y", "TYPE A MESSAGE");
    }
    return n;
}

bool menu_select_button() {
#ifdef __3DS__
    if (in_race() || menu_page() < 0) return false;
    settings::Settings &s = settings::edit();
    s.menu_style = (s.menu_style + 1) % 3;
    static const char *const names[] = {"buttons", "mirror", "panel"};
    settings::save("MenuStyle", names[s.menu_style]);
    log("menu: Select -> bottom screen style %s\n", names[s.menu_style]);
    return true;
#else
    return false;
#endif
}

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
    const uint32_t menu = RD32(MENU);
    if (!menu) return;
    {   // after the page's frame registered its items, before the next keys are handled (window procedure)
        const int page = menu_page();
        int n = static_cast<int>(RD32(menu + COUNT));
        if (n > 32) n = 32;
        Item items[32];
        for (int i = 0; i < n; i++) items[i] = read_item(menu, i);
        default_cursor(menu, page, items, n);
    }
    menu_audit(menu);
    static const bool on = getenv("MOTORACER_MENU_DUMP") != nullptr;
    if (!on) return;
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
