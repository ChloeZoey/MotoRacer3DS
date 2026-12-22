#!/usr/bin/env bash
# Desktop loopback test of link_uds.cpp + session.cpp against a mock UDS layer (no emulator, no console).
#   scripts/3ds/uds_mock/run.sh [scenario ...]   (default: all)
# Scenarios: clean (the client leaves), kill (the client's process dies: a console switched off),
# radio (the client's wireless switch off), hostradio (the host's), hostkill (the host dies).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-/tmp/uds_mock}; mkdir -p "$OUT"
c++ -std=c++20 -O1 -g -Wall -D__3DS__ -I"$HERE/fake" -I"$ROOT/runtime/include" -I"$ROOT/runtime/src/net" \
  "$HERE/link_loopback.cpp" "$HERE/mock_uds.cpp" "$ROOT/runtime/src/net/session.cpp" "$ROOT/runtime/src/net/link_uds.cpp" \
  -o "$OUT/link_loopback" -lpthread || exit 1
fail=0
run() {   # <name> <what happens at 6 s>
  local name=$1 ev=$2 port=$((47710 + RANDOM % 200))
  export MOCK_UDS_PORT=$port
  "$OUT/link_loopback" host 14 2> "$OUT/$name.host.txt" & H=$!
  sleep 0.5
  "$OUT/link_loopback" join 14 2> "$OUT/$name.join.txt" & J=$!
  sleep 6
  case $ev in
    clean) kill -TERM $J ;; kill) kill -KILL $J ;; radio) kill -USR1 $J ;;
    hostradio) kill -USR1 $H ;; hostkill) kill -KILL $H ;;
  esac
  t0=$(date +%s.%N)
  wait $J 2>/dev/null; wait $H 2>/dev/null
  echo "== $name"; grep -h -E "RESULT|node .* left|lost the host|network gone|system message|failed|did not stop" "$OUT/$name.host.txt" "$OUT/$name.join.txt" | sed 's/^/  /'
}
for s in ${@:-clean kill radio hostradio hostkill}; do run "$s" "$s"; done
