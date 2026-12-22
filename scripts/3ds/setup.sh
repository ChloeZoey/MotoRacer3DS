#!/bin/bash
# One-step 3DS build: unpacks your GOG Moto Racer installer, recompiles the game for the Nintendo 3DS and
# makes a folder to copy to the SD card (3ds/MotoRacer: MotoRacer.3dsx and your game files). macOS and
# Linux (started by ./setup.sh --3ds). Needs a 3DS with custom firmware (Luma3DS) and the Homebrew
# Launcher. Guide: docs/guides/3ds-build.md.
#
#   ./setup.sh --3ds [path/to/setup_moto_racer_2.1.0.11.exe]
#
# Without an argument the installer is looked for in ~/Downloads and this folder; when the game is
# already unpacked (by this script or the desktop setup) it is reused.
#
# The toolchain (devkitARM, with innoextract, ffmpeg and the recompiler's Python) runs in a container:
# podman or docker is the only thing to install. With DEVKITPRO set to a working devkitPro install the
# build runs on this system instead (then cmake, ninja or make, innoextract, Python 3 are needed).
#
# Options (environment):
#   GAME_DIR=<dir>     game files (default: the desktop setup's folder)
#   OUT=<dir>          where the SD-card folder goes (default: build/3ds-sd)
#   CONTAINER=podman|docker   the container engine (default: podman when installed)
#   DEVKITPRO=<dir>    build with this devkitPro install instead of the container
#   N3DS_MUSIC=ogg|wav|none   CD music on the SD card (default ogg, 31 MB; wav 345 MB; scripts/3ds/package.sh)
#   N3DS_CIA=1         also an installable .cia (downloads makerom and bannertool, pinned and
#                      checksum-verified, into build/cia-tools; Linux x86-64 only)
#   N3DS_BANNER=3d     the .cia's experimental 3D banner (scripts/3ds/cia.sh; also N3DS_BANNER_ART)
set -euo pipefail

HERE=$(cd "$(dirname "$0")/../.." && pwd)
cd "$HERE"
say() { printf '\n==> %s\n' "$*"; }
die() { printf '\nerror: %s\n' "$*" >&2; exit 1; }

# --- platform -------------------------------------------------------------------------------------
case $(uname -s) in
    Darwin) GAME_DEFAULT="$HOME/Library/Application Support/MotoRacerRecomp/game" ;;
    Linux)  GAME_DEFAULT="${XDG_DATA_HOME:-$HOME/.local/share}/MotoRacerRecomp/game" ;;
    *)      die "this script is for macOS and Linux (on Windows: run it in WSL)" ;;
esac
GAME_DIR=${GAME_DIR:-$GAME_DEFAULT}
OUT=${OUT:-$HERE/build/3ds-sd}
BUILD=build/3ds            # relative to the source folder (the container sees it as /src/build/3ds)
mkdir -p build "$OUT"
OUT=$(cd "$OUT" && pwd)

# --- find the installer ---------------------------------------------------------------------------
SETUP=${1:-}
if [ -z "$SETUP" ] && [ ! -f "$GAME_DIR/game.EXE" ]; then
    for f in "$HOME"/Downloads/setup_moto_racer*.exe ./setup_moto_racer*.exe; do
        [ -f "$f" ] && SETUP=$f && break
    done
    [ -n "$SETUP" ] || die "GOG installer not found: pass it as an argument, e.g. ./setup.sh --3ds ~/Downloads/setup_moto_racer_2.1.0.11.exe"
fi
[ -z "$SETUP" ] || [ -f "$SETUP" ] || die "installer not found: $SETUP"

# --- toolchain: local devkitPro, or the container -------------------------------------------------
LOCAL=false
if [ -n "${DEVKITPRO:-}" ]; then
    [ -f "$DEVKITPRO/cmake/3DS.cmake" ] && [ -x "$DEVKITPRO/devkitARM/bin/arm-none-eabi-gcc" ] ||
        die "DEVKITPRO=$DEVKITPRO has no devkitARM with the 3DS CMake files (dkp-pacman -S 3ds-dev)"
    LOCAL=true
    say "Using devkitPro in $DEVKITPRO"
else
    ENGINE=${CONTAINER:-}
    if [ -z "$ENGINE" ]; then
        for e in podman docker; do command -v $e >/dev/null 2>&1 && { ENGINE=$e; break; }; done
    fi
    [ -n "$ENGINE" ] && command -v "$ENGINE" >/dev/null 2>&1 ||
        die "podman or docker is needed (Fedora: sudo dnf install podman; Debian/Ubuntu: sudo apt install podman; macOS: brew install podman && podman machine init && podman machine start)"
    "$ENGINE" info >/dev/null 2>&1 || die "$ENGINE does not run (macOS: podman machine start; docker: is the daemon running and are you allowed to use it?)"
    export CONTAINER=$ENGINE
    if ! "$ENGINE" image inspect motoracer3ds-build >/dev/null 2>&1; then
        say "Preparing the 3DS toolchain container (devkitARM, ~1.5 GB download, once)"
        "$ENGINE" build -t motoracer3ds-build -f scripts/3ds/Containerfile scripts/3ds
    fi
fi
# runs a command in the toolchain container, with the source folder at /src (working folder), the game
# at /game, the output at /out and the CIA tools (if any) on the PATH
ctr() {
    local args=(--rm -v "$HERE":/src:z -w /src -v "$OUT":/out:z)
    [ ! -d "$GAME_DIR" ] || args+=(-v "$GAME_DIR":/game:z)
    [ ! -d "$HERE/build/cia-tools" ] || args+=(-v "$HERE/build/cia-tools":/opt/ciatools:ro,z)
    [ "$ENGINE" != docker ] || args+=(--user "$(id -u):$(id -g)" -e HOME=/tmp)
    "$ENGINE" run "${args[@]}" -e PATH=/opt/ciatools:/opt/devkitpro/devkitARM/bin:/opt/devkitpro/tools/bin:/usr/local/bin:/usr/bin:/bin \
        -e N3DS_MUSIC -e N3DS_CIA -e N3DS_SETTINGS -e N3DS_O3DS_MODE -e N3DS_BANNER -e N3DS_BANNER_ART -e N3DS_BANNER_SOUND -e N3DS_BANNER_TRACK -e N3DS_BANNER_AT \
        motoracer3ds-build "$@"
}

# --- game files ------------------------------------------------------------------------------------
if [ -n "$SETUP" ]; then
    say "Unpacking $(basename "$SETUP") to $GAME_DIR"
    if command -v innoextract >/dev/null 2>&1 || $LOCAL; then
        scripts/setup/install_game.sh "$SETUP" "$GAME_DIR"
    else
        # innoextract from the container
        mkdir -p "$GAME_DIR"
        SETUP_ABS=$(cd "$(dirname "$SETUP")" && pwd)/$(basename "$SETUP")
        args=(--rm -v "$HERE":/src:ro,z -v "$GAME_DIR":/game:z -v "$SETUP_ABS":/setup.exe:ro,z)
        [ "$ENGINE" != docker ] || args+=(--user "$(id -u):$(id -g)" -e HOME=/tmp)
        "$ENGINE" run "${args[@]}" motoracer3ds-build /src/scripts/setup/install_game.sh /setup.exe /game
    fi
else
    say "Game files already installed in $GAME_DIR"
fi
[ -f "$GAME_DIR/game.EXE" ] || die "no game.EXE in $GAME_DIR"

# --- build -----------------------------------------------------------------------------------------
say "Building for the 3DS (the first build recompiles game.EXE: several minutes)"
if $LOCAL; then
    export PATH="$DEVKITPRO/devkitARM/bin:$DEVKITPRO/tools/bin:$PATH"
    VENV="$HERE/.venv"
    [ -x "$VENV/bin/python" ] || python3 -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check -r recompiler/requirements.txt pillow
    gen=(); command -v ninja >/dev/null 2>&1 && gen=(-G Ninja)
    [ -f "$BUILD/CMakeCache.txt" ] ||
        cmake -S . -B "$BUILD" ${gen[@]+"${gen[@]}"} -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/3DS.cmake" \
            -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGAME_EXE="$GAME_DIR/game.EXE" -DRECOMP_PYTHON="$VENV/bin/python" >/dev/null
    cmake --build "$BUILD" -j "$( (nproc || sysctl -n hw.ncpu) 2>/dev/null)"
else
    GAME_DIR="$GAME_DIR" scripts/3ds/build.sh "$BUILD"
fi
[ -f "$BUILD/motoracer.3dsx" ] || die "the build made no $BUILD/motoracer.3dsx (see the messages above)"

# --- package ---------------------------------------------------------------------------------------
if [ "${N3DS_CIA:-}" = 1 ]; then
    case $(uname -s):$(uname -m) in
        Linux:x86_64) say "Getting makerom and bannertool for the .cia"; scripts/3ds/get_cia_tools.sh >/dev/null ;;
        *) die "N3DS_CIA=1: the CIA tools are Linux x86-64 programs (build the .3dsx without it)" ;;
    esac
fi
say "Packaging (MotoRacer.3dsx, your game files${N3DS_CIA:+, the .cia})"
if $LOCAL; then
    [ "${N3DS_CIA:-}" != 1 ] || export PATH="$HERE/build/cia-tools:$PATH" PY="$VENV/bin/python"
    scripts/3ds/package.sh "$BUILD" "$GAME_DIR" "$OUT"
else
    ctr scripts/3ds/package.sh "$BUILD" /game /out | sed "s|/out|$OUT|g"
fi

cat <<EOF

Done. Copy the folder
    $OUT/3ds
to the root of your 3DS's SD card (merge it with the 3ds folder there), so that the card has
    3ds/MotoRacer/MotoRacer.3dsx  and  3ds/MotoRacer/game/game.EXE
Then start the Homebrew Launcher (with Luma3DS: from Download Play, see 3ds.hacks.guide) and choose
Moto Racer. Guide and controls: docs/guides/3ds-build.md.
EOF
if [ -f "$OUT/cias/MotoRacer.cia" ]; then cat <<EOF
The installable version is $OUT/cias/MotoRacer.cia: copy it to the SD card and install it with FBI
(it also needs the 3ds/MotoRacer/game folder above).
EOF
fi
cat <<EOF
Sound needs sdmc:/3ds/dspfirm.cdc (made once on the console with DSP1). The folder holds your own game:
do not share it.
EOF
