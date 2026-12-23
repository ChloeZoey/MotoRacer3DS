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
#   N3DS_BANNER=2d|3d               2d (default): a flat 256x128 picture (bannertool's own CGFX);
#                                   3d: a CGFX scene with the game's bike turning under the title logo
#                                   (scripts/3ds/cgfx_banner.py, pycgfx from get_cia_tools.sh); the 2d
#                                   banner when it cannot be made.
#                                   !!! DANGER: two 3d banners (v1, v4) FROZE THE WHOLE CONSOLE on a
#                                   !!! New 3DS the moment the title was highlighted (forced power-off).
#                                   !!! v2 / v3 load. The likely cause (texture data not 128-byte
#                                   !!! aligned) is fixed and the structure is v3's, checked
#                                   !!! (cgfx_dump.py --proven), but v7 has not been on a console yet.
#                                   !!! Use it only if you accept another hard power-off.
#   N3DS_BANNER_ART=bike|plain      the 2d picture: the title logo and a bike (default) or the game
#                                   icon on a dark band; bike=<speed|ktm|ktmpkt|speedpkt> picks the bike
#                                   (also for 3d)
#   N3DS_BANNER_SOUND=<sample>      the banner sound: a sample of the game's data/SFX.BKF, by name or
#                                   index (default LETSGO, the announcer's "Let's go!"; the list:
#                                   python3 -I scripts/3ds/home_assets.py sounds <game dir>);
#                                   cd: an excerpt of a CD track instead; none: silent
#   N3DS_BANNER_TRACK=NN            with N3DS_BANNER_SOUND=cd: the CD track (default 02)
#   N3DS_BANNER_AT=<seconds>        with N3DS_BANNER_SOUND=cd: where in the track it starts (default 8)
set -euo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -eq 3 ] || { sed -n '2,31p' "$0" >&2; exit 2; }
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

# icon from the game's icon; banner: the 3D scene or the picture (scripts/3ds/home_assets.py,
# cgfx_banner.py, banner_scene.py), all from the player's game files
"$PY" -I "$HERE/scripts/3ds/home_assets.py" icon "$game" "$work/icon.png"
art=${N3DS_BANNER_ART:-bike}
case $art in bike|bike=*|plain) ;; *) echo "error: N3DS_BANNER_ART=$art (bike, bike=<name> or plain)" >&2; exit 2 ;; esac
banner_args=()
case ${N3DS_BANNER:-2d} in
2d) ;;
3d)
    bike=; [[ $art == bike=* ]] && bike=${art#bike=}
    pycgfx=${PYCGFX:-$(dirname "$(command -v bannertool)")/pycgfx}
    echo "WARNING: N3DS_BANNER=3d is experimental: an earlier 3D banner froze the whole console on a" >&2
    echo "WARNING: New 3DS when the title was highlighted (forced power-off). Use 2d unless you accept that." >&2
    if "$PY" -I "$HERE/scripts/3ds/cgfx_banner.py" "$pycgfx" "$game" "$work/banner.cgfx" "$bike"; then
        banner_args=(-ci "$work/banner.cgfx")
    else
        echo "warning: no 3D banner (see above), the flat one instead" >&2
    fi ;;
*) echo "error: N3DS_BANNER=${N3DS_BANNER} (2d or 3d)" >&2; exit 2 ;;
esac
if [ ${#banner_args[@]} -eq 0 ]; then
    "$PY" -I "$HERE/scripts/3ds/home_assets.py" banner "$game" "$work/banner.png" "$art"
    banner_args=(-i "$work/banner.png")
fi

# banner sound: at most ~3 s (longer is cut by the HOME Menu), 16-bit PCM, 22.05 kHz, two channels
# (3dbrew's CBMD page: a banner CWAV must have 2 channels; Nintendo's and ClouDS Music's are stereo).
# Default: a line of the game's announcer from data/SFX.BKF (scripts/3ds/home_assets.py sound), its
# leading silence cut. Silent when the sample or track is missing.
sound=${N3DS_BANNER_SOUND:-LETSGO}
silent() { ffmpeg -nostdin -loglevel error -y -f lavfi -i anullsrc=r=22050:cl=stereo -t 1 -c:a pcm_s16le "$work/banner.wav"; }
case $sound in
none) silent ;;
cd)
    track=${N3DS_BANNER_TRACK:-02} at=${N3DS_BANNER_AT:-8}
    if [ -f "$game/$track.wav" ]; then
        ffmpeg -nostdin -loglevel error -y -ss "$at" -t 2.9 -i "$game/$track.wav" \
            -af 'afade=t=in:d=0.3,afade=t=out:st=2.3:d=0.6' -ac 2 -ar 22050 -c:a pcm_s16le "$work/banner.wav"
    else
        echo "warning: no CD track $track.wav, silent banner" >&2; silent
    fi ;;
*)
    if "$PY" -I "$HERE/scripts/3ds/home_assets.py" sound "$game" "$work/voice.wav" "$sound" &&
        ffmpeg -nostdin -loglevel error -y -i "$work/voice.wav" -t 2.9 \
            -af 'silenceremove=start_periods=1:start_threshold=-50dB,afade=t=out:st=2.6:d=0.3,apad=pad_dur=0.15' \
            -ac 2 -ar 22050 -c:a pcm_s16le "$work/banner.wav"; then :
    else
        echo "warning: no banner sound \"$sound\", silent banner" >&2; silent
    fi ;;
esac

bannertool makebanner "${banner_args[@]}" -a "$work/banner.wav" -o "$work/banner.bnr" >/dev/null
bannertool makesmdh -s "Moto Racer" -l "Moto Racer (1997), recompiled for the Nintendo 3DS" \
    -p "Moto Racer Recomp (from your GOG copy)" -i "$work/icon.png" -o "$work/icon.icn" >/dev/null
mkdir -p "$(dirname "$cia")"
makerom -f cia -o "$cia" -target t -exefslogo -elf "$work/motoracer.elf" -rsf "$HERE/packaging/3ds/cia.rsf" \
    -icon "$work/icon.icn" -banner "$work/banner.bnr" -DAPP_UNIQUE_ID=$UNIQUE_ID -DAPP_SYSTEM_MODE=$mode
# The DSP memory must be an IO (uncached) mapping, as hb:ldr gives the .3dsx: kernel capability pair
# 0xFF81FF00 / 0xFF81FF80 in the exheader (a cacheable "static" end, 0xFF91FF80, made the sound stutter).
"$PY" -I - "$cia" <<'EOF' || { rm -f "$cia"; exit 1; }
import struct, sys
d = open(sys.argv[1], 'rb').read()
a = lambda x: (x + 63) & ~63
hs, _, _, cs, tks, tms = struct.unpack_from('<IHHIII', d, 0)
n = a(hs) + a(cs) + a(tks) + a(tms)          # first content: the NCCH (not encrypted)
caps = struct.unpack_from('<28I', d, n + 0x200 + 0x370)
if d[n + 0x100:n + 0x104] != b'NCCH' or 0xFF81FF00 not in caps or 0xFF81FF80 not in caps:
    sys.exit('error: the .cia does not map the DSP memory 1FF00000-1FF7FFFF as IO (packaging/3ds/cia.rsf)')
EOF
echo "$cia (title ID 000400000F7D4C00, Old 3DS memory mode $mode)"
