# Building the Nintendo 3DS version

One script turns the GOG installer into a folder for the 3DS's SD card. It runs on Linux and macOS
(on Windows: in WSL). Port details and history: [30-3ds-port.md](../notes/30-3ds-port.md).

> The 3DS port is in development: see the notes for what works today.

## What you need
- The GOG offline installer `setup_moto_racer_2.1.0.11.exe` (GOG › Moto Racer › Download offline backup
  game installers). The script looks for it in your Downloads folder.
- A 3DS, 2DS, New 3DS or New 2DS XL with custom firmware ([Luma3DS](https://3ds.hacks.guide)) and the
  Homebrew Launcher. A New 3DS / New 2DS XL is recommended (faster CPU, more memory).
- `sdmc:/3ds/dspfirm.cdc` on the SD card for sound: run [DSP1](https://github.com/zoogie/DSP1/releases)
  once on the console (the 3ds.hacks.guide setup does this). Without it the game runs silently.
- [podman](https://podman.io) or [Docker](https://www.docker.com): the 3DS toolchain (devkitARM) runs in a
  container, so nothing else needs to be installed. Fedora: `sudo dnf install podman`; Debian / Ubuntu:
  `sudo apt install podman`; macOS: `brew install podman && podman machine init && podman machine start`.
  (Developers with devkitPro installed can set `DEVKITPRO` instead, see below.)
- About 4 GB free on the computer while building (the toolchain container is ~2 GB), 130 MB on the SD
  card (450 MB with `N3DS_MUSIC=wav`, see the options).

## Build
Get the source (`git clone https://github.com/segovia-no/MotoRacerRecomp.git`, or Code › Download ZIP).
In a terminal in the source folder:
```sh
./setup.sh --3ds ~/Downloads/setup_moto_racer_2.1.0.11.exe
```

The first run downloads the toolchain container (devkitARM, ~1.5 GB, once) and recompiles `game.EXE`
for the 3DS: several minutes. Later runs (after a `git pull`) only rebuild what changed; no argument is
needed once the game is unpacked.

## Install on the 3DS
Copy the folder **`build/3ds-sd/3ds`** to the root of the SD card (merge it with the `3ds` folder
there). The card then has:
```
3ds/MotoRacer/MotoRacer.3dsx      the game program
3ds/MotoRacer/game/               your game files (game.EXE, data/, the CD music)
```
Start the Homebrew Launcher and choose **Moto Racer**. (Following 3ds.hacks.guide, the Homebrew
Launcher opens from the Download Play application; the guide's "Homebrew Launcher" page explains how.)

The game writes its settings (`game/motoracer.ini`), championship saves (`game/data/`) and a log
(`3ds/MotoRacer/motoracer.log`) next to it on the SD card. To keep them when you install a new build,
copy only `MotoRacer.3dsx`, or merge the folders without overwriting.

### Installable title (optional)
`N3DS_CIA=1 ./setup.sh --3ds` also makes **`build/3ds-sd/cias/MotoRacer.cia`**: Moto Racer as a HOME
Menu icon of its own, with a banner (the game's title logo and a superbike, drawn from your game's
own logo and 3D model at build time) that calls out the announcer's "Let's go!" from your game's
sound bank when you select it.
Install it with FBI; it still reads the game from `3ds/MotoRacer/game`, so copy that folder as well.
On a New 3DS / New 2DS XL the installed title asks for the larger memory mode (124 MB) and the 804 MHz
clock by itself. Its title ID is `000400000F7D4C00`; uninstall it in System Settings › Data Management.
(Linux x86-64 only: the CIA tools, makerom and bannertool, are downloaded on first use — pinned
versions, checksum-verified — into `build/cia-tools`.)

## Controls
| 3DS | Race | Menus |
|---|---|---|
| A | accelerate | confirm |
| B | brake | back |
| ZR / ZL (New 3DS) | accelerate / brake (same as A / B) | — |
| Circle Pad / D-pad | steer | move |
| R / L | gear up / down (manual gears) | Select race: laps + / − |
| X | stunts / turbo | Choose bike: automatic / manual gears; Select race: TIME ATTACK on / off; Play Link games: refresh the list |
| Y (hold) | rear view (look back) | Play Link lobby: type a message |
| Start | pause | back |
| Select | speedometer on / off | — |
| HOME | HOME Menu (the game is suspended; closing it from there ends the game) | |

In the menus the D-pad moves the highlight and A presses it. A page opens with the highlight on its
main button (Continue, Start, Single Race, ...), never on Back. On **Select race** (Practice / Single
Race) Down from Back reaches the laps − / + and TIME ATTACK buttons, and on **Choose bike** Down from
Back reaches A-T (automatic) and M-T (manual); Left / Right move along that row, Up leaves it
(elsewhere on those pages Left / Right change the track / bike). The buttons in the table do the same
in one press; the 3DS shows them in the page's header.

The layout is fixed: Options › **config** (next to CONTROLLER, which reads "3DS" and cannot be changed)
shows the race buttons in 3DS terms, with Start / Select / Y listed below them; nothing there can be
rebound (B or Start goes back). The layout is put back at every start, whatever the saved options
say (also after rebinding with an older build), without touching the other options.

Typing: when a race earns a place in the TOP 5, the 3DS keyboard opens for your initials (up to 3
letters or digits); Y opens it again, and without it the D-pad works too (up / down picks a letter,
right or A keeps it, left or B deletes, Start confirms). On the ENTER YOUR NAME screen at the start
(up to 8 letters; it starts with the last name used, "DSI" the first time):

| Button | ENTER YOUR NAME |
|---|---|
| D-pad / Circle Pad | move the highlight over the letters (it starts on A) |
| A | type the highlighted letter; on ← delete the last letter; on ↵ (OK) take the name |
| B | delete the last letter (the highlight stays where it is) |
| Start | take the name |
| Y | type the name on the 3DS keyboard instead |

## Play Link: two consoles over local wireless
Two 3DS consoles in the same room can race each other (no internet, no access point: the consoles talk
directly). Each console needs this build and its own copy of the game files.
1. Make sure the wireless is on (the switch / Home Menu setting; not in Sleep or flight mode).
2. On both: main menu › **Play Link** (A): the games page opens (the 3DS has one connection, local
   wireless, so its choice page is skipped; B there goes back to the main menu).
3. Console 1: the cursor is on **New game**: press A. You are the host; the lobby opens.
4. Console 2: wait a second or two until the host's game shows in the **Games** list (its riders show
   on the right); the cursor is on **Join**: press A. The list refreshes itself every second (a game
   that closed goes within a few seconds); **X** refreshes it at once.
5. Console 2: the cursor is on **Validate**: press A when ready (the rider's light turns on).
6. Console 1: once every rider is ready, **Start** appears and the cursor moves to it: press A.

In these menus the D-pad moves the highlight between everything on the page (Games list rows, the
track / laps / features arrows, rider rows, the buttons) and A presses it, as a click would. B is Back
/ Disconnect. In the lobby, **Y** opens the keyboard: the message shows next to your name on every
console (a new message replaces it). While a game is open the console does not go to sleep when you
close it (that would end the wireless link). If a console is switched off, its wireless is switched off or
it goes out of range, the others carry on without it: at once when the system reports it, else after
about 10 seconds; if it was the host, the game says "you are the new server" and the race goes on.

(Play Link is part of the 3DS build by default. A build folder made before it was can still have it
off: `rm -rf build/3ds` and run the script again.)

## What the script does
1. Checks for podman or docker (or the devkitPro in `DEVKITPRO`) and builds the toolchain image from
   `scripts/3ds/Containerfile` once: devkitARM with libctru and citro3d, innoextract, ffmpeg, and the
   recompiler's Python (pefile, capstone, Pillow).
2. Unpacks the installer to the desktop version's game folder (`~/.local/share/MotoRacerRecomp/game`,
   `~/Library/Application Support/MotoRacerRecomp/game`; `GAME_DIR` to change it) with innoextract (the
   container's when your system has none). An existing install is reused, with your settings and best
   times.
3. Configures and builds `build/3ds` (`scripts/3ds/build.sh`, devkitPro's `3DS.cmake`). The HOME Menu
   icon is the game's own Windows icon (the "M" on a checkered flag), taken out of your `game.EXE` at
   build time (`scripts/3ds/home_assets.py`).
4. Packages `build/3ds-sd/3ds/MotoRacer` (`scripts/3ds/package.sh`): the program, the game files
   without the Windows launcher, GOG's support files and the readmes, the CD tracks, and 3DS settings
   in `motoracer.ini` (`scripts/3ds/settings.ini`: draw distance 1, the original).

Options (environment variables before `./setup.sh --3ds`):

| | |
|---|---|
| `OUT=<dir>` | where the SD-card folder goes (default `build/3ds-sd`) |
| `GAME_DIR=<dir>` | the unpacked game |
| `CONTAINER=docker` | use Docker when both podman and Docker are installed |
| `DEVKITPRO=/opt/devkitpro` | build with an installed devkitPro (`3ds-dev`) instead of the container; then cmake, ninja (or make), innoextract and Python 3 are needed |
| `N3DS_MUSIC=ogg` | the CD music as Ogg Vorbis (default, 31 MB) |
| `N3DS_MUSIC=wav` | the CD music as the original WAVs (345 MB; no decoding, lighter on an old 3DS) |
| `N3DS_MUSIC=none` | no CD music |
| `N3DS_CIA=1` | also the installable `.cia` |
| `N3DS_BANNER_SOUND=<sample>` | `.cia` banner sound: another announcer line of `data/SFX.BKF`, by name or number (default `LETSGO`; e.g. `GO`, `YEEHAAA`, `WELLDONE`, `TITLE`; list them with `python3 -I scripts/3ds/home_assets.py sounds <game dir>`), `cd` for a few seconds of CD track 02 (`N3DS_BANNER_TRACK=NN`, `N3DS_BANNER_AT=<s>`), `none` for silence |
| `N3DS_BANNER_ART=<art>` | `.cia` banner picture: `bike` (default: the title logo and the superbike), `bike=ktm` (or `ktmpkt`, `speedpkt`: another bike), `plain` (the game's Windows icon on a dark band) |
| `N3DS_BANNER=3d` | `.cia` **experimental 3D banner. ⚠️ DANGER: two earlier versions FROZE THE WHOLE CONSOLE on a New 3DS as soon as the title was highlighted, and only holding POWER got out of it.** The likely cause (texture data not 128-byte aligned in the file) is fixed and the build refuses anything but the structure that has loaded on a console, but this version has not been on one yet: leave this off unless you accept another forced power-off. (The bike turns slowly under the title logo, with stereo depth; downloads pycgfx, pinned and checksum-verified; falls back to the flat banner when it cannot be made.) If it freezes: hold POWER, then boot holding START (Luma) into GodMode9 or FBI and uninstall title `000400000F7D4C00` before the HOME Menu shows it again |
| `N3DS_O3DS_MODE=80MB` | `.cia` on an Old 3DS: the larger memory mode (default 64MB; 80MB leaves the HOME Menu less memory, so some applets do not open over the game) |

## Troubleshooting
- The game does not show up in the Homebrew Launcher: the file must be `sdmc:/3ds/MotoRacer/MotoRacer.3dsx`.
- "no game.EXE" or a black screen right away: the game files must be in `sdmc:/3ds/MotoRacer/game`
  (`game.EXE` directly in that folder).
- No sound: `sdmc:/3ds/dspfirm.cdc` is missing; run DSP1 once.
- A crash leaves `sdmc:/3ds/MotoRacer/motoracer.log`: please attach it to a bug report.
- "podman or docker is needed": install one of them (above). On macOS start the podman machine first.
- The build fails: the messages above the error say why; `rm -rf build/3ds` and running the script again
  starts the build from scratch.

The SD-card folder holds your own game files and code translated from your `game.EXE`: do not share it
(see [Distribution and legal](../../README.md#distribution-and-legal)).
