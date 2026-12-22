#!/usr/bin/env bash
# 3DS QA scenarios (docs/qa/3ds-checklist.md): Azahar runs with scripted input, then log / image checks.
#   scripts/3ds/qa/qa.sh <out dir> <scenario|all|report> ...
#   QA_3DSX=<.3dsx> (default build/3ds/motoracer.3dsx), QA_CHECK_ONLY=1 re-checks existing runs.
# Scenarios: build cia menus name_kbd demos race stereo timeout practice link o3ds track_<n> tracks
# Each writes <out>/<scenario>.log / .shots/ (scripts/3ds/qa/run.sh) and appends check records to
# <out>/results.jsonl; "report" writes <out>/report.md and <out>/sheet.png.
# Notes on scripted input (Azahar, New 3DS):
#  - MOTORACER_AUTOKEYS (keyboard) counts from the game's first message pump (~27 s after start);
#    MOTORACER_FAKE_HID (3DS buttons) from the first HID poll (~1 s). Shots (MOTORACER_3DS_SHOT) are in
#    ms since start; MOTORACER_3DS_SHOT_RACE in race frames (the same moments whatever the speed).
#  - Name screen: confirm with START (or Enter), not A (A types the highlighted letter).
#  - Throttle with the keyboard's UP (the 3DS layout's keyboard column) or the pad's A.
set -uo pipefail
HERE=$(cd "$(dirname "$0")/../../.." && pwd)
QA=$HERE/scripts/3ds/qa
OUT=$(realpath -m "${1:?out dir}"); shift
X=${QA_3DSX:-$HERE/build/3ds/motoracer.3dsx}
mkdir -p "$OUT"
export QA_RESULTS=$OUT/results.jsonl
CK="python3 -I $QA/check.py"

# keyboard path: intro -> title -> name (Enter keeps DSI) -> main menu -> Solo -> Single race -> track page
TO_TRACKS="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT ENTER 4000 UP UP ENTER 4000"
CONTINUE="UP UP UP ENTER"                 # track page: Continue on the shown track
START_BIKE="4000 DOWN DOWN ENTER"         # bike page: Start
SOLO_RACE="$TO_TRACKS $CONTINUE $START_BIKE"

run() {   # run <name> <secs> KEY=VALUE...
    local name=$1; shift
    [ "${QA_CHECK_ONLY:-}" = 1 ] && return 0
    # a private copy: bash reads a script as it runs it, so an edit of run.sh during a long lock wait
    # would make a queued run execute the wrong bytes
    local snap; snap=$(mktemp "$OUT/.run.XXXXXX.sh"); cp "$QA/run.sh" "$snap"
    QA_SHOT2PNG=$HERE/scripts/3ds/shot2png.py bash "$snap" "$X" "$OUT" "$name" "$@" 2>&1 | grep -v ' Killed '
    rm -f "$snap"
}
L() { echo "$OUT/$1.log"; }
S() { echo "$OUT/$1.shots/shot_$2.png"; }          # S <run> <ms|1000000+frame>_<topl|topr|bot>
shots() { ls "$OUT/$1.shots/"*"_$2.png" 2>/dev/null | sort -t_ -k2 -n; }
hangcheck() {   # X6 for every run
    if ls "$OUT/$1".*hang*.txt >/dev/null 2>&1; then $CK note X6 FAIL "$1: hang file $(ls "$OUT/$1".*hang*.txt)"
    else $CK note X6 PASS "$1: no hang file"; fi
}
COMMON_FORBID=(--forbid 'FATAL' --forbid 'CPU exception' --forbid 'vertex pool: [0-9]+ of' --forbid 'render thread off')

s_build() {
    (cd "$HERE" && scripts/3ds/build.sh build/3ds) > "$OUT/build.txt" 2>&1
    if [ -f "$X" ]; then $CK note P1 PASS "$(ls -la "$X" | awk '{print $5, $9}')"; else $CK note P1 FAIL "no $X (see $OUT/build.txt)"; fi
}

s_cia() {
    local tools=$HERE/build/cia-tools
    [ -x "$tools/makerom" ] || "$HERE/scripts/3ds/get_cia_tools.sh" "$tools" >/dev/null
    rm -f "$OUT/MotoRacer.cia"
    podman run --rm -v "$HERE":/src:z -w /src -v "${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}":/game:ro,z \
        -v "$tools":/opt/ciatools:ro,z -v "$OUT":/out:z \
        -e PATH=/opt/ciatools:/opt/devkitpro/devkitARM/bin:/opt/devkitpro/tools/bin:/usr/local/bin:/usr/bin:/bin \
        motoracer3ds-build scripts/3ds/cia.sh "$(realpath --relative-to="$HERE" "$(dirname "$X")")" /game /out/MotoRacer.cia \
        > "$OUT/cia.txt" 2>&1
    $CK cia P2 "$OUT/MotoRacer.cia"
    $CK note P3 MANUAL "banner model / logo / sound on the HOME Menu: console only ($(grep -m1 'banner' "$OUT/cia.txt"))"
}

# boot, name screen by pad, Options, Recomp page, controls page, exit
s_menus() {
    local h="45000 A 3500 B 400 B 400 B 400 B 800 A 600 RIGHT 400 A 600 RIGHT 400 A 1000 START 6000 DOWN 600 DOWN 600 A 7000" i
    for i in $(seq 14); do h="$h DOWN 500"; done
    h="$h 1000"; for i in $(seq 14); do h="$h UP 500"; done
    h="$h 2000 B 5000 DOWN 600 DOWN 600 RIGHT 600 A 4000 A 3000 A"
    QA_UNTIL="guest exited" run menus 170 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 "MOTORACER_FAKE_HID=$h" \
        "MOTORACER_3DS_SHOT=$(seq -s' ' 20000 2000 150000)"
    local l; l=$(L menus); hangcheck menus
    $CK log B1 "$l" --want 'entering the game' --want 'citro3d ready' --want 'game thread started' "${COMMON_FORBID[@]}"
    $CK log B3 "$l" --want 'memory \(start\): New 3DS'
    $CK log B4 "$l" --want 'render thread on core 2'
    $CK log O5 "$l" --want 'flags 11' --forbid 'flags 8\b'
    $CK nonblack B2 $(shots menus topl | head -12)
    $CK log N1 "$l" --want 'name screen highlight from OK to A'
    $CK log N2 "$l" --want 'name screen holds "ABC", Enter' --forbid 'name screen holds "DSI"'
    $CK log X1 "$l" --want 'guest exited with code 0' "${COMMON_FORBID[@]}"
    $CK note N4 MANUAL "letter shimmer / shake: see the name page shots in $OUT/menus.shots (console look)"
}

s_name_kbd() {
    QA_UNTIL='menu: page 3' run name_kbd 120 MOTORACER_INPUT_LOG=1 "MOTORACER_SWKBD_TEXT=Moto r8cer!" \
        "MOTORACER_FAKE_HID=45000 A 4000 Y"
    hangcheck name_kbd
    $CK log N3 "$(L name_kbd)" --want 'system keyboard -> name "MOTORCER"' --want 'menu: page 3' "${COMMON_FORBID[@]}"
}

s_demos() {
    run demos 430 MOTORACER_INPUT_LOG=1 MOTORACER_GPU_STATS=1 "MOTORACER_3DS_SHOT=$(seq -s' ' 40000 6000 430000)"
    hangcheck demos
    local l; l=$(L demos)
    $CK log B5 "$l" --want 'data.ile[0-9]+' "${COMMON_FORBID[@]}"
    $CK nonblack B5 $(shots demos topl | tail -20)
    $CK fps B6 "$l" 50   # Azahar, relative; the console is the real test (manual)
    $CK note B6 MANUAL "desert (West Way) demo smoothness on the console"
}

# Speed Bay, 1 lap with the warp, replay (YES), TOP 5 initials; rear view and pause by pad
s_race() {
    local tag=${1:-race} extra=("${@:2}")
    QA_UNTIL='system keyboard -> initials' QA_AFTER=8 run "$tag" 330 MOTORACER_INPUT_LOG=1 MOTORACER_REPLAY_LOG=1 MOTORACER_WARP_REPLAY=1 MOTORACER_WARP=12 \
        MOTORACER_LAPS=1 MOTORACER_SWKBD_TEXT=ab1 MOTORACER_GPU_STATS=1 \
        "MOTORACER_AUTOKEYS=$SOLO_RACE 3000 +UP 40000 -UP 42000 LEFT 500 ENTER 85000 RIGHT 500 ENTER 6000 DOWN 500 ENTER" \
        "MOTORACER_3DS_SHOT_RACE=1 30 60 120 300 600 900 1200 2000 2600 3000 3400 4000" \
        "MOTORACER_FAKE_HID=95000 +Y 2000 -Y 3000 START 5000 START" \
        "MOTORACER_3DS_SHOT=${RACE_SHOTS:-95000 96500 $(seq -s' ' 99000 500 110000) $(seq -s' ' 130000 4000 300000)}" "${extra[@]}"
    hangcheck "$tag"
    local l; l=$(L "$tag")
    $CK log R4 "$l" --want 'render target 400x240 -> 400x240 at 0,0' "${COMMON_FORBID[@]}"
    $CK log E1 "$l" --want 'speedometer: hidden by the game for its race-end sequence'
    $CK replay E2 "$l"
    $CK log E4 "$l" --want 'system keyboard -> initials "AB1"'
    $CK log R6 "$l" --want 'rear view on' --want 'rear view off'
    $CK differ R6 "$(S "$tag" 95000_topl)" "$(S "$tag" 96500_topl)"
    $CK mapfit H2 $(shots "$tag" bot | grep -E '_1000(300|600|900|1200)_')
    $CK note R7 MANUAL "pause open / close bottom-screen shots $OUT/$tag.shots/shot_99000..110000_bot.png (QA visual review)"
    $CK note H3 MANUAL "race start bottom shots shot_1000001/1000030/1000060_bot.png (QA visual review)"
    $CK fps X5 "$l" 45
}

s_stereo() {
    RACE_SHOTS="$(seq -s' ' 36000 1500 80000) $(seq -s' ' 130000 4000 300000)" \
        s_race stereo MOTORACER_3D_FORCE=1 MOTORACER_3DS_GARBAGE=1
}

# exploration-grade scenarios (keys still being tuned): practice setup, bike page, Play Link, time-out
s_practice() {
    local k="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT ENTER 5000 UP 800 LEFT 800 LEFT 800 ENTER 6000 DOWN 800 DOWN 800 DOWN 800 ENTER 1500 RIGHT 1500 LEFT 1500 ENTER 1500 DOWN 800 ENTER 1500 DOWN 800 ENTER 2000 UP 800 UP 800 UP 800 UP 800 ENTER 6000 DOWN 800 RIGHT 800 ENTER 1500 RIGHT 800 ENTER 1500 LEFT 800 ENTER 2000"
    run practice 170 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 "MOTORACER_AUTOKEYS=$k" "MOTORACER_3DS_SHOT=$(seq -s' ' 50000 1500 170000)"
    hangcheck practice
    $CK log S1 "$(L practice)" "${COMMON_FORBID[@]}"
}
s_link() {
    local k="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT 800 RIGHT 800 ENTER 5000 DOWN 800 ENTER 6000 DOWN 800 DOWN 800 DOWN 800 UP 800 UP 800 UP 800 RIGHT 800 ENTER 8000 DOWN 800 ENTER 3000 ESC 4000 ESC 4000 ESC 4000 ESC 4000 DOWN 800 DOWN 800 RIGHT 800 ENTER 3000 ENTER 3000 ENTER"
    QA_UNTIL="guest exited" run link 180 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 MOTORACER_NET_LOG=1 "MOTORACER_AUTOKEYS=$k" "MOTORACER_3DS_SHOT=$(seq -s' ' 44000 1500 180000)"
    hangcheck link
    local l; l=$(L link)
    $CK log L3 "$l" --want 'flags 11' --forbid 'flags 8\b' "${COMMON_FORBID[@]}"
    $CK log X2 "$l" --want 'guest exited with code 0' "${COMMON_FORBID[@]}"
}
s_timeout() {
    run timeout 250 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 "MOTORACER_AUTOKEYS=$SOLO_RACE" \
        "MOTORACER_3DS_SHOT_RACE=$(seq -s' ' 1200 20 2400)" "MOTORACER_3DS_SHOT=$(seq -s' ' 110000 3000 250000)"
    hangcheck timeout
    $CK log E5 "$(L timeout)" "${COMMON_FORBID[@]}"
}
s_o3ds() {
    QA_AZAHAR='s/^is_new_3ds=true/is_new_3ds=false/; s/^is_new_3ds\\default=true/is_new_3ds\\default=false/' \
        QA_UNTIL_FILE=shot_1000600_bot.raw run o3ds 220 MOTORACER_INPUT_LOG=1 MOTORACER_GPU_STATS=1 \
        "MOTORACER_AUTOKEYS=$SOLO_RACE 3000 +UP" "MOTORACER_3DS_SHOT_RACE=1 300 600"
    hangcheck o3ds
    $CK log X7 "$(L o3ds)" --want 'memory \(start\): Old 3DS' --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
}

track_keys() {   # track_keys <n>: n RIGHT presses from Speed Bay, then Continue
    local k="" i
    for ((i = 0; i < $1; i++)); do k="$k +RIGHT 20 -RIGHT 2500"; done
    echo "$k +DOWN 20 -DOWN 1500 ENTER"
}
s_track() {   # s_track <n> (0 Speed Bay ... 9 Sea of Sand)
    local n=$1 tag=track_$1
    QA_UNTIL_FILE=shot_1000900_bot.raw run "$tag" 200 MOTORACER_INPUT_LOG=1 MOTORACER_GPU_STATS=1 \
        "MOTORACER_AUTOKEYS=$TO_TRACKS $(track_keys "$n") $START_BIKE 3000 +UP" \
        "MOTORACER_3DS_SHOT_RACE=1 30 60 300 600 900"
    hangcheck "$tag"
    local l; l=$(L "$tag")
    $CK log R1 "$l" --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    $CK note S4 "$(grep -q 'data.ile' "$l" && echo PASS || echo FAIL)" "$tag loads $(grep -o 'data.ile[0-9]*' "$l" | sort -u | tr '\n' ' ')"
    $CK tiles R2 2 $(shots "$tag" topl | grep -E '_10000(30|60)|_1000[369]00')
    $CK mapfit H2 $(shots "$tag" bot | grep -E '_1000[369]00')
    $CK fps X5 "$l" 45
}

s_report() {
    $CK report "$QA_RESULTS" "$HERE/docs/qa/3ds-checklist.md" "$OUT/report.md"
    $CK sheet "$OUT/sheet.png" ${QA_SHEET:-$(ls "$OUT"/*.shots/*.png 2>/dev/null | head -40)}
}

for s in "$@"; do
    case $s in
    all) for t in build cia menus name_kbd practice link timeout race stereo demos tracks o3ds report; do "$0" "$OUT" "$t"; done ;;
    tracks) for n in 0 1 2 3 4 5 6 7 8 9; do s_track "$n"; done ;;
    track_*) s_track "${s#track_}" ;;
    report) s_report ;;
    *) "s_$s" ;;
    esac
done
