#!/usr/bin/env bash
# Runs a 3DS build in Azahar (flatpak) for a while, screenshots the window and copies back the log.
#   scripts/3ds/emu_run.sh <3dsx> <out-prefix> [seconds] [KEY=VALUE ...]
# The game is staged on the emulator's SD card at sdmc:/3ds/MotoRacer (game files without the CD WAVs
# unless WITH_MUSIC=1); KEY=VALUE pairs go to sdmc:/3ds/MotoRacer/env.txt (dev settings, e.g.
# MOTORACER_AUTOKEYS). One emulator at a time (lock shared with other projects' test scripts).
# Only emulators started with -w by scripts are killed, never one the user opened.
set -uo pipefail
X=$(realpath "$1"); OUT=$2; SECS=${3:-20}; shift 3 || shift $#
GAME=${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}
SD=$HOME/.var/app/org.azahar_emu.Azahar/data/azahar-emu/sdmc/3ds/MotoRacer
mkdir -p "$HOME/.cache/folio-test" "$SD/game" "$(dirname "$OUT")"
exec 9>"$HOME/.cache/folio-test/emu.lock"
flock 9
if [ ! -f "$SD/game/game.EXE" ] || [ "$GAME/game.EXE" -nt "$SD/game/game.EXE" ]; then
  rsync -a --exclude='*.wav' --exclude='__support' --exclude='webcache.zip' "$GAME/" "$SD/game/"
fi
[ "${WITH_MUSIC:-}" = 1 ] && rsync -a "$GAME/"*.wav "$SD/game/"
: > "$SD/env.txt"
for kv in "$@"; do echo "$kv" >> "$SD/env.txt"; done
rm -f "$SD/motoracer.log"
cp "$X" "$SD/MotoRacer.3dsx"
close() { pkill -KILL -f "^azahar -w .*MotoRacer.3dsx" 2>/dev/null; pkill -KILL -f "azahar-launcher -w .*MotoRacer.3dsx" 2>/dev/null; true; }
trap close EXIT
flatpak run org.azahar_emu.Azahar -w "$SD/MotoRacer.3dsx" >"$OUT.emu.txt" 2>&1 &
for shot in ${SHOTS:-$SECS}; do
  sleep $(( shot - ${prev:-0} )); prev=$shot
  spectacle -b -n -a -o "$OUT-$shot.png" >/dev/null 2>&1 || true
done
close; sleep 1
cp "$SD/motoracer.log" "$OUT.log" 2>/dev/null || echo "(no log)" > "$OUT.log"
pgrep -f "^azahar -w .*MotoRacer.3dsx" >/dev/null && echo "WARNING: emulator still running" >&2
tail -5 "$OUT.log"
