# MotoRacer3DS

[![License: MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)
![Platform: Nintendo 3DS](https://img.shields.io/badge/platform-Nintendo%203DS-red)

An unofficial, AI-assisted Nintendo 3DS port of **Moto Racer** (Delphine Software, 1997), built on the
[Moto Racer Recomp](https://github.com/segovia-no/MotoRacerRecomp) static recompilation.

> **No game is included.** This repository holds only the recompiler, the runtime and the build
> scripts. You need your own copy of *Moto Racer* from [GOG](https://www.gog.com/game/moto_racer)
> (the offline installer `setup_moto_racer_2.1.0.11.exe`). The game code and data are translated and
> unpacked from that installer on your own computer when you build.

## Features on the 3DS
- **60 fps races on New 3DS / New 2DS XL.** The game logic keeps its original 30 Hz step. Every
  displayed frame is drawn in between steps, and replays stay identical to the race. Rendering
  runs on its own thread on the New 3DS's extra core.
- **Stereoscopic 3D** in races, replays and menus. The depth is tuned for the chase and cockpit views,
  trackside replay cameras, menu cards and the 3D bikes.
- **Bottom-screen HUD:**
  - the speedometer, rev counter, lap times, time and position move to the touch screen, around a live track map;
  - the top screen shows only the race.
- **Menus playable with buttons or touch.** Three styles you can switch with Select:
  - *Mirror:* the menu is shown on the bottom screen, and you tap anything;
  - *Touch panel:* the page's buttons become large touch tiles;
  - *Buttons:* the bottom screen lists what each button does.

  The system keyboard is used for typing.
- **Play Link over local wireless.** The game's own network play runs over the 3DS's local
  wireless (UDS), for races between consoles.
- **3DS controls** throughout: Circle Pad or D-pad steering, A / ZR to accelerate, R / L for manual gears.
- **Optional installable title (.cia).** It gets its own HOME Menu icon, taken from the game's
  original icon. Its banner is built from your copy's logo and bike model, with the announcer's voice.
- **Old 3DS / 2DS supported.** They run at a lower frame rate.

## Requirements
- A 3DS family console with custom firmware ([Luma3DS](https://3ds.hacks.guide)) and the Homebrew
  Launcher. A **New 3DS / New 2DS XL** is recommended.
- `sdmc:/3ds/dspfirm.cdc` on the SD card for sound. Run [DSP1](https://github.com/zoogie/DSP1/releases) once to make it.
- A Linux or macOS computer (Windows: WSL) with [podman](https://podman.io) or
  [Docker](https://www.docker.com). The devkitARM toolchain runs in a container.
- The GOG offline installer of Moto Racer, in your Downloads folder.

## Quick start
```sh
git clone https://github.com/ChloeZoey/MotoRacer3DS.git
cd MotoRacer3DS
./setup.sh --3ds ~/Downloads/setup_moto_racer_2.1.0.11.exe
```
1. Copy `build/3ds-sd/3ds` to the root of your SD card.
2. Start **Moto Racer** from the Homebrew Launcher.

To also get an installable title, run `N3DS_CIA=1 ./setup.sh --3ds`. The CIA is written to
`build/3ds-sd/cias/MotoRacer.cia`. Install it with FBI.

The full guide covers controls, Play Link, options and troubleshooting:
**[docs/guides/3ds-build.md](docs/guides/3ds-build.md)**.

## How it works
Moto Racer Recomp translates the original Windows executable, instruction by instruction, into C.
That C is linked against a runtime that re-implements the parts of Windows, DirectDraw/Direct3D,
DirectSound, DirectPlay and CD audio that the game uses. No emulator is involved.

This port adds a 3DS runtime layer on top:
- `runtime/src/n3ds/`:
  - Direct3D on citro3d;
  - the stereo 3D and the two-screen layout;
  - audio through the DSP;
  - input, touch and the software keyboard;
  - local wireless for Play Link.
- `scripts/3ds/`:
  - the build;
  - the CIA packaging;
  - emulator and QA test scripts.

Technical notes:
- [docs/notes/30-3ds-port.md](docs/notes/30-3ds-port.md): the 3DS port;
- [docs/notes/31-link-multiplayer.md](docs/notes/31-link-multiplayer.md): Play Link;
- [docs/qa/3ds-checklist.md](docs/qa/3ds-checklist.md): the QA checklist;
- [docs/README.md](docs/README.md): the index of all notes.

The desktop (macOS, Windows, Linux, Steam Deck) and PSP code from the upstream project is still in the
tree. For those builds, see the upstream project.

## Status
The port is playable from start to finish on real New 3DS hardware.
- **Untested:** Play Link between two real consoles.
- **Opt-in:** the 3D (animated) HOME Menu banner. Some 3D banner layouts froze the HOME Menu, so the
  default CIA uses a flat banner. See the guide.

Bug reports are welcome. Please include `sdmc:/3ds/MotoRacer/motoracer.log`.

## Contributing
See [CONTRIBUTING.md](CONTRIBUTING.md). The main rule: **never commit game files or anything made from
them.** That covers `game.EXE`, the data files, CD tracks, generated C, built binaries, `.3dsx` / `.cia`
files and screenshots.

## Credits
- [Moto Racer Recomp](https://github.com/segovia-no/MotoRacerRecomp) by Diego Segovia: the
  recompiler, the runtime and the desktop and PSP ports this work is based on.
- [devkitPro](https://devkitpro.org) (devkitARM, libctru, citro3d).
- [makerom](https://github.com/3DSGuy/Project_CTR), [bannertool](https://github.com/Steveice10/bannertool)
  and [pycgfx](https://github.com/skyfloogle/pycgfx) for CIA packaging.
- [Claude](https://claude.com/claude-code) (Anthropic): this port was written largely by Claude, an AI model, working under the project owner's direction and testing on real hardware. The commits it co-wrote carry a `Co-Authored-By: Claude` line.

## Legal
This is an unofficial fan project for preservation and interoperability. It is not affiliated with or
endorsed by Delphine Software, the rights holders of Moto Racer, GOG or Nintendo. "Moto Racer" and
"Nintendo 3DS" are trademarks of their respective owners.

The recompiler, runtime, scripts and documentation are released under the [MIT License](LICENSE). The
license does not cover Moto Racer itself or anything generated from it. The files a build produces
contain code and data from your copy of the game and must **not** be redistributed:
- `build/`, including the generated C;
- `MotoRacer.3dsx` and `MotoRacer.cia`;
- the SD-card folder.
