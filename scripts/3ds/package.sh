#!/bin/bash
# SD-card folder for a 3DS (docs/guides/3ds-build.md, docs/notes/30-3ds-port.md):
#   <out>/3ds/MotoRacer/MotoRacer.3dsx      the program (HOME Menu icon from your game, see CMakeLists.txt)
#   <out>/3ds/MotoRacer/game/               your GOG game files (game.EXE, data/, the CD tracks)
#   <out>/cias/MotoRacer.cia                with N3DS_CIA=1 (scripts/3ds/cia.sh)
# Copy <out>/3ds (and cias/) to the root of the SD card. Everything in it is made from your own game:
# do not share it.
#
#   scripts/3ds/package.sh <build dir> <game dir> <out dir>
#
# Runs in the devkitARM container (scripts/3ds/setup.sh) or on a system with the same tools (tar,
# awk; ffmpeg for N3DS_MUSIC=ogg and the .cia's banner sound; Python with Pillow for the .cia).
# Options (environment):
#   N3DS_MUSIC=ogg    the CD tracks as Ogg Vorbis (default; NN.ogg + cdaudio.txt, ~31 MB, decoded with
#                     Tremor; docs/notes/30-3ds-port.md, "CD music")
#   N3DS_MUSIC=wav    the CD tracks as the WAVs (345 MB; no decoding: the lighter choice for an old 3DS)
#   N3DS_MUSIC=none   no CD music (the game runs without it)
#   N3DS_CIA=1        also the installable .cia (needs makerom and bannertool on the PATH)
#   N3DS_SETTINGS=<file>  Key=value lines for motoracer.ini's [Recomp] (default scripts/3ds/settings.ini)
set -euo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -eq 3 ] || { sed -n '2,20p' "$0" >&2; exit 2; }
build=$1 game=$2 out=$3
[ -f "$build/motoracer.3dsx" ] || { echo "error: no motoracer.3dsx in $build" >&2; exit 1; }
[ -f "$game/game.EXE" ] || { echo "error: no game.EXE in $game" >&2; exit 1; }
music=${N3DS_MUSIC:-ogg}
case $music in wav|ogg|none) ;; *) echo "error: N3DS_MUSIC=$music (wav, ogg or none)" >&2; exit 2 ;; esac

app=$out/3ds/MotoRacer
mkdir -p "$app"
cp "$build/motoracer.3dsx" "$app/MotoRacer.3dsx"

# --- game files ----------------------------------------------------------------------------------------
# Copied over an existing package (files the game wrote there, e.g. championship saves, stay); the CD
# tracks are replaced as a whole.
mkdir -p "$app/game"
rm -f "$app/game"/[0-9][0-9].wav "$app/game"/[0-9][0-9].ogg "$app/game/cdaudio.txt"
# not needed on the 3DS: the Windows launcher and its DLLs, GOG's support files and web cache, icons,
# readmes and FAQs, logs, the desktop's dev settings; the CD tracks are handled below
(cd "$game" && tar cf - --exclude './__support' --exclude './webcache.zip' --exclude '*.dll' \
    --exclude './MotoRacer.exe' --exclude './goggame-*' --exclude '*.ico' --exclude './readme*.txt' \
    --exclude './lisezmoi.txt' --exclude './faq_*.txt' --exclude '*.log*' --exclude './env.txt' \
    --exclude './psp_env.txt' --exclude './[0-9][0-9].wav' --exclude './gamecode*' --exclude './recomp_state.txt' .) |
    (cd "$app/game" && tar xf -)

# --- CD music ----------------------------------------------------------------------------------------
wav_frames() {   # CD frames of a WAV = PCM bytes / 2352, from its "data" chunk
    python3 -I - "$1" <<'PY'
import struct, sys
with open(sys.argv[1], 'rb') as f:
    f.seek(12)
    while True:
        h = f.read(8)
        if len(h) < 8: sys.exit("no data chunk")
        cid, n = h[:4], struct.unpack('<I', h[4:])[0]
        if cid == b'data': print(n // 2352); break
        f.seek(n + (n & 1), 1)
PY
}
case $music in
wav)
    for wav in "$game"/[0-9][0-9].wav; do [ -e "$wav" ] && cp "$wav" "$app/game/"; done ;;
ogg)
    # Ogg Vorbis q4 (~128 kbps), 44.1 kHz stereo like the CD; cdaudio.txt keeps the WAV lengths for the
    # virtual disc's table of contents (the same file as the PSP's MP3 package). Converted tracks are
    # cached next to the build and reused while the WAV is unchanged.
    cache=$build/cd-ogg
    mkdir -p "$cache"
    : > "$app/game/cdaudio.txt"
    for wav in "$game"/[0-9][0-9].wav; do
        [ -e "$wav" ] || continue
        n=$(basename "$wav" .wav)
        if [ ! -s "$cache/$n.ogg" ] || [ "$wav" -nt "$cache/$n.ogg" ]; then
            ffmpeg -nostdin -loglevel error -y -i "$wav" -map_metadata -1 -c:a libvorbis -q:a 4 -ar 44100 -ac 2 \
                "$cache/$n.tmp.ogg"
            mv "$cache/$n.tmp.ogg" "$cache/$n.ogg"
        fi
        cp "$cache/$n.ogg" "$app/game/$n.ogg"
        echo "$n.ogg $(wav_frames "$wav")" >> "$app/game/cdaudio.txt"
    done ;;
none) ;;
esac

# --- 3DS settings ---------------------------------------------------------------------------------------
# Key=value lines from N3DS_SETTINGS go into motoracer.ini's [Recomp] section (replaced or added; the
# section is added when the ini has none). The ini keeps its CRLF line ends if it has them.
settings=${N3DS_SETTINGS:-$HERE/scripts/3ds/settings.ini}
ini=$app/game/motoracer.ini
if [ -f "$settings" ] && grep -q '^[A-Za-z]' "$settings"; then
    [ -f "$ini" ] || : > "$ini"
    awk -v settings="$settings" '
        BEGIN {
            while ((getline line < settings) > 0) {
                sub(/\r$/, "", line)
                if (line ~ /^[ \t]*($|;)/ || index(line, "=") == 0) continue
                k = substr(line, 1, index(line, "=") - 1); keys[++n] = k; val[k] = line
            }
        }
        { cr = ($0 ~ /\r$/) ? "\r" : ""; any_cr = any_cr || cr != ""; l = $0; sub(/\r$/, "", l) }
        function flush(   i) { for (i = 1; i <= n; i++) if (!(keys[i] in done)) print val[keys[i]] eol(); }
        function eol() { return any_cr ? "\r" : "" }
        l ~ /^\[/ { if (in_r) flush(); in_r = (tolower(l) == "[recomp]"); seen_r = seen_r || in_r; print; next }
        in_r && index(l, "=") { k = substr(l, 1, index(l, "=") - 1); if (k in val) { print val[k] cr; done[k] = 1; next } }
        { print }
        END { if (in_r) flush(); else if (!seen_r) { print "[Recomp]" eol(); flush() } }
    ' "$ini" > "$ini.new"
    mv "$ini.new" "$ini"
fi

# --- optional .cia ----------------------------------------------------------------------------------------
if [ "${N3DS_CIA:-}" = 1 ]; then
    mkdir -p "$out/cias"
    "$HERE/scripts/3ds/cia.sh" "$build" "$game" "$out/cias/MotoRacer.cia"
fi

echo "$app: $(du -sh "$app" | cut -f1) (MotoRacer.3dsx $(du -h "$app/MotoRacer.3dsx" | cut -f1), music: $music)"
[ ! -f "$out/cias/MotoRacer.cia" ] || echo "$out/cias/MotoRacer.cia: $(du -h "$out/cias/MotoRacer.cia" | cut -f1)"
