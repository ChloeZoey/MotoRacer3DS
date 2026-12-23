# 3DS QA checklist

Every expected behaviour of the 3DS port that the owner reported on or that a fix promised, one line
each: what to check, how, and the expected result. Sources: docs/notes/30-3ds-port.md,
31-link-multiplayer.md, 16-frame-rate.md ("Replays with the fixed step"), 13-e2e-testing.md,
docs/guides/3ds-build.md, and the owner's feedback lists.

**How**: `auto:<scenario>` = `scripts/3ds/qa/qa.sh <scenario>` (Azahar, scripted input, exact
screenshots, log and image checks; `scripts/3ds/qa/qa.sh all` runs every one and writes a report);
`manual` = a console step for the owner (Azahar timing, audio, the HOME Menu, the real 3D screen and
two consoles are not testable by scripts). Emulator fps numbers are relative only (Azahar is not
hardware timing).

Scripts: `scripts/3ds/qa/run.sh` (one run: lock, staging from the GOG copy, early stop on a log line,
shots and hang files moved off the SD card before the lock is released, byte-identical Azahar config
backup / restore), `scripts/3ds/qa/qa.sh` (the scenarios), `scripts/3ds/qa/check.py` (log, image,
replay and CIA checks, report, contact sheet).

## Boot, intro, title, demos
| ID | Check | How | Expected |
|---|---|---|---|
| B1 | Boots to the game | auto:boot | log has `entering the game`, `citro3d ready`, `game thread started`; no `FATAL`, no hang.txt |
| B2 | Intro plays, then title | auto:boot | intro shot non-black; title page shown (`menu: page` logged) |
| B3 | Memory report at start | auto:boot | `memory (start): New 3DS` line, app heap and linear heap reported |
| B4 | Render thread on by default (New 3DS) | auto:boot | `render thread on core 2`; no `render thread off` |
| B5 | Demo replays (attract mode after the title: West Way = the desert canyon `ile02`, then Snow Ride `ile05`, ...) run | auto:demos (idle on the title ~7 min) | each demo track loads (`data\ileNN`), race frames presented, shots non-black, no FATAL |
| B6 | Desert demo (West Way) does not stutter | auto:demos (fps / late per 5 s window, relative), manual | Azahar: fps of the desert demo windows comparable to the other demo; console: smooth |
| B7 | No undefined pixels (magenta) in intro / title / menus with `MOTORACER_3DS_GARBAGE=1` | auto:garbage | no magenta pixels in any shot |

## Name screen (ENTER YOUR NAME, page 15)
| ID | Check | How | Expected |
|---|---|---|---|
| N1 | Highlight starts on A with a pad | auto:name | `controller: name screen` logged at open |
| N2 | B deletes, A types the highlighted letter, Start confirms | auto:name (FAKE_HID: B x3, A, RIGHT A, START) | name logged / main menu (page 3) reached after START, not after the first A |
| N3 | Y opens the keyboard (dev `MOTORACER_SWKBD_TEXT`) | auto:name_kbd | the given text (upper-cased, A-Z, max 8) becomes the name; page 3 |
| N4 | No letter shimmer / shake | auto:name (two shots 100 ms apart after the letters settle) + manual | letters' pixels identical between the shots (settled); console: still letters |

## Main menu and transitions
| ID | Check | How | Expected |
|---|---|---|---|
| M1 | Stereo depth consistent: pictures 8 px, cards 4 px at full slider | auto:stereo_menus (`MOTORACER_3D_FORCE=1`) | left/right eye disparity of the picture ~8 px on every page and transition; cards ~4 px |
| M2 | Raised cards in main menu | auto:stereo_menus | card disparity < picture disparity (cards in front) |
| M3 | No depth pop on transitions (bike page) | auto:stereo_menus + manual | rider disparity small (1-3 px) from its first frame; no jump between shots |
| M4 | Left and right eyes differ in stereo, equal in mono | auto:stereo_menus, auto:boot | stereo: topl != topr; mono: topr unused or equal |

## Menus by button, bottom screen, touch (docs/notes/30-3ds-port.md, "Menus: every page by button")
| ID | Check | How | Expected |
|---|---|---|---|
| T1 | Every page reachable by the pad (the D-pad reaches every clickable item; B leaves where the page has a way back) | auto:menu_styles (`MOTORACER_MENU_AUDIT=1`) | every `menu audit:` line ends `with the fill none`; Options: `B / Escape clicks its Accept button`, main menu reached; TOP 5: `page 9: A / B click its only button`, back on select race |
| T2 | Select switches the bottom-screen style on menu pages (BUTTONS / MIRROR / TOUCH PANEL), saved | auto:menu_styles + manual | `Select -> bottom screen style panel / buttons / mirror`; bottom shots: page copy (MIRROR), tiles (PANEL), button list (BUTTONS); Recomp page row BOTTOM SCREEN shows the same; after a restart the style is kept |
| T3 | MIRROR: the page on the bottom screen, a tap clicks what is under it | auto:menu_styles | bottom shot = the top's 4:3 picture; taps on Options / Solo / Link open those pages (`input: touch`, `menu: page 11 / 5 / 7`) |
| T4 | TOUCH PANEL: the page's items as tiles, a tap clicks that item | auto:menu_styles + manual | tiles in the bottom shot (main menu 4, lobby 17 + Messages); a tile tap changes the page / the lobby setting |
| T5 | Lobby text field: a tap on Messages (MIRROR) or its tile (PANEL) opens the keyboard; Y in every style | auto:menu_styles (`MOTORACER_SWKBD_TEXT`) | `(text field: keyboard)`, `lobby chat: "hello"` |
| T6 | Focus box around the D-pad's item, top screen (and the mirrored page) | auto:menu_styles (shots) + manual | yellow box on the selected item after a D-pad press; none while the stylus is in charge; stereo: at the cards' depth |
| T7 | Races keep the HUD on the bottom screen whatever the style | auto:race / tracks | race bottom shots unchanged (H1-H3) |
| T8 | Menu fps per style (Azahar, relative) | manual / `fps` run in the notes | no fps change; MIRROR on Direct3D pages: render-thread replay about +1.3 ms |

## Options
| ID | Check | How | Expected |
|---|---|---|---|
| O1 | Game Options hides D3D, SCREEN MODE, 16/9 MODE, WAVE OUTPUT | auto:options (shot + `MOTORACER_MENU_DUMP=1` cursor) | rows absent in the shot; cursor never on their items |
| O2 | Recomp page hides FRAME RATE, VSYNC, SCALING FILTER, HUD SCALE, WIDESCREEN CROP, DRAW DISTANCE, GAMEPAD IN MENUS | auto:options | rows absent in the shot |
| O3 | Navigation skips hidden rows | auto:options | MENU_DUMP cursor sequence never lands on a hidden item |
| O4 | CONTROLLER reads "3DS", cannot be changed | auto:options | shot shows 3DS; A on it changes nothing; `0x4dc11c`-driven layout unchanged |
| O5 | Forced values at load (frame rate -2, vsync, D3D, fullscreen, draw distance 1) | auto:boot | no windowed mode (`flags 11`), `render target ... 400x240 at 0,0` in races |

## Controls page
| ID | Check | How | Expected |
|---|---|---|---|
| C1 | 3DS button names (A / ZR, Circle Pad / D-Pad, START Pause, SELECT Speedometer, Y Rear view) | auto:controls (shot) + manual read | names visible in the shot |
| C2 | Read-only: presses do not rebind | auto:controls | no `controller: 3DS layout put back` at the next start; layout unchanged |
| C3 | B and Start leave the page | auto:controls | page changes back (menu page logged) after B; again after Start |

## Solo menus
| ID | Check | How | Expected |
|---|---|---|---|
| S1 | Practice mode setup reachable and operable by pad | auto:practice | practice page items selectable (cursor moves, values change), race starts |
| S2 | Bike select: transmission switch (auto / manual) | auto:bike | the transmission value changes on the bike page (shot differs / log) |
| S3 | Bike select: rider depth in stereo | auto:stereo_menus | rider in front of the picture |
| S4 | Track select: RIGHT / LEFT step through the tracks the save has opened; all 10 with `MOTORACER_UNLOCK=tracks` | auto:tracks (with the unlock) + manual | with the unlock each scripted track loads its `data\ileNN` folder. **Expected without it** (original design, not a port bug): a save that has not raced the championship offers 6 — Speed Bay, Snow Ride, West Way, Dirt Arena, Fun Fair, Sea of Sand; Rock Forest, Lost Ruins, Great Wall and Red City open one by one as the championship reaches them (a race finished in the first three opens its track, saved in LIST.BPT), or all at once with the game's cheat code ISLAND. Log: `tracks: 6 of 10 open in single races; not yet opened by the championship: …` (docs/notes/30-all-tracks.md) |

## Races (each track)
Track list order on the select-race page (RIGHT from Speed Bay): 0 Speed Bay `ile01` (seaside), 1 Snow Ride
`ile05` (snow), 2 Rock Forest `ile03`, 3 Lost Ruins `ile04`, 4 West Way `ile02` (desert canyon), 5 Great Wall
`ile06`, 6 Red City `ile08`, 7 Dirt Arena `ile09` (mud), 8 Fun Fair `ile10`, 9 Sea of Sand `ile11` (desert).

| ID | Check | How | Expected |
|---|---|---|---|
| R1 | A race runs on every track (Speed Bay, Snow Ride, Rock Forest, Lost Ruins, West Way, Great Wall, Red City, Dirt Arena, Fun Fair, Sea of Sand) | auto:tracks | race frames presented, bike speed > 0, no FATAL / `vertex pool` overflow / hang |
| R2 | Snow and mud textures correct: no black or white squares | auto:tracks (snow / dirt shots, block check) + manual look | no large uniform pure-black / pure-white 8x8 tiles in the 3D view |
| R3 | Seaside trees and the forest section: no blue lines between them | auto:tracks (Speed Bay shots) + manual (console: the forest section, also with `MOTORACER_3DS_SEAM_GROW=0` for the A/B) | no isolated sky-blue seams in green tree areas (manual verdict from shots; Azahar never showed them: the console is the test) |
| R4 | Race renders 400x240 at 0,0 (not the windowed letterbox) | auto:race | `render target ... 400x240 at 0,0` |
| R5 | LOD of other bikers looks right | manual (+ auto:race shots) | no bikes popping / wrong model at distance |
| R6 | Rear view on Y | auto:race (`+Y` ... `-Y`) | `controller: rear view on` / `off` logged; shot while held differs from before |
| R7 | Pause menu whole on the top screen, never on the bottom while it opens / closes | auto:pause | bottom-screen shots during open / closing contain no pause glyphs (HUD trace: no 8x9 glyph groups on bottom) |
| R8 | Throttle on the pad: A and ZR held make the bike race (1-lap warp race ends as with the keyboard); also in a Play Link race | auto:throttle_A, throttle_ZR, link_uds | race end within 450 fixed steps (keyboard: ~330-380); Play Link (ZR held on both, no warp, no steering): median ≥ 40 units / step (87 / 99 on 2026-12-22, 81-150 km/h; 2-3 means no throttle). A `MOTORACER_FAKE_HID` script that ends in `+ZR` holds ZR to the end (`buttons held to the end`); before 2026-12-22 it let go at once, which was the whole R8 Play Link failure |

## Bottom-screen HUD
| ID | Check | How | Expected |
|---|---|---|---|
| H1 | Lap / time top-left, best / TIME / POS top-right, gauges 1.5x bottom-right | auto:race (bottom shot) | HUD content in those corners of the bottom shot |
| H2 | Map fits without overlapping HUD boxes (incl. desert) | auto:tracks | map pixels (amber / white ribbon) not inside the HUD groups' boxes |
| H3 | No menu elements on the bottom screen at race start | auto:race (bottom shots, race frames 1-60) | only gradient + HUD + map; no menu card pixels |
| H4 | No hopping when the time blinks | auto:timeout | POS / TIME pixels identical between blink on / off shots |
| H5 | Speedometer present in race 2+, Select cycles it | auto:race2 | `speedometer: shown again` or gauges present in race 2 shots; Select toggles |
| H6 | Bottom screen black in menus, no garbage | auto:garbage | no magenta |

## Race end, replay, records
| ID | Check | How | Expected |
|---|---|---|---|
| E1 | Race end -> REPLAY prompt | auto:replay | prompt reached (race frames continue past the finish, `speedometer: hidden by the game`) |
| E2 | Replay matches the race | auto:replay (`MOTORACER_REPLAY_LOG=1`, `MOTORACER_WARP_REPLAY=1`) | `RP 0` and `RP 1` lines identical for every step up to the finish |
| E3 | Replay camera stereo not flat | auto:replay_stereo + manual | replay frames: eyes differ, scenery disparity > bike disparity; race-end credits shots (bike behind the camera, e.g. Speed Bay's sail; `MOTORACER_3D_CONV_LOG=1` logs "(behind)", conv = scene near): only the nearest object on the screen plane, the rest behind it |
| E4 | Record / initials: keyboard opens after the delay | auto:replay (`MOTORACER_SWKBD_TEXT=ab1`) | initials AB1 entered (`system keyboard` log), TOP 5 page |
| E5 | GAME OVER / continue (championship / time out) | auto:timeout | GAME OVER page reached, continue / leave works, no FATAL |

## Play Link

Two-emulator UDS and console checks are owned by the Play Link transport work; until it lands they are recorded as pending (NT).
| ID | Check | How | Expected |
|---|---|---|---|
| L1 | Play Link goes straight to the session page | auto:link | after Play Link: session page (no connection-type page), UDS init ok |
| L2 | Refresh / search on the session page (X: REFRESH in the header) | auto:link (X pressed on the games page) + shots | a refresh item exists and A on it rescans |
| L3 | Host a game (New game -> lobby) | auto:link | lobby reached, no windowed switch (`flags 11` stays) |
| L4 | Two desktop instances over UDP race each other | manual / desktop script (31-link-multiplayer.md) | both reach the race |
| L5 | Two emulators over UDS | auto:link_uds (`scripts/3ds/link_test.sh`: two Azahar instances in a private room) | host `Open (create`, join `Open (join) -> ok`, both reach `first Blt present (race)` |
| L6 | Two consoles | manual | join, lobby chat, race |
| L7 | Link transport on a mock UDS layer (client leaves / dies / radio off, host radio off / dies) | auto:uds_mock (`scripts/3ds/uds_mock/run.sh`, desktop) | all 5 scenarios run, RESULT lines with 0 out of order, the client is told it is the host when the host goes |

## Exit, stability, stereo, performance
| ID | Check | How | Expected |
|---|---|---|---|
| X1 | Exit from the main menu (D-pad to Exit, A; START there is ignored on purpose): no crash, clean log | auto:menus | `guest exited with code 0`, emulator back to its list, no FATAL / exception |
| X2 | Exit after visiting Play Link | auto:exit_link | as X1 |
| X3 | No undefined pixels with GARBAGE=1 in races (stereo too) | auto:garbage | no magenta outside the documented single seam pixels (< 0.05% of a shot) |
| X4 | Stereo off: eyes not separated; stereo on (`MOTORACER_3D_FORCE=1`) separated | auto:race / auto:garbage | mono topl==topr or unused; stereo topl != topr |
| X5 | Race fps (Azahar relative) | auto:race (`MOTORACER_GPU_STATS=1`) | fps line logged; compare with the previous QA run (no large regression) |
| X6 | No hang watchdog file, no `lost wakeups` growing without bound | every auto run | no hang.txt / render_thread_hang.txt |
| X7 | Old 3DS mode boots and races | auto:o3ds (Azahar `is_new_3ds=false`, config restored byte-identically) | `Old 3DS` memory line, sync replay, race frames |
| A1 | Music and sounds without stutter (owner: music stuttery on a recent build) | auto:demos, race, track_* (log) + manual (console listen) | no `ran dry` blocks, no DSP dropped frames in the `audio:` lines; on the console the title music, demo and race music play smoothly |

## Packaging
| ID | Check | How | Expected |
|---|---|---|---|
| P1 | .3dsx builds | auto:build | `build/3ds/motoracer.3dsx` |
| P2 | CIA builds with banner (structure) | auto:cia | cia.sh passes (DSP IO register mapping check included), NCSD/NCCH structure valid, ExeFS has `banner` (CBMD, CGFX model, BCWAV PCM16), `icon` (SMDH), title ID 000400000F7D4C00 |
| P3 | Banner shows the bike model + logo, plays "Let's go!" | manual (HOME Menu) | 3D bike and logo visible, sound plays |

## Manual console checks (owner)
Collected in the QA report: R2/R3/R5 look, N4 shake, M3 pop, B6 demo smoothness, E3 replay stereo,
L4-L6 Play Link, P3 banner, HOME / sleep / exit on hardware.
