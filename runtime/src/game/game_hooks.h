// Game-specific runtime behaviour (see game_hooks.cpp).
#pragma once
#include <string>

namespace game {
void frame_tick();   // once per presented frame
void patch_image();  // after load_image: changes to the game's own data (the title's subtitle)
void tracks_apply();  // tracks.cpp: the Recomp menu toggled ALL TRACKS
bool first_run();    // no first-run defaults applied yet (recomp_state.txt has no Defaults=1)
bool speedometer_button();      // a race is on and gamepad Back is free: Back sends F7 (speedometer)
bool rear_view_button();       // a race is on and gamepad Y is free: Y held sends Tab (rear view)
bool initials_entry_active();   // the end-of-race record page (9) is waiting for initials
int initials_count();           // initials typed so far (0..3)
constexpr int kInitialsMax = 3, kNameMax = 8;
bool name_entry_active();       // the startup ENTER YOUR NAME screen (page 15)
std::string name_text();        // the name on it so far (A..Z, up to kNameMax)
bool name_highlight_from_ok_to_letters();   // its grid's highlight on OK moves to A (true if it did)
int name_highlight();           // its grid's highlight: 0-25 A-Z, 26 delete, 27 OK
void set_name_highlight(int item);
int menu_page();                // the page manager's current page (-1 before it exists)
bool lobby_chat_available();    // menu_nav.cpp: the Play Link lobby (page 8) can take a chat line
void lobby_chat_send(const std::string &text);   // ... typed in for the player (printable ASCII)
void menu_tick();               // menu_nav.cpp: once per frame (MOTORACER_MENU_DUMP, dev)
bool menu_button(char b);       // menu_nav.cpp: X / L / R in the menus (page buttons: refresh, laps, toggles); true = used
// menu_nav.cpp, for the 3DS bottom screen / touch (n3ds/menu_screen.cpp): the page's clickable items on the
// page (640x480 pixels, at most `max`), the D-pad cursor among them (-1: none, or the mouse is in charge)
struct MenuBox { int x0, y0, x1, y1; bool text; };   // text: a text item (an option's value), else a button
int menu_boxes(MenuBox *out, int max, int *cursor);
// the buttons that do something on the current page: {button, what it does}
struct MenuHelp { const char *button; std::string action; };
int menu_help(MenuHelp *out, int max);
bool menu_select_button();      // Select outside races (3DS: the next bottom-screen style); true = used
bool in_race();                 // a race (or its pause menu / replay) is on screen
bool recomp_page_open();        // recomp_menu.cpp: the Options page shows the Recomp settings
int preferred_frame_width();    // width of the remembered SCREEN MODE (0 if none yet)
bool mode_169_live();           // the live 16/9 flag 0x4dc0d4 (0 in the 640x480 menus)
}
