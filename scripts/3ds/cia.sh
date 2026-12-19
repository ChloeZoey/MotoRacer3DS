#!/bin/bash
# Installable .cia (optional; the .3dsx through the Homebrew Launcher is the main way to play): the same
# program, plus a HOME Menu banner, with the memory and clock settings of packaging/3ds/cia.rsf. The
# icon, banner picture and banner sound are made here from the player's game files (nothing of the game
# is in the repository); the game itself still reads sdmc:/3ds/MotoRacer/game.
#
#   scripts/3ds/cia.sh <build dir> <game dir> <out.cia>
#
# Needs makerom and bannertool on the PATH (scripts/3ds/get_cia_tools.sh: pinned, checksum-verified
# Linux x86-64 builds), arm-none-eabi-strip (devkitARM), Python with Pillow, ffmpeg. scripts/3ds/setup.sh
# runs it in the devkitARM container.
# Options (environment):
#   N3DS_O3DS_MODE=64MB|80MB|96MB   Old 3DS memory mode (default 64MB, see packaging/3ds/cia.rsf)
#   N3DS_BANNER_TRACK=NN            CD track for the banner sound (default 02; none: silent)
#   N3DS_BANNER_AT=<seconds>        where in the track the 3-second banner sound starts (default 8)
set -euo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -eq 3 ] || { sed -n '2,15p' "$0" >&2; exit 2; }
build=$1 game=$2 cia=$3
for t in makerom bannertool ffmpeg; do
    command -v $t >/dev/null 2>&1 || { echo "error: $t not found (scripts/3ds/get_cia_tools.sh)" >&2; exit 1; }
done
elf=$build/motoracer.elf
[ -f "$elf" ] || { echo "error: no motoracer.elf in $build" >&2; exit 1; }
PY=${PY:-$(command -v /opt/recomp-venv/bin/python || command -v python3)}
STRIP=${STRIP:-$(command -v arm-none-eabi-strip || echo /opt/devkitpro/devkitARM/bin/arm-none-eabi-strip)}
UNIQUE_ID=0xF7D4C     # title ID 000400000F7D4C00 (packaging/3ds/cia.rsf)
mode=${N3DS_O3DS_MODE:-64MB}
case $mode in 64MB|80MB|96MB) ;; *) echo "error: N3DS_O3DS_MODE=$mode (64MB, 80MB or 96MB)" >&2; exit 2 ;; esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$STRIP" "$elf" -o "$work/motoracer.elf"

# icon and banner picture from the game's icon (scripts/3ds/home_assets.py)
"$PY" -I "$HERE/scripts/3ds/home_assets.py" icon "$game" "$work/icon.png"
"$PY" -I "$HERE/scripts/3ds/home_assets.py" banner "$game" "$work/banner.png"

# banner sound: at most ~3 s (longer is cut by the HOME Menu), 16-bit PCM; mono 22.05 kHz keeps it small
track=${N3DS_BANNER_TRACK:-02} at=${N3DS_BANNER_AT:-8}
if [ "$track" != none ] && [ -f "$game/$track.wav" ]; then
    ffmpeg -nostdin -loglevel error -y -ss "$at" -t 2.9 -i "$game/$track.wav" \
        -af 'afade=t=in:d=0.3,afade=t=out:st=2.3:d=0.6' -ac 1 -ar 22050 -c:a pcm_s16le "$work/banner.wav"
else
    ffmpeg -nostdin -loglevel error -y -f lavfi -i anullsrc=r=22050:cl=mono -t 1 -c:a pcm_s16le "$work/banner.wav"
fi

bannertool makebanner -i "$work/banner.png" -a "$work/banner.wav" -o "$work/banner.bnr" >/dev/null
bannertool makesmdh -s "Moto Racer" -l "Moto Racer (1997), recompiled for the Nintendo 3DS" \
    -p "Moto Racer Recomp (from your GOG copy)" -i "$work/icon.png" -o "$work/icon.icn" >/dev/null
mkdir -p "$(dirname "$cia")"
makerom -f cia -o "$cia" -target t -exefslogo -elf "$work/motoracer.elf" -rsf "$HERE/packaging/3ds/cia.rsf" \
    -icon "$work/icon.icn" -banner "$work/banner.bnr" -DAPP_UNIQUE_ID=$UNIQUE_ID -DAPP_SYSTEM_MODE=$mode
echo "$cia (title ID 000400000F7D4C00, Old 3DS memory mode $mode)"
