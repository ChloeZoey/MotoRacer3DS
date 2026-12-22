cmake_minimum_required(VERSION 3.24)
project(MotoRacerRecomp LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# The user's own copy of the GOG game.EXE. Recompiled C is generated from it at build time
# and never committed.
set(GAME_EXE "${CMAKE_SOURCE_DIR}/extracted/app/game.EXE" CACHE FILEPATH "GOG Moto Racer game.EXE")
set(RECOMP_PYTHON "${CMAKE_SOURCE_DIR}/.venv/bin/python" CACHE FILEPATH "Python with pefile+capstone")
set(GEN_DIR "${CMAKE_BINARY_DIR}/gen")
set(GEN_FILE_COUNT 64)

set(GEN_SOURCES "${GEN_DIR}/dispatch_table.c" "${GEN_DIR}/imports.c")
math(EXPR _last "${GEN_FILE_COUNT} - 1")
foreach(i RANGE ${_last})
  string(LENGTH "${i}" _len)
  if(_len EQUAL 1)
    set(_n "00${i}")
  elseif(_len EQUAL 2)
    set(_n "0${i}")
  else()
    set(_n "${i}")
  endif()
  list(APPEND GEN_SOURCES "${GEN_DIR}/code_${_n}.c")
endforeach()

# Translator optimisations (docs/notes/23-translator-speed.md): guest registers in C locals, local memory
# base. OFF builds the plain translation, for benchmarks.
option(MOTORACER_GUEST_OPT "Optimised translation (registers in locals, local memory base)" ON)
set(MOTORACER_TRANSLATOR_FLAGS "" CACHE STRING "Extra recomp_main.py flags (benchmarks, e.g. --no-x87-locals)")
mark_as_advanced(MOTORACER_TRANSLATOR_FLAGS)
set(RECOMP_TRANSLATOR_FLAGS ${MOTORACER_TRANSLATOR_FLAGS})
if(NOT MOTORACER_GUEST_OPT)
  list(APPEND RECOMP_TRANSLATOR_FLAGS --no-regcache)
endif()
# Game code as a module (docs/notes/28-easy-install.md): the program (runtime, SDL) contains no translated
# code and loads gamecode.so / gamecode.dll from its own folder at start.
option(MOTORACER_GAME_MODULE "Build the game code as a module the program loads at start" OFF)
if(MOTORACER_GAME_MODULE)
  list(APPEND RECOMP_TRANSLATOR_FLAGS --module)
endif()
# Without game.EXE a module build makes the program only (CI, releases: docs/notes/28-easy-install.md);
# the player's machine builds the module with recompiler/build_gamecode.py.
set(MOTORACER_HAVE_GAME ON)
if(MOTORACER_GAME_MODULE AND NOT EXISTS "${GAME_EXE}")
  set(MOTORACER_HAVE_GAME OFF)
  message(STATUS "No game.EXE: building the program only (game code: recompiler/build_gamecode.py)")
endif()
if(MOTORACER_HAVE_GAME)
file(GLOB RECOMP_TOOL_SOURCES "${CMAKE_SOURCE_DIR}/recompiler/*.py" "${CMAKE_SOURCE_DIR}/recompiler/recomp/*.py")
add_custom_command(
  OUTPUT ${GEN_SOURCES} "${GEN_DIR}/recomp_funcs.h" "${GEN_DIR}/imports.h"
  COMMAND "${RECOMP_PYTHON}" -I "${CMAKE_SOURCE_DIR}/recompiler/recomp_main.py"
          "${GAME_EXE}" "${GEN_DIR}" --files ${GEN_FILE_COUNT} ${RECOMP_TRANSLATOR_FLAGS}
  DEPENDS "${GAME_EXE}" ${RECOMP_TOOL_SOURCES}
  COMMENT "Recompiling game.EXE to C"
  VERBATIM)

# Generated guest code: plain C, warnings off (it is machine output).
add_library(gamecode OBJECT ${GEN_SOURCES})
target_include_directories(gamecode PRIVATE runtime/include "${GEN_DIR}")
set(MOTORACER_GUEST_OPT_LEVEL "-O2" CACHE STRING "Optimisation level for the generated game code")
target_compile_options(gamecode PRIVATE -w ${MOTORACER_GUEST_OPT_LEVEL} -fno-strict-aliasing)
# Profile-guided game code (PSP: the translated functions are larger than the 16 KB instruction cache;
# GCC moves the code a run never took out of the hot paths and orders functions by use).
# MOTORACER_PGO=gen: instrumented build (training run: scripts/psp/pgo.sh); =use: built with the counts
# found next to the objects (the same build directory, after the training run's .gcda files are copied in).
set(MOTORACER_PGO "" CACHE STRING "Profile-guided game code: gen or use (empty: off)")
# Link-time optimisation of the game code: GCC inlines small translated functions (vector helpers,
# matrix copies: a call costs the x86 calling convention through guest registers and the guest stack)
# into their callers across the generated files. The optimisation flags go to the link as well.
option(MOTORACER_LTO "Link-time optimisation of the game code" OFF)
# (the translated helpers carry the guest-register prologue / epilogue: beyond -O2's default size limit
# for inlining functions not declared inline; LTO takes these limits from the compile options)
set(MOTORACER_LTO_INLINE "--param=max-inline-insns-auto=150" CACHE STRING "LTO inlining limits")
if(MOTORACER_LTO)
  target_compile_options(gamecode PRIVATE -flto ${MOTORACER_LTO_INLINE})
  add_link_options(-flto=auto ${MOTORACER_GUEST_OPT_LEVEL} -fno-strict-aliasing ${MOTORACER_LTO_INLINE})
  if(PSP)
    add_link_options(-G0 -fno-math-errno)
  endif()
  if(MOTORACER_PGO STREQUAL "use")
    add_link_options(-fprofile-use -fprofile-partial-training -Wno-missing-profile)
  endif()
endif()
if(MOTORACER_PGO STREQUAL "gen")
  target_compile_options(gamecode PRIVATE -fprofile-generate -fprofile-update=single)
  add_compile_definitions(RECOMP_PGO_GEN)
  add_link_options(-fprofile-generate)
elseif(MOTORACER_PGO STREQUAL "use")
  # (no hot / cold function splitting: -freorder-blocks-and-partition breaks on MIPS — assembler CFI
  # errors, then HI16 / LO16 relocation pairs split across .text.hot and .text.unlikely)
  target_compile_options(gamecode PRIVATE -fprofile-use -fprofile-partial-training -Wno-missing-profile)
endif()
if(MOTORACER_GUEST_OPT)
  target_compile_definitions(gamecode PRIVATE RECOMP_GENERATED)
endif()
if(MOTORACER_GAME_MODULE)
  # only recomp_module is exported; calls between guest functions stay direct
  set_target_properties(gamecode PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
  target_compile_definitions(gamecode PRIVATE RECOMP_MODULE)
endif()
endif()  # MOTORACER_HAVE_GAME

# SDL3: the system package by default. MOTORACER_BUNDLED_SDL builds a pinned release and links it
# statically; SDL then loads X11/Wayland/Vulkan/audio libraries at run time, so the binary needs
# only glibc (Steam Deck / any Linux, see docs/notes/15-ports-plan.md).
option(MOTORACER_BUNDLED_SDL "Build SDL3 from source and link it statically" OFF)
# Profiling for small targets (docs/notes/21-psp-feasibility.md): x87 in single precision, and a counter of
# executed x86 instructions (MOTORACER_ICOUNT=1 logs them per frame).
option(MOTORACER_FPU_FLOAT "Emulate the x87 FPU in single precision" OFF)
# PSP (docs/notes/25-psp-port.md; configure with psp-cmake from pspdev): single-precision x87 (the
# Allegrex FPU has no doubles), the compact guest address space (no virtual memory), small data
# section off (-G0: the game has more globals than gp-relative addressing reaches).
if(NINTENDO_3DS)
  # Nintendo 3DS (docs/notes/30-3ds-port.md): single-precision x87 (the VFP11 runs floats ~2x faster than
  # doubles, and the natives are verified in float), the compact guest address space (32-bit host: no 4 GB
  # reservation). The game code is large: -O2, and long calls are not needed (one ELF, < 32 MB of text).
  set(MOTORACER_FPU_FLOAT ON CACHE BOOL "" FORCE)
  add_compile_definitions(RECOMP_COMPACT_GUEST)
  add_compile_options(-fno-math-errno)
  if(TARGET gamecode)
    target_compile_options(gamecode PRIVATE -fno-math-errno)
  endif()
endif()
if(PSP)
  set(MOTORACER_FPU_FLOAT ON CACHE BOOL "" FORCE)
  add_compile_definitions(RECOMP_COMPACT_GUEST)
  # -fno-math-errno: sqrtf is the FPU's sqrt.s instead of a libm call (nothing reads errno)
  add_compile_options(-G0 -fno-math-errno)
  # add_compile_options reaches only targets created after it: the game code (created above) too.
  # Without it the generated code addressed small runtime globals (M, prof_fn) gp-relative, which
  # links only while they happen to lie within 32 KB of _gp.
  if(TARGET gamecode)
    target_compile_options(gamecode PRIVATE -G0 -fno-math-errno)
  endif()
endif()
option(MOTORACER_COUNT_INSNS "Count executed x86 instructions (slow)" OFF)
option(MOTORACER_CHECK_SAVED "Check the translator's register-spill assumptions at run time" OFF)
if(MOTORACER_CHECK_SAVED)
  add_compile_definitions(RECOMP_CHECK_SAVED)
endif()
# PSP dev: PPSSPP does not trap unaligned lw/sw like the real Allegrex; this makes every "proven
# aligned" access (RD32A & co., translator and native code) check its address and stop with FATAL.
option(MOTORACER_PROF_FUNCS "Profiling build: the sampler also counts the running guest function" OFF)
if(MOTORACER_PROF_FUNCS)
  add_compile_definitions(RECOMP_PROF_FUNCS)
endif()
option(MOTORACER_CHECK_ALIGN "Check aligned guest memory accesses at run time" OFF)
if(MOTORACER_CHECK_ALIGN)
  add_compile_definitions(RECOMP_CHECK_ALIGN)
endif()
if(MOTORACER_FPU_FLOAT)
  add_compile_definitions(RECOMP_FPU_FLOAT)
endif()
if(MOTORACER_COUNT_INSNS)
  add_compile_definitions(RECOMP_COUNT_INSNS)
endif()
if(MOTORACER_BUNDLED_SDL)
  include(FetchContent)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz
    URL_HASH SHA256=7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68)
  FetchContent_MakeAvailable(SDL3)
  set(SDL3_TARGET SDL3::SDL3-static)
elseif(NINTENDO_3DS)
  # 3DS: SDL's headers only (for the types); runtime/src/n3ds/sdl_3ds.cpp implements the subset the runtime
  # uses on libctru, as sdl_psp.cpp does on the PSP. The headers come from the pinned SDL release.
  set(_sdl_dir "${CMAKE_BINARY_DIR}/sdl3-src")
  if(NOT EXISTS "${_sdl_dir}/include/SDL3/SDL.h")
    file(DOWNLOAD https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz
         "${CMAKE_BINARY_DIR}/SDL3-3.4.16.tar.gz"
         EXPECTED_HASH SHA256=7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68)
    file(ARCHIVE_EXTRACT INPUT "${CMAKE_BINARY_DIR}/SDL3-3.4.16.tar.gz" DESTINATION "${CMAKE_BINARY_DIR}/sdl3-x")
    file(RENAME "${CMAKE_BINARY_DIR}/sdl3-x/SDL3-3.4.16" "${_sdl_dir}")
  endif()
  add_library(sdl3_headers INTERFACE)
  target_include_directories(sdl3_headers INTERFACE "${_sdl_dir}/include")
  set(SDL3_TARGET sdl3_headers)
elseif(PSP)
  # PSP: SDL's headers only; runtime/src/psp/sdl_psp.cpp implements the subset the runtime uses on
  # the PSP's own APIs (SDL3's static library brought ~2 MB of unused video / renderer code and data).
  find_package(SDL3 REQUIRED CONFIG)
  get_target_property(SDL3_INCLUDES SDL3::SDL3 INTERFACE_INCLUDE_DIRECTORIES)
  add_library(sdl3_headers INTERFACE)
  target_include_directories(sdl3_headers INTERFACE ${SDL3_INCLUDES})
  set(SDL3_TARGET sdl3_headers)
else()
  find_package(SDL3 REQUIRED CONFIG)
  set(SDL3_TARGET SDL3::SDL3)
endif()

# runtime/src: core/ (loader, memory, exceptions, dispatch), win32/ dx/ gpu/ (Windows / DirectX),
# host/ (SDL window, audio, video), game/ (Moto Racer: hooks, menu, settings, installer, natives/),
# platform/ and psp/ (OS adapters, added below)
file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS
  runtime/src/core/*.cpp runtime/src/core/*.c runtime/src/win32/*.cpp runtime/src/dx/*.cpp runtime/src/gpu/*.cpp
  runtime/src/host/*.cpp runtime/src/game/*.cpp runtime/src/game/natives/*.cpp)

# Host platform adapters (runtime/src/platform/platform.h): exactly one set per OS / CPU.
set(PLAT runtime/src/platform)
if(APPLE)
  list(APPEND RUNTIME_SOURCES ${PLAT}/posix.cpp ${PLAT}/paths_macos.cpp)
elseif(WIN32)
  list(APPEND RUNTIME_SOURCES ${PLAT}/win32.cpp)
elseif(NINTENDO_3DS)
  # no SDL_GPU on the 3DS: the citro3d backend (runtime/src/n3ds) replaces the SDL_GPU presenter and the
  # Direct3D backend
  list(REMOVE_ITEM RUNTIME_SOURCES ${CMAKE_SOURCE_DIR}/runtime/src/host/host_gpu.cpp
       ${CMAKE_SOURCE_DIR}/runtime/src/dx/d3d_gpu.cpp ${CMAKE_SOURCE_DIR}/runtime/src/gpu/shaders.cpp)
  file(GLOB N3DS_SOURCES CONFIGURE_DEPENDS runtime/src/n3ds/*.cpp runtime/src/n3ds/*.c)
  list(APPEND RUNTIME_SOURCES ${PLAT}/n3ds.cpp ${N3DS_SOURCES})
elseif(PSP)
  # no SDL_GPU on the PSP: the GE backend (runtime/src/psp) replaces the SDL_GPU presenter and
  # Direct3D backend
  list(REMOVE_ITEM RUNTIME_SOURCES ${CMAKE_SOURCE_DIR}/runtime/src/host/host_gpu.cpp
       ${CMAKE_SOURCE_DIR}/runtime/src/dx/d3d_gpu.cpp ${CMAKE_SOURCE_DIR}/runtime/src/gpu/shaders.cpp)
  list(APPEND RUNTIME_SOURCES ${PLAT}/psp.cpp ${PLAT}/stack_mips.S runtime/src/psp/ge.cpp
       runtime/src/psp/gpu_psp.cpp runtime/src/psp/d3d_ge.cpp runtime/src/psp/sdl_psp.cpp
       runtime/src/psp/malloc_trace.cpp runtime/src/psp/mp3_psp.cpp)
elseif(UNIX)
  list(APPEND RUNTIME_SOURCES ${PLAT}/posix.cpp ${PLAT}/paths_xdg.cpp ${PLAT}/launchers_xdg.cpp)
else()
  message(FATAL_ERROR "no platform adapters for ${CMAKE_SYSTEM_NAME} yet (see docs/notes/15-ports-plan.md)")
endif()
# Play Link (docs/notes/31-link-multiplayer.md): the game's DirectPlay multiplayer on the runtime's own
# session layer, over UDP on the local network (Linux / macOS) or the 3DS's local wireless.
# On by default for the 3DS: nothing of it runs until Play Link is chosen (same race fps and heap use;
# +74 KB of code), and the session page / lobby work with the D-pad (menu_nav.cpp).
set(_link_default OFF)
if(NINTENDO_3DS)
  set(_link_default ON)
endif()
option(MOTORACER_LINK "Play Link multiplayer (DirectPlay over UDP / 3DS local wireless)" ${_link_default})
if(MOTORACER_LINK)
  set(_net runtime/src/net)
  if(NINTENDO_3DS)
    list(APPEND RUNTIME_SOURCES ${_net}/dplay.cpp ${_net}/session.cpp ${_net}/link_uds.cpp)
  elseif(UNIX AND NOT PSP)
    list(APPEND RUNTIME_SOURCES ${_net}/dplay.cpp ${_net}/session.cpp ${_net}/link_udp.cpp)
  else()
    message(FATAL_ERROR "MOTORACER_LINK: no transport for this platform yet")
  endif()
  add_compile_definitions(MOTORACER_LINK)
endif()
if(WIN32 OR PSP OR NINTENDO_3DS)
  # Windows: the deep stack is a fiber (win32.cpp); PSP: stack_mips.S (above); 3DS: a thread of its own
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
  list(APPEND RUNTIME_SOURCES ${PLAT}/stack_arm64.S)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  list(APPEND RUNTIME_SOURCES ${PLAT}/stack_x86_64_sysv.S)
else()
  message(FATAL_ERROR "no call_on_stack trampoline for ${CMAKE_SYSTEM_PROCESSOR}")
endif()

if(MOTORACER_GAME_MODULE)
  add_executable(motoracer ${RUNTIME_SOURCES})
  target_compile_definitions(motoracer PRIVATE RECOMP_GAME_MODULE)
  # the module links against the program's runtime symbols (R, M, the hooks, the import shims);
  # Windows: exported from the .exe, with an import library (libmotoracer.dll.a) for linking the DLL
  set_target_properties(motoracer PROPERTIES ENABLE_EXPORTS ON)
  if(WIN32)
    target_link_options(motoracer PRIVATE -Wl,--export-all-symbols)
  endif()
  # The guest functions the runtime calls by name (the natives' translated callees f_<va> and their
  # check-mode fallbacks f_<va>_t) live in the module: core/guest_code.cpp defines forwarders for every
  # one the runtime sources mention, listed here (re-scanned whenever a runtime source changes).
  file(GLOB_RECURSE _rt_scan CONFIGURE_DEPENDS runtime/src/*.cpp runtime/src/*.h runtime/src/*.c)
  set(_guest_fns "")
  foreach(_src IN LISTS _rt_scan)
    file(STRINGS "${_src}" _hits REGEX "f_[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]")
    foreach(_line IN LISTS _hits)
      string(REGEX MATCHALL "f_[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f](_t)?" _m "${_line}")
      list(APPEND _guest_fns ${_m})
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_src}")
  endforeach()
  list(REMOVE_DUPLICATES _guest_fns)
  list(SORT _guest_fns)
  set(_fwd "// Generated by CMakeLists.txt from the runtime sources: guest functions the runtime calls by name.\n")
  foreach(_f IN LISTS _guest_fns)
    if(_f MATCHES "^f_([0-9a-f]+)_t$")
      string(APPEND _fwd "GUEST_FALLBACK(${CMAKE_MATCH_1})\n")
    elseif(_f MATCHES "^f_([0-9a-f]+)$")
      string(APPEND _fwd "GUEST_FN(${CMAKE_MATCH_1})\n")
    endif()
  endforeach()
  file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/guest_forwarders.inc" CONTENT "${_fwd}" @ONLY)
  target_include_directories(motoracer PRIVATE "${CMAKE_BINARY_DIR}")
  if(MOTORACER_HAVE_GAME)
    add_library(gamemodule MODULE $<TARGET_OBJECTS:gamecode>)
    set_target_properties(gamemodule PROPERTIES PREFIX "" OUTPUT_NAME gamecode
                          RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    target_link_libraries(gamemodule PRIVATE motoracer)
  endif()
else()
  add_executable(motoracer ${RUNTIME_SOURCES} $<TARGET_OBJECTS:gamecode>)
endif()
target_include_directories(motoracer PRIVATE runtime/include runtime/src runtime/src/win32 runtime/src/dx "${GEN_DIR}")
target_compile_options(motoracer PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter $<$<BOOL:${NINTENDO_3DS}>:-Wno-format>>)
# Native replacements of guest functions must round like the translated code (one rounding per x87
# operation): no fused multiply-add contraction of their expressions.
set(_natives runtime/src/game/natives)
set_source_files_properties(${_natives}/native_geom.cpp ${_natives}/native_render.cpp ${_natives}/native_load.cpp
  ${_natives}/native_race_a.cpp ${_natives}/native_race_b.cpp ${_natives}/native_race_c.cpp ${_natives}/native_race_d.cpp
  ${_natives}/native_race_e.cpp
  PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_link_libraries(motoracer PRIVATE ${SDL3_TARGET})
if(NINTENDO_3DS)
  # gfx3ds.cpp relies on libctru / citro3d internals (the GX queue at offset 0 of __C3D_Context and its
  # callback at +12, C3Di_RenderQueueWaitDone, libctru calling the newest APT hook first, C3D_FrameEnd's
  # flags): checked against libctru 2.7.0 and citro3d 1.7.1 only (scripts/3ds/Containerfile pins the
  # image that has them). The versions come from dkp-pacman's package database. Another version may
  # build and still misbehave on a console: check those internals, then set MOTORACER_3DS_ANY_LIBS=ON.
  # (The program also checks the queue at start and turns the hooks off when it looks wrong.)
  option(MOTORACER_3DS_ANY_LIBS "Build with libctru / citro3d versions other than the checked ones" OFF)
  set(_n3ds_pkgdb "$ENV{DEVKITPRO}/pacman/var/lib/pacman/local")
  foreach(_lib_ver "libctru;2.7.0" "citro3d;1.7.1")
    list(GET _lib_ver 0 _lib)
    list(GET _lib_ver 1 _want)
    file(GLOB _found LIST_DIRECTORIES true "${_n3ds_pkgdb}/${_lib}-[0-9]*")
    if(NOT _found)
      message(WARNING "3DS: cannot tell the ${_lib} version (no ${_n3ds_pkgdb}/${_lib}-*); checked with ${_want}")
      continue()
    endif()
    list(GET _found 0 _found)
    get_filename_component(_have "${_found}" NAME)
    string(REGEX REPLACE "^${_lib}-([^-]+)-.*$" "\\1" _have "${_have}")
    if(_have VERSION_EQUAL _want)
      message(STATUS "3DS: ${_lib} ${_have}")
    elseif(MOTORACER_3DS_ANY_LIBS)
      message(WARNING "3DS: ${_lib} ${_have}, checked with ${_want} (MOTORACER_3DS_ANY_LIBS)")
    else()
      message(FATAL_ERROR "3DS: ${_lib} ${_have} found, the port is checked with ${_want} only "
                          "(use the pinned scripts/3ds/Containerfile image, or -DMOTORACER_3DS_ANY_LIBS=ON)")
    endif()
  endforeach()
  # PICA200 shaders (runtime/src/n3ds/*.v.pica), embedded in the program
  file(GLOB N3DS_SHADERS CONFIGURE_DEPENDS runtime/src/n3ds/*.v.pica)
  if(N3DS_SHADERS)
    ctr_add_shader_library(n3ds_shaders ${N3DS_SHADERS})
    dkp_add_embedded_binary_library(n3ds_shaders_bin n3ds_shaders)
    target_link_libraries(motoracer PRIVATE n3ds_shaders_bin)
  endif()
  # Tremor (devkitPro portlibs: 3ds-libvorbisidec): the CD tracks as Ogg (ogg_3ds.cpp)
  target_include_directories(motoracer PRIVATE "$ENV{DEVKITPRO}/portlibs/3ds/include")
  target_link_directories(motoracer PRIVATE "$ENV{DEVKITPRO}/portlibs/3ds/lib")
  target_link_libraries(motoracer PRIVATE citro3d vorbisidec ogg ctru m)
  # HOME Menu icon (48x48): made at build time from the player's own game icon, the one inside game.EXE
  # (scripts/3ds/home_assets.py, needs Pillow and pefile in RECOMP_PYTHON; else Motoracer.ico / goggame-*.ico),
  # never committed. MOTORACER_3DS_ICON=<png> uses a given picture instead.
  # Without either, devkitPro's default icon.
  set(MOTORACER_3DS_ICON "" CACHE FILEPATH "48x48 home-menu icon (empty: made from the game's icon)")
  get_filename_component(_n3ds_game_dir "${GAME_EXE}" DIRECTORY)
  set(_n3ds_icon "")
  if(MOTORACER_3DS_ICON AND EXISTS "${MOTORACER_3DS_ICON}")
    set(_n3ds_icon "${MOTORACER_3DS_ICON}")
  else()
    file(GLOB _n3ds_ico "${GAME_EXE}" "${_n3ds_game_dir}/Motoracer.ico" "${_n3ds_game_dir}/goggame-*.ico")
    execute_process(COMMAND "${RECOMP_PYTHON}" -c "import PIL" RESULT_VARIABLE _n3ds_no_pil OUTPUT_QUIET ERROR_QUIET)
    if(_n3ds_ico AND _n3ds_no_pil EQUAL 0)
      set(_n3ds_icon "${CMAKE_BINARY_DIR}/n3ds-icon.png")
      add_custom_command(OUTPUT "${_n3ds_icon}"
        COMMAND "${RECOMP_PYTHON}" -I "${CMAKE_SOURCE_DIR}/scripts/3ds/home_assets.py" icon "${_n3ds_game_dir}" "${_n3ds_icon}"
        DEPENDS ${_n3ds_ico} "${CMAKE_SOURCE_DIR}/scripts/3ds/home_assets.py" VERBATIM)
    else()
      message(STATUS "3DS: no game icon or no Pillow for ${RECOMP_PYTHON}: default HOME Menu icon")
    endif()
  endif()
  set(_n3ds_smdh NAME "Moto Racer" DESCRIPTION "Moto Racer (1997), recompiled for the Nintendo 3DS"
                 AUTHOR "Moto Racer Recomp (from your GOG copy)")
  if(_n3ds_icon)
    list(APPEND _n3ds_smdh ICON "${_n3ds_icon}")
  endif()
  ctr_generate_smdh(motoracer.smdh ${_n3ds_smdh})
  ctr_create_3dsx(motoracer SMDH motoracer.smdh)
endif()
if(PSP)
  target_link_libraries(motoracer PRIVATE pspgu pspge pspdisplay psppower pspaudio pspctrl pspvfpu pspmp3 psputility)
  # dev: live host heap blocks by call site in the MOTORACER_MEM_STATS log (runtime/src/psp/malloc_trace.cpp)
  option(MOTORACER_MALLOC_TRACE "PSP: trace host malloc call sites (dev)" OFF)
  if(MOTORACER_MALLOC_TRACE)
    target_compile_definitions(motoracer PRIVATE RECOMP_MALLOC_TRACE)
    target_link_options(motoracer PRIVATE -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=memalign,--wrap=free)
  endif()
endif()

get_filename_component(GAME_DIR_FOR_ICON "${GAME_EXE}" DIRECTORY)
if(WIN32)
  # GUI program (no console window), one self-contained .exe (static C++ runtime), manifest
  # (UTF-8 code page, DPI awareness) and the game's own icon from the user's GOG files.
  enable_language(RC)
  set(_rc "1 24 \"${CMAKE_SOURCE_DIR}/packaging/windows/motoracer.manifest\"\n")
  if(EXISTS "${GAME_DIR_FOR_ICON}/goggame-1207658895.ico")
    string(APPEND _rc "1 ICON \"${GAME_DIR_FOR_ICON}/goggame-1207658895.ico\"\n")
  endif()
  file(WRITE "${CMAKE_BINARY_DIR}/motoracer.rc" "${_rc}")
  target_sources(motoracer PRIVATE "${CMAKE_BINARY_DIR}/motoracer.rc")
  target_link_options(motoracer PRIVATE -mwindows -static)
endif()

# PSP: EBOOT.PBP next to the build (copy it to ms0:/PSP/GAME/MOTORACER/ with the game files in game/).
# MEMSIZE 1: the extended memory of PSP-2000/3000 (64 MB). MOTORACER_PSP_1000: without it, so the
# program gets the PSP-1000's ~24 MB user partition on every model (PPSSPP enforces it too).
option(MOTORACER_PSP_1000 "PSP: fit the PSP-1000 (no extended memory)" OFF)
if(PSP AND MOTORACER_PSP_1000)
  # races peak at 12.8 MB (Dirt Arena, 23 bikes); the unused x86 .text adds ~0.75 MB (donate_text_to_heap)
  # quitting a race to the menus peaks at 12.8 MB. 12.75 MB + ~0.9 MB of .text: the C heap needs the
  # rest (13 MB left it ~50 KB free on West Way: out of host memory at the first race frame)
  set(MOTORACER_PSP_HEAP_KB 13056 CACHE STRING "PSP-1000: guest heap size in KB")
  add_compile_definitions(RECOMP_GUEST_HEAP_KB=${MOTORACER_PSP_HEAP_KB})
endif()
if(PSP)
  if(MOTORACER_PSP_1000)
    create_pbp_file(TARGET motoracer TITLE "Moto Racer Recompiled")
  else()
    create_pbp_file(TARGET motoracer TITLE "Moto Racer Recompiled" MEMSIZE 1)
  endif()
endif()

# `cmake --build build/cmake --target app` -> build/cmake/MotoRacer.app
if(APPLE)
  add_custom_target(app
  COMMAND "${CMAKE_SOURCE_DIR}/packaging/macos/make_app.sh" "$<TARGET_FILE:motoracer>" "${CMAKE_BINARY_DIR}" "${GAME_DIR_FOR_ICON}"
  DEPENDS motoracer
  COMMENT "Assembling MotoRacer.app"
  VERBATIM)
endif()
