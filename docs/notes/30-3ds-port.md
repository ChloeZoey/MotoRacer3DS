# Nintendo 3DS port (started 2026-12-18)

Owner request: a 3DS port that uses the system well — race HUD on the bottom screen, stereoscopic 3D,
smooth 60 fps gameplay. Same model as the PSP port: the player builds it from their own GOG installer;
nothing of the game is in the repository or a release.

## Target
- New 3DS / New 2DS XL first (804 MHz ARM11 MPCore x4, 2 MB L2, 124+ MB for applications); old 3DS
  (268 MHz, 64 MB) should boot and play, slower.
- PICA200 GPU through citro3d: fixed-function fragment stages (TEV), programmable vertex shader,
  textures must be in linear (GPU-visible) memory or VRAM, tiled (8x8 Morton), power-of-two sizes,
  formats RGBA8 / RGB8 / RGB565 / RGBA5551 / RGBA4 / LA / L8 / A8 / ETC1 (no paletted textures).
- Screens: top 400x240 (800x240 in the "wide" mode, which is incompatible with stereo), stereo 3D via
  a left and a right image; bottom 320x240, touch.

## Decisions
- Toolchain: devkitARM in a container (`scripts/3ds/Containerfile`, `scripts/3ds/build.sh`; the
  owner prefers no host devkitPro install). CMake with devkitPro's 3DS.cmake: `NINTENDO_3DS`,
  `__3DS__`.
- Compact guest layout (`RECOMP_COMPACT_GUEST`, as the PSP) on the 32-bit host; x87 in single
  precision (`RECOMP_FPU_FLOAT`): the VFP11 runs floats about twice as fast as doubles and every native
  was verified in float on the PSP.
- No SDL port: `runtime/src/n3ds/sdl_3ds.cpp` implements the SDL3 subset the runtime calls on libctru
  (as `sdl_psp.cpp` does), SDL's headers only (pinned release, downloaded at configure time).
- The desktop's fixed 30 Hz race logic with interpolated drawing (`fixed_step.cpp`, `frame_rate.cpp`)
  is ON for the 3DS (the PSP has it off): the game logic stays at its reference 30 Hz and every 60 Hz
  frame draws the bikes / cameras blended between logic steps, which is what makes 60 fps smooth.
- Display mode: the PSP profile mechanism with a 3DS mode (`HANDHELD_W/H` in game_hooks.cpp).
- Files: `sdmc:/3ds/MotoRacer/` holds `MotoRacer.3dsx`, `game/` (the GOG files), `motoracer.log`,
  settings, and `env.txt` (dev settings, KEY=VALUE lines, like the PSP's psp_env.txt).
- Testing: Azahar (flatpak, New 3DS mode) through `scripts/3ds/emu_run.sh` (one emulator at a time,
  staged game copy on the emulator SD, screenshots, log). Emulator timing is not hardware timing.

## Status
- 2026-12-18: scaffolding builds `build/3ds/motoracer.3dsx` (stub graphics / audio / input); in
  Azahar the recompiled game boots through the CRT, Win32 setup, DirectDraw and its mode list.

## Packaging (player setup)
- `./setup.sh --3ds` → `scripts/3ds/setup.sh`: finds / unpacks the installer (innoextract from the
  container when the host has none), builds `build/3ds` in the container (podman or docker; or a local
  devkitPro with `DEVKITPRO`), then `scripts/3ds/package.sh` makes `build/3ds-sd/3ds/MotoRacer/`
  (`MotoRacer.3dsx`, `game/` without the Windows launcher, DLLs, GOG support files, readmes). Player
  guide: [3ds-build.md](../guides/3ds-build.md).
- HOME Menu icon: `scripts/3ds/home_assets.py` cuts the 48x48 icon from the GOG installer's
  `goggame-*.ico` (256 px) at build time into `build/3ds/n3ds-icon.png` (CMake custom command; needs
  Pillow in `RECOMP_PYTHON`, the container's venv has it). `MOTORACER_3DS_ICON=<png>` overrides it.
  Nothing of the game is committed.
- 3DS defaults for `motoracer.ini`: `scripts/3ds/settings.ini`, Key=value lines that package.sh sets in
  the packaged ini's `[Recomp]` section (now `DrawDistance=1`). Graphics / platform: put the keys the
  3DS should default to there.
- Optional `.cia` (`N3DS_CIA=1`, `scripts/3ds/cia.sh`, `packaging/3ds/cia.rsf`): makerom 0.18.4 and
  bannertool 1.2.0 (diasurgical), pinned and SHA-256 checked (`scripts/3ds/get_cia_tools.sh`, the
  same pins as the owner's Folio project; Linux x86-64 builds that run in the container's glibc 2.36).
  Unique ID `0xF7D4C` (title ID `000400000F7D4C00`). Banner: the game icon on a dark band (256x128)
  and a 2.9 s excerpt of CD track 02 (mono 22.05 kHz), both made from the player's files.
  The ELF is stripped first (RelWithDebInfo); the .cia is ~2.8 MB. No RomFS.

## Memory: .3dsx vs .cia
- A `.cia` declares its memory: `SystemModeExt: 124MB` gives 124 MB on New 3DS (with `CpuSpeed: 804MHz`,
  `EnableL2Cache`); on Old 3DS `SystemMode: 64MB` (retail) by default, `N3DS_O3DS_MODE=80MB` for the
  development layout (more for the game, less for the HOME Menu's applets). "178MB" / "96MB" are dev
  modes that break HOME Menu features: not offered by default.
- A `.3dsx` run from the Homebrew Launcher gets the memory of the title the launcher runs in (Luma3DS:
  Download Play by default, or whatever title "Switch the hb. title to the current app" picked).
  Whether that is 64 or 124 MB on a New 3DS depends on Luma3DS's handling of that title, so it is a
  risk for this big program: **TODO (platform)** log `osGetMemRegionSize(MEMREGION_APPLICATION)` and
  `osGetMemRegionFree` at start; if the .3dsx gets only 64 MB on New 3DS and the game needs more, make
  the .cia the recommended way on New 3DS (the guide then says so).
- Today: ELF text 4.4 MB, guest block ~26 MB (compact layout, 18 MB guest heap), plus textures in
  linear memory and the audio buffers.

## CD music
- `N3DS_MUSIC=wav` (default): the 12 WAVs as shipped (345 MB, 44.1 kHz 16-bit stereo), read by the
  same code as the desktop (`winmm_cd.cpp`).
- `N3DS_MUSIC=ogg` (off by default until the runtime plays it): `game/NN.ogg` (Ogg Vorbis, ffmpeg
  libvorbis `-q:a 4` ≈ 128 kbps, 44.1 kHz stereo, no metadata; 31 MB for all 12) and
  `game/cdaudio.txt` with one line per track, `NN.ogg <CD frames>` (frames = WAV PCM bytes / 2352: the
  virtual disc's table of contents keeps the WAV lengths), the same file format as the PSP's MP3
  package (`scripts/psp/cd_mp3.sh`). The audio side decodes them (stb_vorbis or libvorbisidec /
  tremor from devkitPro's portlibs) and then flips the default in `scripts/3ds/package.sh` to ogg.
