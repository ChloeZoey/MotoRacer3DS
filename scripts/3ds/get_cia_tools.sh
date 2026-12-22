#!/usr/bin/env bash
# Fetches the CIA packaging tools (not part of devkitPro) into build/cia-tools/ (or $1):
#   makerom    - 3DSGuy/Project_CTR makerom v0.18.4 (official release)
#   bannertool - diasurgical/bannertool 1.2.0 (maintained fork of Steveice10's, Linux build)
#   pycgfx     - skyfloogle/pycgfx at a pinned commit (MIT, Python: glTF -> CGFX for HOME Menu banners),
#                only with N3DS_BANNER=3d (the 3D banner, scripts/3ds/cgfx_banner.py); its main.py,
#                cgfx/ and LICENSE go to <target>/pycgfx
# Both are Linux x86-64 programs and run inside the devkitARM container (Debian 12, glibc 2.36), which
# is why they are pinned to releases built against an old enough glibc (makerom 0.19 and
# carstene1ns/3ds-bannertool 1.2.x need glibc 2.38). Every archive is checked against its SHA-256
# before it is unpacked; nothing is installed outside the target folder. Re-running is a no-op.
#   scripts/3ds/get_cia_tools.sh [target dir]
set -euo pipefail
BIN=${1:-$(cd "$(dirname "$0")/../.." && pwd)/build/cia-tools}

# name | url | sha256 | path of the binary inside the archive
TOOLS=(
  "makerom|https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v0.18.4/makerom-v0.18.4-ubuntu_x86_64.zip|dd596854718c195c6e3229286be485b122921715555af8ae5cf8e9a465d9f970|makerom"
  "bannertool|https://github.com/diasurgical/bannertool/releases/download/1.2.0/bannertool.zip|69768596f836acb3e3aeaa66e47c6ba560dde813c6dfcd33c8afc25fe29b7524|linux-x86_64/bannertool"
)
sha256() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

mkdir -p "$BIN"
for t in "${TOOLS[@]}"; do
    IFS='|' read -r name url sum inner <<<"$t"
    stamp="$BIN/.$name.sha256"
    if [[ -x "$BIN/$name" && -f "$stamp" && "$(cat "$stamp")" == "$sum" ]]; then continue; fi
    work=$(mktemp -d)    # each download in a fresh, empty folder
    trap 'rm -rf "$work"' EXIT
    archive="$work/${url##*/}"
    echo "$name: downloading ${url##*/}"
    curl -fsSL --proto '=https' -o "$archive" "$url"
    [[ "$(sha256 "$archive")" == "$sum" ]] || { echo "$name: checksum mismatch, not used" >&2; exit 1; }
    mkdir "$work/x"
    unzip -q "$archive" "$inner" -d "$work/x"
    install -m 0755 "$work/x/$inner" "$BIN/$name"
    echo "$sum" > "$stamp"
    rm -rf "$work"
    trap - EXIT
done

if [[ "${N3DS_BANNER:-}" == 3d ]]; then
    rev=6c2e0cd53a5f4c3265b9aa9a1f30806f8291116e
    sum=dacc4a3450a426013df798d1ab2bc80025f2cf285d0b59f77e5e84e346179bbf
    stamp="$BIN/.pycgfx.sha256"
    if ! [[ -f "$BIN/pycgfx/main.py" && -f "$stamp" && "$(cat "$stamp")" == "$sum" ]]; then
        work=$(mktemp -d)
        trap 'rm -rf "$work"' EXIT
        echo "pycgfx: downloading $rev"
        curl -fsSL --proto '=https' -o "$work/pycgfx.tar.gz" "https://github.com/skyfloogle/pycgfx/archive/$rev.tar.gz"
        [[ "$(sha256 "$work/pycgfx.tar.gz")" == "$sum" ]] || { echo "pycgfx: checksum mismatch, not used" >&2; exit 1; }
        mkdir "$work/x"
        tar -xzf "$work/pycgfx.tar.gz" -C "$work/x" --strip-components=1 "pycgfx-$rev/main.py" "pycgfx-$rev/cgfx" "pycgfx-$rev/LICENSE"
        rm -rf "$BIN/pycgfx"
        mv "$work/x" "$BIN/pycgfx"
        echo "$sum" > "$stamp"
        rm -rf "$work"
        trap - EXIT
    fi
fi
echo "$BIN"
