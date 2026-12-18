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
