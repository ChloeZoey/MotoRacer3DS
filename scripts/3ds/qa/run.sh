#!/usr/bin/env bash
# One QA scenario run in Azahar (docs/qa/3ds-checklist.md). Like scripts/3ds/emu_run.sh, but:
#  - the game files staged on the emulator SD are put back to the GOG copy's before the run (saves,
#    CONFIG.BPT, best scores, track list), and hang files of earlier runs are moved away;
#  - the run can stop early: QA_UNTIL=<extended regex> ends it once the log matches (checked every 2 s),
#    QA_UNTIL_FILE=<name> once sdmc:/3ds/MotoRacer/<name> exists (e.g. the last exact shot); QA_AFTER=<s>
#    more seconds after either (default 3);
#  - exact screenshots (MOTORACER_3DS_SHOT / _SHOT_RACE) and hang.txt are moved off the SD card *before*
#    the emulator lock is released, then converted to PNGs;
#  - QA_AZAHAR=<sed script> edits Azahar's qt-config.ini for this run only (e.g. stereo layout, old 3DS);
#    the owner's file is backed up and put back byte-identically (checked with cmp) before the lock goes.
#
#   scripts/3ds/qa/run.sh <3dsx> <out dir> <name> <max seconds> [KEY=VALUE ...]
# Output: <out dir>/<name>.log (motoracer.log), <name>.emu.txt, <name>.shots/*.png, <name>.hang.txt.
# Never touches an emulator it did not start (kills only its own "azahar -w .../qa-run.3dsx").
set -uo pipefail
QA=$(cd "$(dirname "$0")" && pwd)
X=$(realpath "$1"); OUTD=$2; NAME=$3; SECS=$4; shift 4
GAME=${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}
AZ=$HOME/.var/app/org.azahar_emu.Azahar
SDR=$AZ/data/azahar-emu/sdmc
SD=$SDR/3ds/MotoRacer
CFG=$AZ/config/azahar-emu/qt-config.ini
OUT=$OUTD/$NAME
mkdir -p "$HOME/.cache/folio-test" "$SD/game" "$OUTD"
exec 9>"$HOME/.cache/folio-test/emu.lock"
t_wait=$(date +%s)
flock 9
echo "[$NAME] lock after $(( $(date +%s) - t_wait )) s"
rm -rf "$OUT.shots" "$OUT.log" "$OUT".*hang*.txt "$OUT.emu.txt"
# game files as shipped (rsync copies only what differs from the GOG copy: saves, CONFIG.BPT, lists)
rsync -a --exclude='*.wav' --exclude='__support' --exclude='webcache.zip' "$GAME/" "$SD/game/"
[ "${WITH_MUSIC:-}" = 1 ] && rsync -a "$GAME/"*.wav "$SD/game/"
rm -f "$SD"/shot_*.raw "$SD/motoracer.log" "$SD/hang.txt" "$SD/render_thread_hang.txt"
: > "$SD/env.txt"
for kv in "$@"; do printf '%s\n' "$kv" >> "$SD/env.txt"; done
# own file name: other test scripts' clean-ups kill "azahar -w .../MotoRacer.3dsx" (an interrupted one
# killed QA runs); the game finds its folder by a fixed path, not by the program's name
APP=$SD/qa-run.3dsx
cp "$X" "$APP"
echo "$(sha256sum "$X" | cut -c1-12) $(date -r "$X" "+%F %T") $X" > "$OUT.build"   # which build this run used

backup=""
BAK=$HOME/.cache/folio-test/motoracer-qa-qt-config.bak
# a run killed before its restore left the backup: put it back first
[ -f "$BAK" ] && { cp -p "$BAK" "$CFG" && cmp -s "$BAK" "$CFG" && rm -f "$BAK"; echo "[$NAME] restored the Azahar config left by an interrupted run"; }
restore_cfg() {
    [ -n "$backup" ] || return 0
    cp -p "$backup" "$CFG"
    if cmp -s "$backup" "$CFG"; then echo "[$NAME] Azahar config restored (byte-identical)"; rm -f "$backup"
    else echo "[$NAME] ERROR: Azahar config differs from its backup $backup" >&2; fi
    backup=""
}
close() {
    pkill -KILL -f "^azahar -w $APP" 2>/dev/null
    pkill -KILL -f "azahar-launcher -w $APP" 2>/dev/null
    sleep 1; restore_cfg; true
}
trap close EXIT
if [ -n "${QA_AZAHAR:-}" ]; then
    backup=$BAK
    cp -p "$CFG" "$backup"
    sed -i -e "$QA_AZAHAR" "$CFG"
fi

# an emulator that disappears without the game having exited was killed from outside (seen with other
# agents' clean-ups): start again, at most twice, still holding the lock
for attempt in 1 2 3; do
    rm -f "$SD"/shot_*.raw "$SD/motoracer.log"
    t0=$(date +%s)
    flatpak run org.azahar_emu.Azahar -w "$APP" >"$OUT.emu.txt" 2>&1 &
    killed=0
    while :; do
        sleep 2
        el=$(( $(date +%s) - t0 ))
        [ "$el" -ge "$SECS" ] && { echo "[$NAME] stopped at the time limit ($SECS s)"; break; }
        if [ -n "${QA_UNTIL:-}" ] && grep -qE "$QA_UNTIL" "$SD/motoracer.log" 2>/dev/null; then
            sleep "${QA_AFTER:-3}"; echo "[$NAME] log matched QA_UNTIL after $el s"; break
        fi
        if [ -n "${QA_UNTIL_FILE:-}" ] && [ -e "$SD/$QA_UNTIL_FILE" ]; then
            sleep "${QA_AFTER:-3}"; echo "[$NAME] $QA_UNTIL_FILE written after $el s"; break
        fi
        if ! pgrep -f "^azahar -w $APP" >/dev/null; then
            echo "[$NAME] emulator ended by itself after $el s"
            grep -qE 'guest exited|FATAL|CPU exception' "$SD/motoracer.log" 2>/dev/null || killed=1
            break
        fi
    done
    [ "$killed" = 1 ] && [ "$attempt" -lt 3 ] && { echo "[$NAME] no exit in the log: killed from outside? retrying"; sleep 2; continue; }
    break
done
close
echo "$(( $(date +%s) - t0 ))" > "$OUT.secs"
cp "$SD/motoracer.log" "$OUT.log" 2>/dev/null || echo "(no log)" > "$OUT.log"
mkdir -p "$OUT.shots"
mv "$SD"/shot_*.raw "$OUT.shots/" 2>/dev/null
for h in hang.txt render_thread_hang.txt; do [ -f "$SD/$h" ] && mv "$SD/$h" "$OUT.$h"; done
rm -f "$APP"
pgrep -f "^azahar -w $APP" >/dev/null && echo "[$NAME] WARNING: emulator still running" >&2
exec 9>&-   # lock released: everything is off the SD card

if ls "$OUT.shots"/*.raw >/dev/null 2>&1; then
    python3 -I "${QA_SHOT2PNG:-$QA/../shot2png.py}" "$OUT.shots"/*.raw && rm -f "$OUT.shots"/*.raw
fi
echo "[$NAME] $(grep -c . "$OUT.log") log lines, $(ls "$OUT.shots" | wc -l) shot files"
