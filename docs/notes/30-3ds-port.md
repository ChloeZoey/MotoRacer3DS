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
  `__3DS__`. Pinned (2026-12-22): the image by digest (`devkitpro/devkitarm@sha256:116afba8...`, the
  index of the base the port was checked in), and configure checks libctru 2.7.0 / citro3d 1.7.1 from
  dkp-pacman's database (`$DEVKITPRO/pacman/var/lib/pacman/local/<pkg>-<ver>-<rel>`): another version
  stops the build unless `-DMOTORACER_3DS_ANY_LIBS=ON`; no database only warns. Moving the pin means
  re-checking the internals listed in "Hardware-only risks" below.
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
- HOME Menu icon: `scripts/3ds/home_assets.py` makes the 48x48 icon at build time into
  `build/3ds/n3ds-icon.png` (CMake custom command; needs Pillow and pefile in `RECOMP_PYTHON`, the
  container's venv has both) and cia.sh's SMDH from the same code. Owner's choice (2026-12-22): the
  icon Windows shows for game.EXE (the "M" on a blue / green checkered flag ellipse), not GOG's
  photo icon. game.EXE's RT_GROUP_ICON has 32x32 4/8 bpp, 16x16 4/8 bpp, 48x48 8 bpp and 32x32 1 bpp
  images (MotoRacer.exe and Motoracer.ico hold the same); the 48 px one is the same 32x20 drawing on
  a mostly empty canvas with 76 colours, the 32 px 8-bit one has 210, so the picker takes the image
  with the largest drawing, then the most colours (the 32 px), crops it and scales it to 44x28 with
  Lanczos on premultiplied alpha (1.5x nearest neighbour would be uneven), on a dark blue-grey
  gradient: the SMDH icon is RGB565 without alpha, transparent pixels would be black. The 24x24 small
  icon is made by bannertool / smdhtool from the 48 (2x2 averages; neither takes its own). Order:
  game.EXE (MotoRacer.exe), Motoracer.ico, goggame-*.ico. The `plain` 2D banner uses it too, at a
  whole-number nearest-neighbour scale (3x, 96x60). `MOTORACER_3DS_ICON=<png>` overrides the
  .3dsx icon. Nothing of the game is committed.
- 3DS defaults for `motoracer.ini`: `scripts/3ds/settings.ini`, Key=value lines that package.sh sets in
  the packaged ini's `[Recomp]` section (now `DrawDistance=1`). Graphics / platform: put the keys the
  3DS should default to there.
- Optional `.cia` (`N3DS_CIA=1`, `scripts/3ds/cia.sh`, `packaging/3ds/cia.rsf`): makerom 0.18.4 and
  bannertool 1.2.0 (diasurgical), pinned and SHA-256 checked (`scripts/3ds/get_cia_tools.sh`, the
  same pins as the owner's Folio project; Linux x86-64 builds that run in the container's glibc 2.36).
  Unique ID `0xF7D4C` (title ID `000400000F7D4C00`). Banner: a picture of the title logo and a bike
  (or a 3D scene, below) and a voice line of the announcer, all made from the player's files at build
  time (never committed).
- Banner art (`scripts/3ds/banner_scene.py`, 2026-12-22). Game formats, read from the data and checked
  by drawing them: BKF archives; RAW pictures are Image Alchemy "mhwanh" (32-byte header, BE w/h/palette
  count; 24-bit RGB or 768-byte palette + indices), black = colour key; 3DF meshes (u16 1, u16 nverts,
  float xyz, then polygons `u16 n, u16 n, u16 idx[n]`, u16 0 at the end); MAP texturing (0x200 header,
  0x80 per polygon: u16 n, two u32 u[4]/v[4] sets, the second is what the game draws with, flags at
  +0x4A: 0x200000 textured, bit 0 = page BNK00_01 instead of BNK00_00 / CORPS.RAW; else RGB555 colour
  in the top half). Bike: `SPEED.BKF` `MEDIUM\CORPS.3DF` (bike + rider already posed, metres; the
  detailed `CORPS.3DF` is in bind pose and needs `CORPS.SKL`/`.PIV`/`.ROT`, not decoded). Logo:
  `PAGES.BKF` `TITLEMR\{ELLIPSE,MOTO,RACER}.3DF` quads on `TITLEMR\BNK00_00.RAW`; that MOTO is the
  intro's motion-blurred one, the sharp one is taken from `TITLEGP\` (same lettering; its RACER has
  "GP" under it). TITLEMR's RACER is motion-blurred too; since v4 (2026-12-22) both banners take
  TITLEGP's RACER letters (rows 207-248; from row 240 on, columns 99+ are the "GP" badge and its dither
  streak and are cleared, the R's tail stays) on TITLEMR's RACER quad (`banner_scene.logo_layers`). The flat 256x128 picture (`home_assets.py banner`,
  `N3DS_BANNER_ART=bike|bike=<name>|plain`) is drawn by a small software renderer (z-buffer, nearest
  texels, 3x supersampled) and ordered-dithered to 4 bits per channel (bannertool stores RGBA4444).
  Any read error gives the old icon banner.
- 3D banner (`N3DS_BANNER=3d`, `scripts/3ds/cgfx_banner.py`; experimental, default stays 2d). The
  HOME Menu banner is a CGFX (CBMD, LZ11; the camera and shader are the HOME Menu's own: perspective
  30 degrees, at (0, 1, 44.8) looking down -z, so ~40 x 24 units at z = 0). Writer: skyfloogle/pycgfx
  (MIT Python glTF -> CGFX for banners; SPICA's Gfx writer never writes index buffers, EveryFileExplorer
  is WinForms with one texture and no alpha), pinned commit and SHA-256 in `get_cia_tools.sh` (only
  fetched with `N3DS_BANNER=3d`). Its converter is fed an in-memory glTF object model (no gltflib).
  Scene (first layout; the current one is v4 below): model `COMMON`; bone `name` = logo (placement baked into the vertices, Y-axis billboard,
  z = +2.5 so it stands out with the slider up); bone `world` = the bike (17 units long, centre
  (0, -3.9, -1)) with a looping CANM `COMMON` that turns it once in 12 s (all nine transform curves,
  rot_y linear 0..-2pi). Following the hardware-tested ClouDS Music banner and the GBAtemp 3D-banner
  guide: rigid meshes only (soft skinning froze the HOME Menu while Azahar drew it), `mesh_node_name`
  set, matte materials (no specular), textures <= 256 and not RGBA8 (broken there; v1-v3 RGBA4), CGFX <= 512 KiB
  (checked), alpha test for the colour key. bannertool packs it (`makebanner -ci`).
  **Hardware result 2026-12-22: the first layout FROZE THE WHOLE New 3DS** when the title was
  highlighted (forced power-off). That CGFX (336 KB) was compared with `scripts/3ds/cgfx_dump.py`
  against the one pycgfx banner known to work on hardware (ClouDS Music's `banner_3d/banner.cgfx`, same
  pycgfx, same post-conversion patches) and bannertool's flat template. No outright defect was found:
  no index past its vertex count, no skin streams or skinning mode, `COMMON` model and CANM, every
  `mesh_node_name` set, RGBA4 textures, `DefaultShader` references, same material / TEV / alpha test
  / animation-group / light / LUT setup, StepLinear64 linear curves of the same form as ClouDS's, CGFX
  under 512 KiB. What differed: (1) bones Scene root -> world (meshes, animated) + name, where ClouDS
  has Scene root -> COMMON -> name, world (still) -> one mesh node each (animated); (2) two meshes on
  one bone with the same SOBJ name (pycgfx names a mesh after the last material it created); (3) two
  256x256 RGBA4 textures (256 KiB) where ClouDS has 48 KiB; (4) a full turn over 720 frames (ClouDS:
  small sways over 72); (5) a mono CWAV, which 3dbrew says must be stereo ("or the model may fail to
  load"); ClouDS's is stereo (the owner's Folio CIA uses a mono one, with a flat banner). (1)-(3) and (5)
  are now changed (Scene root -> COMMON -> name, world -> body, wheels; unique mesh names; 128x128
  textures; stereo banner sound for every banner); (4) is kept. None of them is a proven cause, so the
  new 3D layout has not been handed out for a console test: 3D stays opt-in with loud warnings in
  cia.sh and the guide. Recovery: hold POWER, boot into GodMode9 / FBI (Luma: START at boot),
  uninstall `000400000F7D4C00`.
  **Hardware, later 2026-12-22: that layout (v2) and v3 load on the owner's New 3DS.** v2's logo was cut
  off at the top; v3 moved it down. Owner on v3: RACER very blurry, the bike cut off at the bottom, the
  lighting off. The HOME Menu screenshot of v2 (`HNI_0019.JPG`, 432x528: top screen unscaled at
  (16, 16)-(416, 256), bottom screen at (56, 272)) calibrated the view: the logo (19 units at z 2.5)
  measured ~204 px against 201 predicted and sat where predicted, the turning bike too, so the camera
  above is right. But the banner is only drawn on rows 29-234 (straight horizontal cuts through the
  logo and the bike's front wheel; the theme shows above and below), the status bar is above row 18,
  and the Y / camera and L+R hints cover x < 80 and x >= 320 from row 217.
  v4 (`cgfx_banner.py` constants and `layout` / `fit_bike`): the logo is one quad with its own 256x128
  texture: the whole logo composited (premultiplied, 4x, Lanczos down; alpha thresholded: the colour
  key) at the width it has on the screen (`LOGO_PX` 172 x 83), corners on pixel corners at rows 33-115,
  one texel per pixel, sampler set to nearest; the old 128x128 atlas halved RACER's 256 texels to 128
  for ~160 px. The bike: 15.5 units long (shorter in 0.25 steps if it does not fit: `bike=ktm` 13.25, `ktmpkt` 10.5,
  `speedpkt` 12.5), z -2, its height found by a search so that its lowest point
  over the whole turn (sampled every 3 degrees, all vertices) is on row 230; checked to stay below the
  logo (3 px), inside the width and clear of the hint corners, else no 3D banner. End-on it reaches
  rows 121-230, side-on 121-217. Textures (v4; v7 is RGBA4, below) RGBA5551 (`TEX_FORMAT`; 5 bits a colour, the 1-bit colour
  key), ordered-dithered, colour bled into keyed texels; pycgfx itself writes RGBA5551 correctly (its
  swizzler), but no banner of ours with it has been on a console yet; `TEX_FORMAT = 'RGBA4'` is the
  proven fallback. Paint page 128x128 (256 showed little gain in the preview), wheel part 64x64:
  104 KiB of textures, 185 KB of CGFX. Three materials / meshes (name, body, wheels; each its own
  texture). Lighting: the HOME Menu's fragment lighting with the file's light, colour = texture x
  min(1, emission + diffuse x max(0, N.L)). v1-v3 had emission and ambient 0 and pycgfx's light
  (direction (0, 0, -1), from the camera): every face not facing the camera went dark, the ones facing
  up (seat, tank, windscreen) black (the black band across the rider in the photo). The game itself
  lights nothing per vertex in 3D (its own T&L, a shade table per polygon; the textures carry the
  shading), so v4: bike emission 0.58 + diffuse 0.5 from direction (0.45, -0.55, -0.70) (from the upper
  front left), the logo emission 1 (its texture as is; diffuse 1 too, which changes nothing then but
  keeps it at 0.7 rather than black if emission were ignored). Normals: the game's polygons are
  wound one way all over (every shared edge but two runs both ways), so they are smoothed (area-weighted,
  50 degree crease); pycgfx's double-sided copy (reversed winding, negated normals) and back-face culling
  give the visible side the outward normal either way. The photo showed faces turned to the camera lit,
  so the culling and the light's sign agree. The preview (`Banner.preview`) renders that: stored
  (dithered) textures, bilinear bike / nearest logo, lighting per vertex, culled back faces, the
  covered rows greyed. Not known until a console shows it: whether the HOME Menu honours emission (the bike would be
  darker) and the light direction as stored, and RGBA5551.
  **Hardware, evening 2026-12-22: v4 FROZE THE WHOLE New 3DS again** (forced power-off). v3 -> v4
  structurally (`cgfx_dump.py` on both): textures 2 -> 3 (`Logo` 256x128, `BikePaint` 128x128,
  `BikeWheel` 64x64), RGBA4 -> RGBA5551, 64 -> 104 KiB of textures, materials 2 -> 3 (one texture each),
  MaterialAnimation members 32 -> 48; values: emission 0 -> 0.58 / 1, light direction (0, 0, -1) ->
  (0.45, -0.55, -0.70), light ambient 1 -> 0, smoothed normals, logo 12 -> 4 triangles; bones, meshes,
  shaders, TEV, LUTs, alpha test, CANM, banner sound (CWAV byte-identical) unchanged. The texture data
  offsets in the file: v2 / v3 0x12480 / 0x1a480, ClouDS 0x45f00 / 0x49f00, bannertool's flat template
  (256x128 RGBA4, every flat banner) 0x1580: all multiples of 128; v1 0x11db0 / 0x31db0 and v4
  0x12e60 / 0x22e60 / 0x2ae60: 48 and 96 mod 128. pycgfx aligns its IMAG blobs to 16 only, so v2 / v3
  were 128-aligned by luck. Vertex and index buffers are 16-aligned (not 128) in all six files, working
  or not, so they are not it. Suspects, most likely first: (1) texture data not 128-byte aligned
  (the only difference that splits all six files: loaded / froze; Nintendo's tools align texture
  images to 128); (2) RGBA5551 (only in v4; never in a banner that loaded); (3) a texture side of 256
  (v1, v4; but the flat template's 256x128 loads, so not on its own); (4) a third texture (only v4;
  ClouDS has 4 materials, 2 of them untextured, so material count alone is not it); (5) more texture
  bytes (v1 256 KiB, v4 104 KiB vs 64 / 48 KiB); (6) the material / light values and smoothed normals:
  floats into the same registers, very unlikely.
  v7 (2026-12-22): back to v3's structure, with v4's look. `write_cgfx` is pycgfx's write with each
  texture's data placed at a multiple of 128 bytes (same objects otherwise: checked, dump identical but
  for offsets, texture bytes identical). Textures as v3: `LogoWheel` and `BikePaint`, 128x128 RGBA4
  (dithered), materials `mt_logo` / `mt_paint`, meshes name / body / wheels (wheels on `mt_logo`, as v3).
  The sharp logo still fits: one texel a pixel at 172x83 in the 128x128 atlas as two pieces (left 128
  columns as is, the other 44 turned a quarter below it, a free row between; two quads), the wheel
  page's part in the 44x44 corner left over (v3 had ~58x48, v4 64x64). `mt_logo` keeps emission 1 for
  the logo, so the wheels' light (0.58 + 0.5 / 2) is baked into their texels. The light's ambient is
  pycgfx's (1, 1, 1) again (as v3; the materials' ambient is 0, so it changes nothing). v3 -> v7 in
  the dump: values only (material colours, light direction, the logo's vertices / uvs, smoothed
  normals, the world bone's position, CGFX size) and the texture offsets now 128-aligned.
  `cgfx_dump.py --proven` / `cgfx_dump.proven()` compares a CGFX with `PROVEN` (what has loaded on a
  console) and `cgfx_banner.py` refuses (flat banner) any CGFX outside it: model COMMON; at most 2
  textures, RGBA4, at most 128 a side, at most 64 KiB, data 128-aligned; at most 4 materials, one
  texture each, DefaultShader, fragment lighting flags 0; at most 4 meshes; one directional light;
  bones Scene root -> COMMON -> name (the only Y billboard), world; one skeletal CANM `COMMON`, no
  other animations; no skinning; at most 512 KiB. It accepts v3 and ClouDS and rejects v1, v4 and an
  unaligned v7.
  Proven safe on hardware: that structure (v2, v3, ClouDS), RGBA4 128x128 / 128x64, 2 textures, 2 (4)
  materials, 3 (4) meshes, 128-aligned texture data, a stereo PCM16 CWAV, rigid bone CANM over 720
  frames. Froze: v1, v4 (the shared factor: unaligned texture data). Not on a console yet: RGBA5551, a
  256-px texture in a pycgfx file, 3 textures, non-zero emission, a light direction other than
  (0, 0, -1), light ambient 0, and v7 as a whole. If v7 loads, alignment is confirmed as the likely
  cause and the others can be tried one at a time (widening `PROVEN` only after each loads).
- Banner sound: `home_assets.py sound` takes a sample out of `data/SFX.BKF` (250 RIFF WAVs: u32 count,
  44-byte entries of name[36] + offset + size; a file starting with `r` has its 0x24-byte header, its
  8-byte data chunk header and its PCM each scrambled, byte i lowered by `((0xF8 - i) << 2) & 0xFF`;
  the game's reader is `0x440d30`, the unscrambling `0x440d00`). cia.sh cuts its leading silence,
  resamples it to 22.05 kHz 16-bit stereo (mono before 2026-12-22; 3dbrew asks for 2 channels), at most 2.9 s, and bannertool makes the CWAV (PCM16). Default
  `16_BITS\VOICES\MENU\LETSGO.WAV` ("Let's go!", 1.32 s; 1.16 s in the banner): picked by name and
  envelope (two syllable bursts with a decaying tail), not by ear. `N3DS_BANNER_SOUND=<name|index>`
  picks another (16-bit copy first), `cd` the old CD-track excerpt, `none` silence; a missing sample
  gives a silent banner with a warning. Candidates (16-bit, 11025 Hz unless said):
  `GO` (58, 0.89 s, the start call), `LETSGO` (14), `YEEHAAA` (80, 2.69 s), `YEAAH` (82, 1.16 s),
  `YEEES` (81, 1.47 s), `WELLDONE` (83, 1.15 s), `WOUAOU` (84, 0.86 s), `RACECMPL` (67, 1.32 s),
  `PLAYSOLO` (11), `SELERACE` (9), `CNGRATIM` (16, 3.06 s, cut at 2.9), `MENU\TITLE` (5, 22050 Hz,
  1.70 s: the title-screen sound, two bursts, maybe "Moto Racer" or an effect, not checked).
  Checked: the CWAV in the built .cia's ExeFS banner (CBMD at 0x84) is PCM16 22050 Hz, 25512 samples,
  and holds the same PCM as the converted WAV. Not checked: hearing it on the HOME Menu (Azahar shows
  the HOME Menu only with the system files; the owner's 3DS is the test).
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
- Layout (`game_hooks.cpp` `k3dsJoy`; since 2026-12-19 fixed and put back at every start, see "Fixed
  controls" below): A
  accelerate, B brake, Circle Pad / D-pad steer, R / L gear up / down, X stunts / turbo; Start pause,
  Select speedometer, Y (held) rear view. ZR / ZL press A / B in `joyGetPosEx` (`winmm_joy.cpp`, `__3DS__`) and never move
  the Y axis, so the Circle Pad's vertical never throttles. Player guide: docs/guides/3ds-build.md.
- Rear view (owner report: no button for it): the game has no joystick action for it, only Tab
  (held: key-down 0x43147b turns the player's camera to angle pi, key-up 0x4328c7 turns it back). The
  runtime's controller mapping (`host_window.cpp`, `game::rear_view_button`) sends Tab while Y is held
  during races, on every platform, unless the player bound Y (joystick input 3) to a game action; no
  preset uses Y. Works on old 3DS (no ZL / ZR / C-stick needed). `MOTORACER_INPUT_LOG=1` logs
  `controller: rear view on / off (Y -> Tab)`. Verified in Azahar (`MOTORACER_FAKE_HID=55000 +Y 15000
  -Y` with the race autokeys): looking back at the start banner while held, the bike's back view after.
- Typed text (owner report: the record entry after a race had no proper way to type letters): the 3DS
  software keyboard applet (libctru swkbd, `n3ds::text_input` in `sdl_3ds.cpp`; the logic in
  `host_window.cpp`, "system keyboard"). Two screens take typed text:
  - record page 9 (TOP 5 after a solo race, `game::initials_entry_active`): opens by itself 2.3 s after
    the page starts wanting initials (none typed yet; was 0.7 s, which covered the TOP 5 page before it
    had finished showing — owner, hardware; `MOTORACER_SWKBD_DELAY=<ms>` dev override); Y opens it at
    once (and it then no longer opens by itself); cancel leaves the D-pad picker
    (up / down letter, right / A keep, left / B delete, Start confirm). Up to 3, A-Z 0-9, sent as
    WM_CHAR (Backspaces for any already typed, the letters, Enter), 60 ms apart;
  - startup ENTER YOUR NAME, page 15 (per frame `0x487bb0`): the game's own letter grid (below); Y
    opens the keyboard with the current name (`0x5f6518`, length `0x5f1a44`, at most 8:
    `0x487a73`; the grid has A-Z only). Sent as WM_KEYDOWN / UP 50 ms apart: Backspaces (length + 1),
    the letters, Enter.
  The text is upper-cased and filtered to what the screen takes. The applet takes the GPU and both
  screens: it is called on the game thread from the message pump (`controller_tick`), after
  `n3ds_gfx::drain()` (render thread idle), and only when `n3ds_gfx::in_frame()` is false (else retried
  at the next pump). citro3d's and ndsp's APT hooks handle the GPU state and sound around it, as for the
  HOME Menu. Graphics backend: if anything it caches outside citro3d is lost across a library applet,
  it needs re-setting on resume (`state_dirty()` is not called from here: it is the render side's).
  `MOTORACER_SWKBD_TEXT=<text>` (dev) returns that text without the applet (`!CANCEL` = cancelled):
  scripted input cannot type into the applet. `MOTORACER_INPUT_LOG=1` also logs the menu pages
  (`menu: page N`). Verified in Azahar with the dev text: name screen "Moto r8cer!" -> "MOTORCER",
  Enter, main menu; record page (row 1 marked by a temporary harness after a 1-lap warped race) "ab1!" ->
  initials AB1 shown in row 1. The applet itself (dialog, OK / cancel, return to the game with the
  picture intact) only on hardware / by hand in Azahar.
- ENTER YOUR NAME letter grid (owner report, hardware: A took the name instead of typing the letter on
  screen). How the game's page works (0x487bb0, keyboard mode only, i.e. menu +4 == 0): 28 items, 7 per
  row: 0-25 A-Z, 26 ← (delete), 27 ↵ (OK); highlight `0x5f647c`. Keys (`[menu]+0xc`, jump table at
  0x488748): arrows move it (left / right +-1, up / down +-7, wrapping over the 28); **Space** presses the
  highlighted item (letter: 0x487a70 types it; ←: deletes; ↵: confirms if the name is not empty);
  **Enter** confirms at once (name not empty); Backspace deletes and moves the highlight to ←; A-Z type
  directly. Mouse mode: the item nearest the pointer is highlighted, a click presses it. The page's setup
  (0x487070) fills in the last player's name ("DSI" on a first run, so the name is never empty) and puts
  the highlight on ↵ — so with A = Enter the first A always took "DSI". Now (`host_window.cpp`,
  `name_screen_button` / `name_screen_tick`, every platform with `ControllerMenus` on, so desktop pads
  and the PSP too): on page 15 the pad's A sends Space, B Backspace, Start Enter (the key a button
  pressed is the one released); the D-pad / stick stay the arrows. When the page opens with a gamepad
  present (`SDL_HasGamepad`: always on 3DS / PSP), the highlight moves from ↵ to A (within the first
  second; keyboard / mouse players keep the game's start on ↵). After B the game's move to ← is undone
  (the highlight goes back where it was once the length drops). `MOTORACER_INPUT_LOG=1` logs
  `controller: name screen ...` per press. Verified in Azahar with `MOTORACER_FAKE_HID` (the name page
  shows on every start; A at ~45 s script time on the title reaches it): highlight on A at open; B x3
  cleared "DSI"; D-pad + A typed M, O; B deleted O with the highlight left on O; A typed O again; T, O
  -> "MOTO"; D-pad to ↵, A -> main menu (page 3). Second run: B x4 (the 4th on an empty name does
  nothing), A on B, A on C, Start -> "BC", page 3. Third: Y with `MOTORACER_SWKBD_TEXT=Hello` -> "HELLO",
  Enter, page 3 (unchanged).
- Menus with the pad (2026-12-22, owner: "practice mode options are not able to be interacted with",
  "auto and manual transmission are unable to be switched on bike selection screen"). Survey: every page
  the pad reaches (desktop build, `MOTORACER_MENU_DUMP=1`, each page's last item list checked for items
  that no D-pad link or pad key (Esc, Enter, arrows) reaches): main menu 3, select mode 26 / 5, select
  race 6 (Practice, Single Race and Championship variants), TOP 5 9, choose bike 10, Options 11 and the
  Recomp page, controls 12, name 15, title 14, Play Link 7 / 8. Unreachable: select race's laps − / +
  (items with the shortcuts numpad − / +, all links to Continue) and TIME ATTACK (Practice; no links),
  choose bike's A-T / M-T (items 4 / 5, no links; [0x4dc0a0] = 1 automatic). Everything else was
  reachable (the Options / main menu / Link fixes of earlier). Not surveyed with a dump: the pages after
  a race (results, REPLAY prompt, TOP 5 entry; their keys were checked by earlier work) and the
  championship's standings / unlock pages (a full championship by script did not finish here).
  On both pages Left / Right are the shortcuts of the big track / bike arrows, so the new links are
  vertical into a row of their own (`menu_nav.cpp`, `game_hook_menu_hints` at 0x448ac6 / 0x44f5af, in
  the page frame after its items are registered and before the present that handles the keys): select
  race Continue ↕ Top 5 ↕ Back, Down from Back -> TIME ATTACK (+ without it), in the row − ↔ + ↔ TIME
  ATTACK, Right from the last -> Top 5, Up -> Back; choose bike Down from Back -> A-T ↕ M-T, Right ->
  Start / Back. While the cursor is in that row the arrows' shortcut keys are removed, so Left / Right
  move the cursor (the bike page registers its items only at open / a transmission change: the keys
  are put back when the cursor leaves). Buttons (`game::menu_button`, `host_window.cpp`, every
  platform's pad): L / R laps − / +, X TIME ATTACK; X on the bike page switches A-T / M-T; each clicks
  the game's own item. 3DS: the buttons are written in the page's header (right of the logo), e.g.
  "L/R: LAPS  X: TIME ATTACK", "X: AUTOMATIC / MANUAL", "X: REFRESH" on the Play Link games
  page.
  The game opens every page with no cursor and the first D-pad press put it on item 0, which is Back on
  most pages (Back + A left the page: an easy way to "not be able to interact"). On pad-only hosts (3DS,
  PSP) a page whose item 0 is Back (Escape) or the left arrow (choose bike) opens with the cursor on the item Enter clicks (Continue,
  Start) or else the top of Back's up links (select mode: Single Race; championship select race:
  Continue) (`default_cursor`, menu_tick).
- Play Link (local wireless, 31-link-multiplayer.md): the session page and the lobby were mouse-only.
  The runtime gives their items D-pad links laid out as on screen (`menu_nav.cpp`, the game's own key
  handler moves the highlight, A clicks); Y in the lobby opens the software keyboard for a chat line
  (fed to the game a character per frame from the page's own hook; `MOTORACER_SWKBD_TEXT` works for it).
- Touch screen and the bottom screen in the menus: see "Menus: every page by button, the bottom screen
  and touch" below (until 2026-12-22 the bottom screen was black in the menus and touch did nothing).
- `MOTORACER_FAKE_HID` (dev, env.txt): a script of 3DS button presses replacing the real HID state
  (`3000 A 500 +ZR 2000 -ZR CL START`: ms waits, taps, +press / -release; CL CR CU CD = Circle Pad held
  fully left / right / up / down). Exercises the real path (HID state → SDL events and gamepad state →
  menu mapping and the game's joystick polling). `MOTORACER_INPUT_LOG=1` logs every button / axis change.
  At its end the real HID state comes back, except that buttons still held (a script ending in `+ZR`) stay
  held (`script done, buttons held to the end`): before 2026-12-22 they were let go at once, so the Play
  Link test's "ZR held" race ran without throttle (QA R8, docs/notes/31-link-multiplayer.md).
  Touch (2026-12-22): `T:x,y` taps the bottom screen at (x, y) (pixels 0-319 / 0-239, held 80 ms), `+T:x,y`
  touches or drags there, `-T` lifts the stylus; with `MOTORACER_INPUT_LOG=1` the log shows `input: touch
  x,y`, `touch -> mouse button down / up`, `touch released`.

### Menus: every page by button, the bottom screen and touch (2026-12-22)
Owner (New 3DS): "Certain menus, especially the Play Link new game menu seems to expect a mouse and
keyboard. There are menus in the game that are still not button friendly." Three ways were asked for, each
to be offered if possible: (1) the menu screen on both screens, (2) the touch-friendly elements on the bottom
screen, (3) the menus made button friendly. All three are in, as bottom-screen styles the player switches
(the D-pad / A / B work in all three).

**Audit** (`MOTORACER_MENU_AUDIT=1`, dev: per page, the items the pad cannot reach — no link of the game
leads there and no key the pad sends (Enter = A, Escape = B / Start, the arrows) is their shortcut — with the
game's links and with the runtime's fill below; plus the earlier surveys, "Menus with the pad" above and
31-link-multiplayer.md). What is mouse- or keyboard-only in the game, and where it stands now:
| Page | Needed the mouse / a keyboard | Now |
|---|---|---|
| Play Link "new game" | There is no form: New game creates the session at once, named after the player's name (the ENTER YOUR NAME page), 8 riders, no password (31-link-multiplayer.md). | — |
| Play Link lobby (8) | Every item mouse-only (masks 0xffffffff): Disconnect, the 8 ready lights, the mode bar, A-T, the Features / track / laps arrows, Start / Validate; the chat line takes typed characters only with the mouse pointer over the Messages panel (the "_" there). | D-pad links (2026-12-19); Y types a message (system keyboard); the bottom screen says so (BUTTONS), a tap on the Messages panel opens the keyboard (MIRROR), a Messages tile (PANEL). |
| Play Link games (7) | Join / the list / Refresh mouse-only; Up / Down were the scroll arrows' shortcuts. | D-pad links, X refreshes (earlier). |
| Main menu (3) | Reverse / Pocket toggles (when unlocked) had no links. | Linked (18-main-menu-modes.md). |
| Select race (6) | Laps − / + (numpad shortcuts), TIME ATTACK: no links. | Linked, L / R / X (earlier). |
| Choose bike (10) | A-T / M-T: no links. | Linked, X (earlier). |
| Options (11) | B did nothing: no Escape item (only Accept leaves). The config button had no Right link. | B clicks Accept (`menu: page 11: B / Escape clicks its Accept button`); Right from config goes to Accept (fill). |
| TOP 5 records (9, from select race) | Its one button (Back) has no key and the page starts in mouse mode: A / B / Start did nothing until an arrow put the cursor on it. | A and B click it (`menu: page 9: A / B click its only button`); any page with a single button and no key gets the same, except the title. |
| Controls (12) | Its rows pick the row to rebind (mouse); the 3DS does not rebind. | Unchanged on purpose: read-only, B / Start leave (no fill, no tiles for the rows). |
| ENTER YOUR NAME (15) | Typing. | Letter grid by D-pad (A types, B deletes, Start OK), Y = system keyboard (earlier). |
| TOP 5 entry (9, after a race) | Typing the initials. | D-pad picker, Y / automatic system keyboard (earlier). |
| Every other page reached (title 14, select mode 5, select race 6, the Recomp page, Data disk 23) | — | The audit finds nothing the pad cannot reach. |
Not reached by the scripts (no audit line): the championship's standings / unlock pages and the end-of-race
results; their keys were checked by earlier work.

**Style 3, BUTTONS** (every style has this part):
- `game_hook_menu_key` (`menu_nav.cpp`, hook at the key handler's entry 0x40a0f0: thiscall menu, key; it
  runs before the handler reads the cursor item's mask): an arrow with no usable link from the cursor item
  gets the nearest item on screen that way (the Play Link pages' rule: centres clearly that way, gap that
  way + 3x the gap across); a link of the game is replaced only when the nearest item that way is one no
  link of the page reaches at all. Links the game has to reachable items stay, so pages that already worked
  keep their exact moves. Skipped: the name page (its own grid), the Play Link pages (fully linked by
  `game_hook_link_menu_nav`, whose empty games rows must stay out of reach), the controls page. An item's
  shortcut still wins (the track / bike arrows' Left / Right). Escape (B, Start) on a page whose Back button
  has no Escape shortcut gets one for that key; on Options the Accept button (not while it shows the Recomp
  page, which closes on Escape itself and whose Back is the same sprite). `MOTORACER_MENU_FILL=0` (dev) off.
- A focus box (yellow, 1 px, black edge) around the item the D-pad selected, on the top screen (both eyes,
  at the cards' depth) and on the mirrored page: the game's own highlight is a colour change that is easy to
  miss on small items (the lobby's arrows and lights). Only in keyboard mode (none while the stylus / mouse is
  in charge). `MOTORACER_MENU_FOCUS=0` (dev) hides it.
- The bottom screen lists what the buttons do on the page (`game::menu_help`): D-pad / A / B, and per page
  L/R LAPS, X TIME ATTACK, X AUTOMATIC / MANUAL, X REFRESH THE GAMES, Y TYPE A MESSAGE; the name and initials
  pages their own; the main menu has no B (it would quit). Text: libctru's console font (8x8,
  `consoleGetDefault()->font`, MSB = left pixel), one 512x8 L8 texture per line, cached (24, reused once the
  GPU is past the frames that drew them). Touch does nothing in this style.

**Style 1, MIRROR**: the menu page on the bottom screen too, the top keeps its 3D. The 640x480 page is shown
at 320x240 on both (the top's 4:3 picture is 320x240 of its 400x240), so the bottom copy is 1:1 and touch maps
1:1 onto the game's mouse: page = touch * 2.
- CPU-drawn pages (most): the same 320x240 texture drawn once more on the bottom target (`gpu_3ds.cpp`).
  Direct3D menu frames (the bike page's rider, the name page's letters, page transitions): the frame's
  commands replayed a second time onto the bottom target with the mirror map (`Pass::Mirror` in
  `d3d_c3d.cpp`'s replay; flat, no eye shift), the CPU picture of the frame as a scaled quad.
- Touch: `sdl_3ds.cpp` sends the touch screen as the SDL mouse in bottom-screen pixels;
  `host::gpu::window_to_game` -> `n3ds_menu::touch_to_game` maps them to the page; the window code sends
  WM_MOUSEMOVE / WM_LBUTTONDOWN / UP as on a PC. The game clicks the item its per-frame hover test last put
  the cursor on (not the one under the pointer at the press): a move and a press in the same frame clicked
  the previous cursor item (first try: a tap on Play Link opened Solo). The button now goes down only two
  frames (and 40 ms) after the move; a shorter tap is pressed and let go late.
- Text field: a tap on the lobby's Messages panel opens the system keyboard (as Y), not a click.
- In races the bottom screen is the HUD again (touch ignored there).

**Style 2, TOUCH PANEL**: the page's clickable items as tiles on the bottom screen, the full page on the
top. Each tile shows its item cut from the page's picture with what is around it (the box with a margin,
at least 64x44 page pixels, enlarged to fill the tile but never below the top's half size; a text item — an
option's value or its − / + — takes its row's label to its left), in the page's reading order; a tap
points the mouse at the item's centre (the same click path as MIRROR). The D-pad's item has a yellow frame.
The lobby gets a Messages tile (keyboard). Grid: about sqrt(1.4 n) columns, two columns on pages of
wide rows (Options). Limits, from the shots: good on button pages (main menu, select mode, bike page, the
Play Link pages: 4-17 tiles); on Options (23 items in 2 x 12 tiles) the rows are as small as on the top
screen and the tiles add little over MIRROR; tiles are cut from the page's CPU-drawn picture, so 3D models
are not in them (the bike page's rider; the name page uses MIRROR instead, its letters being 3D).

**Switching**: the Recomp page (Options › Recomp) row BOTTOM SCREEN (BUTTONS / MIRROR / TOUCH PANEL), or
Select on any menu page (`game::menu_select_button`; in races Select stays the speedometer). Saved as
`MenuStyle=buttons|mirror|panel` in motoracer.ini [Recomp]; `MOTORACER_MENU_STYLE=0|1|2` (dev) overrides.
Default: MIRROR (every page tappable as on a PC, nothing to learn; the buttons work as well).

**Cost** (Azahar New 3DS, `MOTORACER_GPU_STATS`, 20 s per style, run fps2):
| Page | BUTTONS | MIRROR | PANEL |
|---|---|---|---|
| Main menu (CPU-drawn) | 59.8 fps, replay CPU 7.07 ms | 59.8 fps, 7.00 ms | 59.8 fps, 7.45 ms |
| Bike page (Direct3D, 3D rider) | 46.7 fps, replay CPU 2.0-2.2 ms, ~16k draws / 5 s | 46.5 fps, 3.3-3.5 ms, ~32k draws / 5 s | 46.7 fps, 2.5-2.8 ms |
GPU time per frame unchanged (0.51 / ~1.3 ms). The replay runs on the render thread (core 2), so the
mirror's +1.3 ms there does not slow the game thread; fps unchanged (the bike page is game-thread bound).
Races: nothing changes (the snapshot says "not a menu").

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
  finished (20 ms blocks): the game's sounds queue 7 blocks (140 ms latency; 5 = 100 ms until
  2026-12-22), the CD music 12 (240 ms: SD reads, Ogg decoding). The threads are woken by the DSP: ndsp
  calls `ndspSetCallback`'s callback on its own thread after every DSP frame (~4.9 ms, once it has read
  back the wave buffers' states), which pulses a `LightEvent` all stream threads wait on (10 ms timeout:
  no callbacks while asleep or while an applet has the DSP). Before 2026-12-22 they polled with
  `svcSleepThread(2-5 ms)`. Cores: New 3DS core 2 for both; old 3DS the system core
  (`APT_SetAppCpuTimeLimit(30)`, one thread allowed) for the game's sounds and the application core for
  the CD. Priority: game's sounds 0x19, CD music 0x1a (above the game thread's 0x2f, below the graphics
  render thread's 0x18 on core 2; two threads of one priority never preempt each other, and a CD block
  can take 10–90 ms). On the application core (old 3DS core 0; the CD there, or both if the system core
  is refused) both are two lower, 0x1b / 0x1c, since 2026-12-22: below libctru's GSP event thread there
  (0x1a: it feeds the GX queue and signals vblanks; Ogg decoding above it held those up). The log line
  `audio: stream on DSP channel ...` names core and priority. The threads never write the log file (an SD write would hold up a block): the game
  thread logs their statistics every minute, or every 10 s when a channel ran dry: `audio: channel N: B
  blocks, ran dry D times since the last report, slowest block X ms of 20; wake-up after a DSP frame W
  ms (worst M), longest gap G ms (n x 20 ms queued)` and `audio: DSP dropped F frames since the last
  report` (`ndspGetDroppedFrames`); with MOTORACER_PROF also the profiler's `prof: audio: ... late` line.
- **The .cia's DSP memory must be mapped as IO (uncached), 2026-12-22.** ndsp reads and writes the DSP's
  shared memory (channel parameters, wave buffer queue, frame counter, played positions) with plain
  loads and stores and no cache maintenance: it expects the uncached mapping retail titles and Luma's
  hb:ldr give it. cia.rsf first had `MemoryMapping: 1FF00000-1FF7FFFF`, which makerom writes as a
  *static* range (end descriptor `0xFF91FF80`: bit 20 = static = cacheable, 3dbrew "NCCH/Extended
  Header"). Then the ARM11's writes reached the DSP only when the cache evicted them and its reads saw
  stale states: on a New 3DS the game's sounds (5 blocks) "ran dry" 20–40 times per 5 s with blocks
  that took 1–2 ms to make, and the music stuttered; the same program as a .3dsx (hb:ldr's
  `0xFF81FF00`/`0xFF81FF80`, IO) had 0. Now `IORegisterMapping: 1FF00000-1FF7FFFF` (makerom:
  `0xFF81FF00`/`0xFF81FF80`, byte for byte hb:ldr's). The rest of the ARM11 local caps matched
  hb:ldr's where scheduling is concerned (main thread priority 0x30, ideal core 0, affinity mask 1,
  application resource limits; core 2 has no CPU-time limit, only core 1 is preemptible), and libctru's
  ndsp thread is 0x18 on the ideal core (0) in both.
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

### Exit (2026-12-19)
- Owner: a crash on exiting the game (Luma3DS dump): data abort on core 2 in `pthread_mutex_lock` from
  the net session worker (`session.cpp` worker_main), FAR = its SP - 8 (a write fault: the stack's page
  was gone). libctru frees the heap at exit and returns to the Homebrew Launcher; detached threads still
  running fault on their heap stacks. Mapped with the 30161aa build's ELF.
- Now every thread the runtime starts is joinable and stopped from an atexit handler: the net worker
  (`net::stop_worker`, also called by the UDS handler before `udsExit`), the profiler's sampler, the
  hang watchdog and the render thread (drained, stopped, joined; then citro3d and gfx shut down).
  Azahar: Exit from the main menu, also after the Play Link session page had started the worker:
  `guest exited with code 0`, back to the game list, no fault. The original fault is hardware timing
  (the worker waking after the heap was freed), so only a console run confirms it.

### Open (platform)
- Hardware: dspfirm.cdc requirement, HOME / sleep / power-off paths, FPSCR value, the .3dsx's memory on
  New / old 3DS, Ogg decoding cost, C-stick through ir:rst, old 3DS system-core thread.
- Crash handler: `threadOnException` on the game thread (n3ds.cpp) logs "CPU exception" + the runtime's FATAL state; untested (needs a deliberate fault), and Luma3DS only passes exceptions on when no debugger is attached.

## Graphics (2026-12-19)
Files: `runtime/src/n3ds/gfx3ds.{h,cpp}` (citro3d setup, targets, arenas, screen maps, stats),
`d3d_c3d.cpp` (`dx::gpu` for the game's Direct3D 5 Execute buffers), `gpu_3ds.cpp` (`host::gpu`
presents of CPU-drawn 16-bit frames), `d3d.v.pica` (vertex shader). Built on the PSP's design
(`25-psp-port.md`, `d3d_ge.cpp`): draws recorded per frame, replayed at present.

### Pipeline
- Targets: top left / right 240x400, bottom 240x320, RGB565 colour (the game's own back buffer is
  16-bit 565: same picture, half the colour bandwidth of RGBA8; default RGBA8 + D24S8 since a GPU hang at the first frame on a real New 3DS; RGB565 + D24 only with `MOTORACER_3DS_RGB565=1`) +
  24-bit depth without stencil; output RGB8. Clears go through `g::clear` (memory fills write the
  buffer's own format: 565 values for 16-bit buffers). Screens are rotated:
  the map is clip.x = 1 - 2*y/240, clip.y = 1 - 2*x/W (uniforms `mapx`, `mapy`, dot products with
  (sx, sy, 1)), so screen-space D3DTLVERTEXes go to the GPU unchanged: the vertex buffer is the game's
  32-byte vertices (attributes: float4 position+rhw, ubyte4 colour, 4 bytes of specular skipped, float2 uv).
- Depth: d = 2^-20 + clamp(sz)(1 - 2^-21), z_out = -d*w with w = 1/rhw (perspective-correct texturing),
  `C3D_DepthMap(true, -1, 0)`; D3D's ZFUNC maps straight to PICA's. The depth buffer gets z/w = d,
  interpolated in screen space as Direct3D's sz.
- w = 1 for untextured draws (uniform `dep.zw`, `set_perspective`): the game leaves rhw unset where
  nothing is textured (0 next to ~1/256 in one triangle; `MOTORACER_3DS_DUMP_VERTS=1` shows it), and
  w = 1/rhw then weighted Gouraud colours by up to 1e5 between vertices — the name-entry screen's 3D
  letters showed one vertex's colour smeared over faces, moving as they wobble (the owner's "z-fighting").
  Direct3D 5 interpolates those colours in screen space, as w = 1 does.
- Pixel centres: the d3d-centred map puts game (g) at screen o + (g + 0.5) * scale - 1/16: at 1:1 no
  integer edge falls on a pixel centre, so a quad [x0, x1) covers x0 .. x1 - 1 whatever the fill rule
  (the rotated framebuffers make the game's bottom / right edges the GPU's left / top ones, which a
  top-left rule includes: every HUD glyph drew one row / column more from the next atlas region — the
  dotted lines and marks around the HUD text, in Azahar and on hardware). Textures keep the +1/16 texel nudge.
- Sprite texels (`snap_sprite_texels`, 2026-12-19): many of the game's 2D sprites map texels as
  u = texel / (width - 1) (128-texel atlases at /127): the sample drifts 1/127 texel a pixel and starts up
  to 0.9 into the first texel, so the 1/16-pixel shift plus the nudge crossed into the next texel: the
  REPLAY prompt's YES / NO had a column of the atlas neighbour at their right ends and glyphs shifted a
  column (N drawn as "\|"); the best-lap bars (8-pixel tiles of a /127 texture) showed a black column of
  the name text in every tile (the owner's "black slits" in the names). Screen-space (rhw 1, sz 0 /
  1/65536) point-sampled quads with about one texel per pixel get texel-edge coordinates for the texels
  Direct3D samples at the pixel centres (vertices rewritten in the arena at record time; a quad's second
  triangle, also in a later draw, may see the first one's rewritten vertices: values within a texel are
  taken as the same). Every scale then samples inside the right texel.
- Screen positions are snapped to 1/16 pixel in the vertex shader: vertices the game computes per
  polygon (clipped edges, single-precision x87) a few 1/1000 pixel apart then meet. Aimed at the
  owner's thin lines between distant geometry (seen sometimes, hardware); unconfirmed — if they stay,
  next suspects are T-junctions in the meshes (compare the desktop build) and the black clear showing
  through (clear to the horizon colour).
- Scissor = the whole target on every `draw_on`: stereo overscan / eye shifts put vertices past the left /
  right edges, and the PICA clips x / y only by a guard band; without the scissor, outside pixels are not
  guaranteed to be dropped and may land in the next VRAM buffer (hypothesis for the hardware-only 3D
  edge / top-left-corner garbage; Azahar clips to the framebuffer).
- `n3ds_gfx::after_applet()`: called after the software keyboard (sdl_3ds.cpp) to drop the backend's
  cached uniform / 3D-mode state (citro3d restores its own through its APT hook).
- Render thread (New 3DS, 2026-12-19): at present the game thread only hands the recorded frame (its
  commands, HUD placement, map, stereo settings) to a thread on core 2 (priority 0x20, under the audio
  threads) and goes on recording the next frame; the render thread does frame begin (vsync pacing, GPU
  wait), the replay of both eyes and the bottom screen, frame end. One frame queued at most (`g::post`
  waits until the previous one was taken). GPU frames carry tickets (`g::issue`, in submission order);
  `g::done()` = newest ticket the GPU finished (set after C3D_FrameBegin). Three vertex arenas in turn,
  each reused once the GPU is done with its ticket; retired textures freed when done >= the ticket they
  were retired in; upload-ring slots likewise. citro3d is never used by two threads: CPU-drawn frames
  (`present16`), flushes for `sync_to_cpu` and target changes `g::drain()` the render thread first and run
  synchronously. Only the game thread allocates / frees linear memory. `draw_quad` vertices come from a
  small per-frame arena of the executing thread. Old 3DS (or `MOTORACER_3DS_SYNC=1`): the same replay on
  the game thread.
- Render thread default (2026-12-19, second pass): ON for New 3DS. It had been opt-in
  (`MOTORACER_3DS_ASYNC=1`) after a GPU hang at the first frame on hardware, which came with the RGB565
  targets (fixed by going back to RGBA8). Review of the threading found a real race: two frame slots, and
  `render()` rewrote slot k (commands swapped / cleared / refilled, placements) as soon as the *previous*
  `post()` had returned — which only means the frame two back was taken, not finished: its replay could
  still be in its vsync / GPU wait or drawing, and then drew from a vector being refilled (garbage
  draws, possibly a GPU hang). Now `g::wait_job(slot)` waits until no queued or running job uses that slot.
  Priority 0x18 on core 2 (the highest an application thread may take: 0x17 fails to create), above the
  audio threads (now 0x19): the CD thread there takes up to ~13 ms for a block on hardware, which would
  otherwise delay a replay past its vblank; audio queues 100-240 ms (Azahar with music: 0 dry blocks).
  `MOTORACER_3DS_RENDER_PRIO=0x20` (dev) gives the old priority. Note: the MOTORACER_PROF sampler is also
  0x18 on core 2, so it can lose samples while the render thread works.
  Pipeline: frame N replaying (or waiting for its vblank), N+1 queued, N+2 recorded; a game-thread spike
  of up to a frame is absorbed by the queued frame. Latency up to one frame more than sync.
- APT: the HOME Menu, library applets (software keyboard) and sleep suspend the program inside
  `aptMainLoop` on the game thread, where citro3d's own APT hook waits for / clears the GPU queue
  (suspend) and marks all its state dirty (restore) — neither safe while the render thread is inside
  citro3d. `gfx3ds.cpp` registers its own hook after `C3D_Init`; libctru calls the newest hook first
  (`aptHook` puts it at the head; checked in libctru.a's disassembly), so it drains the render thread on
  suspend / sleep / exit and drops the cached uniform / 3D state on restore (`after_applet`). The hang
  watchdog ignores time spent suspended.
- Fallback: if the watchdog sees no frame for 10 s while the render thread is inside a job, it writes
  `sdmc:/3ds/MotoRacer/render_thread_hang.txt` (and hang.txt as before); later starts then replay on the
  game thread and log "render thread off: it hung in an earlier run" until the file is deleted.
  `MOTORACER_3DS_SYNC=1` forces sync; `MOTORACER_3DS_ASYNC=1` forces the thread on (ignores the file).
- Waits (2026-12-19, after two hardware hang.txt reports: "game thread at `post: waiting for the render
  thread`, render thread at `idle`, async 1", and "game thread at `frame_end: done`, render thread idle"):
  every condition-variable wait of the render thread / post / wait_job / drain is a 20 ms timed wait in a
  loop, so a lost wakeup costs a slice instead of a hang; the render thread counts the jobs it found only
  after a timeout ("lost wakeups N" in the GPU stats line and in hang.txt). The game thread's stage is
  now set after each wait returns (`game code (after post)`, `(after wait_job)`, `(after a synchronous
  frame)`): the first report's stage stayed "post: waiting" after post() had returned, so the game
  thread may have been anywhere in game code (unproven which). hang.txt adds whether a job is queued /
  running. A hang outside the graphics code still writes hang.txt, now with an honest stage.
- Caches (hardware only; the emulator has none): every CPU-written GPU input is flushed
  (`GSPGPU_FlushDataCache`): converted textures, upload / menu textures, the frame's arena at hand-over,
  the quad arena at frame end; the `sync_to_cpu` readback is flushed before and invalidated after its
  display transfer. The 438afdd build flushed none of these — the prime suspect for the garbage the
  owner saw around HUD elements and in the pause menu on a New 3DS.
- `C3D_FrameEnd(0)` also flushed the data caches over the WHOLE linear heap (40 MB) every frame: a kernel
  cache operation on every core (it interrupts the game thread too) that empties the shared L2. Since
  everything above is flushed where it is written, frames now end with `GX_CMDLIST_FLUSH` (only the
  command list), and every in-frame split (`g::split()`, before memory-fill clears) flushes its list too
  (libctru's `GX_ProcessCommandList` passes bit 1 to GSP, which flushes the list: checked in the
  disassembly). Init keeps one whole-heap flush (after gfxInit). `MOTORACER_3DS_FULL_FLUSH=1` (dev)
  restores the per-frame whole-heap flush for an A/B. Any new CPU write that the GPU reads must flush
  itself now.
- No undefined pixels: VRAM targets cleared at start; the top targets cleared (black, depth 1) at the
  start of every presented frame unless a flush already drew into it (the race's own depth-only clear
  right after is skipped) — in race frames depth only since 2026-12-19 (overnight; see "GPU queue and
  per-frame cost" below: the game draws the whole view and clears only depth, as on the PC); textures: power-of-two padding replicates the edge texels, fully transparent
  texels (colour key / alpha 0) take the colour of their nearest visible neighbour (alpha stays 0) so
  bilinear filtering (the 1.5x HUD groups) never blends in the key colour. `MOTORACER_3DS_GARBAGE=1`
  (dev) fills new textures and the targets with magenta first: in Azahar no magenta shows anywhere
  (intro, menus, menu transitions, race, pause menu, stereo).
- Recording: `add_vertices` copies a batch into the current 2 MB linear arena (vertices
  3/4, indices 1/4, both bump-allocated); `draw` stores state + texture + indices relative to the
  arena's vertex base (49152 vertices fit 16-bit indices), so consecutive draws with the same state and
  texture merge into one GPU draw even across vertex batches. ~92% of the remaining breaks are texture
  changes (~400-500 draws per race frame); a texture atlas would be the next step.
- Textures: converted on first use / change to PICA formats (8-bit paletted -> RGB565 / RGBA5551 when
  colour-keyed since 2026-12-19, RGBA8 before and with `MOTORACER_3DS_TEX16=0`; 4444 -> RGBA4,
  1555 -> RGBA5551, colour-keyed 565 -> 5551 with alpha 0, 565 as is), power-of-two, Morton-tiled; the
  guest's row y is tiled row y and t = 1 - v (PICA's t = 1 is the first row in memory). Replaced
  textures are freed once the GPU finished the frame they were replaced in.
- TEV: one stage per TEXTUREMAPBLEND (MODULATE / MODULATEALPHA / DECAL / DECALALPHA / ADD / COPY);
  SRC = DST = INVSRCALPHA (the game's 50% mix) becomes SRCALPHA / INVSRCALPHA with alpha 0.5 (TEV
  constant), as on the desktop. Colour key = alpha test GREATER 0.
- Bike shadows: white / black squares on the dirt and snow tracks (owner, New 3DS, 2026-12-22: "Snow and
  mud tracks currently render as black or white squares"). Reproduced in Azahar on Snow Ride at the start
  (exact shots, race frames 300-500: a white rectangle under the dirt bike's rear wheel). Draw dump: the
  shadow (effects page 256x256 RGBA4, uv 0.06..0.22 x 0.01..0.13, the game's 50% blend 6/6, depth write
  on) is drawn before the ground strip under it (box 0..400 x 222..240, drawn ~10 draws later, both at sz
  ~0.0065..0.0077): the ground failed the depth test where the shadow had written depth, and the shadow
  stayed blended over whatever the colour buffer held — the previous frame since the depth-only race
  clear (it feeds back to white on snow), black with a colour clear. Speed Bay draws the ground first
  (no square). Not a texture problem: UVs are all inside 0..1, every texture fits VRAM (`3ds d3d: VRAM
  full` is logged otherwise), and MOTORACER_3DS_TEX16 / TEX_VRAM played no part. Fix (`draw`): the 50%
  blend's 3D draws (shadows, smoke) write no depth (`MOTORACER_3DS_SHADOW_ZWRITE=1`: as before); ground
  drawn later then covers the shadow as ground drawn earlier is shaded by it. Azahar, same race frames
  with and without: square gone, the shadows elsewhere unchanged. The dirt tracks (dirt bike, same
  effects page and blend) are expected to be the same case; hardware to confirm all of them.
- Speed Bay's trees, "blue lines in between" (owner, New 3DS, 2026-12-22; the "thin lines between distant
  geometry" of earlier reports): NOT reproduced in Azahar. Exact shots over a lap (warp, every 15 race
  frames) zoomed: fir / round trees, the palm atlas, the island's tree line (tex 0044, 4 strips side by
  side, nearest-sampled, blended), the forest canopies — no blue seam in the emulator. What the texture
  dumps show: the trees are RGBA4 atlases (alpha 0 / 15 only) drawn with SRCALPHA blending and bilinear
  filtering; the palms' outer frond texels are opaque and blue-tinted in the art itself (anti-aliased
  against a blue background), and the lamp posts in front of the hedge row have pale blue shafts (art,
  the desktop shows the same). Changed (`finish_texels`): transparent texels next to visible ones now
  take the average of their visible direct (else diagonal) neighbours; before, every transparent texel
  took its row's nearest visible one, so the texel above / below a sprite's edge could take a colour from
  far along the row (the fir's left edge took the white of an unused atlas area; under the palms the
  blue-tinted frond edges), which bilinear filtering blends in along horizontal edges. Simulated on the
  dumped atlases (bilinear, 6x): the white fringe at the fir's edge is gone; otherwise small.
  `MOTORACER_3DS_EDGE_FILL=row` restores the old fill for a hardware A/B. Not explained: anything
  hardware-only. Suspects for the owner's lines, in order: (1) cracks between the polygons of the tree
  meshes / strips where the game computes a shared vertex twice (the PICA rasterises at 1/16 pixel; a
  pair that straddles a 1/16 rounding step after the shader's snap leaves a one-pixel gap the sky shows
  through — Azahar's hardware renderer rasterises in float); (2) the PICA's texture-coordinate precision
  at the strips' shared u edges. Needs a hardware photo / `MOTORACER_3DS_SHOT_RACE` shot of the spot.
  Owner, 2026-12-22 (later): the lines are on the trees of Speed Bay's forest section, not the palms,
  "between seams of the polygons letting through the background": see "Seams between polygons" below
  (suspect 1 ruled out by the vertex dumps; overlapped seams since 2026-12-23).
- Dev aids: the command dump (`MOTORACER_3DS_DUMP`) shows each draw's texture size / PICA format / UV
  range; `MOTORACER_3DS_TEX_DUMP=1` writes every converted texture (before tiling, after the edge fill) to
  `sdmc:/3ds/MotoRacer/tex_NNNN.raw` ("W H TW TH FMT KEYED CKEY_LO CKEY_HI" then the texels; the log
  maps texture pointers to files).
- CPU drawing (menus, 640x480 16-bit): presents through `host::gpu::present16` (2x2-averaged to 320x240,
  centred, black side bars, ~55 fps in the emulator). CPU writes between GPU draws are uploaded as a
  textured quad (one of 4 ring textures); a CPU read after GPU drawing (`sync_to_cpu`) renders, copies the
  target back with a display transfer and upscales into the guest buffer (implemented, hit rarely,
  not visually verified).
- Pacing: `frame_rate = -2` on the 3DS (display rate; settings.h) and vsync by waiting for a vblank in
  `frame_begin` only when none passed since the last present (C3D_FRAME_SYNCDRAW always waited,
  which quantised 25 fps to 20).

### Seams between polygons: Speed Bay's forest (2026-12-23)
- Owner (New 3DS): blue lines on the trees of Speed Bay's forest section (not the palms), "between seams of
  the polygons letting through the background". Azahar shows none (two agents, many exact shots).
- The forest (a lap toured with `MOTORACER_WARP=1 MOTORACER_WARP_STEP=3`, the warp's 3 sectors a frame
  along the centre line: forest at race frames ~700-1200; `MOTORACER_3DS_DUMP`, `_TEX_DUMP`): the sky
  first (one full-screen textured draw, sz 0.998, depth write), then walls of opaque bilinear quads (a
  128x128 RGB565 texture whose 80x128 forest picture the game cuts into 2 x 3 tiles, UVs inset half a
  texel: 0.0039..0.3098 / 0.3176..0.6235 x 0.0039..0.4353 / 0.4431..0.8118 / 0.8196..0.9922) and the trees'
  outlines as cut-out quads (RGBA4 with alpha 0 / 15, SRCALPHA blending, point-sampled; distant ones
  bilinear). Any pixel the walls miss shows the sky: blue. The textures have no blue near those UV
  regions (black padding and the sky pictures lie 20+ texels away): not texture bleeding or the edge fill.
- Vertex dumps (`MOTORACER_3DS_VERT_DUMP=<race frame> ...`: every draw's state and vertices in index order
  as the game sent them, sdmc:/3ds/MotoRacer/verts_<n>.bin) through `scripts/3ds/seams.py`, a model of
  our vertex shader and of a fixed-point rasteriser (1/16 pixel, top-left rule, depth test; Citra's model
  of the PICA), five race frames of 322-1009 3D triangles:
  - every vertex the game sends lies on a whole pixel (sx, sy integers), and polygons sharing a corner get
    bit-identical floats: no pair within 1/100 pixel that the shader's 1/16 snap separates; vertices at one
    position with different rhw / sz are different objects meeting at a pixel;
  - no crack in the forest frames, exact maths or the shader in float24 (17-bit mantissa per operation)
    with the 1/16 conversion rounded or truncated (`--modes exact,round,floor`: 0 pixels; the race-end
    frame has 10, gaps in the models' own meshes that Azahar shows too). So our vertex path keeps shared
    vertices identical after the transform (the 1/16 snap and the stereo shift, a function of sz alone,
    give equal inputs equal outputs), and the walls have no T-junctions. Nothing on our side to weld.
- Likely cause (not provable without the console): the PICA's rasteriser is not watertight on shared
  edges: a pixel centre on an edge (a tie), or within a hair of it, is drawn by neither triangle. With
  whole-pixel corners at k + 7/16 (set_screen_map) pixel centres lie exactly on edges whose dx = dy
  (mod 16) — along a slope-1 diagonal, on every pixel. Models: `--drop tie` (ties drawn by neither): 5-46
  missing pixels per forest frame; `--drop eps:0.03` (within 1/32 pixel of an edge): 360-658, along the
  walls' seams and the quads' diagonals, where the sky shows through on the console.
- Fix (`grow_frame`, d3d_c3d.cpp): every edge of the race's opaque 3D triangles, and of the cut-out ones
  (SRCALPHA / INVSRCALPHA, a texture whose alpha is only 0 or full: `TexData::alpha_binary`, vertex alpha
  full), moved out by 1/8 game pixel in screen space: each vertex along the mitre of its two edges' outward
  normals (capped at 4x for sharp corners); texture coordinates unchanged (the texture is squeezed by
  1/8 pixel, nothing is sampled past the triangle's own texels). Neighbours then overlap along shared
  edges instead of meeting on them: opaque pixels drawn twice look the same, cut-out pixels replace or
  keep (bilinear: only the outline's fringe pixels that fall in the overlap get a little more opaque).
  Models with the overlap (`--grow 0.125`, same frames): `--drop tie` 0 (one frame keeps the single gap
  its exact model has too), `--drop eps:0.03` 8-34, mostly at the apex of very thin ground triangles
  where the capped mitre moves the edges less, none along the walls. Silhouettes grow by 1/8
  pixel; not visible. Blended draws other than cut-outs (shadows, smoke, the 50% blend), the HUD and the
  menus are left alone.
- How: the game thread only marks the draws (`Cmd::grow`, merged draws must agree); the replaying thread
  copies each marked draw's triangles (three vertices each, the indices resolved) into a ring of three
  384 KB linear buffers (one per replayed frame, reused three frames later: `g::done()` checked, never
  waited for; 4096 triangles a frame, a frame with more keeps the rest as they are), grows them and draws
  them through one shared index list 0, 1, 2, ... (the arena's indices are not rewritten), one cache flush
  per frame. It runs at the start of `replay_frame`, before `frame_begin`'s vsync / GPU wait. Cost
  (`MOTORACER_GPU_STATS=1` logs `3ds seams: overlap X us per race frame`), Azahar, the forest tour, emulated
  time: 0.78 / 1.34 ms per race frame for 585 / 1036 triangles (1.3 us a triangle) on the render thread;
  the same windows with `MOTORACER_3DS_SEAM_GROW=0`: the render thread's own work (replay minus its
  vsync / GPU wait) 0.5-1.4 ms less, the game thread's hand-over the same (2.00 / 1.64 / 8.48 / 7.09 /
  3.91 ms against 2.05 / 1.68 / 8.50 / 7.14 / 3.95), fps the same (53.7 / 59.6 / 57.0 / 53.2 / 57.1
  against 53.7 / 59.6 / 57.1 / 52.8 / 57.5). Azahar's ticks are not the console's cycles: to be read
  from a console log (hw5: the replay's own CPU work was ~3.7 ms of a 16.7 ms frame, the GPU 9-12 ms).
  A first version on the game thread (in `draw`) cost 1.1-1.8 ms of emulated time per race frame (631-987 triangles; 1.8 us per
  triangle including the timer calls) on the thread that has none to spare: moved.
- Without the render thread (old 3DS, or after a render-thread hang) the replay runs on the game thread:
  no overlap there (and no buffers taken from the old 3DS's linear memory) unless
  `MOTORACER_3DS_SEAM_GROW` is set.
- A/B on the console: `MOTORACER_3DS_SEAM_GROW=0` (off: the game's vertices as they come),
  `=<game pixels>` (default 0.125; e.g. 0.25 if lines remain). The owner to check: the forest section
  (and the "thin lines between distant geometry") with and without; with the overlap, any line left
  along the walls would mean something other than the rasteriser (then a Rosalina screenshot of it).

### The game's windowed mode (fixed 2026-12-19): letterbox and menus shifted down
- Owner, New 3DS: races "in a small letterbox in the middle of the screen, with odd rendering on the
  sides", menus that "scoot down" after a transition (buttons cut off); fine in Azahar at first, and still
  there with every GPU option off. Cause (proven from the owner's logs and reproduced in Azahar): the
  game's own windowed mode (option FullScreen 0 at 0x4dbff0, `SetCooperativeLevel` flags 8 instead of
  0x11). It renders into a "window" of the reported 640x480 desktop under its caption (the menus' shift)
  and limits the race mode to what fits (320x240: a 320x180 band, `render target 320x180 -> 320x180 at
  40,30` instead of `400x240 at 0,0`).
- How the game got there: the Play Link connection page switches to windowed right after
  `DirectPlayCreate` for every provider but IPX (0x486dc7: `strstr(name, "IPX")` = 0 -> FullScreen 0,
  display re-init; TCP/IP, modem and serial show Windows dialogs), and the session pages do the same
  while they wait for DirectPlay (0x442ef3 / 0x44a273). The option is saved to CONFIG.BPT on exit, so
  every later start was windowed too (owner's motoracer.log.1: flags 11 until `DirectPlayCreate (Local
  wireless)`, then flags 8; the next start windowed from its first init).
- Fix (3DS and PSP, `game_hooks.cpp`): after the options load (0x42b15a) a FullScreen 0 is put back to
  1 (`display: the game's windowed mode ... -> fullscreen`, once on the first start of a console that
  has the bad CONFIG.BPT); the provider test (0x486dc3) counts ours as IPX; the session pages' wait
  skips the switch. Azahar: Play Link -> Local wireless -> sessions -> back stays at flags 11, menus and
  the race at 400x240. `MOTORACER_ALLOW_WINDOWED=1` (dev) lets the switch through to reproduce it.
- The owner's speedometer flashing between the screens at the start was the same mode: reproduced in
  Azahar only in it (old build, Play Link visited first; race frames 187-238 alternate), never at
  400x240 (Speed Bay, race frames 1-200 every 3rd). See the HUD notes below for the layout hardening.

### Options hidden on the 3DS (2026-12-19)
Owner: hide graphical options the user should not touch on this hardware. Removed (not greyed out):
- Game Options page: **D3D** (item 5; OFF is the game's software renderer, never meant for this
  backend), **SCREEN MODE** (item 9) and **16/9 MODE** (item 10; the 3DS mode is the top screen's
  400x240 band, chosen by the runtime). `game_hook_options_hide_row` (jump hooks at 0x443642 and
  0x443a9b) skips their code and registers invisible placeholder items (off screen, no text) so the
  item numbers the game's code uses stay the same; `game_hook_options_rows_done` (0x44448f) links up /
  down around them and moves the cursor off one. The rows leave blank lines (the game places rows by
  fixed y). Kept: difficulty, controller (+ config), detail levels, opponents, voices / sounds / music,
  volumes, sessions refresh rate, the Recomp / Data disk / Accept buttons.
- Game Options page, 2026-12-22 (owner: "wave output settings should be hidden"): **WAVE OUTPUT** (item
  11, "16 bits / 22 KHz / stereo"; Enter cycles 8 / 16 bits and 11 / 22 kHz through 0x409570, which
  reopens the primary buffer, and 8 bits loads the game's 8-bit sound set). Same mechanism: jump hook
  0x443cea -> 0x443e0a (`game_hook_options_hide_row`, one placeholder). Forced at the options load
  (`game_hook_input_loaded`, after CONFIG.BPT's "Wave16Bits" 0x4db670, "Stereo" 0x503530, "ReplayRate"
  0x504568 are read): 16 bits, stereo, 22050 Hz (the 3DS mixer's rate), logged once when a saved value
  differed (`sound: wave output ... -> 16 bits / stereo / 22050 Hz`).
- Recomp page: FRAME RATE, VSYNC (the 3DS's own pacing), SCALING FILTER, HUD SCALE, WIDESCREEN CROP
  (the desktop renderer's only), and DRAW DISTANCE (2026-12-19, second pass): the compact guest layout
  keeps the game's transformed-vertex pool at its original 8000 vertices (0x6d20d8, no limit check,
  `recomp.h`), and 2x overflowed it at a race start (Azahar: `vertex pool: 11174 of 8000`, then `FATAL:
  indirect call/jump to unknown guest address` through the overwritten timeGetTime import slot 0x70da04,
  twice in four runs). The packaged ini already said 1; the setting is now forced to 1 at load
  (`MOTORACER_DRAW_DISTANCE` still overrides). A longer distance would need the pool moved out of the
  image (as on the desktop). GAMEPAD IN MENUS too (2026-12-22, owner): the pad is the only input, so the
  menu mapping is forced on at load (`settings.cpp`, whatever motoracer.ini says). Kept: SMOOTH BIKE
  PITCH, ALL TRACKS.
- Forced at load whatever a copied or edited file says: motoracer.ini frame rate -2, vsync on, Direct3D
  on, the runtime's display modes on (`settings.cpp`; `MOTORACER_FRAMERATE` / `_VSYNC` / `_RENDERER`
  still override for tests); the game's D3D on and FullScreen on (0x42b15a), 16/9 MODE on (per frame,
  `3DS: 16/9 MODE on (not an option here)`).
- Azahar: the Options cursor goes 0, 1, 3, 4, 6, 7, 8, 11, ... down and back up (never 5, 9 or 10),
  screenshots of both pages checked.

### Fixed controls (2026-12-19)
Owner: the controller setting must not offer other input methods; the controls page should show the 3DS
buttons; put back bindings that may have been changed by accident there.
- Options › CONTROLLER (item 1: KEYBOARD / JOYPAD / JOYSTICK, Enter cycles `0x4e90d0`, applied to
  `0x4dc11c` by config / Accept): jump hook `game_hook_options_controller_value` (0x4433eb ->
  0x443497, `recomp_menu.cpp`) draws "3DS" as plain text at the value's place and registers an
  off-page placeholder; `game_hook_options_rows_done` gives the config button (item 2, same row) the
  value's up / down links (DIFFICULTY / DETAIL LEVELS: written, the placeholder has none) and points
  links to item 1 at it (D-pad: DIFFICULTY -> config -> DETAIL LEVELS, checked with
  `MOTORACER_MENU_DUMP=1`: cursor 0, 2, 3, 2, 0). CONTROLLER is JOYSTICK at every start (`game_hook_input_loaded`, pad-only hosts) and per
  frame (`apply_controller_preset`).
- The controls page (12, per frame 0x444f30) is read-only. The game shows one column, by `0x4e90d0`:
  keys (KEYBOARD) or joystick inputs (JOYPAD / JOYSTICK: "%s Button %d", arrow icons for the axes), and
  **binds whatever is pressed while it is open** to the highlighted row (`0x53f790`, Accelerate when it
  opens; the rows have no D-pad links, the original picks a row with the mouse), removing it from the
  row that had it: keyboard mode the key (0x44500d), joypad / joystick mode the joystick input polled
  every frame (0x4450b6 / 0x445100 -> `0x418c60` -> `0x431140`). With a pad every press binds (A, B,
  X, the D-pad = Y axis), and the polling stops the runtime's menu keys (`game_reads_pad`), so only
  Start (always Escape) left the page — after being bound itself. That is how the owner's layout got
  mixed up. Rebinding is not kept on the 3DS: the capture cannot tell a press meant to leave from one
  meant to bind, the page cannot select rows without a mouse, and the runtime's own buttons (Start,
  Select, Y, ZR / ZL mirroring A / B) depend on the fixed layout. Jump hooks at the three captures ->
  0x445258 (`game_hook_controls_capture`, 3DS only): nothing binds, the game no longer polls the pad
  there, so B / Start leave (Escape, the Back button's shortcut).
- Names (`w32::pad_input_label`, 3DS): A / ZR, B / ZL, X, Y, L, R, SELECT, START, "Circle Pad /
  D-Pad" for steering (the action says left / right), Circle Pad up / down; the rows read "Accelerate A
  / ZR", "Turn Left Circle Pad / D-Pad", "Higher Gear R", ... (`game_hook_joy_label`). Under the rider
  picture, left of Back (items: Back 260..380 x 420..460, rows 251..602 from y 148, 37 apart),
  `game_hook_controls_rows_done` (0x4456a9) adds "START Pause", "SELECT Speedometer", "Y (hold) Rear
  view" (the runtime's buttons, not game bindings) and clears the row highlight (`0x53f790` = 7: only
  compared with the row numbers).
- Reset (`apply_controller_preset`, 3DS branch, per frame once the options are loaded): CONTROLLER 2,
  joystick column `k3dsJoy`, keyboard column the shipped CONFIG.BPT's (Up, Down, Left, Right, A, Z,
  Space; the runtime's pad keys Escape / Tab / F7 must not drive). Logged once when anything differed:
  `controller: 3DS layout put back (... was <row>:<key>/<joy> ...)`. The game saves the bindings and
  CONTROLLER to CONFIG.BPT at exit; nothing else is touched (difficulty, volumes, names, records). No
  version marker: every start, so a console that crashes before saving still starts with the layout.
  `ControllerPreset=0` has no effect on the 3DS.
- Azahar: a CONFIG.BPT saved (clean exit through Exit) by a build with a temporary test aid that set
  JOYPAD and rebound every row (keys Esc, Tab, F7, Enter, Z, Space; joystick B, Start, Y down, Y,
  none, A) -> `put back (was 0:27/1 1:9/7 2:118/-5 4:13/3 5:90/-1 6:32/0)`, Options shows CONTROLLER
  3DS, the controls page the 3DS layout (A / X / D-pad / B pressed there: nothing changes, B leaves),
  and a Speed Bay race driven with A: 0 -> 108 -> 123 km/h at race frames 150 / 450 / 750.
- Scripted input in the menus (`MOTORACER_FAKE_HID`): a page starts in mouse mode with no item
  selected; the first D-pad press only selects item 0, and presses during the page's transition are
  lost. Options › config: `DOWN DOWN A` once the page has settled (~15 s after the main menu's A).

### Race layout: 400x240 top, HUD on the bottom
- 3DS display mode 400x300 with the 3D band made 240 rows (`game_hook_band`, `MOTORACER_3DS_BAND`): the
  race renders 400x240, 1:1 on the top screen.
- HUD split (as the desktop's hud_record / hud_apply): draws with every vertex at sz 0 or 1/65536 are
  HUD; they are grouped into elements (overlapping boxes, 3D needles inside a sprite box join it).
  Elements in the middle column (GET READY, countdown, lap / wrong-way messages) and any larger than half
  the screen stay on the top screen; the corner groups (lap + time, best lap, time / position, gauges)
  go to the bottom screen, each region's box sticky over a race (no jumping as elements appear), over a
  blue-grey gradient. One fixed scale per group for the whole race (2026-12-19; before, the scale was
  chosen per frame from what fitted, and the top-right group took 2x for the first frames until the
  TIME / POS lines appeared — the owner's "very big at the start"): the gauges `MOTORACER_3DS_GAUGES`
  (default 1.5; 1 or 2), everything else 1:1, the game's point sampling, on whole pixels, 4 px from the
  edges; left groups anchored by the band's left edge, right ones by their box's right edge, top-row
  groups by the band's top edge (the game's rows 1:1, 2 px down), the others by their box's bottom /
  centre. At 1.5x game pixels alternate 2 and 1 screen pixels; with the texel rewrite
  above every sample stays in its own texel, and the result reads cleanly (2x took 190x136 of the
  screen: "a bit too big"). A group that would overlap one placed before (the gauges first) slides
  towards the middle row (the transient start list at the bottom left). Speed Bay: lap / lap time top
  left, best lap (+ the best-lap list after a lap) and TIME / POS top right, gauges bottom right; the
  middle-left holds the track map (below). The big dial's right side is cut at the band's
  edge by the game itself (400-wide mode), as before.
  Elements are formed from boxes that touch within half a text height, so a message passing a corner
  element merges with it; the merged element is then too big or central and stays on the top screen
  whole (the speedometer flashing at the start in the windowed mode above; the gauges at the GAME OVER
  logo). Only the gauges are kept: draws of such an element inside the gauges' box from earlier frames
  of the race, with a texture the gauges drew (or a needle), stay on the bottom screen (`3ds hud: a
  gauge draw kept on the bottom screen`, first 8 logged). The first version (ee4ab59) did this for
  every group, and the pause menu's text (the corner texts' font) was pulled into the top-left /
  top-right groups: the owner's pause menu "cut in half between the top and bottom screens".
  The layout (group boxes, the gauges' textures) starts over at every menu frame and at the game's race
  setup (0x410120, `dx::gpu::new_race`).
- Pause menu on the bottom screen while it opens / closes (owner, f49304e: whole on top once open, "but
  when transitioning in and out, the pause menu briefly shows on the bottom screen"). The pause menu is
  drawn in the HUD's screen-space font (8x9 glyph quads, a 15x22 title, a growing panel) while the HUD
  goes on; its lines slide in from the left / out to the left and right, and a line crossing the left or
  right third formed a corner element of its own (`MOTORACER_3DS_HUD_TRACE=1` logged `B1[53,131 ...]`: the
  line at y 131 in group 1 while sliding in; another into group 2 / 0 on the way out). Signal: the game's
  in-race window slots 0x4e8904..0x4e8910 (run by 0x4126a0; the pause menu is 0x4e8904): non-zero from the
  key press, 2 frames before the menu's first draw, but cleared at once when it closes, ~15 frames before
  its closing slide ends. Now (`hud_layout`): while a slot is set and 700 ms after, the layout is frozen —
  each HUD draw by itself goes to the bottom screen only if it lies inside a group's box from before (±1)
  and, for sprites, uses a texture that group drew before the window (`group_tex`); anything else stays on
  the top screen, and no group grows. Azahar (`MOTORACER_3DS_HUD_TRACE`, a scripted race, ESC at ~frame
  700, ESC again ~frame 835): no 8x9 / 15x22 glyph and no panel on the bottom screen in any frame of the
  opening, the open menu or the closing (before: the sliding lines in groups 1 / 0 / 2); the corner HUD
  stays on the bottom. The game itself draws only part of its HUD while paused (frames alternate between
  ~5, 15 and 16 HUD sprites, the gauges not at all, and during the closing slide only the gauges): the
  bottom screen shows what it draws (unchanged, same as before the fix). The trace shows it is the game's
  draw list, not the split.
- Timer "hopping" on the bottom screen when time runs out (owner, f49304e). The remaining time blinks
  (its digits at 356..399, 57..74 drawn every other moment, orange then red); with them gone the TIME /
  POS element of the top-right corner splits, and POS alone (332..400, 75..94) has its centre in the
  middle row: it became group 4 with a placement of its own, and went back to group 3 when the digits
  came back (trace: `B4[352,75 ...]` in 313 frames of a timed-out race). Placement was already stable
  (sticky boxes, fixed anchors); the assignment was not. Now an element lying inside a group's box from
  earlier frames of the race stays in that group, wherever its own centre is; only elements outside every
  known box are placed by region. Azahar, a race left to time out (`MOTORACER_3DS_SHOT_RACE` every 2nd
  frame through the blinking): no group 4 any more, POS / the position number / TIME stay on the same
  pixels while the digits blink from 10 to 00. The other changing elements (the lap counter and lap times
  top left, the best-lap list growing under BEST LAP, LAST LAP / WRONG WAY / checkpoint messages in the
  middle column, which stay on the top screen) were already inside their groups' boxes.
- Speedometer missing in later races (owner, ee4ab59): the game hides it for its race-end sequence
  (0x412a3a: ShowCounter saved at 0x4dbe38, set 0, flag 0x504ea0) and puts it back in 0x411010; the
  race setup 0x410120 clears the flag without restoring, so leaving a race before the restore kept
  ShowCounter 0 (saved to CONFIG.BPT at exit too). The owner's log: `speedometer: hidden` at the first
  race's end, no speedometer line after. `game_hook_race_setup` (0x410258) restores the saved value
  when the flag is still set (`speedometer: shown again ...`); the hide is logged
  (`speedometer: hidden by the game for its race-end sequence`). All platforms.
  `MOTORACER_3DS_DUMP=<race frame>` logs a frame's commands with their boxes (`MOTORACER_3DS_DUMP_VERTS=2`:
  the HUD draws' vertices only).
- Exact screenshots (dev): `MOTORACER_3DS_SHOT=<ms ...>` (since start) and `MOTORACER_3DS_SHOT_RACE=<race
  frame ...>` (the same race moments whatever the emulator's speed) write the three targets as the GPU
  finished the previous frame to `sdmc:/3ds/MotoRacer/shot_<ms | 1000000 + frame>_<topl|topr|bot>.raw`
  (CPU reads of VRAM at frame begin); `scripts/3ds/shot2png.py` makes PNGs as the screens show them.
  Azahar's window is scaled by a non-integer factor: no use for pixel-level checks. The run that reaches
  the REPLAY prompt and the TOP 5 page: the race autokeys + ` 40000 -UP`, `MOTORACER_WARP=12
  MOTORACER_LAPS=1`; the prompt comes ~2550 race frames in (after the finish camera and the credits),
  answered by itself after a few seconds, then RESTART / QUIT RACE (`DOWN ENTER` -> TOP 5). Restore the
  staged `game/data/bestscor.dat` from the GOG copy first, or earlier test records change what TOP 5
  shows.
- Elements on the move stay on the top screen (owner, 2026-12-22: menu elements "on the bottom screen
  moving away at the start of the race"). The race start's two information lines (8x8 glyphs at y 206 /
  230, sliding left ~10 px a frame) became group 2 once past the left third (trace: `B2[...]` in race
  frames 6-18) and grew its box (the track map shrank to make room). Now an element that overlaps one
  of the previous frame but has fewer than half of its sprite quads equal to a previous one (place,
  texture, the first vertex's texel coordinates: the lines move 7-11 px a frame with 8-px glyphs, so
  places alone often coincide) stays on the top screen, unless it lies inside a group's box from before
  (the gauges' moving parts, the blinking time). The HUD's text never moves (digits change in place).
  Azahar trace (3 races on the 716-sector track, frames 0-2800): no group 2 at any frame; the lines
  slide out on the top screen.
- Best lap / timer "misaligned" on a track without a record (owner, hardware 2026-12-22: bottom shot
  with BEST LAP and its row 29 px below the LAP TIME group; log `group 3 box 221,2..400,94 -> ... at
  -84,30`). Two causes. (1) At each lap the game pops the lap time out of the corner lists in big glyphs
  (25x17) and flies it to the middle of the screen (and the LAST LAP banner leaves to the right). In its
  first one or two frames the glyphs touch the lap / lap-time and TIME / best-lap elements, which are
  mostly still, so the element motion test took them for still: drawn in groups 0 / 3 for a frame and
  growing their sticky boxes for the rest of the race (group 0 to x 131-149, group 3 to x 221-239;
  trace `B3[221,58 25x17]` at the lap). The grown boxes overlapped on the bottom screen and group 3 slid
  down 28 px; the banner made a group 4 of its own. (2) Without a record the top-right group is TIME /
  POS alone at first (y 45..94) and was anchored by that box at the top of the screen; when the first
  lap gave a best lap (y 2..) the box grew upwards and TIME / POS jumped 43 px down. The relative
  arrangement inside the group was always the game's (`MOTORACER_3DS_HUD=0`, new: the HUD stays on the
  top screen as the game draws it: the best-lap row is the time left of the name tag there too).
  Now (`hud_layout`), per sprite quad against the previous frame: unchanged (same glyph, same place),
  placed (something was at its place: a digit changing in place, a blinking tag) or shifted (the same
  glyph, same size, gone from its old place, moved by a displacement at least 3 quads share: rigidly
  moving text; a copy of a glyph that is still at its old place does not count, e.g. a blinking lap
  tag next to the same tag on the next row). Shifted quads stay on the top screen; a quad new at its
  place outside its group's box (or in an element that has one) is drawn on neither screen for that
  frame, so a group grows only by what has stood still for a frame (a new best-lap row and a group's
  first frame come one frame late); an unchanged quad inside a group's box with a texture that group
  drew stays in the group when its element is merged with a passing message (too big / central /
  moving: before, only the gauges had this, and the lap group went to the top screen for the lap pop's
  first frame). A model (a needle) goes with its element's sprites (hidden with them; before, at the
  race start the needle alone was the gauges' first box for a frame and the dial then moved the group).
  Top-row groups are anchored by the band's top edge, so TIME / POS have the game's place
  (bottom y 47) from the start and nothing moves when the best lap appears.
- Race start information lines on the bottom screen (owner, hardware 2026-12-22: "some red HUD elements
  quickly move off of the top screen"). They are the game's video-mode lines (`400X240`, `LETTER BOXED
  FORMAT`, `FULL SCREEN`, `030`, `VIDEO 256.00M TXT 256.00M`: 8x8 glyphs on red bars, y 206..238), shown
  in every race on every platform and slid out to the left over race frames 0-17 (`MOTORACER_3DS_HUD=0`
  shows the same on the top screen). Kept on the top screen (474644f) they were the only HUD left there,
  a red flicker at the bottom left of the picture. Chosen: the whole block on the bottom screen, as one
  piece with its slide, so all of the race's HUD is on one screen and the start reads as the game's
  animation; an element in the first 90 frames of a race whose box starts at the band's left edge, lies
  in its bottom fifth and is made of quads at most 8.5 px high is drawn 1:1 at the bottom screen's top
  left (anchored by the block's first-frame top, so lines leaving do not move the rest). Not at the
  game's own place (bottom left): there the longest line ran over the small dial for ~5 frames. Nothing
  else is at the top left then (the lap group comes after the countdown, ~300 frames; the track map is
  fitted 45 frames in, below it), and the lines join no group, so no sticky box and no map box changes
  (the earlier problem: group 2 grew and the map shrank). `MOTORACER_3DS_HUD_TRACE`: group 6 = these
  lines, 7 = drawn nowhere this frame; `=2` logs the bottom screen's draws only (a line holds ~60).
- HUD draws are drawn at screen depth in both eyes.

### Track map on the bottom screen (2026-12-19)
Owner: "see if you can either put a map or reverse view behind the HUD". A rear view is a second 3D
render of the scene (game-side camera, transform, faces, polygon setup and the GPU drawing it again,
on top of the stereo pair): too costly while races are near the frame budget. A map is a few hundred
small triangles: done. `runtime/src/n3ds/race_map.{h,cpp}`; hooks in d3d_c3d.cpp: `Frame::map`,
`n3ds_map::snapshot` in `render()` (race presents, before the arena flush), `n3ds_map::draw` in
`bottom_screen()` (after the gradient, before the HUD replay).
- Data (guest memory, as dev_warp.cpp / dev_trace.cpp / native_race_e.cpp read it): track object
  `0x52c108` = {sector array, count `[0x52c10c]`}, 252-byte sectors, +0 the centre point (x, y, z) —
  the loop the riders and the AI follow (Speed Bay 788 sectors, the others 648-1048); bikes `0x581218 +
  0x3209 * i`, i = 1 .. `[0x509bac]` - 1 (the bike draw loop 0x458b80), active when `[+0x68]`, position
  `+0x30` (x, y, z); the player's index `[0x508834]`.
- Outline: built on the game thread when the sector array, count or sector 0's centre change (a new
  track): x right / z up (the view from above), the box and turn (15-degree steps, unturned unless a
  turn gains 10%) that show it largest — among the free boxes the HUD groups leave (below) — then the centre line simplified to within 0.3 pixel
  (chords up to 40 px: 65-112 points per track) and drawn as a ribbon (core 1.8 px, 0.7 px fringes
  fading to alpha 0: the PICA has no line smoothing) plus a start / finish tick at sector 0. One linear
  block (vertices + indices, 270-460 vertices), flushed once; the previous track's block is freed when
  `g::done()` passes the ticket issued when it was replaced.
- Riders: each frame a 13-vertex soft disc per rider (opponents near white r 1.9, the player amber r 2.8
  in a dark ring), written into the frame's recording arena (`g::alloc_vertices`), so the hand-over's
  `arena_flush` covers them; one static index buffer (40 discs) in linear memory, flushed once. Riders
  outside the track's extent (+5%) are skipped; no dots, no outline when the data is not sane (count
  8..20000, array inside guest memory, finite centres). Only race frames draw it (menus never); in the
  pause menu and replays the data is there and the map stays.
- Drawn flat on the bottom screen (eye 0, its own blend / TEV state, then `state_dirty()`), so the 3D
  slider has no effect (checked with `MOTORACER_3D_FORCE=1`). No depth test or write: the HUD is
  replayed over it.
- Cost (Azahar, emulated time, `MOTORACER_GPU_STATS=1` logs `3ds map: per frame snapshot X us (game
  thread), draw Y us (replay), N triangles` every 600 race frames): snapshot 25 us, draw (citro3d
  command building) 31 us, 882-1116 triangles (outline ~430-670, dots 24 x 18). The c3d cpu / gpu
  averages showed no difference on / off beyond run-to-run noise (Azahar's GPU times are not
  hardware's). GPU: two draws of tiny triangles (a few thousand pixels): expected well under 0.1 ms.
- Checked in Azahar: Speed Bay and five more tracks the select page reaches (668, 648, 716, 1048, 848 sectors), Speed Bay
  in Reverse mode (`MOTORACER_UNLOCK=reverse`: same sectors, the riders go the other way),
  `MOTORACER_3DS_GARBAGE=1` (no magenta). The race start's sliding lines no longer reach the bottom
  screen (see the HUD notes).
- Box (2026-12-22; owner: "Desert level's bottom screen map could be adjusted better to fit lap times").
  It was one of two fixed boxes (tall 8,30..168,232 or wide 8,30..228,160); on the desert track (716
  sectors here) the lap / lap-time group grows a line a lap to y 52 and the best-lap list widens the top-right
  group to x 137 on the bottom screen, into those boxes. Now `hud_layout` hands the groups' boxes as
  placed on the bottom screen (`hud_rects`) to `n3ds_map::snapshot`; the candidates are every rectangle
  whose edges are the screen's (6 px margin) or a group box's (4 px gap) and that overlaps none
  (`free_boxes`), with the top-row groups extended 16 px down (their lists grow) and the lap / time
  group reserved before it first shows (~5 s in, after the countdown). The fit (box and turn) is the
  largest scale over all of them. Fitted once the boxes have stayed the same for 45 race frames (the
  groups appear over the first second), fitted again — hidden meanwhile, same wait — when a group's
  real box reaches into the map's, or when a 15% larger fit has become free. Azahar, the 716-sector track, 3
  laps (`MOTORACER_WARP=12 MOTORACER_LAPS=3`, exact bottom-screen shots at race frames 60-2800; two
  runs, the same result): fit
  at frame 45 (6,43..170,234, 0.00202 px/unit), one refit at frame 889 when the best-lap list widened
  (6,116..170,234, 0.00159); no overlap with any group in any shot (before: 6,134..170,234 at 0.00148,
  under the race-start lines' group 2, and the fixed boxes ran into the lap times).
- `MOTORACER_3DS_MAP=0` turns it off. Open: hardware look (size of the dots and line on the real
  screen) and cost; the other tracks with this fit (the select page's scripted RIGHT presses were not
  reliable: 3 and 9 presses both reached the 716-sector track, 8 the 648-sector one, which looked
  fine with an earlier build of this fit; Speed Bay likewise).

### Stereo 3D (reworked 2026-12-19 after the owner's first hardware run)
- Everywhere the slider is above 0.02: races, the intro, the menus. Both eyes replay the same recording
  with a shift in the vertex shader: clip.x += eye * (1 - clamp(conv / sz, floor, 1)^gamma) + eyc, i.e. nothing
  in front of the screen plane (sz <= conv sits on it), the full separation at infinity; gamma < 1
  spreads the depths beyond the plane (1 would be the physical parallax, which puts everything past the
  bike almost at infinity).
- Measured sz (`MOTORACER_3DS_DUMP_EVERY=<n>` dumps every n-th presented frame): the player's bike
  0.006-0.0096, track / scenery 0.01-1 (median ~0.16, 90% below 0.42), menu and intro models
  0.014-0.09. The old screen plane (conv 0.02, pop-out up to 1.5x) put the bike at the largest pop-out:
  the owner's "too close and flat".
- Defaults: 20 px total separation at infinity at full slider (`MOTORACER_3D_SEP`), race screen plane
  0.0045 just in front of the bike (`MOTORACER_3D_CONV`; the bike then sits ~2.5-6 px of disparity
  behind the screen, scenery 15-18 px), menus / intro 0.012 (`MOTORACER_3D_CONV_MENU`), gamma 0.5
  (`MOTORACER_3D_GAMMA`). HUD-depth draws (sz 0 / 1/65536) stay on the screen plane.
- Replay cameras (owner, hardware, 2026-12-22: "certain replay camera angles look very flat in 3D").
  Replays and the attract-mode demos cut between the chase view and trackside cameras 1000-15000 units
  from the bike (`MOTORACER_3D_CONV_LOG=1` logs the player's distance along the view axis every 10th
  race frame: chase 460-600, trackside up to ~15600). With the fixed plane 0.0045 a trackside view put
  everything in the far part of the curve: Azahar exact shots of the attract demo (western town and
  canyon track), block disparity
  7-19 px (one view 5-11 px) of the 20 at full slider. Now (`race_conv`, d3d_c3d.cpp) the plane moves
  out when the bike is farther than the chase view: conv = 0.0045 * z / 600 (the bike keeps its chase
  depth, ~5 px), but no farther than the depth nearer than which 3% of the frame's 3D triangle area lies
  (`scene_near`, log buckets; a low camera's road in front of a far bike would otherwise go flat on the
  screen plane — tried first, the measured shot had most of the picture at 0 px). Camera `[0x4dc0f8]` of
  the table `0x5161c0` (0x238 bytes): position +0x98, view matrix +0x68 row-major, column 2 the view
  axis (checked against the bike's measured sz in the chase view: z 503 -> sz 0.0077); the bike
  `0x581218 + 0x3209 * [0x508834]` +0x30. Smoothed in log space (0.25 s), a camera cut (z x1.6 in a
  frame) is taken at once. Chase and cockpit views keep 0.0045 exactly (the scene scan is skipped:
  100-400 us of Azahar time per trackside frame). Measured, the same demo moments: 2-18 px (the
  nearest scenery 2-4 px; the screen centre, where a trackside camera holds the bike, 10-14 px, was
  14-16). The bike itself does not come to the screen plane when road or scenery lies between it and
  the camera (the usual trackside view): the cap keeps that foreground out of the plane, and the
  spread goes to the whole scene instead. Hardware: whether the trackside views now read as deep
  enough, and the smoothing at camera moves. `MOTORACER_3D_CONV_FOLLOW=0` (dev) gives
  the fixed plane back.
- Cameras with the bike behind them (QA E3, 2026-12-22: Speed Bay's sail close-up under the
  "Copyright 1997 Delphine" credits, 0 px everywhere but the sky). After the finish the game rolls its
  credits over shots of the scenery taken from cameras that look away from the player's bike (bike z
  -4000..-5600 along the view axis; also the replay's "road ahead" views, the bike coming from behind). The
  race-end sequence picks its shots at random: the sail is one of them, the trophy tunnel and the road
  ahead others. `race_conv` gave these the fixed chase plane 0.0045 like the cockpit view, and their
  subject lies just there: the sail at sz ~0.005 or nearer, on or in front of
  the screen plane, i.e. flat; the road-ahead credits shots had the road at 0-1 px. Now a camera with
  the bike more than 600 units behind it (z < -600, logged "(behind)") takes the scene's near depth
  alone as the plane (`scene_near`, 3%), clamped to 0.25..40 x the chase plane (so nearer than 0.0045
  when the scene is), smoothed like the other views; a change of side (in front / behind) counts as a
  cut. Chase, cockpit, rear-ish orbit shots (z > -600) and the trackside views are unchanged (the race
  itself: conv 0.0045 in every logged frame, before and after). Azahar, the QA race (Speed Bay, 1 lap
  warp, replay; a temporary exact shot 30 / 60 frames into each behind-the-camera stretch; 5x3 block
  disparity as in check.py): before (one run, 6 shots), road-ahead credits shots road 0-1 px, sides
  5-7, sky 12-16, trophy shots 0-5 px below the sky; after (three runs, 12 shots), conv 0.0026-0.02
  (the first credits shot, right after the finish: scene near 0.0032-0.0036 against 0.0045 before),
  road 4-9 px, sides 9-16, sky 14-19; the credits text and the trophy stay on the plane (0 px). The sail
  itself was not caught again in these runs' shots (the shots are random); the QA picture of it (no
  conv log) measured the sail 0-2 px and the sky 13 at conv 0.0045, i.e. sail sz ~0.005, sky ~0.037: with
  a near depth like the logged first credits shots (0.0029-0.0036) the sail spans ~0-5 px, the sea
  ~4-6 and the sky ~14. Hardware: whether these shots now read as deep and stay comfortable.
- Flat pictures in races (CPU uploads in D3D race frames): a constant shift putting them 25% of the
  separation behind the screen (`MOTORACER_3D_FLAT`); D3D sprites at sz 0 stay on the plane.
- Menus: one depth scheme (2026-12-19, owner on f49304e: "the sudden 3D depth change between the previous
  menu and the biker select is pretty jarring ... at first the menu and biker are behind the transition,
  then suddenly the biker pops out"; and "the cards in the main menu could be raised a bit more than the
  background"). How the menus are drawn (dumps with `MOTORACER_3DS_DUMP_EVERY`, which now log the time
  on the shot clock and the menu page): a page at rest is a CPU-drawn 640x480 picture (`present16`, or an
  upload in a D3D frame); a page transition is D3D: the new page's picture (upload) under the old page as
  a full-screen textured mesh (131 triangles) that starts at sz 0.0284-0.0287 on every transition seen
  (title, name, main menu, select mode / race, bike) and shatters towards the viewer down to sz 0.004 in
  ~1 s; the bike page is its picture plus the rider (sz 0.0214-0.0248); the name page its picture plus 3D
  letters that fly in from sz ~0.09 to rest at 0.036-0.0375; the title a light sweep at sz 0.081. The
  f49304e rule (screen plane at the frame's nearest model, picture at 0.4 only in frames with models; 0.25
  otherwise) changed every depth whenever models came or went, and took the shards for models.
  Now one fixed scheme for every non-race frame (`gfx3ds.cpp` `stereo_menu_*`, `d3d_c3d.cpp` render()):
  - every picture at 0.4 of the separation behind the screen (`MOTORACER_3D_MENU_BG`; 8 px at full slider);
  - the page's sprite buttons / cards (the game's item list, as `menu_nav.cpp` reads it, at their current
    slide-in position each frame; `n3ds_gfx::menu_cards`) drawn again over the picture as their own quads
    at 0.2 (`MOTORACER_3D_MENU_CARD`; 4 px; `MOTORACER_3D_MENU_CARDS=0` off). The item list is rebuilt
    by the next page's set-up the moment a button is pressed while the old picture stays a few frames:
    the old boxes are kept and eased back to the picture's depth (150 ms), the new page's eased forward
    (300 ms) from the transition's first frame (the new page under the shards) — no card snaps. The
    picture's own copy of a card shows ~2 px beside it per eye (the card's "edge"), by design;
  - 3D draws by one fixed curve 1 - (conv / sz)^1.57, never deeper than the pictures (a floor on conv / sz
    in the vertex shader, `eyc.z`): full-screen meshes (`Cmd::page`: a textured draw spanning 3/4 of the
    picture each way; looked for only after a non-race present) with conv 0.0207, which puts a page at rest
    (0.0287) exactly on the pictures' depth and brings the shards forward to the screen as they fly at
    the viewer; models with a screen plane per page (`stereo_menu_model_conv`): 0.0207
    (`MOTORACER_3D_MENU_CONV`; the rider's front ~1 px behind the screen, its back ~5 px), the name page
    0.035 (`MOTORACER_3D_MENU_CONV_NAME`; the letters fly in from the pictures' depth to 1-2 px), the
    title's sweep on its picture; gamma `MOTORACER_3D_MENU_MODEL_GAMMA`;
  - name letters "buggy and shaking again" (owner, hardware, 2026-12-22): the letters are one untextured
    draw of 0..598 x 102..456 at rest (546-630 triangles, sz 0.0266-0.039); the page test had no
    texture condition, and as the letters turn the draw's height crossed 360 (3/4 of 480) about every 15
    frames: those frames took conv 0.0207 and the floor, and every letter jumped from 0-2 px to the
    backdrop's 8 px and back. Exact shots every 3rd frame on page 15 (`MOTORACER_3DS_SHOT_PAGE=15 30 3
    40`, dev): 11 of 40 at 8 px before, none after (0-3 px once flown in). Only textured draws are pages
    now (the shards carry the old page's picture). The other suspects were checked and ruled out: w = 1
    for untextured draws is still applied (`set_perspective(c.tex != nullptr)`, the letters' tex is null),
    and the 1/16-pixel snap moves a vertex by at most 1/32 px. Mono (slider off) was never affected;
    the desktop build was not compared (no desktop build on this machine);
  - before the first CPU-drawn menu frame (the intro's 3D scenes) the models keep the scene curve (conv
    0.012, gamma 0.5); its pictures are at 0.4 already.
  Measured (Azahar exact shots, `MOTORACER_3D_FORCE=1`, sep 20; block disparity left vs right eye over
  the top screen every 120-250 ms through title -> name -> main menu -> select mode -> select race ->
  bike page -> race loading): every picture 8 px on every page and during every transition (before: 5 on
  plain pages, 8 on the bike page, 3-9 jumping during transitions), cards 4 px (main menu Solo / Link /
  Options / Exit, select mode cards, arrows and buttons, the title's Start), 6 px mid-ease after a press,
  the shards from the pictures' depth to 0 px as they fly out, the bike page's rider 1-3 px from its
  first frame under the shards, the name letters 1-2 px. (A shot can catch a frame replayed for a CPU
  read-back, left eye only — one such pair read 4 px; not a displayed frame.)
- Edges: in full-screen pictures the 3D draws are enlarged horizontally by (1 + sep / 400) about the
  centre in stereo (overscan) so the shifted far plane still covers the screen edges (no black strip);
  4:3 pictures shift into their black bars.
- `MOTORACER_3D_FORCE=<0..1>` fixes the slider (the emulator's slider is not scriptable). Azahar shows
  both eyes with `[Layout] render_3d=1` (side by side; with `layout_option=1` each eye is large) in its
  qt-config.ini — the owner's file: back it up and restore it byte-identically around a test run.
  Verified both eyes there: race, pause menu, menus, no undefined pixels with MOTORACER_3DS_GARBAGE.
  The owner (New 3DS): "the 3D feels great" with these settings; the top-left corner artifact in 3D was
  hardware-only (see Scissor above).

### Measured (Azahar, New 3DS mode; emulator timing is not hardware timing)
- Menus ~55-58 fps; intro D3D animation 30 (its own pacing).
- Race, mono: 26 fps at the start (full grid in view) to 31-49 fps later; present 5-8 ms of a 30-38 ms
  frame (citro3d command building ~13 us per draw); `MOTORACER_PROF`: the game's own render natives
  (faces / faces2 / transform / poly setup / flush ≈ 15-18 ms) dominate. Stereo: ~22 fps at the start
  (the replay runs twice).
- `MOTORACER_GPU_STATS=1`: every 5 s fps, `late` (presents that came a refresh or more after the previous
  one: a refresh showed the same picture), draws (merged), triangles, texture conversions, replay time
  per frame (and its vsync / GPU wait, and `frame end` = time in C3D_FrameEnd), the game thread's
  hand-over time (and its wait for the render thread), citro3d CPU (begin..end) / GPU (submission..queue
  done) times averaged over the window with the window's maxima, sync / render thread, free linear memory.
  With the render thread, `replay` includes its vsync wait (~16.7 ms at 60 fps); its own work is
  replay - vsync/gpu wait.
- Owner's New 3DS (build 438afdd, before the render thread): races 48-60 fps, mostly 57-60; present CPU
  4-6 ms, citro3d CPU 2-5 ms, GPU 5.5-11 ms per frame (mono). In stereo the GPU draws the top screen
  twice: hence RGB565 targets / no stencil / one clear fewer; unmeasured on hardware yet.
- Render thread, Azahar, the scripted race (same 10 s window): mono 26.1 -> 33.0 fps (game thread no
  longer replays: hand-over 0.5 ms instead of 8 ms; the render thread's replay 8 ms runs alongside);
  stereo 33 fps as well (replay 15 ms on core 2, still under the game thread's ~30 ms). Azahar runs the
  cores interleaved on emulated time, so core 2's parallel work does show; the absolute numbers are not
  hardware numbers.

- Render thread + command-list-only flush, Azahar, the scripted race (`MOTORACER_GPU_STATS=1
  MOTORACER_PROF=1`, mono): the heavy start windows 30.8 / 32.1 fps sync -> 41.8 / 42.4 fps with the
  render thread, "present" on the game thread 8.7 -> 1.2 ms per frame (`MOTORACER_PROF`); later windows
  60 fps either way. Hardware (hw5 log, sync, 2026-12-19): "present" 6.3-7.2 ms of the game thread's
  16.8 ms (replay 4.8 incl. 1.1 vsync/GPU wait, hud layout and hand-over ~1.3), draw-only frames 16.1 ms:
  the game thread had no headroom. Expected with the render thread: ~11 ms per draw-only frame and ~12
  per logic frame on the game thread; the render thread then needs replay CPU (B, ~3.7 ms) + GPU (G,
  9-12 ms) <= 16.7 ms, because citro3d's single command buffer makes the next frame's commands wait for
  the GPU to finish the previous one.
- GPU time floor (hw5): CPU-drawn menu frames (one textured quad, clears, transfers) show 6.4-7.8 ms
  of GPU time at ~58 fps, race frames 9-12 ms, but a few loading windows 3 ms with thousands of draws:
  most of G looks like fixed per-frame cost (clears / display transfers / queue latency), not the race's
  triangles. Unexplained; the next hardware log's per-window GPU average / max will tell more.

### GPU queue and per-frame cost (2026-12-19, overnight, no hardware)
How the GPU time is measured, and what a frame costs the GPU besides its draws (task: the hw5 "GPU time
floor" — 6.4-7.8 ms for CPU-drawn menu frames with one quad, 9-12 ms for races, ~3 ms in some loading
windows with thousands of draws).
- citro3d keeps its GX queue stopped during a frame: `C3D_FrameSplit` (every command list), memory fills
  (clears) and the display transfers are only queued, and `C3D_FrameEnd` runs them all. libctru's gxqueue
  (pinned libctru 2.7.0 / citro3d 1.7.1 sources) hands up to three entries at a time to GSP and each next
  one from the GSP event thread (core 0, priority 0x1A) on the entry's completion interrupt (P3D command
  list, PSC0 fill, PPF transfer); the last completion calls citro3d's `onQueueFinish` (the screen swaps).
- `C3D_GetDrawingTime` (the old "c3d gpu") = from `C3D_FrameEnd`'s queue run to `onQueueFinish`: every
  entry of the frame back to back, plus a GSP round trip per entry (interrupt -> GSP on the system core ->
  event -> next entry). No vsync wait is in it (nothing in the queue waits for a vblank). It is a fair
  "GPU busy" for the whole frame, but it cannot tell clears from draws from transfers. So the GPU work of a
  CPU-drawn menu frame is: a fill of the top target (colour + depth: 2 x 384 KB, two fill units), the
  quad, a fill of the bottom target (2 x 300 KB), and two display transfers (VRAM -> FCRAM framebuffers:
  read 384 + 300 KB, write 288 + 230 KB BGR8), ~6 queue entries — in stereo another fill and transfer.
  At 6.4-7.8 ms that is a fixed cost of the same order as a race frame's draws; the hardware rate of
  fills / transfers is not documented well enough to split it by reasoning alone.
- GPU timeline (`MOTORACER_GPU_STATS=1` or `MOTORACER_PROF=1`), new log line every 5 s:
  `3ds gpu timeline: N frames | span S ms (max), after frame end A, before B, early wait W | fills F/frame
  x ms (2nd buffer ...), lists L/frame y ms, transfers T/frame z ms`. GSP event callbacks (PSC0 / PSC1 /
  PPF / P3D) timestamp every completion; per frame the time from the previous completion (or the queue's
  first run) to each one is added to its kind, so x / y / z are the fills', command lists' and transfers'
  shares of the span (each including the GSP gap before it), span = first run -> last completion, A =
  citro3d's own number (from frame end). With early submission B is how long the frame's entries ran
  before frame end, W the render thread's wait for them there. The next hardware log answers the floor:
  menus (fills + transfers only), races (lists per frame and their ms -> the per-draw GPU cost).
- The queue has 32 entries and libctru panics (svcBreak) when they are full; a frame with many clears
  (2 entries each) could reach that. `split()` / `clear()` now check (`queue_room`): when an entry would
  leave fewer than the 4 that `C3D_FrameEnd` adds, the queue is run and emptied mid-frame first.
- Our wrapper around the queue's callback (`queue_cb`, installed after `C3D_Init` and re-checked each
  frame) calls citro3d's and records which completion it ran for: a wait for the queue can then also wait
  for `onQueueFinish` itself (libctru clears `isRunning` just before calling it). The queue is found as the
  first member of citro3d's internal `__C3D_Context` (citro3d 1.7.1 `internal.h`): re-check on a citro3d
  update.

Changes (each an A/B switch in env.txt; defaults in brackets):
- Early submission `MOTORACER_3DS_EARLY` [on: 1 = a command list every 96 draws; N = every N draws;
  0 = off]: the GPU starts while the render thread is still building the frame. Replay order with it:
  bottom screen first (small), then the top-left eye with a command list kicked to the GPU every 96 draws,
  a kick after each eye. `kick()` = `split()` + `gxCmdQueueRun`; once the queue is active, libctru runs
  every later entry as it is added. Before `C3D_FrameEnd` the render thread waits for the queue to finish
  and empties it (`queue_drain_midframe`, with the callback wait above): `C3D_FrameEnd` sets the swap
  flags after queueing the transfers, and a mid-frame `onQueueFinish` in that window would swap a screen
  before its transfer, or never — the swap-flag race of the earlier notes. The wait costs nothing on the
  critical path (the transfers would queue behind those entries anyway). Without it citro3d's render
  thread needs B (command building) + G (GPU) per frame (`C3D_FrameBegin` waits for the previous frame's
  GPU work before reusing its one command buffer); with it about max(B, G) + the tail (last list +
  transfers). draw_quad's vertices are flushed at every split now (they may be read before frame end).
  Off by itself after a render thread hang (`render_thread_hang.txt`), like the render thread.
  Azahar (no GPU timing): pictures identical, stereo and mono; ~0.5 ms more render-thread time there
  (Azahar runs the GPU work inside the submitting thread's time).
- Race frames clear the top targets' depth only `MOTORACER_3DS_RACE_CLEAR` [depth; `colour` = black as
  well]: the game covers the 3D view itself and only clears depth (the PC build never clears colour
  either). `MOTORACER_3DS_GARBAGE=1` makes that fill magenta instead: in Azahar no magenta at the race's
  edges, in stereo, at the start or after the finish — only a few pixels in the finish trophy scene (gaps
  between the trophy's polygons) and single pixels at polygon seams. Those gaps showed black before; now
  they show the previous frame's pixel, as on the PC: likely the owner's "lines between geometry in the
  distance" (hardware check). Saves the colour half of the fill (one of the two fill units).
- Bottom screen in races: the HUD's gradient background writes colour and the far depth, so the bottom
  target needs no memory fill `MOTORACER_3DS_BOTTOM_FILL` [0; 1 = fill as before]. Elsewhere it shows
  black: it is cleared and transferred once, then left alone while it stays black (no transfer, no swap:
  the displayed buffer keeps the black picture) `MOTORACER_3DS_BOTTOM_SKIP` [1; 0 = every frame]; an
  applet (HOME Menu, keyboard) resets that. Saves a fill and a transfer per menu frame.
- 8-bit paletted textures as RGB565 / RGBA5551 `MOTORACER_3DS_TEX16` [1; 0 = RGBA8]: half the memory
  and texture bandwidth; the game draws a 16-bit 565 picture anyway (Azahar screenshots: no visible
  difference).
- Textures in VRAM `MOTORACER_3DS_TEX_VRAM` [1; 0 = linear memory]: the PICA samples VRAM much faster
  than FCRAM, which the four CPU cores share. The CPU cannot write VRAM (citro3d's own comment; its
  `C3D_TexLoadImage` uses a GX texture copy too): the conversion stays in linear memory as a staging copy,
  the frame that first uses it carries the upload (`Frame::uploads`), and its replay queues a GX texture
  copy before any draw (`copy_to_vram`); the staging copy is freed when that frame's ticket is done, the
  VRAM block like the texture (`C3D_TexDelete` frees by address). VRAM free after the targets: 3.95 MB;
  a texture goes to VRAM only with 256 KB left after it, else linear memory as before. Race: linear free
  25.8 -> 29.1 MB (Azahar).
- Framebuffers (dev A/Bs, default off): `MOTORACER_3DS_FB565=1` RGB565 framebuffers (transfers write a
  third less; the game's own 16-bit look, but the RGBA8 targets' smooth gradients get 565 banding);
  `MOTORACER_3DS_VRAM_FB=1` framebuffers in VRAM (transfers VRAM -> VRAM; ~1.6 MB of VRAM less for
  textures; how the HOME Menu / keyboard applets treat VRAM framebuffers is untested).
- Not done: RGB565 colour targets (the frame-1 hang on hardware was RGB565 + D24). Unproven suspect:
  a 16-bit colour buffer with a 24-bit depth buffer (the usual pairs are RGBA8 + D24S8 and RGB565 +
  D16); alignment is less likely (citro3d allocates and sizes the targets itself). D16 would need the HUD
  depths re-spaced (0 and 1/65536 are 1 apart in 16 bits). ETC1: runtime encoding
  costs loading time, and colour keys need ETC1A4 (8 bpp: no gain over 16-bit). A texture atlas: wait for
  the timeline's per-draw cost. Reusing the left eye's command list for the right eye: with early
  submission the GPU, not command building, is the stereo limit.

Old 3DS (Azahar `is_new_3ds=false`, the owner's qt-config.ini backed up and restored byte-identically
around the run): boots, menus, races, sync replay on the game thread, early submission on. Azahar gives
the .3dsx a 96 MB region and does not slow the CPU to 268 MHz, so its fps says nothing; memory in a race:
malloc 23.4 MB, linear 11.4 MB used (command buffer 2 MB, three 2 MB vertex arenas, framebuffers 1.6 MB,
upload textures 1.5 MB; race textures in VRAM). A real old 3DS (64 MB: ~56 MB left -> 36 MB app heap +
20 MB linear) fits with room. Speed there: CPU-bound, ~3x the New 3DS per frame (268 vs 804 MHz, no L2),
replay included: expect ~20 fps races.

### Hardware-only risks (fixed 2026-12-22, from a review against the libctru 2.7.0 / citro3d 1.7.1 archives)
None of these shows in Azahar; all were found by reading the libraries' disassembly.
- Read-back (`download_target`, mixed CPU / GPU menu frames): `C3D_SyncDisplayTransfer` outside a frame
  queues the transfer, runs the queue and waits with `gspWaitForEvent(GSPGPU_EVENT_PPF, false)`; libctru's
  PPF LightEvent is sticky (every frame's screen transfers set it), so the wait returned at once and the
  CPU invalidated and read the buffer before the transfer had run (stale / uninitialised pixels). Now
  `g::transfer_begin()` waits for the previous queue and citro3d's callback first, `g::transfer_wait()`
  after it for the queue (`gxCmdQueueWait`: libctru's isRunning) and the callback (`cb_last`), then the
  invalidate and the read. (Inside a frame `C3D_SyncDisplayTransfer` only queues the transfer: it is
  never called there.)
- citro3d internals used by gfx3ds.cpp: the GX queue as the first member of `__C3D_Context`
  (`gxCmdQueue_s`: entries +0, maxEntries +4, numEntries +6, curEntry +8, lastEntry +10, callback +12;
  libctru's interrupt handler clears isRunning, then calls the callback at +12), `C3Di_RenderQueueWaitDone`,
  `C3D_GetCmdBufUsage` (= ctx +28, written at each split only), libctru's newest-first APT hooks,
  `C3D_FrameEnd`'s flags. Checked at start (`check_queue`, after `C3D_Init`): 32 entries and a callback in
  [`__start__`, `__exidx_start`) (the program's .text + .rodata); else logged and the queue is left alone
  (no callback wrapper, no early submission, no `queue_room`, waits by `gxCmdQueueWait` only). Log:
  `3ds gfx: citro3d's GX queue checked (32 entries, callback 0x...)`. `MOTORACER_3DS_NO_QUEUE_HOOKS=1`
  (dev) takes the fallback on purpose.
- `present16` (CPU-drawn frames) flipped the Direct3D vertex arena and took a ticket while Direct3D
  draws could be pending: the latest batch pointer then pointed into a reset arena, recorded vertices
  were never flushed, and retirements tagged `issued() + 1` (textures, upload ring slots) got the CPU
  frame's ticket and were freed before the frame that drew them. present16 only uses draw_quad's
  vertices, so it no longer flips; retired textures and upload slots are kept per recording and tagged
  with the recording's own ticket in `render()`.
- Bounded waits: the APT hook drains the render thread for at most 500 ms (HOME / sleep / close), logs and
  goes on; exit waits 2 s for the render thread and 2 s for the GX queue (`gxCmdQueueWait`), and on a
  timeout logs, flushes and calls `svcExitProcess` without `C3D_Fini` / `gfxExit`.
- Command buffer: one 2 MB buffer per frame; `GPUCMD_Add` calls svcBreak on overflow. `replay()` checks
  `g::cmdbuf_full()` before each command: more than 90% used, from libctru's live `gpuCmdBufSize -
  gpuCmdBufOffset` (each split moves `gpuCmdBuf` on and shrinks the size) or `C3D_GetCmdBufUsage()`
  (updated at splits), drops the rest of the frame's draws (`3ds gfx: command buffer N% full ...`, at most
  every 5 s). `MOTORACER_3DS_CMDBUF_LIMIT=<fraction>` (dev, up to 0.9) lowers the threshold.
- Linear memory: the upload ring textures, present16's texture and the read-back buffer are checked; out
  of memory an upload slot is retried at its next use (that CPU drawing is not shown), present16 skips
  the frame, the read-back is skipped (the guest buffer keeps the CPU's pixels) after waiting for the
  flushed frame. Logged at the first failure and every 600th.
- Azahar (no caches, no real GSP timing: "no regression" only), 2026-12-22: menus, a race mono and
  stereo (`MOTORACER_3D_FORCE=1`), the pause menu in stereo with `MOTORACER_3DS_GARBAGE=1` (no magenta in
  any shot), Exit from the main menu (`guest exited with code 0`, also with `MOTORACER_3DS_NO_QUEUE_HOOKS=1`:
  `early submission off`, menus normal), old 3DS mode (sync replay, race; after the rebase onto the DSP-woken
  audio threads: the CD stream on the system core at 0x1a, the game sounds on core -2 at 0x1b, 0 dry
  blocks; the owner's qt-config.ini restored byte-identically). Read-back: the only one
  in menus and races is at the name page's exit (page 15, the page transition's shards); with a temporary
  dump the read-back buffer matched the displayed target (max channel difference 4 = RGB565 rounding)
  and the shards showed the name page. `MOTORACER_3DS_CMDBUF_LIMIT=0.03` in a stereo race: `command
  buffer 3% full ...` every 5 s, the top cut part-way and the right eye empty, no panic (a full stereo race
  frame uses more than 3% = 60 KB). Hardware must confirm: read-back pixels in that transition (stale /
  garbage shards before), HOME / sleep / close with the render thread, the old 3DS audio priority.

### Open (graphics)
- Hardware: the render thread, the cache flushes (garbage fix), RGB565 targets and the new stereo are
  unconfirmed on a console. If stereo races are GPU-bound there (GPU 5.5-11 ms per eye in mono): fewer
  draws (texture atlas), and a cheaper second eye (record the GPU command list once with the eye offset
  in a separate uniform, replay the raw commands for the right eye).
- The render thread's replay in stereo is ~15 ms (Azahar time) of core 2's 16.7 ms frame: the command
  list reuse above would halve it.
- `sync_to_cpu` downloads (mixed CPU / GPU menu frames) not visually verified; old 3DS only in Azahar.
- Hardware (2026-12-19 overnight build): the GPU timeline numbers; early submission, VRAM textures,
  16-bit paletted textures, the depth-only race clear (and whether the distant lines are gone), the
  bottom screen without fills; the A/Bs listed above.
- `MOTORACER_3DS_CULL_FLIP` (dev) flips the cull mapping if a model is seen inside out.

## CPU speed (2026-12-19)
Goal: a solid 60 fps race on a New 3DS. First hardware log (owner, 3ds 438afdd): race 48-60 fps,
16.8-20.9 ms per frame; per frame ~5 ms present, ~3.4 ms "game code (translated)", ~1.4 ms D3D
Execute, ~6-8 ms the render natives (faces + faces2 ~2-2.4, transform 0.7-1.1, flush vertex loops
0.8, states 0.6, flush polygon 0.6, polygon setup 0.6-0.9), GPU 9-11 ms in the dips. Hardware runs
the race ~2x faster than Azahar (Azahar's timing is roughly an instruction count): judge rankings by
hardware logs, instruction-count changes by Azahar.
- Per race frame (Azahar, Speed Bay start, 23 opponents): ~165 transforms (~5,100 vertices), ~170
  face-loop calls testing ~5,800 faces, ~1,180 polygons set up.
- Interpolation (`fixed_step.cpp`): `interp_apply` searched the whole list of blended dwords (~3,500)
  once per bike / camera group on every draw (~70 K compares a frame); now from the group's first
  dword, and the layout is rebuilt only when the bike count changes. This host work counted as
  "game code (translated)" (`MOTORACER_PROF_FUNCS` showed it under the race frame `0x47d660`):
  Azahar 3.6 -> 1.4 ms per frame.
- fistp (`F_TO_I32`) on ARM VFP: `vcvtr.s32.f32` (round per FPSCR: the game thread keeps round to
  nearest) / plain conversion for truncation, instead of newlib's software `rintf`. Bit-identical (a
  float near +-2^31 is already an integer, so the range test before rounding equals the one after).
- Faces natives (`0x49b7f0` / `0x49c110`): each x87 compare is one VFP compare (the status word is
  made from the last compare's operands only where it is read: before the polygon-setup calls and at
  the end); the face counter, near plane, screen rectangle and clip switch stay in registers between
  calls (written back before / re-read after each); PLD of the face after next (hardware: records
  are 64 bytes = two 32-byte lines). Transform: one compare for the near plane, vcvtr inline.
  Azahar: faces2 5.3 -> 4.0, faces 3.9 -> 3.0, transform 2.9 -> 1.6 ms per frame.
- AiLod default on (as the PSP): only bikes beyond drawing range are updated less often.
- Replays (owner, hardware: the biker rode into walls in the replay) re-simulate the race from its
  recorded inputs and frame times; the fixed step recorded per drawn frame and replayed per logic step,
  and the AI level of detail / AI speed carry kept the race's last state into the replay. Fixed
  2026-12-19 for all platforms; race and replay now match step for step to the finish line (AiLod
  stays on: its choices depend only on the simulation). 16-frame-rate.md, "Replays with the fixed step".
- Desert demo stutter (owner, New 3DS: "the demo replay for the desert track stutters a lot"). The
  attract demos are West Way (ile02, the desert) and Snow Ride (ile05), `data/demo/EA.dem`. A demo is
  not a replay: `[0x4e9834]` = 2 there (1 = a replay), a live race with every bike AI-driven, paced as
  a race (hardware log: 150 logic / 150 draw-only frames per 5 s, ~59.9 fps, as the snow demo). No
  bike has the player flag (`+8`), so the AI level of detail kept its stale default reference (slot 1's
  record) and thinned the bikes the demo's trackside cameras were showing: hardware log, desert demo
  up to 76% of opponent updates skipped, snow demo 0%. Those bikes moved in 100-200 ms jumps.
  Measured in Azahar (`MOTORACER_INTERP_JERK=1`, desert demo, before): `ai lod: ... (mode 2, player
  00584421 seen 0 times)`; as skipping rose (5 -> 34%) the stalls of bikes near the camera rose
  0 -> 359 per 5 s and the jerk ratio 0.33 -> 0.86. Fixed: without a player's bike (demo; also a
  race's end sequence, where the flag goes) a bike within R1 of the camera that draws it
  (`[bike + 0x31dd]`, as the model LOD `0x45f160` reads it) is near too, and bikes the LOD still
  thins are blended between their own updates (16-frame-rate.md, "Thinned bikes"). Races and their
  replays keep the player-only reference while the player rides (a replay must make the race's
  choices). After: desert demo 0% skipped, stalls 0-2 per 5 s, jerk ratio 0.30-0.38; cost, demo only:
  the logic step +0.4-0.7 ms (Azahar) where skipping had been on.
- Bike models (the game's own LOD, `0x45f160`, per logic step from the drawing camera: full model
  below d = 1000, reduced to 3000, a sprite beyond; d = distance / FOV): the 3DS keeps the original
  thresholds (DrawDistance 1, so `game_hook_bike_lod` divides by 1; the desktop's DrawDistance 2 moves
  them 6x out). Checked on the 3DS draw path: the same race frame with `MOTORACER_BIKE_LOD_SCALE=0.25`
  (sprites from 750) shows the sprite at the model's size and place (only the pose differs): no
  scaling fault, the model / sprite switch is the original's. Moving it out costs (Azahar, Snow Ride
  race, 7 windows of 5 s): x2 +0.45 ms of game-thread work per frame (24.56 -> 25.01), +4% triangles.
  Not changed: logic frames on hardware already reach 16.5 of 16.7 ms (hw10: logic 3.7 + its draw
  12.8). If the owner still sees popping now that the AI LOD jumps are gone, x2 is the measured next
  step (one line in `game_hook_bike_lod`).
- The hardware logs (hw10) also show post-race replays at ~60 logic steps a second (299 per 5 s):
  replays recorded per drawn frame, i.e. a build before ec709be. With ec709be a replay runs 150 / 5 s
  (Azahar, 60 fps).
- `MOTORACER_INTERP_JERK=1` (dev): every 5 s, for bikes within 20000 of the drawing camera, the mean
  on-screen step per draw, the mean change of that step (jerk, and jerk / step) and stalls (a moving
  bike whose step fell under a quarter of its previous one). `MOTORACER_INTERP_HOLD=0` and
  `MOTORACER_AI_LOD_DEMO_CAM=0` (dev) turn the two fixes off for A/B runs. The `ai lod:` profiler line
  names the mode (`[0x4e9834]`) and how often the player's bike was seen.
- Azahar scripted race (the same run): 38.5 -> 32.1 ms per frame (26 -> 31 fps).
- `MOTORACER_PROF` also logs `fixed step: logic X ms (max), its draw Y (max), both max Z; draw-only W`
  every 5 s: at 60 fps the logic runs on every other frame, and a logic frame must fit its step and
  its draw in 16.7 ms (the average hides that). Azahar (30 fps: every frame a logic frame): logic
  ~3.2-3.6 ms, max 7.4.
- `MOTORACER_NATIVE_CHECK_FROM=<ms>` (dev): with `MOTORACER_NATIVE=check`, check mode starts only
  after that time (Azahar is too slow to reach a race with every menu native checked); 72000 reaches
  the scripted race. 0 mismatches.
- Tried, not kept: LTO for the game code (`MOTORACER_LTO`): no change in Azahar, text 4.8 -> 5.9 MB
  (worse for the 16 KB I-cache). The natives' VFP loops already compile well at -O2 in ARM mode
  (ARMv6K has no Thumb-2; devkitARM's default is ARM).
- Render thread default on New 3DS (see Graphics / Pipeline): moves the replay (~5 ms with its waits)
  off the game thread. Next ideas: submitting the command lists while recording is done (2026-12-19,
  early submission, see "GPU queue and per-frame cost"); not done: fewer draws (texture atlas:
  ~92% of draw breaks are texture changes), draw-only frames replaying the previous command list with
  interpolated transforms (complex: the game's transform and clip run per draw).
- Next: a hardware log of this build (the step / draw split); a `MOTORACER_PROF_FUNCS` build on
  hardware to rank the translated functions there (they are I-cache bound on hardware, unlike in
  Azahar); then `-Os` for the game code as a hardware A/B; the D3D Execute parser (~1.4 ms).
