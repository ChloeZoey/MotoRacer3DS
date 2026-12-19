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
  risk for this big program. The start of motoracer.log says it: `memory (start): New 3DS, application
  region X MB, left at start Y MB -> app heap A MB ..., linear heap L MB` (see "Platform" below; Azahar
  New 3DS: region 96 MB reported, 119.5 MB left at start, 79.5 app + 40 linear). If the .3dsx gets only
  64 MB on New 3DS and the game needs more, make the .cia the recommended way on New 3DS.
- Today: ELF text 4.4 MB, guest block ~26 MB (compact layout, 18 MB guest heap), plus textures in
  linear memory and the audio buffers.

## CD music
- `N3DS_MUSIC=wav`: the 12 WAVs as shipped (345 MB, 44.1 kHz 16-bit stereo), read by the
  same code as the desktop (`winmm_cd.cpp`). No decoding: the lighter choice for an old 3DS.
- `N3DS_MUSIC=ogg` (default since the runtime plays it, 2026-12-19): `game/NN.ogg` (Ogg Vorbis, ffmpeg
  libvorbis `-q:a 4` ≈ 128 kbps, 44.1 kHz stereo, no metadata; 31 MB for all 12) and
  `game/cdaudio.txt` with one line per track, `NN.ogg <CD frames>` (frames = WAV PCM bytes / 2352: the
  virtual disc's table of contents keeps the WAV lengths), the same file format as the PSP's MP3
  package (`scripts/psp/cd_mp3.sh`). Decoded by Tremor (libvorbisidec + libogg from devkitPro's
  portlibs, integer-only) in `runtime/src/n3ds/ogg_3ds.cpp` (`host::open_ogg_track`); `winmm_cd.cpp`
  picks the decoder by extension (`host::open_compressed_track`: .ogg, else the PSP's MP3). A folder
  with NN.wav still plays the WAVs (looked for first).
- Measured in Azahar (emulated time, not hardware): opening a track ~90 ms (Tremor's seekable open
  reads the end of the file), then up to ~15 ms of decoding per 20 ms block on the stream's thread;
  never ran dry (the CD stream queues 240 ms). On hardware: unmeasured — on a New 3DS it is core 2's
  work; on an old 3DS the CD thread is on the application core (the system core takes one thread, the
  game's sounds), so Ogg costs the game frame time there; WAV is the fallback.

## Platform (2026-12-19)
Input, audio, timing, threads, memory, system integration: `runtime/src/n3ds/sdl_3ds.cpp` (the SDL3
subset), `runtime/src/platform/n3ds.cpp` (plat::Host), `runtime/src/n3ds/ogg_3ds.cpp`.

### Input
- One SDL gamepad, "Nintendo 3DS", from `hidScanInput` on every `SDL_PollEvent` (once per drain of the
  queue) / `SDL_PumpEvents`. Buttons by label, as SDL does for Nintendo pads with labels honoured:
  A = SDL south, B east, X west, Y north — so the runtime's menu mapping (south confirms, east goes
  back) is A confirm / B back, as on every 3DS menu; joyGetPosEx buttons 1-4 = A, B, X, Y. L / R
  shoulders, Select = back (speedometer), Start, D-pad. Circle Pad = left stick (±150 → ±32767, up
  negative as SDL), C-stick (New 3DS, `irrstCstickRead`; its digital directions without ir:rst) =
  right stick, ZL / ZR (New 3DS, digital) = trigger axes 0 / 32767.
- Layout (`game_hooks.cpp` `k3dsJoy`, applied like the PSP's over the factory / Xbox bindings): A
  accelerate, B brake, Circle Pad / D-pad steer, R / L gear up / down, X stunts / turbo; Start pause,
  Select speedometer. ZR / ZL press A / B in `joyGetPosEx` (`winmm_joy.cpp`, `__3DS__`) and never move
  the Y axis, so the Circle Pad's vertical never throttles. Player guide: docs/guides/3ds-build.md.
- Touch screen: unused for now (the bottom screen is the graphics backend's: race HUD). A later option:
  taps as mouse clicks in the 640x480 menus once the backend says where the menu is drawn.
- `MOTORACER_FAKE_HID` (dev, env.txt): a script of 3DS button presses replacing the real HID state
  (`3000 A 500 +ZR 2000 -ZR CL START`: ms waits, taps, +press / -release; CL CR CU CD = Circle Pad held
  fully left / right / up / down). Exercises the real path (HID state → SDL events and gamepad state →
  menu mapping and the game's joystick polling). `MOTORACER_INPUT_LOG=1` logs every button / axis change.

### APT (HOME, sleep, power)
- `aptMainLoop()` runs at the start of every HID poll (the game thread polls events every frame and in
  its waits). The HOME Menu and sleep suspend the program inside it (libctru's APT hooks; ndsp pauses
  and resumes the DSP itself); `false` (closed from the HOME Menu, power off) logs "apt: the system
  asked the application to close" and ends through `rt::exit_process` → `exit()`, whose atexit handler
  stops the audio threads and calls `ndspExit` (libctru then ends its services).
- A long load (no event polling) delays the HOME Menu until the next poll. Unverified on hardware:
  HOME / sleep / lid close (Azahar's HOME button needs a system menu installed).

### Audio
- ndsp (DSP). `ndspInit` needs `sdmc:/3ds/dspfirm.cdc` on real hardware (dump it once with the DSP1
  homebrew); without it the log says so and the game runs silent. Azahar's HLE DSP needs a file there
  too but ignores its content (a 1 KB placeholder on the emulator's SD; not in the repository).
- One DSP channel per bound stream: S16 stereo wave buffers in linear memory (`DSP_FlushDataCache`
  before each `ndspChnWaveBufAdd`), the source rate set on the channel (the DSP resamples, polyphase),
  master volume = the device gain (`ndspSetMasterVol`). The DirectSound mixer runs at 22050 Hz as on
  the PSP (`dsound.cpp`: half the mixing; at most 16 voices mixed) — the DSP resamples it for free.
- One thread per stream pulls through the stream's get callback and refills every block the DSP has
  finished (20 ms blocks; looks every 2–5 ms): the game's sounds queue 5 blocks (100 ms latency), the
  CD music 12 (240 ms: SD reads, Ogg decoding). Cores: New 3DS core 2 for both; old 3DS the system core
  (`APT_SetAppCpuTimeLimit(30)`, one thread allowed) for the game's sounds and the application core for
  the CD. Priority 0x18 (above the game thread's 0x2f). The threads never write the log file (an SD
  write would hold up a block): the game thread logs their statistics every minute, or every 10 s when
  a channel ran dry: `audio: channel N: B blocks, ran dry D times since the last report, slowest block X
  ms of 20`; with MOTORACER_PROF also the profiler's `prof: audio: ... late` line.
- Azahar (New 3DS, emulated time): 0 dry blocks over 75 s of menus with the CD music (WAV and Ogg),
  slowest game-sound block 3 ms.

### Time
- `svcGetSystemTick` (268,111,856 Hz) since start, converted without overflow; `SDL_Delay` =
  `svcSleepThread`.

### CPU, threads, VFP
- `osSetSpeedupEnable(true)` in main (New 3DS: 804 MHz + L2). The game runs on its own thread
  (`run_on_large_stack`: 256 KB stack, application core 0, priority 0x2f, one above the main thread,
  which waits in `threadJoin`). Events, APT and the log are all on that thread.
- FPSCR: the kernel starts threads with 0x03C00000 — flush-to-zero, default NaN, all traps off, but
  rounding toward ZERO. x87 code expects round to nearest, so the game thread sets 0x03000000
  (RunFast with round to nearest: the VFP11 never traps or bounces to its support code, as the x87
  exceptions are masked in the game). Logged: `game thread started (core 0, priority 0x2f, FPSCR
  03000000 -> 03000000)` (Azahar starts threads at 0x03000000 already; hardware is expected to show
  03c00000 on the left). The audio threads keep the kernel's value (integer mixing; the float gains
  truncating is harmless).
- `MOTORACER_PROF`: the sampler is a thread on core 2 (New 3DS only; 200 µs), reading `prof_region`.

### Memory
- `__system_allocateHeaps` is replaced (n3ds.cpp): libctru's default caps the application heap at 24 MB
  when memory is plentiful — too little for the guest block. Now the linear heap gets 40 MB when
  ≥ 80 MB are left at start (New 3DS), else 20 MB (old 3DS, ~56 MB left), never more than half, and the
  application heap the rest. Guest block 21.9 MB (memalign from the application heap). Azahar New 3DS:
  app heap 79.5 MB, malloc in use 22.7 MB in the menus; linear 40 MB, 39.95 MB free with stub graphics.
  Old 3DS estimate: ~36 MB app heap for ~23 MB used in menus; races add more — unmeasured.
- Logged at start and every minute: `memory (start|running): ...`.

### Log
- `motoracer.log` on the SD, fully buffered (16 KB) and flushed like the PSP's: the first 300 lines each,
  then at most once a second (by a line or every presented frame) and before a FATAL; libctru's SD
  writes are committed as they happen, so a flush is enough (no close / reopen).
  `MOTORACER_LOG_SYNC=1`: every line.

### Open (platform)
- Hardware: dspfirm.cdc requirement, HOME / sleep / power-off paths, FPSCR value, the .3dsx's memory on
  New / old 3DS, Ogg decoding cost, C-stick through ir:rst, old 3DS system-core thread.
- Crash handler: `threadOnException` on the game thread (n3ds.cpp) logs "CPU exception" + the runtime's FATAL state; untested (needs a deliberate fault), and Luma3DS only passes exceptions on when no debugger is attached.
