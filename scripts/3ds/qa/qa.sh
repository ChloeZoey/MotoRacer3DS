#!/usr/bin/env bash
# 3DS QA scenarios (docs/qa/3ds-checklist.md): Azahar runs with scripted input, then log / image checks.
#   scripts/3ds/qa/qa.sh <out dir> <scenario|all|report> ...
#   QA_3DSX=<.3dsx> (default build/3ds/motoracer.3dsx), QA_CHECK_ONLY=1 re-checks existing runs.
# Scenarios: build cia menus menu_styles name_kbd demos race stereo timeout practice link o3ds track_<n> tracks
# Each writes <out>/<scenario>.log / .shots/ (scripts/3ds/qa/run.sh) and appends check records to
# <out>/results.jsonl; "report" writes <out>/report.md and <out>/sheet.png.
# Notes on scripted input (Azahar, New 3DS):
#  - MOTORACER_AUTOKEYS (keyboard) counts from the game's first message pump (~27 s after start);
#    MOTORACER_FAKE_HID (3DS buttons) from the first HID poll (~1 s). Shots (MOTORACER_3DS_SHOT) are in
#    ms since start; MOTORACER_3DS_SHOT_RACE in race frames (the same moments whatever the speed).
#  - Name screen: confirm with START (or Enter), not A (A types the highlighted letter).
#  - Throttle with the keyboard's UP (the 3DS layout's keyboard column) or the pad's A.
set -uo pipefail
HERE=${QA_HERE:-$(cd "$(dirname "$0")/../../.." && pwd)}
QA=$HERE/scripts/3ds/qa
OUT=$(realpath -m "${1:?out dir}"); shift
mkdir -p "$OUT"
# run from a private copy (bash reads a script as it goes: an edit during a long run would break it)
if [ -z "${QA_SNAPSHOT:-}" ]; then
    snap=$OUT/.qa.$$; cp "$0" "$snap.sh"; cp "$QA/check.py" "$snap.py"
    QA_SNAPSHOT=$snap QA_HERE=$HERE exec bash "$snap.sh" "$OUT" "$@"
fi
X=${QA_3DSX:-$HERE/build/3ds/motoracer.3dsx}
mkdir -p "$OUT"
export QA_RESULTS=$OUT/results.jsonl
CK="python3 -I $QA_SNAPSHOT.py"

# keyboard path: intro -> title -> name (Enter keeps DSI) -> main menu -> Solo -> Single race -> track page
TO_TRACKS="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT ENTER 4000 UP UP ENTER 4000"
# pages open with the cursor on their main button (Continue / Start) and ENTER is that button's shortcut
CONTINUE="ENTER"                          # track page: Continue on the shown track
START_BIKE="4000 ENTER"                   # bike page: Start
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
    [ "${QA_CHECK_ONLY:-}" = 1 ] || (cd "$HERE" && scripts/3ds/build.sh build/3ds) > "$OUT/build.txt" 2>&1
    if [ -f "$X" ]; then $CK note P1 PASS "$(ls -la "$X" | awk '{print $5, $9}')"; else $CK note P1 FAIL "no $X (see $OUT/build.txt)"; fi
}

s_cia() {   # s_cia [3d]: the default (2d picture) banner, or N3DS_BANNER=3d (the turning bike scene)
    local v=${1:-} tools=$HERE/build/cia-tools name=MotoRacer${1:+_$1}
    if [ "${QA_CHECK_ONLY:-}" != 1 ]; then
    if [ ! -x "$tools/makerom" ] || { [ "$v" = 3d ] && [ ! -f "$tools/pycgfx/main.py" ]; }; then
        N3DS_BANNER=$v "$HERE/scripts/3ds/get_cia_tools.sh" "$tools" >/dev/null
    fi
    rm -f "$OUT/$name.cia"
    podman run --rm -v "$HERE":/src:z -w /src -v "${GAME_DIR:-$HOME/.local/share/MotoRacerRecomp/game}":/game:ro,z \
        -v "$tools":/opt/ciatools:ro,z -v "$OUT":/out:z ${v:+-e N3DS_BANNER=$v} \
        -e PATH=/opt/ciatools:/opt/devkitpro/devkitARM/bin:/opt/devkitpro/tools/bin:/usr/local/bin:/usr/bin:/bin \
        motoracer3ds-build scripts/3ds/cia.sh "$(realpath --relative-to="$HERE" "$(dirname "$X")")" /game /out/$name.cia \
        > "$OUT/$name.txt" 2>&1
    fi
    $CK cia P2 "$OUT/$name.cia"
    if [ "$v" = 3d ]; then
        $CK note P2 "$(grep -q 'no 3D banner' "$OUT/$name.txt" && echo FAIL || echo PASS)" \
            "3d banner made: $(grep -m1 -E 'no 3D banner|^3D banner:' "$OUT/$name.txt")"
        $CK note P3 MANUAL "3D banner (N3DS_BANNER=3d, $OUT/$name.cia): bike turning under the logo, no freeze when highlighted (console only; cia.sh warns of an earlier console freeze)"
    else
        $CK note P3 MANUAL "banner model / logo / sound on the HOME Menu: console only ($(grep -m1 'banner' "$OUT/$name.txt"))"
    fi
}

# boot, name screen by pad, Options (rows, hidden items), controls page, Recomp page, exit from the main menu
# (FAKE_HID times count from the first HID poll, ~27 s after start: shot ms ~= script ms + 27000)
s_menus() {
    local h="45000 A 3500 B 400 B 400 B 400 B 800 A 600 RIGHT 400 A 600 RIGHT 400 A 1000 START" i
    h="$h 6000 DOWN 600 DOWN 600 A"                                   # main menu -> Options
    h="$h 7000 DOWN 600 DOWN 600 A 5000 A 600 X 600 DOWN 600 UP 600 L 600 R 2000 B"   # controls page, B leaves
    h="$h 5000"; for i in $(seq 14); do h="$h DOWN 500"; done          # every row down to Accept
    h="$h 1000"; for i in $(seq 14); do h="$h UP 500"; done
    h="$h 1000"; for i in $(seq 14); do h="$h DOWN 300"; done
    h="$h 600 RIGHT 600 A 4000"; for i in $(seq 10); do h="$h DOWN 500"; done   # Recomp page
    h="$h 1500 START 2000 LEFT 600 A"                  # Start closes Recomp (cursor on it), LEFT = Accept -> main menu
    h="$h 6000 START 3000 DOWN 600 DOWN 600 RIGHT 600 A"  # Start is ignored on the main menu; D-pad to Exit (item 3), A: the game ends
    QA_UNTIL="guest exited" run menus 240 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 "MOTORACER_FAKE_HID=$h" \
        "MOTORACER_3DS_SHOT=$(seq -s' ' 20000 1000 240000)"
    local l; l=$(L menus); hangcheck menus
    $CK log B1 "$l" --want 'entering the game' --want 'citro3d ready' --want 'game thread started' "${COMMON_FORBID[@]}"
    $CK log B3 "$l" --want 'memory \(start\): New 3DS'
    $CK log B4 "$l" --want 'render thread on core 2'
    $CK log O5 "$l" --want 'flags 11' --forbid 'flags 8\b'
    $CK nonblack B2 $(shots menus topl | sed -n '20,40p')
    $CK log N1 "$l" --want 'name screen highlight from OK to A'
    $CK log N2 "$l" --want 'name screen confirms \(Enter\) \("ABC"' --want 'menu: page 3' --forbid 'confirms \(Enter\) \("DSI'
    $CK navskip O3 "$l" 11 1,5,9,10
    $CK navskip O1 "$l" 11 1,5,9,10,11          # 11 = WAVE OUTPUT (owner: hide it)
    $CK log C3 "$l" --want 'menu: page 12'
    $CK log X1 "$l" --want 'B / Start ignored on the main menu' --want 'guest exited with code 0' "${COMMON_FORBID[@]}"
    $CK note N4 MANUAL "letter shimmer / shake: name page shots in $OUT/menus.shots (QA visual review; console look)"
    $CK note O2 MANUAL "Recomp page rows: shots in $OUT/menus.shots (QA visual review)"
    $CK note O4 MANUAL "CONTROLLER reads 3DS: Options shots (QA visual review)"
    $CK note C1 MANUAL "controls page names: shots (QA visual review)"
    $CK note C2 MANUAL "controls page unchanged after A / X / D-pad / L / R: shots (QA visual review)"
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
    $CK audio A1 "$(L demos)" 0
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
        "MOTORACER_3DS_SHOT=${RACE_SHOTS:-$(seq -s' ' 130000 4000 330000)}" "${extra[@]}"
    hangcheck "$tag"
    local l; l=$(L "$tag")
    $CK log R4 "$l" --want 'render target 400x240 -> 400x240 at 0,0' "${COMMON_FORBID[@]}"
    $CK log E1 "$l" --want 'speedometer: hidden by the game for its race-end sequence'
    $CK replay E2 "$l"
    $CK log E4 "$l" --want 'system keyboard -> initials "AB1"'
    $CK mapfit H2 $(shots "$tag" bot | grep -E '_1000(300|600|900|1200)_')
    $CK note H3 MANUAL "race start bottom shots shot_1000001/1000030/1000060_bot.png (QA visual review)"
    $CK fps X5 "$l" 45
    $CK audio A1 "$l" 0
}

s_stereo_checks() {
    local tag=stereo
    $CK magenta X3 0.0005 $(shots $tag topl) $(shots $tag topr) $(shots $tag bot)
    $CK magenta B7 0 $(shots $tag topl | head -30) $(shots $tag bot | head -30)
    $CK magenta H6 0.0005 $(shots $tag bot)
    $CK eyes M4 1 "$(shots $tag topl | sed -n 15p)" "$(shots $tag topr | sed -n 15p)"
    $CK eyes X4 1 "$(S $tag 1000600_topl)" "$(S $tag 1000600_topr)"
    $CK eyes X4 0 "$(S race 1000600_topl)" "$(S race 1000600_topr)"
    # menu pictures 8 px behind the screen at full slider on every page / transition (title band "Moto Racer")
    $CK dispseries M1 45,4,160,32 6 10 $(shots $tag topl | head -18)   # menu pages only (36-61.5 s)
    $CK note M2 MANUAL "main menu cards raised: compare card vs picture disparity in $OUT/$tag.shots (QA visual review)"
    $CK note M3 MANUAL "bike page rider / transitions: $OUT/$tag.shots (QA visual review; console look)"
    $CK note E3 MANUAL "replay camera stereo: replay frames in $OUT/$tag.shots (QA visual review; console look)"
}
s_throttle() {   # s_throttle A|ZR: the same 1-lap warp race as s_race, throttle held on the pad (not the keyboard)
    local b=$1 tag=throttle_$1
    QA_UNTIL='speedometer: hidden by the game' QA_AFTER=3 run "$tag" 200 MOTORACER_INPUT_LOG=1 MOTORACER_REPLAY_LOG=1 \
        MOTORACER_WARP=12 MOTORACER_LAPS=1 MOTORACER_GPU_STATS=1 \
        "MOTORACER_AUTOKEYS=$SOLO_RACE" "MOTORACER_FAKE_HID=35000 +$b 45000 -$b" \
        "MOTORACER_3DS_SHOT_RACE=60 300 600 900" "MOTORACER_3DS_SHOT=$(seq -s' ' 60000 5000 200000)"
    hangcheck "$tag"
    # keyboard UP (s_race): race end at about step 330-380
    $CK finish R8 "$(L "$tag")" 450
    $CK speed R8 "$(L "$tag")" 80
    $CK log R8 "$(L "$tag")" --want "fake HID \+$b" "${COMMON_FORBID[@]}"
}

s_stereo() {
    RACE_SHOTS="$(seq -s' ' 36000 1500 80000) $(seq -s' ' 130000 4000 330000)" \
        s_race stereo MOTORACER_3D_FORCE=1 MOTORACER_3DS_GARBAGE=1
    s_stereo_checks
}

# exploration-grade scenarios (keys still being tuned): practice setup, bike page, Play Link, time-out
# Solo -> select mode (Back 0 / Practice 1, the left card / Single race 2 / Championship 3) -> Practice ->
# the track page (page 6: Back 0, Continue 1 (Enter), arrows 2 / 3 (Left / Right keys), 4 options?, laps - / +
# 5 / 6, TIME ATTACK 7) -> bike page (page 10: arrows 0 / 1, Start 2 (Enter), Back 3, A-T 4, M-T 5) -> race.
# D-pad sweeps on both pages; the checks want every option reached by the cursor.
s_practice() {   # Solo -> Practice; track page: D-pad to the laps - / + / TIME ATTACK row and back to Continue;
    # bike page: D-pad to Back / A-T / M-T, Enter on A-T (switches it; the cursor goes back to Start), Enter = Start
    local p6="DOWN 700 DOWN 700 DOWN 700 LEFT 700 LEFT 700 RIGHT 700 RIGHT 700 UP 700 UP 700 UP 700"
    local p10="DOWN 700 DOWN 700 DOWN 700 UP 700"
    local k="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT ENTER 5000 UP 800 UP 800 LEFT 800 ENTER 7000"
    k="$k $p6 1000 ENTER 7000 $p10 1000 ENTER 3000 ENTER"
    QA_UNTIL='first Blt present \(race\)' QA_AFTER=6 run practice 200 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 \
        "MOTORACER_AUTOKEYS=$k" "MOTORACER_3DS_SHOT=$(seq -s' ' 70000 1500 200000)"
    hangcheck practice
    local l; l=$(L practice)
    $CK log S1 "$l" --want 'menu: page 6' --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    $CK navreach S1 "$l" 6 5,6,7         # laps - / +, TIME ATTACK
    $CK navreach S2 "$l" 10 4,5          # A-T / M-T
    $CK log S2 "$l" --want 'page 10 activated 4' --want 'first Blt present \(race\)'
    $CK note S2 MANUAL "bike page: A-T / M-T highlight follows the switch (shots in $OUT/practice.shots)"
}
s_link() {   # main menu -> Play Link -> sessions (no protocol page on the 3DS) -> New game -> lobby -> chat -> back -> exit
    local k="5000 ESC 4000 ESC 4000 ENTER 3000 ENTER 4000 LEFT 800 RIGHT 800 ENTER 7000 ENTER 30000"
    k="$k ESC 4000 ESC 4000 ESC 4000 ESC"              # lobby -> sessions -> main menu -> ESC = Exit
    QA_UNTIL="guest exited" run link 200 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 MOTORACER_NET_LOG=1 \
        "MOTORACER_SWKBD_TEXT=QA here" "MOTORACER_FAKE_HID=24500 X 19500 Y 3000 Y 3000 Y 3000 Y 3000 Y 3000 Y" \
        "MOTORACER_AUTOKEYS=$k" "MOTORACER_3DS_SHOT=$(seq -s' ' 44000 1500 200000)"
    hangcheck link
    local l; l=$(L link)
    $CK log L1 "$l" --want 'menu: page 7' --forbid 'menu: page 2$'
    $CK log L2 "$l" --want 'session page: X -> refresh the list of games' --want 'net: session list refresh requested'
    $CK note L2 MANUAL "session page header shows X: REFRESH (shots in $OUT/link.shots, ~44-47 s)"
    $CK log L3 "$l" --want 'DirectPlay: Open \(create' --want 'net: (hosting|local wireless network up)' --want 'flags 11' --forbid 'flags 8\b' "${COMMON_FORBID[@]}"
    $CK log X2 "$l" --want 'guest exited with code 0' "${COMMON_FORBID[@]}"
    $CK log L3 "$l" --want 'lobby chat: "QA here"'
    $CK note L4 MANUAL "two desktop instances over UDP: 31-link-multiplayer.md (desktop build)"
    $CK note L6 MANUAL "two consoles"
}
# the bottom-screen styles, touch and the pad on every page (docs/notes/30-3ds-port.md, "Menus: every page by
# button"): MIRROR (the default) taps Options, Recomp (Info), Data disk, Solo, Link; Select cycles the styles
# on Options, the bike page and the lobby; B leaves the TOP 5 page; the lobby's Messages tap opens the keyboard; a PANEL tile tap;
# B leaves Options (its Accept). The audit lines must all end "with the fill none".
s_menu_styles() {
    local h="45000 A 3500 START"                     # name page: keep DSI -> main menu
    h="$h 7000 T:163,223"                            # tap Options
    h="$h 5000 SELECT 2500 SELECT 2500 SELECT"       # Options: panel, buttons, mirror
    h="$h 2000 DOWN 600 DOWN 600 B"                  # D-pad, B = Accept -> main menu
    h="$h 6000 T:163,223 5000 T:42,220"              # Options, tap Recomp (Info)
    h="$h 4000 DOWN 600 DOWN 600 DOWN 600 B"         # Recomp rows, B closes it
    h="$h 2000 T:168,220 5000 B"                     # tap Data disk (page 23), B
    h="$h 4000 B 5000 T:80,130"                      # B (Accept) -> main menu, tap Solo
    h="$h 5000 A 6000 DOWN 600 A"                    # Single race; DOWN = Top 5, A -> TOP 5 page
    h="$h 6000 B 5000 B 5000 A 6000 A"               # B leaves TOP 5, B to select mode, A, A = Continue -> bike page
    h="$h 6000 SELECT 3000 SELECT 3000 SELECT 2000 B"   # bike page: panel / buttons / mirror, B back
    h="$h 5000 B 4000 RIGHT 600 A 6000 B"            # select mode: RIGHT, A, B
    h="$h 4000 B 5000 T:235,130"                     # main menu, tap Link -> sessions
    h="$h 6000 A"                                    # New game -> lobby
    h="$h 6000 T:200,60"                             # tap Messages -> keyboard (dev text)
    h="$h 3000 SELECT 3000 T:40,40"                  # panel; tap the first tile
    h="$h 3000 SELECT 3000 SELECT 2000 DOWN 600 DOWN 600 RIGHT 1000 B"   # buttons, mirror, D-pad, B = Disconnect
    h="$h 5000 B 6000 DOWN 600 DOWN 600 RIGHT 600 A"   # sessions -> main menu -> Exit
    QA_UNTIL="guest exited" run menu_styles 290 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 MOTORACER_MENU_AUDIT=1 \
        MOTORACER_GPU_STATS=1 "MOTORACER_SWKBD_TEXT=hello" "MOTORACER_FAKE_HID=$h" \
        "MOTORACER_3DS_SHOT=$(seq -s' ' 40000 1000 280000)"
    hangcheck menu_styles
    local l; l=$(L menu_styles)
    $CK log T1 "$l" --want 'menu audit: page 11' --want 'menu audit: page 6' --want 'menu audit: page 10' \
        --want 'B / Escape clicks its Accept button' --want 'page 9: A / B click its only button' --want 'menu: page 10' --forbid 'with the fill [0-9]' "${COMMON_FORBID[@]}"
    $CK log T2 "$l" --want 'Select -> bottom screen style panel' --want 'Select -> bottom screen style buttons' \
        --want 'Select -> bottom screen style mirror'
    $CK log T3 "$l" --want 'input: touch 163,223' --want 'touch -> mouse button down' --want 'menu: page 11' \
        --want 'menu: page 23' --want 'menu: page 7'
    $CK log T5 "$l" --want 'text field: keyboard' --want 'lobby chat: "hello"'
    $CK nonblack T3 $(shots menu_styles bot | sed -n '30,60p')
    $CK log X1 "$l" --want 'guest exited with code 0' "${COMMON_FORBID[@]}"
    $CK note T4 MANUAL "panel tiles: bottom shots in $OUT/menu_styles.shots (QA visual review)"
    $CK note T6 MANUAL "focus box: top / bottom shots in $OUT/menu_styles.shots after D-pad presses (QA visual review)"
}
s_link_uds() {   # two emulators in a private room (scripts/3ds/link_test.sh of the transport work), if present
    if [ ! -f "$HERE/scripts/3ds/link_test.sh" ]; then
        $CK note L5 NT "no scripts/3ds/link_test.sh on this branch (two-emulator UDS test is manual)"; return
    fi
    [ "${QA_CHECK_ONLY:-}" = 1 ] || HOST_ENV="MOTORACER_REPLAY_LOG=1" JOIN_ENV="MOTORACER_REPLAY_LOG=1" SHOTS="170 190 210 225" \
        bash "$HERE/scripts/3ds/link_test.sh" "$X" "$OUT/link_uds" 240 > "$OUT/link_uds.txt" 2>&1
    sha256sum "$X" | cut -c1-12 > "$OUT/link_uds.build"
    $CK log L5 "$OUT/link_uds.host.log" --want 'DirectPlay: Open \(create' --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    $CK log L5 "$OUT/link_uds.join.log" --want 'DirectPlay: Open \(join\) -> ok' --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    # ZR held in the Play Link race, no warp and no steering (the bikes graze the walls): 87 / 99 units per
    # step on 2026-12-22 (81-150 km/h); a race without throttle creeps at 2-3 (QA R8 of that day: the
    # script let ZR go as it ended)
    $CK speed R8 "$OUT/link_uds.host.log" 40    # host
    $CK speed R8 "$OUT/link_uds.join.log" 40    # client
    $CK log R8 "$OUT/link_uds.host.log" --want 'fake HID \+ZR' --want 'buttons held to the end'
    $CK log R8 "$OUT/link_uds.join.log" --want 'fake HID \+ZR' --want 'buttons held to the end'
}

s_uds_mock() {   # desktop loopback of link_uds.cpp + session.cpp on a mock UDS layer (no emulator)
    [ "${QA_CHECK_ONLY:-}" = 1 ] || OUT="$OUT/uds_mock" timeout 300 "$HERE/scripts/3ds/uds_mock/run.sh" > "$OUT/uds_mock.txt" 2>&1
    local f=$OUT/uds_mock.txt bad=""
    for sc in clean kill radio hostradio hostkill; do
        grep -q "^== $sc" "$f" || bad="$bad $sc:missing"
    done
    grep -q 'did not stop' "$f" && bad="$bad did-not-stop"
    grep 'RESULT' "$f" | grep -vq '(0 out of order)' && bad="$bad out-of-order"
    [ "$(grep -c 'told it is the host' "$f")" -ge 3 ] || bad="$bad no-host-migration"
    $CK note L7 "$([ -z "$bad" ] && echo PASS || echo FAIL)" \
        "uds_mock: $(grep -c RESULT "$f") RESULT lines, 5 scenarios${bad:+, problems:$bad} ($f)"
}

s_timeout() {   # no throttle: the time runs out (blinking time), CONTINUE YES, out again, NO -> GAME OVER
    run timeout 330 MOTORACER_INPUT_LOG=1 MOTORACER_MENU_DUMP=1 \
        "MOTORACER_AUTOKEYS=$SOLO_RACE 60000 LEFT 500 ENTER 50000 RIGHT 500 ENTER 10000 ENTER 5000 ENTER 5000 ENTER" \
        "MOTORACER_3DS_SHOT_RACE=$(seq -s' ' 1200 20 2100)" "MOTORACER_3DS_SHOT=$(seq -s' ' 110000 3000 330000)"
    hangcheck timeout
    $CK log E5 "$(L timeout)" "${COMMON_FORBID[@]}"
    $CK note E5 MANUAL "CONTINUE prompt / GAME OVER pages: $OUT/timeout.shots (QA review)"
    # POS label and "/24" (bottom screen, top-right group) while the remaining time blinks 09 .. 00
    $CK log H5 "$(L timeout)" --want 'race setup 2'   # a second race (CONTINUE YES): its gauges in the shots
    $CK stable H4 280,76,320,95 $(shots timeout bot | grep -E '_100(1[2-9]|20)[0-9][0-9]_')
}
s_o3ds() {
    QA_AZAHAR='s/^is_new_3ds=true/is_new_3ds=false/; s/^is_new_3ds\\default=true/is_new_3ds\\default=false/' \
        QA_UNTIL_FILE=shot_1000600_bot.raw run o3ds 220 MOTORACER_INPUT_LOG=1 MOTORACER_GPU_STATS=1 \
        "MOTORACER_AUTOKEYS=$SOLO_RACE 3000 +UP" "MOTORACER_3DS_SHOT_RACE=1 300 600"
    hangcheck o3ds
    $CK log X7 "$(L o3ds)" --want 'memory \(start\): old 3DS' --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    $CK fps X7 "$(L o3ds)" 30   # old 3DS in Azahar: about 40-48 fps in race (information; the console is the reference)
}

track_keys() {   # track_keys <n>: from Speed Bay, n x next track (RIGHT, the arrows' shortcut while the
    # cursor is on Continue), then Continue
    local k="" i key=RIGHT n=$1
    [ "${n:0:1}" = L ] && { key=LEFT; n=${n:1}; }   # L<n>: n LEFT presses
    for ((i = 0; i < n; i++)); do k="$k $key 4000"; done
    echo "$k 1500 ENTER"
}
s_track() {   # s_track <n>: n RIGHT presses from Speed Bay, all ten tracks open (MOTORACER_UNLOCK=tracks): the list
    # order, 0 Speed Bay ile01, 1 Snow Ride ile05, 2 Rock Forest ile03, 3 Lost Ruins ile04, 4 West Way ile02, 5 Great
    # Wall ile06, 6 Red City ile08, 7 Dirt Arena ile09, 8 Fun Fair ile10, 9 Sea of Sand ile11 (2026-12-22: 4 -> ile02;
    # the run is labelled by the track it loaded); Speed Bay also: Y rear view, pause open / close
    local n=$1 tag=track_$1 pad=() shots="1 30 60 300 600 900" until=shot_1000900_bot.raw
    if [ "$n" = 0 ]; then   # (L<n> = n LEFT presses)
        pad=("MOTORACER_FAKE_HID=60000 +Y 2000 -Y 3000 START 5000 START 4000 SELECT 2000 SELECT 2000 SELECT 2000 SELECT" \
             "MOTORACER_3DS_SHOT=86000 88500 $(seq -s' ' 91000 500 100000) 112000")
        until=shot_112000_bot.raw
    fi
    # MOTORACER_UNLOCK=tracks: the game's ISLAND cheat flag (not saved), so that the picker offers all ten;
    # without it a fresh save offers six (the championship opens the others: docs/notes/30-all-tracks.md)
    QA_UNTIL_FILE=$until run "$tag" 220 MOTORACER_INPUT_LOG=1 MOTORACER_GPU_STATS=1 MOTORACER_UNLOCK=tracks \
        "MOTORACER_AUTOKEYS=$TO_TRACKS $(track_keys "$n") $START_BIKE 3000 +UP" \
        "MOTORACER_3DS_SHOT_RACE=$shots" "${pad[@]}"
    hangcheck "$tag"
    local l; l=$(L "$tag")
    $CK log R1 "$l" --want 'first Blt present \(race\)' "${COMMON_FORBID[@]}"
    # which track n RIGHT presses reach is not stable in scripted runs (see the QA report), so the run is
    # labelled by the track it loaded; s_report lists which tracks were covered
    local got; got=$(grep -oiE 'data.ile[0-9]+' "$l" | head -1 | grep -oE 'ile[0-9]+')
    $CK note S4 "$([ -n "$got" ] && echo PASS || echo FAIL)" "$tag ($n presses; L = LEFT) raced ${got:-nothing}"
    echo "$got" > "$OUT/$tag.track"
    $CK tiles R2 2 $(shots "$tag" topl | grep -E '_10000(30|60)_|_1000[369]00_')
    $CK mapfit H2 $(shots "$tag" bot | grep -E '_1000[369]00_')
    $CK fps X5 "$l" 45
    $CK audio A1 "$l" 0
    $CK note H3 MANUAL "$tag race start bottom shots shot_1000001/30/60_bot.png (QA visual review)"
    if [ "$n" = 0 ]; then
        $CK log R6 "$l" --want 'rear view on' --want 'rear view off'
        $CK differ R6 "$(S "$tag" 86000_topl)" "$(S "$tag" 88500_topl)"
        $CK log H5 "$l" --want 'speedometer: hidden \(F7'
        $CK note R7 MANUAL "pause open / close bottom shots $OUT/$tag.shots/shot_91000..100000_bot.png (QA visual review)"
    fi
}

s_report() {
    local seen; seen=$(cat "$OUT"/track_*.track 2>/dev/null | sort -u | tr '\n' ' ')
    local miss="" t; for t in ile01 ile02 ile03 ile04 ile05 ile06 ile08 ile09 ile10 ile11; do
        case " $seen " in *" $t "*) ;; *) miss="$miss $t";; esac; done
    $CK note R1 "$([ -z "$miss" ] && echo PASS || echo NT)" "tracks raced: $seen${miss:+; not reached by the scripts:$miss}"
    # QA's visual verdicts on shots (one "ID STATUS detail" per line), written after looking at the evidence
    if [ -f "$OUT/review.txt" ]; then
        while read -r id st rest; do [ -n "$id" ] && [ "${id:0:1}" != "#" ] && $CK note "$id" "$st" "QA review: $rest"; done < "$OUT/review.txt"
    fi
    $CK report "$QA_RESULTS" "$HERE/docs/qa/3ds-checklist.md" "$OUT/report.md"
    # contact sheet: a few key shots of every run (the n-th shot of a kind, when it exists)
    local pick=() r k n f
    pk() { f=$(shots "$1" "$2" | sed -n "${3}p"); [ -n "$f" ] && pick+=("$f"); }
    pk menus topl 40; pk menus topl 55; pk menus topl 70; pk menus topl 85; pk menus topl 100; pk menus topl 160
    pk practice topl 12; pk practice topl 30; pk link topl 10; pk timeout topl 3; pk timeout bot 40
    for r in race stereo; do pk $r topl 6; pk $r bot 6; pk $r topl 20; done
    pk stereo topr 6; pk demos topl 12; pk demos topl 25; pk demos topl 50
    for n in 0 1 2 3 4 5 6 7 8 9; do pk track_$n topl 5; pk track_$n bot 5; done
    pk o3ds topl 2
    $CK sheet "$OUT/sheet.png" ${QA_SHEET:-${pick[@]}}
}

for s in "$@"; do
    case $s in
    all) for t in build cia cia3d menus menu_styles name_kbd practice link link_uds uds_mock timeout race throttle_A throttle_ZR stereo demos tracks o3ds report; do QA_HERE=$HERE bash "$0" "$OUT" "$t"; done ;;
    tracks) for n in 0 1 2 3 4 5 6 7 8 9; do s_track "$n"; done ;;
    track_*) s_track "${s#track_}" ;;
    cia3d) s_cia 3d ;;
    throttle_A) s_throttle A ;;
    throttle_ZR) s_throttle ZR ;;
    report) s_report ;;
    *) "s_$s" ;;
    esac
done
