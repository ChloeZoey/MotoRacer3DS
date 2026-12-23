// The single host window (SDL3) that stands in for the game's top-level Win32 window, plus
// keyboard translation into WM_KEY* messages and GetKeyState.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>

#include "game/game_hooks.h"

#ifdef __3DS__
namespace n3ds {   // sdl_3ds.cpp: the system software keyboard
enum class TextInput { Ok, Cancelled, Busy };
TextInput text_input(const char *hint, const std::string &initial, int max_chars, std::string &out);
}
#endif
#include "runtime.h"
#include "game/settings.h"
#include "user32.h"

using namespace rt;

namespace host {
SDL_Window *sdl_window = nullptr;

// The one host window. Size and fullscreen state come from motoracer.ini [Recomp].
SDL_Window *ensure_window() {
    if (sdl_window) return sdl_window;
    const auto &cfg = settings::get();
    // HiDPI (settings.h): full-density window buffers only when the picture needs them. They are
    // allocated at the window's pixel size: fullscreen on a 5K display at 2x that is 3 x 59 MB, and
    // every frame is scaled into them, while the game typically renders 2560x1440.
    bool hidpi = cfg.hidpi == 1;
    if (cfg.hidpi == -1) {
        hidpi = true;
        if (SDL_DisplayID d = SDL_GetPrimaryDisplay())
            if (const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(d); m && m->pixel_density > 1.f) {
                int want = game::preferred_frame_width();
                if (!want) want = std::min(2560, static_cast<int>(m->w * m->pixel_density));   // first-run pick
                int points = cfg.fullscreen ? m->w : cfg.window_w;   // the window's width at start
                hidpi = want > points;
                log("window: %s pixel density (screen mode %d px wide, window %d points, display at %gx)\n",
                    hidpi ? "full" : "standard", want, points, static_cast<double>(m->pixel_density));
            }
    }
    sdl_window = SDL_CreateWindow("Moto Racer", cfg.window_w, cfg.window_h,
                                  SDL_WINDOW_RESIZABLE | (hidpi ? SDL_WINDOW_HIGH_PIXEL_DENSITY : 0));
    if (!sdl_window) fatal("SDL_CreateWindow failed: %s", SDL_GetError());
    if (cfg.fullscreen) SDL_SetWindowFullscreen(sdl_window, true);
    return sdl_window;
}

void toggle_fullscreen() {
    if (!sdl_window) return;
    bool fs = SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_FULLSCREEN;
    SDL_SetWindowFullscreen(sdl_window, !fs);
}
}  // namespace host

namespace w32 {

extern uint64_t last_poll_ms;   // winmm_joy.cpp
void inject_key(uint32_t vk, uint32_t scancode, bool down);
// One key, two sources: the keyboard and the controller's menu keys (nav below).
enum KeySource { FROM_KEYBOARD, FROM_PAD };
void merged_key(KeySource s, uint32_t vk, uint32_t scancode, bool down, bool repeat);
void controller_event(const SDL_Event &e);

namespace {

uint8_t vk_down[256];
uint8_t vk_toggle[256];
uint32_t vk_scancode[256];   // the scan code of each key's last press (for the releases made up on focus loss)

// SDL scancode -> Windows virtual-key code (US layout).
uint32_t to_vk(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'A' + (sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return '1' + (sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 0x70 + (sc - SDL_SCANCODE_F1);
    switch (sc) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_KP_1: case SDL_SCANCODE_KP_2: case SDL_SCANCODE_KP_3: case SDL_SCANCODE_KP_4:
    case SDL_SCANCODE_KP_5: case SDL_SCANCODE_KP_6: case SDL_SCANCODE_KP_7: case SDL_SCANCODE_KP_8:
    case SDL_SCANCODE_KP_9: return 0x61 + (sc - SDL_SCANCODE_KP_1);
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    default: return 0;
    }
}

}  // namespace

// PC/AT set-1 scan code for an SDL scancode, as Windows puts in lParam bits 16-23.
uint32_t pc_scancode(SDL_Scancode sc);

void host_window_shown(Window *w) {
    if (host::sdl_window) return;
    host::ensure_window();
    log("host window created for hwnd %08x\n", w->hwnd);
}

void host_window_resized(Window *w) { (void)w; }

void host_window_destroyed() {
    if (host::sdl_window) {
        SDL_DestroyWindow(host::sdl_window);
        host::sdl_window = nullptr;
    }
}

// Releases every key the game holds as pressed (WM_KEYUP each). The window lost the keyboard (a
// macOS screenshot Cmd+Shift+3 / 4, Cmd+Tab): the key-ups go to another application, and the game
// kept Shift (or an arrow) pressed: the arrows no longer moved the replay question's YES / NO
// (owner, after two screenshots during a race).
void forget_key_sources();
void release_all_keys() {
    forget_key_sources();
    for (uint32_t vk = 1; vk < 256; vk++)
        if (vk_down[vk]) inject_key(vk, vk_scancode[vk], false);
}

void host_event_hook(const SDL_Event &e) {
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        release_all_keys();
        return;
    }
    if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) {
        // Host hotkeys: Cmd+F / Alt+Enter fullscreen, Cmd+Q quit. Cmd combos never reach the game,
        // but a key's release always does when the game has it pressed (Shift down, then Cmd+Shift+4:
        // the Shift release came with Cmd held and was dropped, and the game kept Shift pressed).
        bool down_evt = e.type == SDL_EVENT_KEY_DOWN;
        if ((e.key.mod & SDL_KMOD_GUI) && (down_evt || !vk_down[to_vk(e.key.scancode)])) {
            if (down_evt && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F) host::toggle_fullscreen();
            if (down_evt && e.key.scancode == SDL_SCANCODE_Q) {
                SDL_Event q{};
                q.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&q);
            }
            static uint64_t last_log = 0;   // a Cmd that stays held for the host drops every key: seen in logs
            if (down_evt && !e.key.repeat && to_vk(e.key.scancode) && SDL_GetTicks() - last_log > 5000) {
                last_log = SDL_GetTicks();
                log("keyboard: key %s dropped (Cmd held)\n", SDL_GetScancodeName(e.key.scancode));
            }
            return;
        }
        if (down_evt && !e.key.repeat && e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT)) {
            host::toggle_fullscreen();
            return;
        }
        uint32_t vk = to_vk(e.key.scancode);
        if (!vk) return;
        merged_key(FROM_KEYBOARD, vk, pc_scancode(e.key.scancode), down_evt, e.key.repeat);
        return;
    }
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) w32::gamepads_refresh();   // also the pads present at start
    controller_event(e);
}

void inject_key(uint32_t vk, uint32_t scancode, bool down) {
    bool was = vk_down[vk];
    vk_down[vk] = down;
    if (down) vk_scancode[vk] = scancode;
    if (down && !was) vk_toggle[vk] ^= 1;
    uint32_t lp = 1 | (scancode << 16) | (was ? 1u << 30 : 0) | (down ? 0 : 0xC0000000u);
    bool alt = vk_down[0x12];
    uint32_t msg = down ? (alt ? WM_SYSKEYDOWN : WM_KEYDOWN) : (alt ? WM_SYSKEYUP : WM_KEYUP);
    if (main_window) post_message(main_window, msg, vk, lp);
}

// The Steam Deck's controller also types its buttons as keys in Desktop Mode (a keyboard "Steam Deck
// Controller": D-pad = arrows, A = Enter, B / Start = Escape), so each press came twice: the D-pad
// moved two rows, Start opened the pause menu and closed it again (owner, Deck). One press for the
// game: a press while the other source holds the key joins it (released when both let go), and a press
// within kSamePressMs of the other source's press is the same one, even when that one was already
// released (after switching windows the keys came later than the controller's events: a short tap
// no longer overlapped, and the doubles were back).
namespace {
constexpr uint64_t kSamePressMs = 150;
struct SourceKeys {
    bool held[256], dup[256];
    uint64_t pressed_at[256];
} sources[2];

bool counts(KeySource s, uint32_t vk) { return sources[s].held[vk] && !sources[s].dup[vk]; }

void note_same_press(uint32_t vk, uint64_t gap) {
    static int logged = 0;
    if (logged < 5) { logged++; log("controller: key %x came from the controller and the keyboard, %llu ms apart: one press\n", vk, static_cast<unsigned long long>(gap)); }
}
}  // namespace

void forget_key_sources() { memset(sources, 0, sizeof sources); }

void merged_key(KeySource s, uint32_t vk, uint32_t scancode, bool down, bool repeat) {
    SourceKeys &me = sources[s], &other = sources[s == FROM_KEYBOARD ? FROM_PAD : FROM_KEYBOARD];
    const KeySource o = s == FROM_KEYBOARD ? FROM_PAD : FROM_KEYBOARD;
    const uint64_t now = SDL_GetTicks();
    if (down && repeat) {
        if (!me.dup[vk] && !counts(o, vk)) inject_key(vk, scancode, true);
        return;
    }
    if (down) {
        if (me.held[vk]) return;
        me.held[vk] = true;
        me.dup[vk] = false;
        me.pressed_at[vk] = now;
        if (counts(o, vk)) { note_same_press(vk, now - other.pressed_at[vk]); return; }
        if (other.pressed_at[vk] && now - other.pressed_at[vk] < kSamePressMs) {
            me.dup[vk] = true;
            note_same_press(vk, now - other.pressed_at[vk]);
            return;
        }
        inject_key(vk, scancode, true);
        return;
    }
    const bool was_dup = me.dup[vk];
    me.held[vk] = me.dup[vk] = false;
    if (was_dup || counts(o, vk)) return;
    if (vk_down[vk]) inject_key(vk, vk_scancode[vk], false);
}

// ---------- controller -> keyboard for the menus ----------
// The menus only read the keyboard/mouse. While the game is not polling the joystick itself
// (it does in races), the D-pad / left stick act as arrow keys, A as Enter and B as Escape.
// Start is Escape (pause) everywhere. In races Back is F7, which cycles the speedometer, and Y is
// Tab, held: the rear view (game_hooks.cpp, rear_view_button).
namespace {
constexpr uint32_t VK_RETURN_ = 0x0D, VK_ESCAPE_ = 0x1B, VK_LEFT_ = 0x25, VK_UP_ = 0x26, VK_RIGHT_ = 0x27,
                   VK_DOWN_ = 0x28, VK_F1_ = 0x70, VK_F7_ = 0x76, VK_TAB_ = 0x09, VK_BACK_ = 0x08, VK_SPACE_ = 0x20;
uint32_t nav_scancode(uint32_t vk) {
    if (vk >= VK_F1_ && vk < VK_F1_ + 10) return 0x3B + (vk - VK_F1_);
    if (vk == VK_F1_ + 10 || vk == VK_F1_ + 11) return 0x57 + (vk - VK_F1_ - 10);   // F11, F12
    switch (vk) {
    case VK_RETURN_: return 0x1C;
    case VK_TAB_: return 0x0F;
    case VK_BACK_: return 0x0E;
    case VK_SPACE_: return 0x39;
    case VK_ESCAPE_: return 0x01;
    case VK_LEFT_: return 0x4B;
    case VK_UP_: return 0x48;
    case VK_RIGHT_: return 0x4D;
    case VK_DOWN_: return 0x50;
    case 0x10: return 0x2A;   // left Shift
    case 0x11: return 0x1D;   // left Ctrl
    default: return 0;
    }
}
bool nav_down[256];
uint32_t held_vk = 0;
uint64_t held_since = 0, last_repeat = 0;
bool stick_dir[4];   // left, up, right, down

bool game_reads_pad() { return SDL_GetTicks() - last_poll_ms < 300; }

void nav(uint32_t vk, bool down, bool always = false) {
    if (down && !always && game_reads_pad()) {
        static uint64_t last = 0;   // dev: the game polls the pad itself, so menu keys are not sent
        if (getenv("MOTORACER_AUTOKEYS") && SDL_GetTicks() - last > 1000) { last = SDL_GetTicks(); log("nav: key %x skipped (game reads the pad)\n", vk); }
        return;
    }
    if (down == nav_down[vk]) return;
    nav_down[vk] = down;
    merged_key(FROM_PAD, vk, nav_scancode(vk), down, false);
    bool dir = vk >= VK_LEFT_ && vk <= VK_DOWN_;
    if (dir && down) { held_vk = vk; held_since = last_repeat = SDL_GetTicks(); }
    if (dir && !down && held_vk == vk) held_vk = 0;
}
}  // namespace

// ---------- gamepad initials on the record page ----------
// The end-of-race record page (9) only takes typed characters (WM_CHAR, up to 3 initials,
// Backspace, Enter). With a gamepad: D-pad up/down cycles the current letter in place, right or A
// keeps it, left or B deletes, Start (or A with no letter pending) confirms. The game keeps only the
// last WM_CHAR it received, so characters are queued and sent 60 ms apart.
namespace {
void system_keyboard_request(bool initials);
const char kInitialChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
int initial_pending = -1;            // index into kInitialChars of the letter being chosen
std::string char_queue;
uint64_t char_next = 0;

void queue_char(char c) { char_queue.push_back(c); }

bool initials_event(const SDL_Event &e) {
    if (e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || !game::initials_entry_active()) {
        if (!game::initials_entry_active()) initial_pending = -1;
        return game::initials_entry_active() && e.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    }
    const int n = static_cast<int>(sizeof kInitialChars - 1);
    auto cycle = [&](int dir) {
        if (initial_pending < 0) {
            if (game::initials_count() >= 3) return;
            initial_pending = dir > 0 ? 0 : n - 1;
        } else {
            queue_char(0x08);
            initial_pending = (initial_pending + dir + n) % n;
        }
        queue_char(kInitialChars[initial_pending]);
    };
    switch (e.gbutton.button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: cycle(1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: cycle(-1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: initial_pending = -1; break;
    case SDL_GAMEPAD_BUTTON_SOUTH:
        if (initial_pending >= 0) initial_pending = -1;
        else queue_char(0x0D);
        break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
    case SDL_GAMEPAD_BUTTON_EAST:
        initial_pending = -1;
        queue_char(0x08);
        break;
    case SDL_GAMEPAD_BUTTON_START:
        initial_pending = -1;
        queue_char(0x0D);
        break;
    case SDL_GAMEPAD_BUTTON_NORTH: system_keyboard_request(true); break;
    default: break;
    }
    return true;
}

void send_queued_chars() {
    if (char_queue.empty()) return;
    uint64_t now = SDL_GetTicks();
    if (now < char_next) return;
    char_next = now + 60;
    if (main_window) post_message(main_window, WM_CHAR, static_cast<uint8_t>(char_queue[0]), 1);
    char_queue.erase(0, 1);
}
// ---------- system keyboard (3DS) ----------
// The 3DS has no keyboard: its software keyboard applet types for the game. On the record page (9) it
// opens by itself once initials are wanted (after auto_open_ms(), once the page has built up); Y opens it
// again (cancel leaves the D-pad picker above). On the startup ENTER YOUR NAME screen (15, its own
// letter grid works with the D-pad, A and B: name_screen_button) Y opens it with the current name. The text, upper-cased and
// filtered to what the screen takes (name: A-Z, 8; initials: A-Z 0-9, 3), replaces what was there:
// Backspaces, the characters, then Enter (initials as WM_CHAR, the name screen as WM_KEYDOWN / UP),
// paced like the gamepad picker's characters. Elsewhere this does nothing.
#ifdef __3DS__
enum class KbdFor { None, Name, Initials, Chat };
KbdFor kbd_request = KbdFor::None;
bool initials_were_active = false;
uint64_t initials_since = 0;
// The TOP 5 page builds up for about two seconds (rows, times, the row being entered); the owner saw
// the keyboard cover it at 0.7 s. MOTORACER_SWKBD_DELAY=<ms> (dev) overrides it.
uint64_t auto_open_ms() {
    static const uint64_t ms = getenv("MOTORACER_SWKBD_DELAY") ? strtoull(getenv("MOTORACER_SWKBD_DELAY"), nullptr, 10) : 2300;
    return ms;
}
struct KeyStep { uint32_t vk; bool down; };
std::deque<KeyStep> key_steps;   // the name screen's keys, one step per kKeyStepMs
uint64_t key_step_next = 0;
constexpr uint64_t kKeyStepMs = 50;

uint32_t letter_scancode(char c) { return pc_scancode(static_cast<SDL_Scancode>(SDL_SCANCODE_A + (c - 'A'))); }

void system_keyboard_request(bool initials) {
    if (initials ? !game::initials_entry_active() : !game::name_entry_active()) return;
    kbd_request = initials ? KbdFor::Initials : KbdFor::Name;
    if (initials) initials_since = 0;   // Y opens it at once; no automatic opening after that
}

// Play Link lobby (page 8): Y types a chat line (game::lobby_chat_send feeds it to the game).
void chat_keyboard_request() {
    if (game::lobby_chat_available()) kbd_request = KbdFor::Chat;
}
constexpr int kChatMax = 48;

std::string keep_chars(const std::string &in, bool digits, size_t max) {
    std::string out;
    for (char ch : in) {
        const char c = static_cast<char>(toupper(static_cast<unsigned char>(ch)));
        if ((c >= 'A' && c <= 'Z') || (digits && c >= '0' && c <= '9')) out.push_back(c);
        if (out.size() == max) break;
    }
    return out;
}

void system_keyboard_tick() {
    const uint64_t now = SDL_GetTicks();
    // the name screen's queued keys
    if (!key_steps.empty() && now >= key_step_next) {
        if (!game::name_entry_active()) key_steps.clear();
        else {
            const KeyStep k = key_steps.front();
            key_steps.pop_front();
            const uint32_t sc = k.vk == 0x08 ? 0x0E : k.vk == VK_RETURN_ ? 0x1C : letter_scancode(static_cast<char>(k.vk));
            if (k.vk == VK_RETURN_ && k.down) log("controller: name screen holds \"%s\", Enter\n", game::name_text().c_str());
            inject_key(k.vk, sc, k.down);
            key_step_next = now + kKeyStepMs;
        }
    }
    // the record page: open once by itself when initials are wanted
    const bool initials = game::initials_entry_active();
    if (initials && !initials_were_active) initials_since = now;
    if (!initials) initials_since = 0;
    initials_were_active = initials;
    if (initials && initials_since && now - initials_since > auto_open_ms()) {
        initials_since = 0;
        if (game::initials_count() == 0 && char_queue.empty()) kbd_request = KbdFor::Initials;
    }
    if (kbd_request == KbdFor::None || !char_queue.empty() || !key_steps.empty()) return;
    if (kbd_request == KbdFor::Chat) {
        if (!game::lobby_chat_available()) { kbd_request = KbdFor::None; return; }
        std::string line;
        const auto r = n3ds::text_input("Message to the other riders", "", kChatMax, line);
        if (r == n3ds::TextInput::Busy) return;
        kbd_request = KbdFor::None;
        if (r == n3ds::TextInput::Ok) game::lobby_chat_send(line);
        return;
    }
    const bool for_initials = kbd_request == KbdFor::Initials;
    if (for_initials ? !initials : !game::name_entry_active()) { kbd_request = KbdFor::None; return; }
    const int max = for_initials ? game::kInitialsMax : game::kNameMax;
    const std::string current = for_initials ? std::string() : game::name_text();
    std::string text;
    const auto r = n3ds::text_input(for_initials ? "Initials for the record (A-Z, 0-9)" : "Your name (A-Z)", current, max, text);
    if (r == n3ds::TextInput::Busy) return;   // a frame is open: at the next pump
    kbd_request = KbdFor::None;
    initial_pending = -1;
    if (r != n3ds::TextInput::Ok) return;
    text = keep_chars(text, for_initials, static_cast<size_t>(max));
    log("controller: system keyboard -> %s \"%s\"\n", for_initials ? "initials" : "name", text.c_str());
    if (text.empty()) return;
    if (for_initials) {
        for (int i = game::initials_count(); i > 0; i--) queue_char(0x08);
        for (char c : text) queue_char(c);
        queue_char(0x0D);
    } else {
        auto tap = [](uint32_t vk) { key_steps.push_back({vk, true}); key_steps.push_back({vk, false}); };
        for (size_t i = current.size() + 1; i > 0; i--) tap(0x08);   // one more: the length may lag
        for (char c : text) tap(static_cast<uint32_t>(c));
        tap(VK_RETURN_);
        key_step_next = now;
    }
}
#else
void system_keyboard_request(bool) {}
void system_keyboard_tick() {}
// No system keyboard: the keyboard types into the chat itself (pointer over the Messages panel).
// MOTORACER_SWKBD_TEXT (dev) stands in for the 3DS keyboard's text here too, to test the chat feed.
void chat_keyboard_request() {
    if (const char *t = getenv("MOTORACER_SWKBD_TEXT"); t && game::lobby_chat_available()) game::lobby_chat_send(t);
}
#endif

// B / Start send Escape, but Escape on the main menu (page 3) quits the game at once, without asking:
// players pressing B to go back closed the game (GitHub issue #15). There the pad does nothing; the
// menu's Exit button and the keyboard's Escape still quit.
constexpr int kMainMenuPage = 3;
void back_button(bool down, bool always) {
    if (down && game::menu_page() == kMainMenuPage) {
        static bool logged = false;
        if (!logged) { logged = true; log("controller: B / Start ignored on the main menu (Escape would quit)\n"); }
        return;
    }
    nav(VK_ESCAPE_, down, always);
}
// The startup ENTER YOUR NAME screen (page 15, per frame 0x487bb0) has its own letter grid: 28 items,
// 7 per row (A-Z, then a delete arrow (26) and OK (27)), highlight at 0x5f647c, moved by the arrows
// (left / right +-1, up / down +-7, wrapping). Space presses the highlighted item (types the letter,
// deletes, or confirms on OK once a letter is typed), Enter confirms the name at once (with a letter
// typed), Backspace deletes the last letter, A-Z type directly; the mouse highlights the nearest item
// and a click presses it. A as Enter confirmed the name instead of typing (owner, 3DS): there A is
// Space, B is Backspace (the page has no way back) and Start is Enter. The D-pad / stick stay arrows.
// The key a button pressed is the one released, even if the page changed in between.
// The page opens with the highlight on OK (a name is always there: the last player's, "DSI" on a first
// run), so the first A would take that name, as the owner found. With a controller the highlight starts
// on A instead (in the first second of the page: its setup may come a frame after the page number); Start,
// or A on OK, takes the name.
// The game's Backspace also moves the highlight to the delete arrow (26); B, a quick fix while typing on
// the grid, keeps it where it was (put back once the game has taken the key).
uint32_t name_held[SDL_GAMEPAD_BUTTON_COUNT];
int name_keep_highlight = -1;
size_t name_keep_len = 0;
uint64_t name_keep_until = 0;
void name_screen_tick() {
    static bool was = false, done = false;
    static uint64_t since = 0;
    const bool on = game::name_entry_active();
    if (name_keep_highlight >= 0) {
        if (!on || SDL_GetTicks() > name_keep_until) name_keep_highlight = -1;
        else if (game::name_text().size() < name_keep_len) {
            if (game::name_highlight() == 26) game::set_name_highlight(name_keep_highlight);
            name_keep_highlight = -1;
        }
    }
    if (on && !was) since = SDL_GetTicks(), done = false;
    was = on;
    if (!on || done || SDL_GetTicks() - since > 1000 || !settings::get().controller_menus) return;
    if (!SDL_HasGamepad()) return;   // keyboard / mouse players keep the game's start on OK
    if (game::name_highlight_from_ok_to_letters()) {
        done = true;
        log("controller: name screen highlight from OK to A (\"%s\" so far)\n", game::name_text().c_str());
    }
}
bool name_screen_button(int button, bool down) {
    if (button < 0 || button >= SDL_GAMEPAD_BUTTON_COUNT) return false;
    if (!down) {
        const uint32_t vk = name_held[button];
        if (!vk) return false;
        name_held[button] = 0;
        nav(vk, false, true);
        return true;
    }
    if (!game::name_entry_active()) return false;
    uint32_t vk = 0;
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: vk = VK_SPACE_; break;
    case SDL_GAMEPAD_BUTTON_EAST: vk = VK_BACK_; break;
    case SDL_GAMEPAD_BUTTON_START: vk = VK_RETURN_; break;
    default: return false;
    }
    static const bool log_input = getenv("MOTORACER_INPUT_LOG") != nullptr;
    if (log_input) log("controller: name screen %s (\"%s\" so far)\n", vk == VK_SPACE_ ? "presses the highlighted item (Space)" : vk == VK_BACK_ ? "deletes (Backspace)" : "confirms (Enter)", game::name_text().c_str());
    if (vk == VK_BACK_ && !game::name_text().empty()) {
        name_keep_highlight = game::name_highlight();
        name_keep_len = game::name_text().size();
        name_keep_until = SDL_GetTicks() + 1000;
    }
    name_held[button] = vk;
    nav(vk, true, true);
    return true;
}
}  // namespace

void controller_event(const SDL_Event &e) {
    if (initials_event(e)) return;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
        bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (down && !game::speedometer_button() && game::menu_select_button()) return;   // 3DS: bottom-screen style
        if (!down || game::speedometer_button()) nav(VK_F7_, down, true);
        return;
    }
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        e.gbutton.button == SDL_GAMEPAD_BUTTON_NORTH) {
        bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (down && game::name_entry_active()) { system_keyboard_request(false); return; }
        if (down && game::lobby_chat_available()) { chat_keyboard_request(); return; }
        if (!down || game::rear_view_button()) {
            static const bool log_input = getenv("MOTORACER_INPUT_LOG") != nullptr;
            if (log_input && down != nav_down[VK_TAB_]) log("controller: rear view %s (Y -> Tab)\n", down ? "on" : "off");
            nav(VK_TAB_, down, true);
        }
        return;
    }
    if (!settings::get().controller_menus) return;
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        bool down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (name_screen_button(e.gbutton.button, down)) return;
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: nav(VK_LEFT_, down); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: nav(VK_RIGHT_, down); break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: nav(VK_UP_, down); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: nav(VK_DOWN_, down); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: nav(VK_RETURN_, down); break;
        case SDL_GAMEPAD_BUTTON_EAST: back_button(down, false); break;
        case SDL_GAMEPAD_BUTTON_START: back_button(down, true); break;
        case SDL_GAMEPAD_BUTTON_WEST: if (down) game::menu_button('X'); break;   // page buttons (menu_nav.cpp)
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: if (down) game::menu_button('L'); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: if (down) game::menu_button('R'); break;
        default: break;
        }
    } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
               (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)) {
        int v = e.gaxis.value;
        int neg = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? 0 : 1, pos = neg + 2;
        uint32_t vneg = neg == 0 ? VK_LEFT_ : VK_UP_, vpos = neg == 0 ? VK_RIGHT_ : VK_DOWN_;
        // hysteresis: press beyond 60%, release below 30%
        bool want_neg = stick_dir[neg] ? v < -10000 : v < -20000;
        bool want_pos = stick_dir[pos] ? v > 10000 : v > 20000;
        if (want_neg != stick_dir[neg]) { stick_dir[neg] = want_neg; nav(vneg, want_neg); }
        if (want_pos != stick_dir[pos]) { stick_dir[pos] = want_pos; nav(vpos, want_pos); }
    }
}

// Developer aid for unattended testing: MOTORACER_AUTOKEYS="3000 ENTER 500 DOWN +UP 2000 -UP"
// waits (numbers, ms) and taps / presses (+) / releases (-) keys: ENTER ESC UP DOWN LEFT RIGHT
// SPACE F1..F12 or a single letter/digit. Taps are held for 80 ms.
namespace {
void autokeys_tick() {
    static const char *spec = getenv("MOTORACER_AUTOKEYS");
    static size_t pos = 0;
    static uint64_t next = 0;
    static uint32_t tapped = 0;
    static int tapped_pad = -1;
    if (!spec || !main_window) return;
    uint64_t now = SDL_GetTicks();
    if (!next) next = now;
    if (now < next) return;
    if (tapped) { inject_key(tapped, nav_scancode(tapped), false); tapped = 0; }
    if (tapped_pad >= 0) {   // release of a PAD: tap
        SDL_Event ev{};
        ev.gbutton.type = SDL_EVENT_GAMEPAD_BUTTON_UP;
        ev.gbutton.button = static_cast<Uint8>(tapped_pad);
        SDL_PushEvent(&ev);
        tapped_pad = -1;
    }
    while (spec[pos] == ' ') pos++;
    if (!spec[pos]) return;
    size_t end = pos;
    while (spec[end] && spec[end] != ' ') end++;
    std::string tok(spec + pos, end - pos);
    pos = end;
    if (isdigit(static_cast<unsigned char>(tok[0]))) { next = now + strtoull(tok.c_str(), nullptr, 10); return; }
    // PAD:A / B / X / Y / UP / DOWN / LEFT / RIGHT / START / BACK / LB / RB taps a gamepad button as an
    // event (the runtime's menu mapping; the game's own joystick polling reads the device state)
    if (tok.rfind("PAD:", 0) == 0) {
        static const std::pair<const char *, SDL_GamepadButton> pads[] = {
            {"A", SDL_GAMEPAD_BUTTON_SOUTH}, {"B", SDL_GAMEPAD_BUTTON_EAST}, {"X", SDL_GAMEPAD_BUTTON_WEST},
            {"Y", SDL_GAMEPAD_BUTTON_NORTH}, {"UP", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"DOWN", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
            {"LEFT", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"RIGHT", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
            {"START", SDL_GAMEPAD_BUTTON_START}, {"BACK", SDL_GAMEPAD_BUTTON_BACK},
            {"LB", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {"RB", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}};
        for (auto &[n, b] : pads)
            if (tok.substr(4) == n) {
                SDL_Event ev{};
                ev.gbutton.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                ev.gbutton.button = static_cast<Uint8>(b);
                ev.gbutton.down = true;
                SDL_PushEvent(&ev);
                tapped_pad = b;
                log("autokeys: %s\n", tok.c_str());
            }
        next = now + 80;
        return;
    }
    // MOUSE:fx,fy moves the mouse to a fraction of the window's client area (points)
    if (tok.rfind("MOUSE:", 0) == 0) {
        float fx = 0, fy = 0;
        int ww = 0, wh = 0;
        SDL_Window *w = host::sdl_window;
        if (w && sscanf(tok.c_str() + 6, "%f,%f", &fx, &fy) == 2 && SDL_GetWindowSize(w, &ww, &wh)) {
            SDL_Event ev{};
            ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.windowID = SDL_GetWindowID(w);
            ev.motion.x = fx * ww;
            ev.motion.y = fy * wh;
            SDL_PushEvent(&ev);
            log("autokeys: mouse %.1f,%.1f (window %dx%d)\n", ev.motion.x, ev.motion.y, ww, wh);
        }
        next = now + 80;
        return;
    }
    char mode = 0;
    if (tok[0] == '+' || tok[0] == '-') { mode = tok[0]; tok.erase(0, 1); }
    static const std::pair<const char *, uint32_t> names[] = {
        {"ENTER", VK_RETURN_}, {"ESC", VK_ESCAPE_}, {"UP", VK_UP_}, {"DOWN", VK_DOWN_},
        {"LEFT", VK_LEFT_},    {"RIGHT", VK_RIGHT_}, {"SPACE", 0x20}, {"BACKSPACE", 0x08}, {"SHIFT", 0x10}, {"CTRL", 0x11}};
    uint32_t vk = tok.size() == 1 ? static_cast<uint32_t>(toupper(tok[0])) : 0;
    if (tok.size() >= 2 && tok[0] == 'F' && isdigit(static_cast<unsigned char>(tok[1]))) {
        int n = atoi(tok.c_str() + 1);
        if (n >= 1 && n <= 12) vk = VK_F1_ + static_cast<uint32_t>(n - 1);
    }
    for (auto &[n, v] : names) if (tok == n) vk = v;
    if (!vk) { log("autokeys: unknown key '%s'\n", tok.c_str()); return; }
    log("autokeys: %c%s\n", mode ? mode : ' ', tok.c_str());
    inject_key(vk, nav_scancode(vk), mode != '-');
    if (!mode) tapped = vk;
    next = now + 80;
}
}  // namespace

// Auto-repeat for a held direction (like keyboard typematic): 400 ms delay, then every 120 ms.
void controller_tick() {
    autokeys_tick();
    send_queued_chars();
    system_keyboard_tick();
    name_screen_tick();
    if (!held_vk || !nav_down[held_vk]) return;
    uint64_t now = SDL_GetTicks();
    if (now - held_since > 400 && now - last_repeat > 120) {
        last_repeat = now;
        if (!game_reads_pad()) merged_key(FROM_PAD, held_vk, nav_scancode(held_vk), true, true);
    }
}

uint32_t key_state(uint32_t vk) {
    if (vk >= 256) return 0;
    return (vk_down[vk] ? 0xFF80u : 0) | vk_toggle[vk];
}

uint32_t pc_scancode(SDL_Scancode sc) {
    static const uint8_t letters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return letters[sc - SDL_SCANCODE_A];
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) return 0x02 + (sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F10) return 0x3B + (sc - SDL_SCANCODE_F1);
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x1C;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x1D;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F11: return 0x57;
    case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_HOME: return 0x47;
    case SDL_SCANCODE_UP: return 0x48;
    case SDL_SCANCODE_PAGEUP: return 0x49;
    case SDL_SCANCODE_LEFT: return 0x4B;
    case SDL_SCANCODE_RIGHT: return 0x4D;
    case SDL_SCANCODE_END: return 0x4F;
    case SDL_SCANCODE_DOWN: return 0x50;
    case SDL_SCANCODE_PAGEDOWN: return 0x51;
    case SDL_SCANCODE_INSERT: return 0x52;
    case SDL_SCANCODE_DELETE: return 0x53;
    default: return 0;
    }
}

}  // namespace w32
