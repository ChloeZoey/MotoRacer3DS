#!/usr/bin/env bash
# Play Link over emulated local wireless: two Azahar instances in a private multiplayer room on this PC.
#   scripts/3ds/link_test.sh <3dsx> <out-prefix> [seconds]
# Azahar emulates the 3DS local wireless (UDS) only between instances in one room. This starts a room
# server on 127.0.0.1, then two instances ("host" and "join"), each with its own config and data
# folders under ~/.cache/motoracer-linktest (its own nickname, SD card and copy of the staged game;
# the player's own Azahar config is never read or written), joins both to the room through the
# accessibility bus (scripts/3ds/azahar_ctl.py: Multiplayer > Direct Connect), and lets the
# MOTORACER_FAKE_HID scripts host on one and join on the other. Logs: <out-prefix>.host.log /
# .join.log (the game), .room.txt, .host.emu.txt / .join.emu.txt. Screenshots (the game's exact
# MOTORACER_3DS_SHOT dumps, seconds after each game's start): <out-prefix>.{host,join}-<sec>-{topl,bot}.png
# at SHOTS="sec ...".
# Env:
#   HOST_HID / JOIN_HID   the fake-input scripts (defaults below: main menu > Play Link > Local
#                         wireless > New game / Join > Validate > Start > race with ZR held)
#   HOST_ENV / JOIN_ENV   more env.txt lines (space-separated KEY=VALUE)
#   EVENTS="sec:who:action ..."  who = host|join; action = pause / resume (Emulation > Pause / Continue:
#                         like the console stopping, e.g. sleep), leave (Leave Room: like the wireless
#                         switched off), kill (the emulator closes: like a console switched off)
#   ROOM_PORT (24873)
# Holds the shared emulator lock (scripts/3ds/emu_run.sh) for the whole test; kills only what it started.
set -uo pipefail
HERE=$(cd "$(dirname "$0")/../.." && pwd)
X=$(realpath "$1"); OUT=$(realpath -m "$2"); SECS=${3:-180}
PORT=${ROOM_PORT:-24873}
STAGED=$HOME/.var/app/org.azahar_emu.Azahar/data/azahar-emu/sdmc
OWNER_CFG=$HOME/.var/app/org.azahar_emu.Azahar/config/azahar-emu/qt-config.ini
W=$HOME/.cache/motoracer-linktest
CTL="python3 $HERE/scripts/3ds/azahar_ctl.py"
GAME=${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}
# Seconds after the start (Azahar, this PC): title A 40; name page: host START (keeps the saved name),
# join RIGHT A START (adds a B: the riders differ); main menu RIGHT RIGHT A (Play Link, straight to the
# session page on the 3DS) 64-67; session page: host A (New game) 85, join A (Join: the cursor moves
# there once the host's game is listed) 98; lobby: join A (Validate) 111, host A (Start) 120-126; race
# loaded about 140: both hold ZR (a script that ends with a button held keeps it held: sdl_3ds.cpp).
HOST_HID=${HOST_HID:-"40000 A 12000 START 12000 RIGHT 1500 RIGHT 1500 A 18000 A 35000 A 3000 A 3000 A 17000 +ZR"}
JOIN_HID=${JOIN_HID:-"40000 A 12000 RIGHT 500 A 500 START 11000 RIGHT 1500 RIGHT 1500 A 31000 A 13000 A 27000 +ZR"}

mkdir -p "$(dirname "$OUT")" "$HOME/.cache/folio-test" "$W"
exec 9>"$HOME/.cache/folio-test/emu.lock"
flock 9

ROOM_PID=; HOST_ID=; JOIN_ID=
close() {
  for who in host join; do pkill -KILL -f "^azahar -w $W/$who/" 2>/dev/null; done
  [ -n "$ROOM_PID" ] && pkill -KILL -P "$ROOM_PID" 2>/dev/null; [ -n "$ROOM_PID" ] && kill -KILL "$ROOM_PID" 2>/dev/null
  pkill -KILL -f "^azahar-room --room-name MRLinkTest --port $PORT" 2>/dev/null
  true
}
trap close EXIT

stage() {   # <who> <nickname> <HID script> <extra env>
  local who=$1 nick=$2 hid=$3 extra=$4 d=$W/$1
  rm -rf "$d"; mkdir -p "$d/config/azahar-emu" "$d/data/azahar-emu/sdmc/3ds/MotoRacer" "$d/cache" "$d/state"
  local sd=$d/data/azahar-emu/sdmc/3ds/MotoRacer
  : > "$OUT.$who.emu.txt"
  # the config: a copy of the player's (no first-start questions), with this instance's room settings
  { echo "[UI]"; echo "Multiplayer\\nickname=$nick"; echo "Multiplayer\\ip=127.0.0.1"; echo "Multiplayer\\port=$PORT"
    grep -v -E '^Multiplayer\\(nickname|ip|port)=' "$OWNER_CFG" | sed '/^\[UI\]$/d'; } > "$d/config/azahar-emu/qt-config.ini"
  # its own copy of the staged game (saves included; reflinked where the file system can)
  if [ -d "$STAGED/3ds/MotoRacer/game" ]; then cp -a --reflink=auto "$STAGED/3ds/MotoRacer/game" "$sd/game"
  else rsync -a --exclude='*.wav' --exclude='__support' --exclude='webcache.zip' "$GAME/" "$sd/game/"; fi
  [ -f "$STAGED/3ds/dspfirm.cdc" ] && cp "$STAGED/3ds/dspfirm.cdc" "$d/data/azahar-emu/sdmc/3ds/"
  cp "$X" "$sd/MotoRacer.3dsx"
  local shots=""; for t in ${SHOTS:-}; do shots="$shots $((t * 1000))"; done
  { echo "MOTORACER_FAKE_HID=$hid"; [ -n "$shots" ] && echo "MOTORACER_3DS_SHOT=${shots# }"
    for kv in $extra; do echo "$kv"; done; } > "$sd/env.txt"
}

launch() {   # <who>: the instance's a11y id goes to $W/<who>.id (two tries: the a11y bus can be restarting)
  local who=$1 d=$W/$1 known try
  for try in 1 2; do
    known=$($CTL apps | tr '\n' ' ')
    flatpak run --filesystem="$d" --env=QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1 --command=sh org.azahar_emu.Azahar -c \
      "export XDG_CONFIG_HOME='$d/config' XDG_DATA_HOME='$d/data' XDG_CACHE_HOME='$d/cache' XDG_STATE_HOME='$d/state'; exec azahar -w '$d/data/azahar-emu/sdmc/3ds/MotoRacer/MotoRacer.3dsx'" \
      >> "$OUT.$who.emu.txt" 2>&1 &
    $CTL new $known > "$W/$who.id" && return 0
    echo "$who: no window on the accessibility bus (try $try)" >&2
    pkill -KILL -f "^azahar -w $d/"; sleep 2
  done
  exit 1
}

stage host LinkHost "$HOST_HID" "${HOST_ENV:-}"
stage join LinkJoin "$JOIN_HID" "${JOIN_ENV:-}"

# room server (stdin kept open: it quits on "Q")
flatpak run --command=azahar-room org.azahar_emu.Azahar --room-name MRLinkTest --port "$PORT" --max_members 4 \
  --preferred-app "Moto Racer" --preferred-app-id 0 < <(sleep 100000) > "$OUT.room.txt" 2>&1 &
ROOM_PID=$!
sleep 2

T0=$(date +%s)
launch host; HOST_ID=$(cat "$W/host.id")
echo "host: $($CTL join "$HOST_ID" LinkHost 127.0.0.1 "$PORT")"
launch join; JOIN_ID=$(cat "$W/join.id")
echo "join: $($CTL join "$JOIN_ID" LinkJoin 127.0.0.1 "$PORT")"
echo "both in the room $(( $(date +%s) - T0 )) s after the first start"

# timeline: screenshots and events, in seconds since the first start
declare -A ID=([host]=$HOST_ID [join]=$JOIN_ID)
{ for e in ${EVENTS:-}; do echo "${e%%:*} ${e#*:}"; done; echo "$SECS end"; } |
  sort -n -k1,1 | while read -r at what; do
  now=$(( $(date +%s) - T0 )); [ "$at" -gt "$now" ] && sleep $(( at - now ))
  case $what in
    *:pause) $CTL menu "${ID[${what%%:*}]}" "Pause" ; echo "$at: ${what%%:*} paused" ;;
    *:resume) $CTL menu "${ID[${what%%:*}]}" "Continue" 2>/dev/null || $CTL menu "${ID[${what%%:*}]}" "Resume"; echo "$at: ${what%%:*} resumed" ;;
    *:leave) id=${ID[${what%%:*}]}; timeout 60 $CTL menu "$id" "Leave Room" 2>/dev/null & sleep 2
             for i in 1 2 3 4 5; do $CTL confirm "$id" 2>/dev/null && break; sleep 1; done
             echo "$at: ${what%%:*} left the room ($($CTL room "$id"))" ;;
    *:kill) pkill -KILL -f "^azahar -w $W/${what%%:*}/"; echo "$at: ${what%%:*} killed" ;;
    end) break ;;
  esac
done
close; sleep 1
for who in host join; do
  cp "$W/$who/data/azahar-emu/sdmc/3ds/MotoRacer/motoracer.log" "$OUT.$who.log" 2>/dev/null || echo "(no log)" > "$OUT.$who.log"
  for f in "$W/$who/data/azahar-emu/sdmc/3ds/MotoRacer/"shot_*_{topl,bot}.raw; do
    [ -f "$f" ] || continue
    b=$(basename "$f" .raw); ms=${b#shot_}; ms=${ms%_*}
    python3 "$HERE/scripts/3ds/shot2png.py" "$f" >/dev/null && mv "${f%.raw}.png" "$OUT.$who-$((ms / 1000))-${b##*_}.png"
  done
done
[ -n "${KEEP:-}" ] || rm -rf "$W/host" "$W/join"
for who in host join; do echo "== $who"; grep -a -E "^net: |Play Link|link" "$OUT.$who.log" | tail -25 || true; done
