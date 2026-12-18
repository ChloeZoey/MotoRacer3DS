#!/bin/bash
# Builds the 3DS version in the devkitARM container (scripts/3ds/Containerfile).
#   scripts/3ds/build.sh [build dir (default build/3ds)] [extra cmake args...]
# GAME_DIR: the unpacked GOG game (default ~/.local/share/MotoRacerRecomp/game).
set -euo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
GAME_DIR=${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}
BUILD=${1:-build/3ds}; shift || true
IMAGE=motoracer3ds-build
podman image exists $IMAGE || podman build -q -t $IMAGE -f "$HERE/scripts/3ds/Containerfile" "$HERE/scripts/3ds"
exec podman run --rm -v "$HERE":/src:z -v "$GAME_DIR":/game:ro,z -w /src $IMAGE bash -c "
  set -e
  [ -f '$BUILD/CMakeCache.txt' ] || cmake -S . -B '$BUILD' -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/3DS.cmake \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGAME_EXE=/game/game.EXE -DRECOMP_PYTHON=/opt/recomp-venv/bin/python $* >/dev/null
  cmake --build '$BUILD' -j\$(nproc) 2>&1 | grep -v -E '^\[[0-9]+/[0-9]+\] (Building|Linking)' || true
  test -f '$BUILD/motoracer.3dsx' && ls -la '$BUILD/motoracer.3dsx'
"
