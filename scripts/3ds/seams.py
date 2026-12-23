#!/usr/bin/env python3
"""Seams between polygons on the PICA200 (docs/notes/30-3ds-port.md, "Seams"): an offline model of the
3DS vertex shader (d3d.v.pica) and the PICA's fixed-point rasteriser, run over a race frame's vertices as
the game sent them (MOTORACER_3DS_VERT_DUMP=<race frame> writes sdmc:/3ds/MotoRacer/verts_<n>.bin; the
replay's seam overlap, grow_frame, comes after the dump: --grow models it).

  seams.py <verts_N.bin> [--out <prefix>] [--modes exact,round,floor] [--drop tie|eps:<px>] [--grow <px>]

Modes (how a vertex becomes a 1/16-pixel rasteriser position):
  exact  float64 shader maths, rounded to the nearest 1/16 pixel (an ideal GPU: what the mesh itself does)
  round  the shader in float24 (17 significant bits per operation, as the PICA's ALU), x * w / w through a
         float24 reciprocal, rounded to the nearest 1/16 (the hardware if its fixed-point conversion rounds)
  floor  the same, truncated to the 1/16 below (the hardware if it truncates)
Each mode rasterises the 3D (non-HUD) draws with a depth buffer (the draws' own z test / write) and
integer edge functions with a top-left rule (watertight for identical vertices, as Citra's model of the
PICA), and counts "cracks": pixels whose front surface is much farther (sz) than both neighbours on one
axis while those neighbours are close to each other (a far surface seen through a one-pixel line).
Vertex statistics: groups of vertices of different polygons at the same snapped position whose rhw / sz
differ (bit-identical inputs give bit-identical GPU positions; others may not), and pairs within 1/100
pixel that the shader's 1/16 snap puts on different subpixels.
--drop tie: pixel centres exactly on an edge are drawn by neither triangle; --drop eps:<px>: pixels within
<px> of an edge are drawn by neither (models of a rasteriser that is not watertight). --grow <px>: every
opaque or SRCALPHA-blended 3D triangle's edges moved out by <px> game pixels first (the fix,
d3d_c3d.cpp grow_frame; the default there is 0.125).
--out writes <prefix>_<mode>.png (landscape, as the top screen): front draw's depth in grey, cracks red.
"""
import math
import struct
import sys

W, H = 400, 240          # top screen (landscape); the GPU's buffer is portrait 240 x 400


def f24r(x):   # float24: 1 + 16 mantissa bits, round to nearest
    if x == 0.0 or not math.isfinite(x):
        return x
    m, e = math.frexp(x)
    return math.ldexp(round(m * 131072.0) / 131072.0, e)


def f32(x):
    return struct.unpack('<f', struct.pack('<f', x))[0]


def load(path):
    with open(path, 'rb') as f:
        data = f.read()
    magic, ver, gw, gh = struct.unpack_from('<4I', data, 0)
    assert magic == 0x4456524D and ver == 1, 'not a verts dump'
    scale, ox, oy = struct.unpack_from('<3f', data, 16)
    nd, = struct.unpack_from('<I', data, 28)
    o = 32
    draws = []
    for _ in range(nd):
        n, = struct.unpack_from('<I', data, o); o += 4
        hud, screen = data[o], data[o + 1]; o += 2
        st = data[o:o + 14]; o += 14
        tw, th = struct.unpack_from('<2I', data, o); o += 8
        su, sv, nu, nv = struct.unpack_from('<4f', data, o); o += 16
        tex, = struct.unpack_from('<Q', data, o); o += 8
        vs = []
        for k in range(n):
            sx, sy, sz, rhw, col, spec, tu, tv = struct.unpack_from('<4f2I2f', data, o); o += 32
            vs.append((sx, sy, sz, rhw, col, tu, tv))
        draws.append(dict(n=n, hud=hud, screen=screen, zen=st[0], zwrite=st[1], zfunc=st[2], blend=st[3],
                          src=st[4], dst=st[5], atest=st[6], cull=st[8], mag=st[10], min=st[11], tex=tex, tw=tw, th=th, v=vs))
    return dict(gw=gw, gh=gh, scale=scale, ox=ox, oy=oy, draws=draws)


def make_map(fr, kx=1.0):
    s, ox, oy = fr['scale'], fr['ox'], fr['oy']
    c = 0.5 * s - 0.0625
    mx = (0.0, f32(-2.0 * s / H), f32(1.0 - 2.0 * (oy + c) / H))
    my = (f32(-2.0 * s * kx / W), 0.0, f32(kx * (1.0 - 2.0 * (ox + c) / W)))
    return mx, my


def transform(v, textured, mx, my, mode, snap=True):
    """-> (U, V) rasteriser position in 1/16 buffer pixels (portrait: U along 240, V along 400), sz."""
    sx, sy, sz, rhw = v[0], v[1], v[2], v[3]
    if mode == 'exact':
        a = (lambda t: t)
    else:
        a = f24r
        sx, sy, sz, rhw = a(sx), a(sy), a(sz), a(rhw)
    if snap:
        gx = math.floor(a(a(16.0 * sx) + 0.5)) * 0.0625
        gy = math.floor(a(a(16.0 * sy) + 0.5)) * 0.0625
    else:
        gx, gy = sx, sy
    cx = a(a(a(mx[1] * gy)) + mx[2])
    cy = a(a(a(my[0] * gx)) + my[2])
    rr = rhw if textured else 1.0
    rr = max(rr, 1e-8)
    w = a(1.0 / rr)
    X, Y = a(cx * w), a(cy * w)
    iw = a(1.0 / w)
    nx, ny = a(X * iw), a(Y * iw)
    u = a(a(nx + 1.0) * 120.0)
    vv = a(a(ny + 1.0) * 200.0)
    if mode == 'floor':
        return math.floor(u * 16.0), math.floor(vv * 16.0), sz
    return int(math.floor(u * 16.0 + 0.5)), int(math.floor(vv * 16.0 + 0.5)), sz


def grow_tri(vs, d):
    """The replay's seam overlap (d3d_c3d.cpp grow_triangle): every edge moved out by d game pixels (the C++
    applies it to opaque draws and to cut-outs: SRCALPHA blending, 0 / full texture alpha, vertex alpha full)."""
    (x0, y0), (x1, y1), (x2, y2) = [(v[0], v[1]) for v in vs]
    a2 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0)
    if abs(a2) < 1e-6:
        return vs
    s = 1.0 if a2 > 0 else -1.0
    P = [(x0, y0), (x1, y1), (x2, y2)]
    n = []
    for i in range(3):
        ax, ay = P[i]; bx, by = P[(i + 1) % 3]
        dx, dy = bx - ax, by - ay
        L = math.hypot(dx, dy)
        n.append((s * dy / L, -s * dx / L))   # outward for a counter-clockwise (y up) / clockwise (y down) order
    out = []
    for k in range(3):
        na, nb = n[(k + 2) % 3], n[k]   # the edges into and out of vertex k
        c = 1.0 + na[0] * nb[0] + na[1] * nb[1]
        f = d / max(c, 0.125)
        v = vs[k]
        out.append((f32(v[0] + (na[0] + nb[0]) * f), f32(v[1] + (na[1] + nb[1]) * f)) + tuple(v[2:]))
    return out


def raster(fr, mode, drop='none', grow=0.0):
    mx, my = make_map(fr)
    BW, BH = 240, 400
    depth = [2.0] * (BW * BH)
    who = [-1] * (BW * BH)
    for di, d in enumerate(fr['draws']):
        if d['hud']:
            continue
        textured = d['tex'] != 0
        vs = d['v']
        for t in range(0, d['n'] - 2, 3):
            tri = vs[t:t + 3]
            if grow and (not d['blend'] or (d['src'] == 5 and d['dst'] == 6)):
                tri = grow_tri(tri, grow)
            p = [transform(tri[k], textured, mx, my, mode) for k in range(3)]
            (x0, y0, z0), (x1, y1, z1), (x2, y2, z2) = p
            area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0)
            if area == 0:
                continue
            if area < 0:
                (x1, y1, z1), (x2, y2, z2) = (x2, y2, z2), (x1, y1, z1)
                area = -area
            # edge functions E(P) = (b - a) x (P - a) > 0 inside (counter-clockwise); top-left ties: an edge
            # whose direction is (dy < 0) or (dy == 0 and dx > 0) keeps its zero-valued pixels
            edges = []
            eps = 0
            if drop.startswith('eps:'):
                eps = float(drop[4:]) * 16.0
            for (ax, ay), (bx, by) in (((x0, y0), (x1, y1)), ((x1, y1), (x2, y2)), ((x2, y2), (x0, y0))):
                dx, dy = bx - ax, by - ay
                bias = 0 if (dy < 0 or (dy == 0 and dx > 0)) else -1
                if drop == 'tie':
                    bias = -1   # a pixel centre exactly on an edge belongs to neither triangle
                elif eps:
                    bias = -max(1, int(eps * math.hypot(dx, dy)))   # within eps of an edge: dropped by both
                edges.append((ax, ay, dx, dy, bias))
            ix0 = max(0, (min(x0, x1, x2) - 8) // 16)
            ix1 = min(BW - 1, (max(x0, x1, x2) - 8) // 16 + 1)
            iy0 = max(0, (min(y0, y1, y2) - 8) // 16)
            iy1 = min(BH - 1, (max(y0, y1, y2) - 8) // 16 + 1)
            zen, zw = d['zen'], d['zwrite']
            for iy in range(iy0, iy1 + 1):
                py = iy * 16 + 8
                for ix in range(ix0, ix1 + 1):
                    px = ix * 16 + 8
                    ws = []
                    ok = True
                    for ax, ay, dx, dy, bias in edges:
                        e = dx * (py - ay) - dy * (px - ax) + bias
                        if e < 0:
                            ok = False
                            break
                        ws.append(e - bias)
                    if not ok:
                        continue
                    # barycentric depth (the edge opposite vertex k weighs it)
                    z = (ws[1] * z0 + ws[2] * z1 + ws[0] * z2) / area
                    k = iy * BW + ix
                    if zen and z > depth[k]:
                        continue
                    if zw or not zen:
                        depth[k] = z
                    who[k] = di
    return depth, who


def cracks(depth, who):
    BW, BH = 240, 400
    out = []
    for iy in range(1, BH - 1):
        for ix in range(1, BW - 1):
            k = iy * BW + ix
            z = depth[k]
            for a, b in ((k - 1, k + 1), (k - BW, k + BW)):
                za, zb = depth[a], depth[b]
                if za > 1.5 or zb > 1.5:
                    continue
                near = max(za, zb)
                if z > 1.5 or z > near * 1.5 + 0.002:
                    if abs(za - zb) < 0.1 * near + 0.001:
                        out.append(k)
                        break
    return out


def landscape(ix, iy):   # buffer pixel -> top-screen pixel (x right, y down)
    return 399 - iy, 239 - ix


def vertex_stats(fr):
    groups = {}
    for di, d in enumerate(fr['draws']):
        if d['hud']:
            continue
        for t, v in enumerate(d['v']):
            key = (math.floor(16.0 * v[0] + 0.5), math.floor(16.0 * v[1] + 0.5))
            groups.setdefault(key, []).append((di, t // 3, v))
    shared = diff_rhw = diff_sz = diff_xy = 0
    worst = 0.0
    for key, g in groups.items():
        tris = {(a, b) for a, b, _ in g}
        if len(tris) < 2:
            continue
        shared += 1
        r = {v[3] for _, _, v in g}
        z = {v[2] for _, _, v in g}
        xy = {(v[0], v[1]) for _, _, v in g}
        if len(r) > 1:
            diff_rhw += 1
            rv = sorted(r)
            worst = max(worst, (rv[-1] - rv[0]) / max(abs(rv[0]), 1e-12))
        diff_sz += len(z) > 1
        diff_xy += len(xy) > 1
    # pairs within 1/100 pixel that snap apart: neighbouring snap cells
    straddle = 0
    for (kx, ky), g in groups.items():
        for nk in ((kx + 1, ky), (kx, ky + 1)):
            if nk in groups:
                for _, _, v in g:
                    for _, _, w in groups[nk]:
                        if abs(v[0] - w[0]) < 0.01 and abs(v[1] - w[1]) < 0.01:
                            straddle += 1
                            break
    return dict(positions=len(groups), shared=shared, shared_rhw_differs=diff_rhw, shared_sz_differs=diff_sz,
                shared_xy_differs=diff_xy, worst_rhw_rel=worst, straddling_pairs=straddle)


def main():
    args = sys.argv[1:]
    path = args[0]
    out = args[args.index('--out') + 1] if '--out' in args else None
    modes = (args[args.index('--modes') + 1] if '--modes' in args else 'exact,round,floor').split(',')
    drop = args[args.index('--drop') + 1] if '--drop' in args else 'none'
    grow = float(args[args.index('--grow') + 1]) if '--grow' in args else 0.0
    fr = load(path)
    nt = sum(d['n'] // 3 for d in fr['draws'] if not d['hud'])
    print(f'{path}: game {fr["gw"]}x{fr["gh"]} scale {fr["scale"]:.3f} at {fr["ox"]:.0f},{fr["oy"]:.0f}; '
          f'{len(fr["draws"])} draws, {nt} 3D triangles')
    print('vertices:', vertex_stats(fr))
    base = None
    for m in modes:
        depth, who = raster(fr, m, drop=drop, grow=grow)
        cr = cracks(depth, who)
        s = set(cr)
        extra = '' if base is None else f', {len(s - base)} not in {modes[0]}'
        print(f'{m}: {len(cr)} crack pixels{extra}')
        if base is None:
            base = s
        if out:
            from PIL import Image
            im = Image.new('RGB', (W, H))
            px = im.load()
            for k, z in enumerate(depth):
                x, y = landscape(k % 240, k // 240)
                g = 0 if z > 1.5 else int(255 * max(0.0, 1 - z) ** 4)
                px[x, y] = (g, g, g)
            for k in s:
                x, y = landscape(k % 240, k // 240)
                px[x, y] = (255, 0, 0) if (base is s or k in base) else (0, 160, 255)
            im.save(f'{out}_{m}.png')


if __name__ == '__main__':
    main()
