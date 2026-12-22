r"""The HOME Menu banner's scene, made from the player's own game files at build time (nothing of the game
is in the repository): one of the game's bikes (its 3D model and textures) and the game's title logo.

Used by home_assets.py (the flat 256x128 banner picture, drawn here by a small software renderer) and
by cgfx_banner.py (the 3D banner: the bike's triangles and the atlas's paint and wheel parts in a CGFX
model, the logo as one picture made by logo_picture at its size on the screen).

Game formats (all little-endian; found in the data, checked by drawing them):
- BKF archive (data/*.BKF): u32 count, count entries of 44 bytes (name[36], u32 offset, u32 size).
- RAW picture: Image Alchemy "mhwanh" HSI raw. 32-byte header: magic[6], u16 version (BE 4), u16 width,
  u16 height (BE), u16 palette colours (BE; 0 = 24-bit RGB). Then RGB triplets, or a 768-byte palette
  and 8-bit indices. The game's textures are 256x256; pure black (0,0,0) is transparent (colour key).
- 3DF mesh: u16 version (1), u16 vertex count, the vertices as 3 floats each, then polygons as
  u16 n, u16 n, u16 index[n] (n = 3 or 4), ended by a u16 0.
- MAP (texturing of a 3DF, polygon by polygon): 0x200-byte header, then 0x80 bytes per polygon:
  u16 n, u32 u[4], u32 v[4] (an unused set), u32 u[4], u32 v[4] (the one the game draws with; texels
  of the 256x256 page), u32, u32, u32 flags, u32. flags & 0x200000: textured, page = flags & 1
  (BNK00_00 then BNK00_01); otherwise untextured, colour = flags >> 16 as RGB555.
- Bikes: SPEED.BKF (the superbike), KTMCROSS.BKF, KTMPKT.BKF, SPEEDPKT.BKF. MEDIUM\CORPS.3DF is the
  whole bike with its rider in the riding pose, in metres (x forwards, y up, z sideways), textured
  from BNK00_00.RAW (paint) and BNK00_01.RAW (wheels). The detailed CORPS.3DF needs the skeleton
  (CORPS.SKL / .PIV and a .ROT pose) and is not used.
- Title logo: PAGES.BKF TITLEMR\ (Moto Racer) and TITLEGP\ (Moto Racer GP): ELLIPSE, MOTO and RACER
  are quads in the y-z plane, textured from that folder's BNK00_00.RAW. TITLEMR's MOTO and RACER are
  the motion-blurred ones of the intro, so the sharp letters are taken from TITLEGP (the same
  lettering; its RACER without the "GP" badge under it), see logo_layers.
"""
import math
import os
import struct

from PIL import Image

BIKES = {'speed': 'SPEED.BKF', 'ktm': 'KTMCROSS.BKF', 'ktmpkt': 'KTMPKT.BKF', 'speedpkt': 'SPEEDPKT.BKF'}
DEFAULT_BIKE = 'speed'


class GameDataError(Exception):
    pass


def bkf(game_dir, name):
    path = os.path.join(game_dir, 'data', name)
    if not os.path.isfile(path):
        raise GameDataError(f'no data/{name}')
    with open(path, 'rb') as f:
        b = f.read()
    n = struct.unpack_from('<I', b, 0)[0]
    out = {}
    for k in range(n):
        o = 4 + 44 * k
        if o + 44 > len(b):
            raise GameDataError(f'{name}: truncated directory')
        entry = b[o:o + 36].split(b'\0')[0].decode('latin-1').upper()
        off, size = struct.unpack_from('<II', b, o + 36)
        out[entry] = b[off:off + size]
    return out


def get(bank, name):
    try:
        return bank[name.upper()]
    except KeyError:
        raise GameDataError(f'no {name}') from None


def raw_image(b):
    """A RAW picture as RGBA, pure black transparent (the game's colour key)."""
    if b[:6] != b'mhwanh':
        raise GameDataError('not a RAW picture')
    w, h, npal = struct.unpack_from('>HHH', b, 8)
    body = b[32:]
    if len(body) >= w * h * 3 and not npal:
        im = Image.frombytes('RGB', (w, h), body[:w * h * 3])
    elif len(body) >= 768 + w * h:
        im = Image.frombytes('P', (w, h), body[768:768 + w * h])
        im.putpalette(body[:768])
        im = im.convert('RGB')
    else:
        raise GameDataError('truncated RAW picture')
    # alpha: 0 where all three channels are 0
    r, g, bl = (c.point(lambda v: 255 if v else 0) for c in im.split())
    mask = Image.merge('RGB', (r, g, bl)).convert('L').point(lambda v: 255 if v else 0)
    out = im.convert('RGBA')
    out.putalpha(mask)
    return out


def mesh_3df(b):
    ver, nv = struct.unpack_from('<HH', b, 0)
    if ver != 1 or 4 + 12 * nv > len(b):
        raise GameDataError('not a 3DF mesh')
    verts = [struct.unpack_from('<3f', b, 4 + 12 * i) for i in range(nv)]
    o = 4 + 12 * nv
    polys = []
    while o + 2 <= len(b):
        n = struct.unpack_from('<H', b, o)[0]
        if n == 0:
            break
        n2 = struct.unpack_from('<H', b, o + 2)[0]
        if n2 < 3 or o + 4 + 2 * n2 > len(b):
            raise GameDataError('bad 3DF polygon')
        idx = struct.unpack_from(f'<{n2}H', b, o + 4)
        if max(idx) >= nv:
            raise GameDataError('bad 3DF index')
        polys.append(idx)
        o += 4 + 2 * n2
    return verts, polys


def map_polys(b):
    out = []
    for i in range((len(b) - 0x200) // 0x80):
        p = 0x200 + 0x80 * i
        a = struct.unpack_from('<20I', b, p + 2)
        out.append({'u': a[8:12], 'v': a[12:16], 'flags': a[18]})
    return out


# --- the scene -------------------------------------------------------------------------------------------
# Triangles: (positions[3] as (x, y, z), uvs[3] as atlas pixels (u, v), group) with group 'bike' or
# 'logo'. The atlas is ATLAS_W x ATLAS_H RGBA: the bike's paint page on the left half; on the right
# half the logo's MOTO and RACER, then the ellipse and the part of the wheel page the bike uses.
ATLAS_W, ATLAS_H = 512, 256


class Scene:
    def __init__(self, tris, atlas):
        self.tris = tris
        self.atlas = atlas


def _paste_region(atlas, src, box, dst_box):
    """Copies src's box into atlas's dst_box (resized); returns a function texel(u, v) -> atlas (u, v)."""
    x0, y0, x1, y1 = box
    dx0, dy0, dx1, dy1 = dst_box
    piece = src.crop(box)
    if piece.size != (dx1 - dx0, dy1 - dy0):
        piece = piece.resize((dx1 - dx0, dy1 - dy0), Image.LANCZOS)
    atlas.paste(piece, (dx0, dy0))
    sx = (dx1 - dx0) / (x1 - x0)
    sy = (dy1 - dy0) / (y1 - y0)
    return lambda u, v: (dx0 + (u - x0) * sx, dy0 + (v - y0) * sy)


def build_scene(game_dir, bike=DEFAULT_BIKE):
    if bike not in BIKES:
        raise GameDataError(f'unknown bike {bike} ({", ".join(BIKES)})')
    bank = bkf(game_dir, BIKES[bike])
    pages = bkf(game_dir, 'PAGES.BKF')
    paint = raw_image(get(bank, 'CORPS.RAW') if 'CORPS.RAW' in bank else get(bank, 'BNK00_00.RAW'))
    wheels = raw_image(get(bank, 'BNK00_01.RAW'))
    verts, polys = mesh_3df(get(bank, r'MEDIUM\CORPS.3DF'))
    maps = map_polys(get(bank, r'MEDIUM\CORPS.MAP'))
    if len(maps) < len(polys):
        raise GameDataError('MAP shorter than its 3DF')

    atlas = Image.new('RGBA', (ATLAS_W, ATLAS_H), (0, 0, 0, 0))
    to_paint = _paste_region(atlas, paint, (0, 0, 256, 256), (0, 0, 256, 256))

    # the part of the wheel page that the bike uses (a few texels of margin for filtering)
    used = [(u, v) for idx, m in zip(polys, maps) if m['flags'] & 0x200000 and m['flags'] & 1
            for u, v in zip(m['u'][:len(idx)], m['v'][:len(idx)])]
    to_wheel = None
    if used:
        wb = (max(0, min(u for u, _ in used) - 2), max(0, min(v for _, v in used) - 2),
              min(256, max(u for u, _ in used) + 3), min(256, max(v for _, v in used) + 3))
        to_wheel = _paste_region(atlas, wheels, wb, (256 + 136, 154, 512, 256))

    tris = []
    for idx, m in zip(polys, maps):
        fl = m['flags']
        n = len(idx)
        if fl & 0x200000:
            conv = to_wheel if fl & 1 else to_paint
            if conv is None:
                continue
            uv = [conv(m['u'][k] + 0.5, m['v'][k] + 0.5) for k in range(n)]
        else:
            continue              # untextured polygons: none in the medium bikes but KTMCROSS (2, tiny)
        p = [verts[i] for i in idx]
        for k in range(1, n - 1):
            tris.append(([p[0], p[k], p[k + 1]], [uv[0], uv[k], uv[k + 1]], 'bike'))

    # the logo: three quads (ellipse at the back, then MOTO, then RACER), in a plane of their own
    dsts = [(256, 154, 256 + 136, 256), (256, 0, 512, 113), (256, 113, 512, 154)]
    for depth, ((pic, (x0, y0, x1, y1)), dst) in enumerate(zip(logo_layers(pages), dsts)):
        conv = _paste_region(atlas, pic, (0, 0) + pic.size, dst)
        # a little depth between the pieces (ellipse behind, the words in front)
        p = [(x0, y0, depth * 6.0), (x1, y0, depth * 6.0), (x1, y1, depth * 6.0), (x0, y1, depth * 6.0)]
        e = 1e-3
        uv = [conv(e, e), conv(pic.width - e, e), conv(pic.width - e, pic.height - e), conv(e, pic.height - e)]
        for k in (1, 2):
            tris.append(([p[0], p[k], p[k + 1]], [uv[0], uv[k], uv[k + 1]], 'logo'))
    return Scene(tris, atlas)


# The logo's pieces. TITLEMR (Moto Racer) has the higher-resolution ellipse, but its MOTO and RACER are the
# intro's motion-blurred ones (horizontal streaks); TITLEGP (Moto Racer GP) has the same lettering sharp,
# its RACER with "GP" and a dither streak under the C-E-R. So: TITLEMR's ellipse; TITLEGP's MOTO (same
# quad as TITLEMR's); TITLEGP's RACER letters (rows 207-248; below row 240 only the R's tail, left of
# column 99, is lettering) on TITLEMR's RACER quad (the GP letters are drawn a little flatter there).
GP_RACER_ROWS = (207, 249)
GP_RACER_TAIL = (240, 99)       # from this row on, columns from here on are the "GP" badge


def _piece(pages, folder, name):
    """(picture texels box, logo-plane rectangle (x0, y_top, x1, y_bottom)) of one logo quad."""
    qv, qp = mesh_3df(get(pages, rf'{folder}\{name}.3DF'))
    m = map_polys(get(pages, rf'{folder}\{name}.MAP'))[0]     # the polygon facing the title camera
    n = len(qp[0])
    us, vs = m['u'][:n], m['v'][:n]
    # logo plane: x = -z of the title (the title camera looks along +x), y up
    pts = [(-qv[i][2], qv[i][1]) for i in qp[0]]
    tl = pts[min(range(n), key=lambda k: us[k] + vs[k])]
    br = pts[max(range(n), key=lambda k: us[k] + vs[k])]
    return (min(us), min(vs), max(us) + 1, max(vs) + 1), (tl[0], tl[1], br[0], br[1])


def logo_layers(pages):
    """The title logo, back to front: [(RGBA picture, (x0, y_top, x1, y_bottom) in the logo plane)]."""
    mr = raw_image(get(pages, r'TITLEMR\BNK00_00.RAW'))
    gp = raw_image(get(pages, r'TITLEGP\BNK00_00.RAW'))
    box, rect = _piece(pages, 'TITLEMR', 'ELLIPSE')
    out = [(mr.crop(box), rect)]
    box, rect = _piece(pages, 'TITLEGP', 'MOTO')
    out.append((gp.crop(box), rect))
    (bx0, by0, bx1, by1), (x0, y0, x1, y1) = _piece(pages, 'TITLEMR', 'RACER')
    # TITLEMR's letters start one row below its quad's top
    y0 += (y1 - y0) / (by1 - by0)
    racer = gp.crop((0, GP_RACER_ROWS[0], 256, GP_RACER_ROWS[1]))
    racer.paste((0, 0, 0, 0), (GP_RACER_TAIL[1], GP_RACER_TAIL[0] - GP_RACER_ROWS[0], 256, racer.height))
    out.append((racer, (x0, y0, x1, y1)))
    return out


def logo_picture(pages, width):
    """The whole logo as one RGBA picture `width` pixels wide (alpha 0 or 255: the colour key), made
    from the layers at 4x and brought down with premultiplied alpha (no dark fringes)."""
    layers = logo_layers(pages)
    lx0 = min(r[0] for _, r in layers)
    lx1 = max(r[2] for _, r in layers)
    ly0 = max(r[1] for _, r in layers)
    ly1 = min(r[3] for _, r in layers)
    s = width / (lx1 - lx0)
    height = int(math.ceil((ly0 - ly1) * s))
    ss = 4
    canvas = Image.new('RGBA', (width * ss, height * ss), (0, 0, 0, 0))
    for pic, (x0, y0, x1, y1) in layers:
        a = (round((x0 - lx0) * s * ss), round((ly0 - y0) * s * ss))
        b = (round((x1 - lx0) * s * ss), round((ly0 - y1) * s * ss))
        piece = pic.convert('RGBa').resize((b[0] - a[0], b[1] - a[1]), Image.LANCZOS).convert('RGBA')
        layer = Image.new('RGBA', canvas.size, (0, 0, 0, 0))
        layer.paste(piece, a)
        canvas = Image.alpha_composite(canvas, layer)
    out = canvas.convert('RGBa').resize((width, height), Image.LANCZOS).convert('RGBA')
    out.putalpha(out.getchannel('A').point(lambda v: 255 if v >= 128 else 0))
    return out, (lx0, ly0, lx1, ly1)


def bounds(tris, group):
    pts = [p for t in tris if t[2] == group for p in t[0]]
    return [(min(p[i] for p in pts), max(p[i] for p in pts)) for i in range(3)]


# --- the flat banner picture: a small software renderer ----------------------------------------------------
def rasterize(tris, atlas, size, bg, ss=3):
    """tris: (screen points[3] as (x, y, depth; smaller is nearer), atlas uvs[3]); returns RGB."""
    W, H = size[0] * ss, size[1] * ss
    zb = [math.inf] * (W * H)
    px = list(bg.convert('RGB').resize((W, H), Image.BICUBIC).getdata()) if isinstance(bg, Image.Image) \
        else [bg] * (W * H)
    tex = atlas.load()
    tw, th = atlas.size
    for pts, uvs in tris:
        (x0, y0, z0), (x1, y1, z1), (x2, y2, z2) = [(p[0] * ss, p[1] * ss, p[2]) for p in pts]
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if abs(area) < 1e-9:
            continue
        minx, maxx = max(0, int(min(x0, x1, x2))), min(W - 1, int(max(x0, x1, x2)) + 1)
        miny, maxy = max(0, int(min(y0, y1, y2))), min(H - 1, int(max(y0, y1, y2)) + 1)
        for y in range(miny, maxy + 1):
            py = y + 0.5
            for x in range(minx, maxx + 1):
                pxx = x + 0.5
                w0 = ((x1 - pxx) * (y2 - py) - (x2 - pxx) * (y1 - py)) / area
                w1 = ((x2 - pxx) * (y0 - py) - (x0 - pxx) * (y2 - py)) / area
                w2 = 1 - w0 - w1
                if w0 < 0 or w1 < 0 or w2 < 0:
                    continue
                z = w0 * z0 + w1 * z1 + w2 * z2
                i = y * W + x
                if z >= zb[i]:
                    continue
                u = w0 * uvs[0][0] + w1 * uvs[1][0] + w2 * uvs[2][0]
                v = w0 * uvs[0][1] + w1 * uvs[1][1] + w2 * uvs[2][1]
                c = tex[min(tw - 1, max(0, int(u))), min(th - 1, max(0, int(v)))]
                if c[3] < 128:
                    continue
                zb[i] = z
                px[i] = c[:3]
    im = Image.new('RGB', (W, H))
    im.putdata(px)
    return im.resize(size, Image.LANCZOS)


def backdrop(w, h):
    """A dark blue-grey gradient with a faint horizon glow (the banner's background)."""
    im = Image.new('RGB', (w, h))
    px = im.load()
    for y in range(h):
        t = y / (h - 1)
        for x in range(w):
            glow = max(0.0, 1 - abs(t - 0.72) * 5) * 0.35
            base = [a + (b - a) * t for a, b in zip((30, 36, 58), (8, 9, 16))]
            px[x, y] = tuple(int(min(255, c + glow * k)) for c, k in zip(base, (90, 70, 30)))
    return im


def flat_banner(scene, w=256, h=128, yaw_deg=-35.0):
    """The 2D banner: the logo on the left, the bike in three-quarter view on the right."""
    tris = []
    # bike: turned yaw_deg about y, perspective, fitted into the right part
    (bx0, bx1), (by0, by1), (bz0, bz1) = bounds(scene.tris, 'bike')
    cx, cy, cz = (bx0 + bx1) / 2, (by0 + by1) / 2, (bz0 + bz1) / 2
    a = math.radians(yaw_deg)
    ca, sa = math.cos(a), math.sin(a)
    cam_d = 6.0
    tilt = math.radians(8)

    def bike_view(p):
        x, y, z = p[0] - cx, p[1] - cy, p[2] - cz
        x, z = x * ca + z * sa, -x * sa + z * ca
        y, z = y * math.cos(tilt) - z * math.sin(tilt), y * math.sin(tilt) + z * math.cos(tilt)
        d = cam_d - z         # the camera looks along -z from +z
        return x / d, y / d, d
    bike = [(list(map(bike_view, t[0])), t[1]) for t in scene.tris if t[2] == 'bike']
    xs = [p[0] for t in bike for p in t[0]]
    ys = [p[1] for t in bike for p in t[0]]
    bw, bh = max(xs) - min(xs), max(ys) - min(ys)
    box = (w * 0.47, h * 0.12, w * 0.98, h * 0.94)
    s = min((box[2] - box[0]) / bw, (box[3] - box[1]) / bh)
    ox = (box[0] + box[2]) / 2 - (min(xs) + max(xs)) / 2 * s
    oy = (box[1] + box[3]) / 2 + (min(ys) + max(ys)) / 2 * s
    for pts, uvs in bike:
        tris.append(([(ox + p[0] * s, oy - p[1] * s, p[2]) for p in pts], uvs))
    # logo: flat, on the left
    (lx0, lx1), (ly0, ly1), _ = bounds(scene.tris, 'logo')
    box = (w * 0.02, h * 0.10, w * 0.50, h * 0.90)
    s = min((box[2] - box[0]) / (lx1 - lx0), (box[3] - box[1]) / (ly1 - ly0))
    ox = (box[0] + box[2]) / 2 - (lx0 + lx1) / 2 * s
    oy = (box[1] + box[3]) / 2 + (ly0 + ly1) / 2 * s
    for t in scene.tris:
        if t[2] == 'logo':
            tris.append(([(ox + p[0] * s, oy - p[1] * s, -1000 - p[2]) for p in t[0]], t[1]))
    return dither4(rasterize(tris, scene.atlas, (w, h), backdrop(w, h)))


def dither4(im):
    """Ordered dithering to 4 bits per channel (bannertool stores the picture as RGBA4444, which would
    band the gradient); each value becomes n * 17, which RGBA4444 keeps exactly."""
    return dither(im.convert('RGB'), 4)


def dither(im, bits):
    """Ordered (4x4 Bayer) dithering of the colour channels to `bits` bits; each value becomes the one the
    GPU makes of the n stored (n * 255 / (2^bits - 1), whose top bits are n). Alpha is left alone."""
    bayer = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5]
    top = (1 << bits) - 1
    lut = [round(n * 255 / top) for n in range(top + 1)]
    out = im.copy()
    px = out.load()
    nc = 3
    for y in range(out.height):
        for x in range(out.width):
            t = (bayer[(y & 3) * 4 + (x & 3)] + 0.5) / 16 - 0.5
            c = px[x, y]
            q = tuple(lut[max(0, min(top, int(v * top / 255 + t + 0.5)))] for v in c[:nc])
            px[x, y] = q + tuple(c[nc:])
    return out
