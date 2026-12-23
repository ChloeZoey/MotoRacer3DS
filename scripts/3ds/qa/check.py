#!/usr/bin/env python3
"""Checks for the 3DS QA scenarios (docs/qa/3ds-checklist.md). Every check prints one line and, with
QA_RESULTS=<file>, appends a JSON record {id, status, detail, evidence} for the report.

  check.py log <id> <log> [--want RE]... [--forbid RE]... [--order]     log assertions
  check.py magenta <id> <max fraction> <png>...                         undefined pixels (GARBAGE=1)
  check.py eyes <id> <stereo:1|0> <topl.png> <topr.png>                 eyes differ / equal, disparity
  check.py disparity <id> <topl.png> <topr.png> <x0,y0,x1,y1> <min> <max> horizontal shift of a box
  check.py tiles <id> <max tiles> <png>...                              flat pure black / white 8x8 squares
  check.py nonblack <id> <png>...                                       picture is not (almost) all black
  check.py same <id> <a.png> <b.png> [x0,y0,x1,y1]                      identical pixels (in a box)
  check.py differ <id> <a.png> <b.png> [x0,y0,x1,y1]                    different pixels (in a box)
  check.py mapfit <id> <bot.png>...                                     track map clear of the HUD boxes
  check.py fps <id> <log> <min median fps>                              race-window fps per track (Azahar)
  check.py navskip <id> <log> <page> [items that must be hidden]       D-pad skips hidden menu rows
  check.py speed <id> <log> <min>                                       median bike speed per step (RP lines)
  check.py finish <id> <log> <max steps>                               race end reached within N steps
  check.py audio <id> <log> <max dry>                                   audio channels ran dry / DSP drops
  check.py dispseries <id> <x0,y0,x1,y1> <lo> <hi> <topl.png>...       eye disparity of a box over shots
  check.py stable <id> <x0,y0,x1,y1> <png>...                           a box identical in every shot
  check.py navreach <id> <log> <page> <items>                           D-pad reaches these menu items
  check.py replay <id> <log>                                            race vs replay RP lines
  check.py cia <id> <cia>                                               CIA / banner structure
  check.py note <id> <status> <detail>                                  record a manual / skipped line
  check.py sheet <out.png> <png>...                                     contact sheet (labels = file names)
  check.py report <results.jsonl> <checklist.md> <out.md>               pass / fail table per checklist line
"""
import json
import math
import os
import re
import struct
import sys

from PIL import Image, ImageChops, ImageDraw


def record(cid, ok, detail, evidence=()):
    status = ok if isinstance(ok, str) else ('PASS' if ok else 'FAIL')
    print(f'{status:5} {cid:5} {detail}')
    out = os.environ.get('QA_RESULTS')
    if out:
        with open(out, 'a') as f:
            f.write(json.dumps({'id': cid, 'status': status, 'detail': detail,
                                'evidence': [str(e) for e in evidence]}) + '\n')
    return ok


def box(s):
    return tuple(int(v) for v in s.split(','))


def rgb(p):
    return Image.open(p).convert('RGB')


def c_log(cid, path, args):
    try:
        text = open(path, errors='replace').read()
    except OSError:
        return record(cid, False, f'no log {path}', [path])
    want, forbid, i = [], [], 0
    while i < len(args):
        (want if args[i] == '--want' else forbid).append(args[i + 1])
        i += 2
    missing = [w for w in want if not re.search(w, text, re.M)]
    found = []
    for f in forbid:
        m = re.search(f, text, re.M)
        if m:
            line = text[text.rfind('\n', 0, m.start()) + 1:text.find('\n', m.start())]
            found.append(f'{f!r}: {line[:120]}')
    ok = not missing and not found
    detail = 'ok' if ok else '; '.join([f'missing {m!r}' for m in missing] + [f'found {f}' for f in found])
    return record(cid, ok, detail, [path])


def magenta_frac(p):
    im = rgb(p)
    px = im.getdata()
    n = sum(1 for r, g, b in px if r > 240 and g < 16 and b > 240)
    return n / (im.width * im.height), n


def c_magenta(cid, maxf, files):
    worst, wf, total = 0.0, None, 0
    for p in files:
        f, n = magenta_frac(p)
        total += n
        if f > worst:
            worst, wf = f, p
    ok = worst <= float(maxf) and files
    return record(cid, bool(ok), f'{len(files)} shots, magenta pixels {total}, worst {worst:.5f}'
                  + (f' in {os.path.basename(wf)}' if wf else ''), [wf] if wf else files[:1])


def shift_score(a, b, bx, d):
    # mean abs difference of box in a vs box shifted by d in b (grey)
    x0, y0, x1, y1 = bx
    ca = a.crop((x0, y0, x1, y1))
    cb = b.crop((x0 + d, y0, x1 + d, y1))
    diff = ImageChops.difference(ca, cb).getdata()
    return sum(diff) / max(1, len(diff))


def disparity(a, b, bx, rng=14):
    a, b = a.convert('L'), b.convert('L')
    best = min(range(-rng, rng + 1), key=lambda d: shift_score(a, b, bx, d))
    return best, shift_score(a, b, bx, best)


def c_eyes(cid, stereo, l, r):
    a, b = rgb(l), rgb(r)
    d = ImageChops.difference(a, b).getbbox()
    same = d is None
    if stereo == '1':
        disp, _ = disparity(a, b, (40, 20, 360, 220))
        return record(cid, not same, f'eyes differ: {not same}, overall disparity {disp} px', [l, r])
    blank = b.convert('L').getextrema()[1] < 8
    return record(cid, same or blank, f'mono: eyes identical {same}, right eye unused (black) {blank}', [l, r])


def c_disparity(cid, l, r, bx, lo, hi):
    disp, err = disparity(rgb(l), rgb(r), box(bx))
    ok = int(lo) <= abs(disp) <= int(hi)
    return record(cid, ok, f'disparity {disp} px in {bx} (want |d| in {lo}..{hi}, residual {err:.1f})', [l, r])


def flat_tiles(p, area=None):
    """flat pure black / white 8x8 tiles that form small patches (at most 9 tiles, like the bike-shadow
    squares); big flat areas (a night sky, a letterbox band) are not counted"""
    im = rgb(p)
    area = area or (0, 0, im.width, im.height)
    x0, y0, x1, y1 = 0, 0, im.width, im.height   # patches are found on the whole frame, counted in the area
    px = im.load()
    flat = {}
    for ty in range(y0, y1 - 7, 8):
        for tx in range(x0, x1 - 7, 8):
            c = px[tx, ty]
            if c not in ((0, 0, 0), (255, 255, 255)):
                continue
            if all(px[tx + i, ty + j] == c for j in range(8) for i in range(8)):
                flat[(tx, ty)] = c
    n, seen = 0, set()
    for t in flat:
        if t in seen:
            continue
        comp, todo = [], [t]
        seen.add(t)
        while todo:
            q = todo.pop(); comp.append(q)
            for d in ((8, 0), (-8, 0), (0, 8), (0, -8)):
                r = (q[0] + d[0], q[1] + d[1])
                if r in flat and r not in seen and flat[r] == flat[t]:
                    seen.add(r); todo.append(r)
        if len(comp) <= 9 and min(q[1] for q in comp) >= area[1]:
            n += len(comp)
    return n


def c_tiles(cid, maxn, files):
    res = [(flat_tiles(p, (0, 96, 400, 240)), p) for p in files]   # patches on the ground (lower part)
    worst = max(res) if res else (0, None)
    ok = files and worst[0] <= int(maxn)
    return record(cid, bool(ok), f'{len(files)} shots, most flat black/white 8x8 tiles {worst[0]}'
                  + (f' in {os.path.basename(worst[1])}' if worst[1] else ''), [worst[1]] if worst[1] else [])


def c_nonblack(cid, files):
    bad = []
    for p in files:
        ex = rgb(p).convert('L').getextrema()
        if ex[1] < 24:
            bad.append(os.path.basename(p))
    return record(cid, bool(files) and not bad, f'{len(files)} shots, black: {bad or "none"}', files[:1])


def c_same(cid, a, b, bx, want_same):
    ia, ib = rgb(a), rgb(b)
    if bx:
        ia, ib = ia.crop(box(bx)), ib.crop(box(bx))
    d = ImageChops.difference(ia, ib)
    bb = d.getbbox()
    n = sum(1 for v in d.convert('L').getdata() if v > 8)
    ok = (bb is None) if want_same else (n > 0)
    return record(cid, ok, f'{"identical" if bb is None else f"{n} pixels differ, bbox {bb}"}'
                  + (f' in {bx}' if bx else ''), [a, b])


def c_replay(cid, path):
    race, rep, fin = {}, {}, None
    nrace = 0
    for line in open(path, errors='replace'):
        if 'speedometer: hidden by the game' in line and fin is None:
            fin = nrace
        m = re.match(r'RP (\d) n (\d+) (.*)', line)
        if not m:
            continue
        mode, n, rest = m.group(1), int(m.group(2)), m.group(3)
        if mode == '0':
            race.setdefault(n, rest)
            nrace = max(nrace, n)
        elif mode == '1':
            rep.setdefault(n, rest)
    if not race or not rep:
        return record(cid, False, f'race steps {len(race)}, replay steps {len(rep)} (no comparison)', [path])
    common = sorted(set(race) & set(rep))
    first = next((n for n in common if race[n] != rep[n]), None)
    upto = fin if fin else nrace
    ok = first is None or (fin is not None and first >= fin - 2)
    return record(cid, ok, f'race {len(race)} steps (finish at ~{fin}), replay {len(rep)}, compared {len(common)}, '
                  f'first difference at step {first}', [path])


def lz11(src):
    # Nintendo LZ11 (the banner's CGFX in CBMD): 0x11, u24 size, then flag bytes and tokens
    if src[0] != 0x11:
        return src
    size = src[1] | src[2] << 8 | src[3] << 16
    out, i = bytearray(), 4
    while len(out) < size and i < len(src):
        flags = src[i]; i += 1
        for bit in range(8):
            if len(out) >= size:
                break
            if not flags & (0x80 >> bit):
                out.append(src[i]); i += 1
                continue
            b = src[i] >> 4
            if b == 0:
                n = ((src[i] & 15) << 4 | src[i + 1] >> 4) + 0x11; d = ((src[i + 1] & 15) << 8 | src[i + 2]) + 1; i += 3
            elif b == 1:
                n = ((src[i] & 15) << 12 | src[i + 1] << 4 | src[i + 2] >> 4) + 0x111
                d = ((src[i + 2] & 15) << 8 | src[i + 3]) + 1; i += 4
            else:
                n = b + 1; d = ((src[i] & 15) << 8 | src[i + 1]) + 1; i += 2
            for _ in range(n):
                out.append(out[-d])
    return bytes(out)


def c_cia(cid, path):
    try:
        d = open(path, 'rb').read()
    except OSError:
        return record(cid, False, f'no CIA {path}', [path])
    notes, ok = [], True
    hdr, ctype, ver, cert, tik, tmd, meta, content = struct.unpack_from('<IHHIIIIQ', d, 0)
    align = lambda x: (x + 63) & ~63
    off = align(hdr) + align(cert) + align(tik)
    tmd_off = off
    content_off = align(off + align(tmd))
    # title id at TMD: signature type 0x10004 (RSA-2048 SHA-256): 4 + 0x100 + 0x3c, then header
    sig = struct.unpack_from('>I', d, tmd_off)[0]
    sig_len = {0x10003: 0x200 + 0x3c, 0x10004: 0x100 + 0x3c, 0x10005: 0x3c + 0x40}.get(sig, 0x13c)
    th = tmd_off + 4 + sig_len
    tid = struct.unpack_from('>Q', d, th + 0x4c)[0]
    notes.append(f'title ID {tid:016X}')
    ok &= tid == 0x000400000F7D4C00
    ncch = content_off
    magic = d[ncch + 0x100:ncch + 0x104]
    notes.append(f'NCCH magic {magic!r}')
    ok &= magic == b'NCCH'
    mu = 0x200
    exefs_off = struct.unpack_from('<I', d, ncch + 0x1a0)[0] * mu
    e = ncch + exefs_off
    files = {}
    for i in range(10):
        name, foff, fsize = struct.unpack_from('<8sII', d, e + i * 16)
        name = name.rstrip(b'\0').decode(errors='replace')
        if name:
            files[name] = (e + 0x200 + foff, fsize)
    notes.append('ExeFS ' + ','.join(files))
    for need in ('.code', 'icon', 'banner'):
        ok &= need in files
    if 'icon' in files:
        o, _ = files['icon']
        ok &= d[o:o + 4] == b'SMDH'
        notes.append(f'icon {d[o:o + 4]!r}')
    if 'banner' in files:
        o, n = files['banner']
        b = d[o:o + n]
        notes.append(f'banner {b[:4]!r} {n} bytes')
        ok &= b[:4] == b'CBMD'
        cgfx_off = struct.unpack_from('<I', b, 0x08)[0]
        cwav_off = struct.unpack_from('<I', b, 0x84)[0]
        cwav = cwav_off if b[cwav_off:cwav_off + 4] == b'CWAV' else b.find(b'CWAV')
        g = lz11(b[cgfx_off:cwav_off if cwav_off > cgfx_off else None])
        notes.append(f'CGFX {g[:4]!r} {len(g)} bytes (unpacked), CWAV at {cwav}')
        ok &= g[:4] == b'CGFX' and cwav >= 0
        counts = {t: g.count(t.encode()) for t in ('CMDL', 'SOBJ', 'TXOB', 'CANM')}
        notes.append('model ' + ' '.join(f'{k} {v}' for k, v in counts.items()))
        ok &= counts['CMDL'] >= 1
        if cwav >= 0:
            # CWAV info block: encoding u8 at info+8 (0 PCM8, 1 PCM16, 2 DSP ADPCM), rate u32 at +0xc
            info = b.find(b'INFO', cwav)
            if info >= 0:
                enc, loop, rate = b[info + 8], b[info + 9], struct.unpack_from('<I', b, info + 0xc)[0]
                notes.append(f'sound encoding {enc} rate {rate}')
    return record(cid, bool(ok), '; '.join(notes), [path])


def c_sheet(out, files, cols=4):
    files = [f for f in files if os.path.exists(f)]
    if not files:
        print('sheet: no pictures')
        return
    ims = [rgb(f) for f in files]
    cw, ch = 400, 240
    W, H = cols * (cw + 8) + 8, ((len(ims) + cols - 1) // cols) * (ch + 26) + 8
    sheet = Image.new('RGB', (W, H), (40, 40, 48))
    dr = ImageDraw.Draw(sheet)
    for i, (im, f) in enumerate(zip(ims, files)):
        im.thumbnail((cw, ch))
        x, y = 8 + (i % cols) * (cw + 8), 8 + (i // cols) * (ch + 26)
        sheet.paste(im, (x + (cw - im.width) // 2, y))
        dr.text((x, y + ch + 4), os.path.basename(os.path.dirname(f)).replace('.shots', '') + '/' + os.path.basename(f), fill=(230, 230, 230))
    sheet.save(out)
    print(f'sheet: {out} ({len(files)} pictures)')


def components(im):
    """non-background pixels of a bottom-screen shot (the HUD gradient is dark blue-grey) in 4-connected
    components: list of (pixels, bbox, map-core count)"""
    w, h = im.size
    px = im.load()
    def fg(c):
        r, g, b = c
        return not (r < 45 and g < 60 and b < 85 and b >= g >= r)   # gradient / black
    def core(c):
        return abs(c[0] - 112) + abs(c[1] - 136) + abs(c[2] - 172) < 30
    seen = bytearray(w * h)
    comps = []
    for y in range(h):
        for x in range(w):
            if seen[y * w + x] or not fg(px[x, y]):
                continue
            stack, pts, nc = [(x, y)], [], 0
            seen[y * w + x] = 1
            while stack:
                cx, cy = stack.pop()
                pts.append((cx, cy))
                nc += core(px[cx, cy])
                for nx, ny in ((cx + 1, cy), (cx - 1, cy), (cx, cy + 1), (cx, cy - 1)):
                    if 0 <= nx < w and 0 <= ny < h and not seen[ny * w + nx] and fg(px[nx, ny]):
                        seen[ny * w + nx] = 1
                        stack.append((nx, ny))
            xs, ys = [p[0] for p in pts], [p[1] for p in pts]
            comps.append((pts, (min(xs), min(ys), max(xs), max(ys)), nc))
    return comps


def c_mapfit(cid, files):
    """the track map (its ribbon's core colour) never comes within 2 px of a HUD element's box"""
    bad, checked = [], 0
    for p in files:
        comps = components(rgb(p))
        if not comps:
            continue
        m = max(comps, key=lambda c: c[2])
        if m[2] < 50:
            continue   # no map in this shot
        checked += 1
        mset = set(m[0])
        for pts, (x0, y0, x1, y1), nc in comps:
            if pts is m[0] or len(pts) < 12 or (x1 - x0 <= 8 and y1 - y0 <= 8):
                continue   # specks and the player's dot (dark ring: a component of its own)
            hit = [q for q in mset if x0 - 2 <= q[0] <= x1 + 2 and y0 - 2 <= q[1] <= y1 + 2]
            if hit:
                bad.append(f'{os.path.basename(p)}: HUD box {x0},{y0}..{x1},{y1} touches the map ({len(hit)} px)')
                break
        mx0, my0, mx1, my1 = m[1]
        if (mx1 - mx0) * (my1 - my0) > 0.6 * 320 * 240:
            bad.append(f'{os.path.basename(p)}: map component spans {m[1]} (merged with HUD?)')
    return record(cid, checked > 0 and not bad, f'{checked} bottom shots with a map; ' + ('; '.join(bad[:3]) or 'no HUD box touches the map'),
                  [b.split(':')[0] for b in bad[:1]] or files[:1])


def c_fps(cid, path, min_fps):
    """per track (data\\ileNN loads) the 5 s GPU windows of race frames: median fps, late presents"""
    cur, per = None, {}
    for line in open(path, errors='replace'):
        m = re.search(r'data.(ile\d\d)', line)
        if m and 'CreateFileA' in line:
            cur = m.group(1)
        m = re.match(r'3ds gpu: ([\d.]+) fps, late (\d+) \| draws (\d+)', line)
        if m and cur and int(m.group(3)) > 20000:   # race windows (menus draw a few hundred)
            per.setdefault(cur, []).append((float(m.group(1)), int(m.group(2))))
    parts, ok = [], bool(per)
    for t, v in per.items():
        f = sorted(x[0] for x in v)
        med = f[len(f) // 2]
        ok &= med >= float(min_fps)
        parts.append(f'{t}: median {med:.1f} fps (min {f[0]:.1f}) over {len(f)} windows, late {sum(x[1] for x in v)}')
    return record(cid, ok, '; '.join(parts) or 'no race windows', [path])


def c_navreach(cid, path, page, need):
    """the D-pad cursor reached every item in <need> (comma list) on <page> (any dump size)"""
    cur = set()
    for l in open(path, errors='replace'):
        m = re.match(r'menu dump: page (\d+) cursor (-?\d+)', l)
        if m and m.group(1) == page:
            cur.add(int(m.group(2)))
    want = {int(v) for v in need.split(',') if v}
    miss = sorted(want - cur)
    return record(cid, bool(cur) and not miss, f'page {page}: cursor visited {sorted(c for c in cur if c >= 0)}'
                  + (f', never reached {miss}' if miss else ''), [path])


def c_navskip(cid, path, page, must_hide):
    """menu dump (MOTORACER_MENU_DUMP=1): on page <page> the D-pad cursor never lands on an item placed
    off screen (hidden rows), and every item in <must_hide> (comma list, may be empty) is hidden"""
    # the page's full item list is its largest dump (the Recomp sub-page reuses page 11 with a few items):
    # only cursor moves made while that list is current count
    lines = open(path, errors='replace').read().splitlines()
    dumps = []
    for i, l in enumerate(lines):
        m = re.match(r'menu dump: page (\d+), (\d+) items', l)
        if m and m.group(1) == page:
            dumps.append((i, int(m.group(2))))
    full = max((n for _, n in dumps), default=0)
    items, cursors, current = {}, [], False
    for i, l in enumerate(lines):
        m = re.match(r'menu dump: page (\d+), (\d+) items', l)
        if m:
            current = m.group(1) == page and int(m.group(2)) == full
            if current:
                for j in range(full):
                    it = re.match(r'\s*(\d+) type .* (-?\d+),(-?\d+) - ', lines[i + 1 + j]) if i + 1 + j < len(lines) else None
                    if it:
                        items[int(it.group(1))] = (int(it.group(2)), int(it.group(3)))
            continue
        m = re.match(r'menu dump: page (\d+) cursor (-?\d+)', l)
        if m and m.group(1) == page and current and int(m.group(2)) >= 0:
            cursors.append(int(m.group(2)))
    hidden = {k for k, (x, y) in items.items() if x >= 1000}
    want = {int(v) for v in must_hide.split(',') if v}
    bad_cur = [c for c in cursors if c in hidden]
    shown = sorted(want - hidden)
    ok = bool(items) and bool(cursors) and not bad_cur and not shown
    return record(cid, ok, f'page {page}: {len(items)} items, hidden {sorted(hidden)}, cursor path {cursors[:40]}'
                  + (f', cursor on hidden {bad_cur}' if bad_cur else '') + (f', should be hidden but shown: {shown}' if shown else ''), [path])


def c_dispseries(cid, bx, lo, hi, files):
    """disparity (left eye vs right eye) of one box over a series of shots (topl names; topr next to them);
    shots where the box is flat (no texture) are skipped"""
    vals, out = [], []
    for p in files:
        r = p.replace('_topl.', '_topr.')
        if not os.path.exists(r):
            continue
        a = rgb(p).convert('L').crop(box(bx))
        if a.getextrema()[1] - a.getextrema()[0] < 40:
            continue
        d, err = disparity(rgb(p), rgb(r), box(bx))
        vals.append(abs(d))
        out.append(f'{os.path.basename(p).split("_")[1]}:{abs(d)}')
        if not int(lo) <= abs(d) <= int(hi):
            out[-1] += '!'
    # a page transition (shards drawn at screen depth over the box) gives an odd frame: allow one in ten
    bad = sum(1 for v in vals if not int(lo) <= v <= int(hi))
    ok = bool(vals) and bad <= len(vals) // 10
    return record(cid, ok, f'box {bx}, want {lo}..{hi} px ({bad} of {len(vals)} out): ' + ' '.join(out), files[:1])


def c_stable(cid, bx, files):
    """a box has the same pixels in every shot (e.g. POS while the time blinks)"""
    if not files:
        return record(cid, False, 'no shots')
    ref = rgb(files[0]).crop(box(bx))
    moved = [os.path.basename(f) for f in files[1:] if ImageChops.difference(ref, rgb(f).crop(box(bx))).getbbox()]
    return record(cid, not moved, f'{len(files)} shots, box {bx} ' + (f'changed in {moved[:4]}' if moved else 'identical in all'),
                  [files[0]] + [f for f in files if os.path.basename(f) in moved[:1]])


def c_report(results, checklist, out):
    recs = {}
    for line in open(results):
        r = json.loads(line)
        recs.setdefault(r['id'], []).append(r)
    rank = {'FAIL': 0, 'NT': 1, 'MANUAL': 2, 'PASS*': 3, 'PASS': 4}
    rows, counts = [], {}
    for line in open(checklist):
        m = re.match(r'\| ([A-Z]\d+) \| ([^|]+) \|', line)
        if not m:
            continue
        cid, what = m.group(1), m.group(2).strip()
        rs = recs.get(cid, [])
        # MANUAL records only say a console look is still wanted: the automated / reviewed ones decide
        auto = [r['status'] for r in rs if r['status'] != 'MANUAL']
        st = min(auto, key=lambda s: rank.get(s, 1)) if auto else ('MANUAL' if rs else 'NT')
        if auto and len(auto) < len(rs) and st == 'PASS':
            st = 'PASS*'   # passes in Azahar; a console look is still listed
        counts[st] = counts.get(st, 0) + 1
        det = ' / '.join(r['detail'] for r in rs)[:400] or 'not run'
        ev = ', '.join(sorted({e for r in rs for e in r['evidence']}))[:300]
        rows.append(f'| {cid} | {st} | {what} | {det} | {ev} |')
    with open(out, 'w') as f:
        f.write('# 3DS QA results\n\n' + ', '.join(f'{k} {v}' for k, v in sorted(counts.items())) + '\n\n'
                'PASS* = passes in Azahar (scripted or QA review of the shots); a console check is still listed. '
                'MANUAL = console only. NT = not tested.\n\n')
        f.write('| ID | Result | Check | Detail | Evidence |\n|---|---|---|---|---|\n' + '\n'.join(rows) + '\n')
    print(f'report: {out} {counts}')



def c_audio(cid, path, max_dry):
    """audio stream health from the log: channel ran-dry counts, DSP dropped frames, wake-up worst"""
    dry, dropped, worst_wake, n = 0, 0, 0.0, 0
    for line in open(path, errors='replace'):
        m = re.search(r'audio: channel \d+: \d+ blocks, ran dry (\d+) times(?:.*?\(worst ([\d.]+)\))?', line)
        if m:
            n += 1; dry += int(m.group(1)); worst_wake = max(worst_wake, float(m.group(2) or 0))
        m = re.search(r'audio: DSP dropped (\d+) frames', line)
        if m:
            dropped += int(m.group(1))
    ok = n > 0 and dry <= int(max_dry)
    return record(cid, ok, f'{os.path.basename(path)}: {n} channel reports, ran dry {dry} times (max {max_dry}), '
                           f'DSP dropped {dropped} frames, worst wake-up {worst_wake:.1f} ms', [path])


def c_finish(cid, path, max_steps):
    """the race (MOTORACER_LAPS=1, warp) ends within max_steps fixed steps: throttle works"""
    nrace, fin = 0, None
    for line in open(path, errors='replace'):
        if 'speedometer: hidden by the game' in line and fin is None:
            fin = nrace
        m = re.match(r'RP 0 n (\d+) ', line)
        if m:
            nrace = max(nrace, int(m.group(1)))
    ok = fin is not None and fin <= int(max_steps)
    return record(cid, ok, f'{os.path.basename(path)}: race end at step {fin} (want <= {max_steps}; '
                           f'{nrace} race steps logged)', [path])


def c_speed(cid, path, min_med):
    """bike speed from the RP lines (MOTORACER_REPLAY_LOG): median distance per fixed step once moving"""
    import statistics
    P = {}
    for line in open(path, errors='replace'):
        m = re.match(r'RP 0 n (\d+) ms \d+ pos (\S+) (\S+) (\S+)', line)
        if m:
            P.setdefault(int(m.group(1)), tuple(map(float, m.groups()[1:])))
    ks = sorted(P)
    d = [math.dist(P[a], P[b]) for a, b in zip(ks, ks[1:]) if b == a + 1]
    d = [x for x in d if x < 5000]          # warps / respawns
    moving = d[next((i for i, x in enumerate(d) if x > 1), len(d)):]
    med = statistics.median(moving) if moving else 0
    return record(cid, med >= float(min_med), f'{os.path.basename(path)}: {len(ks)} steps, median {med:.0f} units / step '
                  f'once moving over {len(moving)} steps (want >= {min_med}; keyboard / pad single race ~134)', [path])

def main(a):
    cmd = a[0]
    if cmd == 'log': c_log(a[1], a[2], a[3:])
    elif cmd == 'magenta': c_magenta(a[1], a[2], a[3:])
    elif cmd == 'eyes': c_eyes(a[1], a[2], a[3], a[4])
    elif cmd == 'disparity': c_disparity(*a[1:7])
    elif cmd == 'tiles': c_tiles(a[1], a[2], a[3:])
    elif cmd == 'nonblack': c_nonblack(a[1], a[2:])
    elif cmd == 'same': c_same(a[1], a[2], a[3], a[4] if len(a) > 4 else None, True)
    elif cmd == 'differ': c_same(a[1], a[2], a[3], a[4] if len(a) > 4 else None, False)
    elif cmd == 'fps': c_fps(a[1], a[2], a[3])
    elif cmd == 'navskip': c_navskip(a[1], a[2], a[3], a[4] if len(a) > 4 else '')
    elif cmd == 'speed': c_speed(a[1], a[2], a[3])
    elif cmd == 'finish': c_finish(a[1], a[2], a[3])
    elif cmd == 'audio': c_audio(a[1], a[2], a[3])
    elif cmd == 'dispseries': c_dispseries(a[1], a[2], a[3], a[4], a[5:])
    elif cmd == 'stable': c_stable(a[1], a[2], a[3:])
    elif cmd == 'navreach': c_navreach(a[1], a[2], a[3], a[4])
    elif cmd == 'mapfit': c_mapfit(a[1], a[2:])
    elif cmd == 'replay': c_replay(a[1], a[2])
    elif cmd == 'cia': c_cia(a[1], a[2])
    elif cmd == 'note': record(a[1], a[2], ' '.join(a[3:]))
    elif cmd == 'sheet': c_sheet(a[1], a[2:])
    elif cmd == 'report': c_report(a[1], a[2], a[3])
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == '__main__':
    main(sys.argv[1:])
