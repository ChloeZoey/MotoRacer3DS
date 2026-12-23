// The bottom screen and the touch screen in the menus (docs/notes/30-3ds-port.md, "Menus: every page by
// button, the bottom screen and touch"). Three styles, chosen on the Recomp page (BOTTOM SCREEN) or with
// Select on any menu page, saved as MenuStyle in motoracer.ini:
//   BUTTONS: the bottom screen lists the page's buttons (A, B, X, Y, L / R, Select); touch does nothing;
//   MIRROR:  the whole menu page on the bottom screen too (320x240, the top's 4:3 picture 1:1), tapped as
//            with a mouse (the game's own hit tests), the Play Link lobby's Messages panel opens the keyboard;
//   PANEL:   the page's clickable items as large tiles (each cropped from the page's picture with a little
//            of what is around it), tapped to click that item; the lobby has a Messages tile too.
// Every style keeps the D-pad / A / B on every page and a focus box on the top screen around the item the
// D-pad selected. Races keep the HUD on the bottom screen.
#pragma once
#include <3ds.h>
#include <citro3d.h>

#include <cstdint>

#include "gfx3ds.h"

namespace n3ds_menu {

enum Style : int { BUTTONS = 0, MIRROR = 1, PANEL = 2 };

constexpr int MAX_TILES = 28, MAX_LINES = 8;
struct Box { float x0, y0, x1, y1; };
struct Tile { Box crop, dst; int item, gx, gy; };   // crop: page pixels (640x480); dst: bottom-screen pixels; item -1:
                                                  // the Messages panel; (gx, gy): where a tap points
struct Line { C3D_Tex *tex; float x, y; int chars, scale; uint32_t argb; };

// What a presented menu frame shows for the menus, taken on the game thread when the frame is recorded and
// read by whichever thread replays it.
struct Snap {
    bool menu = false;   // a menu frame (not a race)
    Style style = BUTTONS;
    int page = -1;
    float scale = 0.5f, ox = 40.f, oy = 0.f;   // page -> top screen
    uint32_t s_w = 0, s_h = 0;                 // the picture's size on the top screen (texels of its texture)
    float mk = 1.f, mox = 0.f, moy = 0.f;      // mirror: bottom = (page * scale) * mk + mo
    bool focus = false;                        // the D-pad's item (keyboard mode), page pixels
    Box focus_box{};
    int ntiles = 0, focus_tile = -1;
    Tile tiles[MAX_TILES];
    int nlines = 0;
    Line lines[MAX_LINES];
};

// Game thread, for a presented frame: race = a race frame (nothing for the menus then). scale / ox / oy:
// the page's map onto the top screen; s_w x s_h its picture there.
void snapshot(Snap &s, bool race, float scale, float ox, float oy, uint32_t s_w, uint32_t s_h);

// The focus box on the current top target (shift: the clip shift of the page's cards for this eye).
void draw_focus_top(const Snap &s, float shift);

// The bottom screen of a menu frame (current target: the bottom one, cleared): picture = the frame's
// CPU-drawn picture texture (s_w x s_h texels at its top-left), or null; mirror(arg) draws the frame's
// Direct3D commands mapped onto the bottom screen (null: the picture is the whole frame). False: nothing to
// show (the caller leaves the screen black).
bool draw_bottom(const Snap &s, C3D_Tex *picture, void (*mirror)(void *), void *arg);
bool wants_bottom(const Snap &s);   // draw_bottom would draw something

// Touch (bottom-screen pixels), game thread: the page pixel the pointer goes to; false: not a target
// (BUTTONS, races, outside the picture / the tiles).
bool touch_to_game(float x, float y, int *gx, int *gy);
// A tap on a text field (the lobby's Messages panel): true when it is one (the caller opens the keyboard).
bool touch_text_field(float x, float y);

}  // namespace n3ds_menu
