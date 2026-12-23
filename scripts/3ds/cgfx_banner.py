r"""The 3D HOME Menu banner: a CGFX scene with the game's bike turning slowly under the game's title logo,
made from the player's own game files at build time (banner_scene.py; nothing of the game is in the
repository).

    python -I scripts/3ds/cgfx_banner.py <pycgfx dir> <game dir> <out.cgfx> [bike] [preview.png]

<pycgfx dir> is skyfloogle/pycgfx (MIT; a glTF -> CGFX converter written for HOME Menu banners), fetched
at a pinned commit by get_cia_tools.sh. Its converter reads a glTF document through the gltflib package;
instead of a glTF file and that package, this script hands it the same object model built in memory
(GltfShim: only the fields the converter reads). bannertool then packs the CGFX and the sound into the
banner (makebanner -ci), as it does with its own flat CGFX. [preview.png]: four points of the turn as
the HOME Menu should show them (software render, see preview()).

WARNING: two layouts of this banner FROZE THE WHOLE CONSOLE on a New 3DS as soon as the title was
highlighted (only a forced power-off got out): v1 (two 256x256 textures, other bones) and v4 (three
RGBA5551 textures, one 256x128). v2 and v3 load. The one thing both frozen files have and none of the
four that loaded (v2, v3, ClouDS Music's pycgfx banner, bannertool's flat one) has: texture data not
at a multiple of 128 bytes in the file (pycgfx aligns to 16; v2 / v3 were 128-aligned by luck). So
this writes the textures 128-aligned (write_cgfx) and keeps v3's structure exactly (v7): two 128x128
RGBA4 textures, two materials, three meshes, one light; only values differ from v3. The written CGFX
must pass cgfx_dump.proven() (the structure that has loaded on a console), or there is no 3D banner.

Scene, in the HOME Menu banner camera's space (pycgfx's banner-camera.gltf: at (0, 1, 44.786), looking
down -z, 30 degree vertical field of view, 5:3, so about 40 x 24 units at z = 0; a hardware photo of v2
matched this projection to a pixel), the bones as in ClouDS Music's banner:
Scene root -> COMMON -> name, world -> body, wheels:
- "name": the title logo, drawn at the size it has on the screen (LOGO_PX wide, one texel per pixel,
  edges on pixel boundaries) and packed into the 128x128 atlas with the wheels in two pieces (Atlas),
  so two quads; its placement baked into the vertices, the bone at identity and a Y-axis billboard (as
  in ClouDS Music's and Nintendo's banners); a little in front of z = 0, so it comes out of the screen
  with the 3D slider;
- "world": empty and still, at the bike's place (fit_bike: as low as the visible area allows);
- "body" / "wheels": the bike's triangles textured from the paint page (BikePaint, mt_paint) / the
  wheel page's part in the atlas (LogoWheel, mt_logo, as in v3), one mesh each, each turned about its
  vertical axis by the CANM (one turn in TURN_SECONDS, looping), rigid bone transforms (ordinary
  Transform members, as ClouDS Music's).
The visible area (measured on that photo): the HOME Menu draws the banner only on rows 29-234 of the
400x240 top screen, the status bar is above that, and the camera / Y and L+R hints cover the bottom
corners (x < 80 and x >= 320 from row 217). Everything is kept inside it with a margin, the bike at
every angle of its turn (end-on, its near end comes closer and lower).
Lighting (the HOME Menu's fragment lighting with this file's light "TheLight" and the material colours):
colour = texture x min(1, emission + diffuse x max(0, N.L)). The game's textures already carry their
shading, so the bike gets a high base (emission) and a gentle key light from the upper front left, with
smoothed normals (CREASE_DEGREES); mt_logo has emission 1 (the logo as it is; the wheels' share of the
light is baked into their texels, WHEEL_SHADE).
What the HOME Menu is known to need or to choke on (ClouDS Music's convert_banner_cgfx.py, the GBAtemp
3D banner guide, pycgfx): the model and the skeletal animation both named COMMON; rigid meshes only
(soft skinning froze the HOME Menu on hardware although Azahar drew it); each mesh's mesh_node_name
set; texture data 128-byte aligned; RGBA4 textures at most 128 px (see cgfx_dump.PROVEN); the CGFX at
most 512 KiB; matte materials (pycgfx's specular term washes the textures out). All of that is done and
checked here; scripts/3ds/cgfx_dump.py prints the result for a comparison with a known-good banner.
Exits with status 2 when something is missing or the CGFX is not of the proven structure (the caller
then makes the flat banner).
"""
import importlib
import io
import itertools
import math
import os
import struct
import sys
import types

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))    # -I leaves the script's folder out
import banner_scene  # noqa: E402
from banner_scene import Image  # noqa: E402

# --- the HOME Menu's view ----------------------------------------------------------------------------------
CAMERA = (0.0, 1.0, 44.786)                 # pycgfx's banner-camera.gltf
SCREEN = (400, 240)
FOCAL = SCREEN[1] / 2 / math.tan(math.radians(15))     # pixels per unit at distance 1 (30 degree vfov)
VISIBLE_ROWS = (29, 234)                    # rows the HOME Menu draws the banner on (v2 hardware photo)
HINTS = (80, 320, 217)                      # hints at x < 80 and x >= 320 from row 217 on
MARGIN = 4                                  # pixels kept free inside that

# --- the layout ---------------------------------------------------------------------------------------------
LOGO_PX = 172            # the logo's width on the screen, pixels (even: its edges fall on pixel boundaries)
LOGO_Z = 2.5             # in front of the screen plane (3D slider)
LOGO_GAP = 3             # pixels between the logo and the bike's highest point
BIKE_LENGTH = 15.5       # units, nose to tail, at most (shorter if a taller bike would not fit)
BIKE_Z = -2.0            # the bike's turning axis
TURN_SECONDS = 12.0      # one full turn of the bike

# --- shading (see the module comment) -----------------------------------------------------------------------
LIGHT_DIRECTION = (0.45, -0.55, -0.70)      # where the light goes: from the upper front left
BIKE_EMISSION = 0.58
BIKE_DIFFUSE = 0.50
CREASE_DEGREES = 50.0    # neighbouring faces closer than this share a smoothed normal

# --- textures -----------------------------------------------------------------------------------------------
MAX_CGFX = 0x80000       # the HOME Menu does not load a larger CGFX
# v7: exactly v3's proven set (see the module comment and cgfx_dump.PROVEN)
TEX = 128                # both textures 128x128, as v3 (and ClouDS Music): 64 KiB in all
TEX_FORMAT = 'RGBA4'     # the only format any banner that loaded on a console used; dithered
# the atlas ("LogoWheel", material mt_logo: the logo and the wheels, as v3): the logo at one texel a
# pixel in two pieces (class Atlas), the wheel page's part in the corner left over
WHEEL_BOX = (256 + 136, 154, 512, 256)      # banner_scene's atlas: where the wheel page's part is
# mt_logo has emission 1 for the logo, so the wheels' lighting is baked into their texels: the bike
# material's mean (emission + diffuse x 1/2)
WHEEL_SHADE = BIKE_EMISSION + BIKE_DIFFUSE * 0.5
BIKE_NODES = (('body', 'paint'), ('wheels', 'wheel'))   # rigid mesh nodes of the bike: (name, texels)


class G:
    """A glTF object: the fields given, None for any other (like gltflib's dataclasses)."""
    def __init__(self, **kw):
        self.__dict__.update(kw)

    def __getattr__(self, name):
        if name.startswith('__'):
            raise AttributeError(name)
        return None


class GltfShim:
    """What pycgfx's convert_gltf reads of a gltflib.GLTF: .model and the binary buffer."""
    def __init__(self):
        self.bin = bytearray()
        self.pictures = {}
        self.model = G(scene=0, scenes=[G(nodes=[])], nodes=[], meshes=[], materials=[],
                       accessors=[], bufferViews=[], buffers=[G(uri=None)], images=[], textures=[],
                       samplers=[G(magFilter=9729, minFilter=9729, wrapS=33071, wrapT=33071)],
                       skins=[], animations=None, extensionsUsed=None)

    def get_glb_resource(self):
        return G(data=bytes(self.bin))

    def view(self, data):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.model.bufferViews.append(G(buffer=0, byteOffset=len(self.bin), byteLength=len(data)))
        self.bin += data
        return len(self.model.bufferViews) - 1

    def accessor(self, fmt, kind, values):
        data = b''.join(struct.pack('<' + fmt, *(v if isinstance(v, tuple) else (v,))) for v in values)
        ctype = {'f': 5126, 'H': 5123, 'I': 5125}[fmt[-1]]
        self.model.accessors.append(G(bufferView=self.view(data), byteOffset=0, componentType=ctype,
                                      count=len(values), type=kind))
        return len(self.model.accessors) - 1

    def texture(self, name, image):
        buf = io.BytesIO()
        image.save(buf, 'PNG')
        self.pictures[name] = image
        self.model.images.append(G(name=name, bufferView=self.view(buf.getvalue()), mimeType='image/png'))
        self.model.textures.append(G(source=len(self.model.images) - 1, sampler=0))
        return len(self.model.textures) - 1


# --- geometry -----------------------------------------------------------------------------------------------
def _sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def _unit(v):
    n = math.sqrt(_dot(v, v)) or 1.0
    return tuple(c / n for c in v)


def project(p):
    """Banner space -> (screen x, screen y, distance), the HOME Menu camera."""
    d = CAMERA[2] - p[2]
    return (SCREEN[0] / 2 + (p[0] - CAMERA[0]) * FOCAL / d,
            SCREEN[1] / 2 - (p[1] - CAMERA[1]) * FOCAL / d, d)


def turn(p, yaw):
    """A bike point (bone space) turned by yaw radians about y, as the CANM's rot_y does."""
    c, s = math.cos(yaw), math.sin(yaw)
    return (p[0] * c + p[2] * s, p[1], -p[0] * s + p[2] * c)


class Bike:
    """The bike's triangles in bone space (centred, `length` long) with smoothed corner normals,
    split by texture: [(points[3], atlas uvs[3], normals[3], 'paint' | 'wheel')]."""
    def __init__(self, scene, length):
        self.length = length
        (x0, x1), (y0, y1), (z0, z1) = banner_scene.bounds(scene.tris, 'bike')
        s = length / (x1 - x0)
        c = ((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2)
        tris = [([tuple((q[i] - c[i]) * s for i in range(3)) for q in pts], uvs)
                for pts, uvs, grp in scene.tris if grp == 'bike']
        # smoothed normals: the game's polygons are wound one way all over the model (checked: every
        # shared edge but two runs both ways), so face normals can be averaged where the angle is small
        faces = [_cross(_sub(p[1], p[0]), _sub(p[2], p[0])) for p, _ in tris]   # area-weighted
        units = [_unit(f) for f in faces]
        at = {}
        for k, (p, _) in enumerate(tris):
            for q in p:
                at.setdefault(tuple(round(v, 4) for v in q), []).append(k)
        cos_crease = math.cos(math.radians(CREASE_DEGREES))
        self.tris = []
        for k, (p, uvs) in enumerate(tris):
            normals = []
            for q in p:
                acc = (0.0, 0.0, 0.0)
                for j in at[tuple(round(v, 4) for v in q)]:
                    if _dot(units[j], units[k]) >= cos_crease:
                        acc = tuple(a + b for a, b in zip(acc, faces[j]))
                normals.append(_unit(acc))
            kind = 'wheel' if sum(u for u, _ in uvs) / 3 >= 256 else 'paint'
            self.tris.append((p, uvs, normals, kind))
        self.hull = list({q for p, _, _, _ in self.tris for q in p})

    def extent(self, center, yaws):
        """(min x, min y, max x, max y) on the screen over the given turn angles."""
        x0 = y0 = math.inf
        x1 = y1 = -math.inf
        for yaw in yaws:
            for q in self.hull:
                r = turn(q, yaw)
                sx, sy, _ = project((r[0] + center[0], r[1] + center[1], r[2] + center[2]))
                x0, x1, y0, y1 = min(x0, sx), max(x1, sx), min(y0, sy), max(y1, sy)
        return x0, y0, x1, y1


TURN_SAMPLES = [2 * math.pi * k / 120 for k in range(120)]


def layout(logo_size):
    """(logo quad in banner space, logo screen box, bike centre): the logo at the top of the visible area,
    the bike under it, as low as the bottom margin allows at every angle of the turn."""
    w, h = logo_size
    d = CAMERA[2] - LOGO_Z
    top = VISIBLE_ROWS[0] + MARGIN
    left = SCREEN[0] // 2 - w // 2

    def unproject(sx, sy):
        return ((sx - SCREEN[0] / 2) * d / FOCAL + CAMERA[0], (SCREEN[1] / 2 - sy) * d / FOCAL + CAMERA[1])
    lx0, ly0 = unproject(left, top)
    lx1, ly1 = unproject(left + w, top + h)
    return (lx0, ly0, lx1, ly1), (left, top, left + w, top + h)


def fit_bike(bike, logo_box):
    """The bike's centre: x 0, z BIKE_Z, y as low as the visible area allows over the whole turn.
    Raises RuntimeError when it does not fit under the logo (then make the bike shorter)."""
    bottom = VISIBLE_ROWS[1] - MARGIN
    lo, hi = -12.0, 4.0
    for _ in range(40):
        mid = (lo + hi) / 2
        if bike.extent((0.0, mid, BIKE_Z), TURN_SAMPLES)[3] > bottom:
            lo = mid
        else:
            hi = mid
    center = (0.0, hi, BIKE_Z)
    x0, y0, x1, y1 = bike.extent(center, TURN_SAMPLES)
    if y0 < logo_box[3] + LOGO_GAP:
        raise RuntimeError(f'the bike does not fit under the logo (top {y0:.1f}, logo to {logo_box[3]})')
    if x0 < MARGIN or x1 > SCREEN[0] - MARGIN:
        raise RuntimeError(f'the bike is too wide ({x0:.1f}..{x1:.1f})')
    # the hints in the bottom corners
    for yaw in TURN_SAMPLES:
        for q in bike.hull:
            r = turn(q, yaw)
            sx, sy, _ = project((r[0] + center[0], r[1] + center[1], r[2] + center[2]))
            if sy > HINTS[2] - MARGIN and not HINTS[0] + MARGIN <= sx < HINTS[1] - MARGIN:
                raise RuntimeError(f'the bike reaches the hints ({sx:.1f}, {sy:.1f})')
    return center


# --- textures -----------------------------------------------------------------------------------------------
class Atlas:
    """Where things are in the TEX x TEX LogoWheel texture. The logo at one texel a pixel in two pieces:
    A, its left TEX columns, at (0, 0) as they are; B, the rest, turned a quarter counter-clockwise, at
    (0, logo height + 1) (a free row between). The wheel slot: the corner right of B and below A (a free
    column from B)."""
    def __init__(self, logo_size):
        w, h = logo_size
        self.logo_size = logo_size
        self.a_w = min(w, TEX)
        self.b_w = w - self.a_w
        self.b_y = h + 1
        if h > TEX or (self.b_w and (self.b_y + self.b_w > TEX or h + 1 > TEX)):
            raise RuntimeError(f'logo {logo_size} does not fit the {TEX}x{TEX} atlas')
        self.wheel = ((h + 1) if self.b_w else 0, self.b_y, TEX, TEX)
        if self.wheel[2] - self.wheel[0] < 32 or self.wheel[3] - self.wheel[1] < 32:
            raise RuntimeError(f'no room for the wheels in the atlas ({self.wheel})')

    def logo_quads(self):
        """[(logo box (x0, y0, x1, y1) in logo pixels, the atlas texel positions of its corners
        (x0, y0), (x0, y1), (x1, y1), (x1, y0))]."""
        w, h = self.logo_size
        quads = [((0, 0, self.a_w, h), [(0, 0), (0, h), (self.a_w, h), (self.a_w, 0)])]
        if self.b_w:
            def t(x, y):            # turned a quarter: logo (a_w + x, y) -> atlas (y, b_y + b_w - x)
                return (y, self.b_y + self.b_w - (x - self.a_w))
            quads.append(((self.a_w, 0, w, h), [t(self.a_w, 0), t(self.a_w, h), t(w, h), t(w, 0)]))
        return quads


def textures(scene, pages):
    """{'atlas': the logo and the wheels, 'paint': the paint page}, dithered to TEX_FORMAT; the logo's size;
    the Atlas."""
    bits = {'RGBA5551': 5, 'RGBA4': 4}[TEX_FORMAT]
    logo, _ = banner_scene.logo_picture(pages, LOGO_PX)
    at = Atlas(logo.size)
    sheet = Image.new('RGBA', (TEX, TEX), (0, 0, 0, 0))
    sheet.paste(logo.crop((0, 0, at.a_w, logo.height)), (0, 0))
    if at.b_w:
        sheet.paste(logo.crop((at.a_w, 0, logo.width, logo.height)).transpose(Image.Transpose.ROTATE_90),
                    (0, at.b_y))
    wx0, wy0, wx1, wy1 = at.wheel
    wheel = scene.atlas.crop(WHEEL_BOX).convert('RGBa').resize((wx1 - wx0, wy1 - wy0), Image.LANCZOS)
    r, g, b, a = wheel.convert('RGBA').split()
    shade = lambda v: min(255, int(v * WHEEL_SHADE + 0.5))   # noqa: E731
    sheet.paste(Image.merge('RGBA', (r.point(shade), g.point(shade), b.point(shade), a)), (wx0, wy0))
    paint = scene.atlas.crop((0, 0, 256, 256)).convert('RGBa').resize((TEX, TEX), Image.LANCZOS)
    out = {}
    for name, im in (('atlas', sheet), ('paint', paint.convert('RGBA'))):
        im = im.copy()
        im.putalpha(im.getchannel('A').point(lambda v: 255 if v >= 128 else 0))
        im = banner_scene.dither(im, bits)
        # colour of the keyed-out texels: their neighbours' (bilinear sampling at an edge mixes them in)
        out[name] = _bleed(im)
    return out, logo.size, at


def _pixels(im):
    return list(im.get_flattened_data() if hasattr(im, 'get_flattened_data') else im.getdata())


def _bleed(im):
    """Transparent texels take the average colour of their opaque neighbours (a few rounds), so
    filtering at the colour key's edge does not pull in black."""
    w, h = im.size
    px = _pixels(im)
    for _ in range(4):
        nxt = px[:]
        changed = False
        for y in range(h):
            for x in range(w):
                if px[y * w + x][3]:
                    continue
                acc = [0, 0, 0, 0]
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                    xx, yy = x + dx, y + dy
                    if 0 <= xx < w and 0 <= yy < h:
                        c = px[yy * w + xx]
                        if c[3] or c[:3] != (0, 0, 0):
                            acc = [a + b for a, b in zip(acc, c[:3] + (1,))]
                if acc[3]:
                    nxt[y * w + x] = tuple(a // acc[3] for a in acc[:3]) + (0,)
                    changed = True
        px = nxt
        if not changed:
            break
    out = Image.new('RGBA', im.size)
    out.putdata(px)
    return out


def tex_texel(atlas, kind, u, v):
    """The game atlas's texel position (u, v) -> (texture, texel position in it): the paint page or the
    atlas's wheel slot."""
    if kind == 'paint':
        return 'paint', (u * TEX / 256.0, v * TEX / 256.0)
    x0, y0, x1, y1 = WHEEL_BOX
    sx0, sy0, sx1, sy1 = atlas.wheel
    return 'atlas', (sx0 + (u - x0) / (x1 - x0) * (sx1 - sx0), sy0 + (v - y0) / (y1 - y0) * (sy1 - sy0))


def logo_point(logo_quad, logo_size, x, y):
    """A point of the logo picture (pixels from its top left) -> banner space, on the logo plane."""
    x0, y0, x1, y1 = logo_quad
    return (x0 + (x1 - x0) * x / logo_size[0], y0 + (y1 - y0) * y / logo_size[1], LOGO_Z)


# --- the glTF object model ----------------------------------------------------------------------------------
def build_gltf(bike, tex, atlas, logo_quad, center):
    """The scene as a glTF object model, laid out like the hardware-tested ClouDS Music banner: an empty
    COMMON root node; under it the logo node "name" (first) and an empty, unanimated "world" node at
    the bike's place; under "world" one rigid mesh node per texture ("body": the paint page,
    "wheels": the wheel page), the nodes the animation turns. One mesh and one material per node, so
    every SOBJ mesh has its own name and bone. Two materials and textures, as v3: mt_logo (LogoWheel: the
    logo and the wheels) and mt_paint (BikePaint)."""
    g = GltfShim()
    mats = {}
    for name, tname, mname in (('atlas', 'LogoWheel', 'mt_logo'), ('paint', 'BikePaint', 'mt_paint')):
        index = g.texture(tname, tex[name])
        g.model.materials.append(G(
            name=mname, alphaMode='MASK', alphaCutoff=0.5, doubleSided=True,
            pbrMetallicRoughness=G(baseColorTexture=G(index=index, texCoord=0), roughnessFactor=1.0,
                                   metallicFactor=0.0)))
        mats[name] = len(g.model.materials) - 1

    def node(name, children=None, mesh=None, translation=None):
        g.model.nodes.append(G(name=name, mesh=mesh, children=children,
                               translation=list(translation) if translation else None))
        return len(g.model.nodes) - 1

    def mesh_node(name, material, pos, nrm, uv):
        attrs = G(POSITION=g.accessor('3f', 'VEC3', pos), NORMAL=g.accessor('3f', 'VEC3', nrm),
                  TEXCOORD_0=g.accessor('2f', 'VEC2', uv))
        prim = G(attributes=attrs, indices=g.accessor('H', 'SCALAR', list(range(len(pos)))),
                 material=mats[material], mode=4)
        g.model.meshes.append(G(name=name, primitives=[prim]))
        return node(name, mesh=len(g.model.meshes) - 1)

    # the logo: a quad a piece, facing the camera, texel corners on pixel corners
    pos, uv = [], []
    for (bx0, by0, bx1, by1), texels in atlas.logo_quads():
        pts = [logo_point(logo_quad, atlas.logo_size, x, y)
               for x, y in ((bx0, by0), (bx0, by1), (bx1, by1), (bx1, by0))]
        for i in (0, 1, 2, 0, 2, 3):                           # counter-clockwise seen from the camera
            pos.append(pts[i])
            uv.append((texels[i][0] / TEX, texels[i][1] / TEX))
    logo = mesh_node('name', 'atlas', pos, [(0.0, 0.0, 1.0)] * len(pos), uv)

    parts = []
    for name, kind in BIKE_NODES:
        pos, nrm, uv, texture = [], [], [], None
        for pts, uvs, normals, k in bike.tris:
            if k != kind:
                continue
            pos += pts
            nrm += normals
            for u, v in uvs:
                texture, (tu, tv) = tex_texel(atlas, kind, u, v)
                uv.append((tu / TEX, tv / TEX))
        if pos:
            parts.append(mesh_node(name, texture, pos, nrm, uv))
    if not parts:
        raise RuntimeError('no bike triangles')
    world = node('world', children=parts, translation=center)
    g.model.scenes[0].nodes.append(node('COMMON', children=[logo, world]))
    return g


def load_pycgfx(root):
    if not os.path.isfile(os.path.join(root, 'main.py')) or not os.path.isdir(os.path.join(root, 'cgfx')):
        raise FileNotFoundError(f'no pycgfx in {root}')
    if not hasattr(itertools, 'batched'):          # Python 3.11 (the build container); pycgfx uses it
        def batched(it, n):
            it = iter(it)
            while chunk := tuple(itertools.islice(it, n)):
                yield chunk
        itertools.batched = batched
    shim = types.ModuleType('gltflib')             # what the converter constructs of gltflib
    shim.GLTF = GltfShim
    shim.Sampler = shim.Material = shim.PBRMetallicRoughness = shim.Accessor = G
    sys.modules['gltflib'] = shim
    sys.path.insert(0, os.path.abspath(root))
    return importlib.import_module('main')


TEX_ALIGN = 128          # texture data offsets in the file (see write_cgfx)


def write_cgfx(cg):
    """pycgfx's write(), but with every texture's data at a multiple of TEX_ALIGN bytes from the start of
    the file. pycgfx aligns its IMAG blobs (vertex and index buffers, textures) to 16 only. Every banner
    that has loaded on a console has its texture data 128-aligned (v2 / v3 by luck, ClouDS Music,
    bannertool's flat template; Nintendo's tools align texture images to 128), both that froze the
    console had it at 48 / 96 mod 128 (v1, v4); the buffers are 16-aligned in all of them."""
    from collections import OrderedDict
    from cgfx.shared import StringTable

    textures = {StringTable.correct(cg.data.textures[n].pixel_based_image.data) for n in cg.data.textures}

    class AlignedImag(StringTable):
        def prepare(self, offset):
            self.offset = offset
            pos, table = 0, OrderedDict()
            for blob in self.table:                       # the order pycgfx added them in
                if blob in textures:
                    pos += -(offset + pos) % TEX_ALIGN
                table[blob] = pos
                pos += len(blob)
            self.table, self.total = table, pos
            self.padding = (-(offset + self.total) % 16) ^ 8   # pycgfx's tail padding
            self.total += self.padding
            return offset + self.total

        def write(self):
            out = bytearray()
            for blob, pos in self.table.items():
                out += b'\0' * (pos - len(out)) + blob
            return bytes(out) + b'\0' * (self.total - len(out))

    # pycgfx main.write(), with the IMAG table above
    strings, imag = StringTable(), AlignedImag()
    offset = cg.prepare(0, strings, imag)
    offset = strings.prepare(offset)
    cg.data.section_size = offset - cg.data.offset
    if not imag.empty():
        cg.header.nr_blocks = 2
        offset += 8                                       # the IMAG header
    offset = imag.prepare(offset)
    cg.header.file_size = offset
    data = cg.write(strings, imag) + strings.write()
    if not imag.empty():
        data += b'IMAG' + imag.size().to_bytes(4, 'little') + imag.write()
    if len(data) != offset:
        raise RuntimeError(f'CGFX writer: {len(data)} bytes written, {offset} laid out')
    return data


def _const_curve(value, frames):
    return _curve([(0, value), (frames, value)], frames)


def _curve(keys, frames):
    from cgfx.canm import FloatAnimationCurve, FloatSegment, InterpolationType, QuantizationType, \
        StepLinear64Key
    curve = FloatAnimationCurve()
    seg = FloatSegment()
    curve.segments.append(seg)
    curve.start_frame = seg.start_frame = 0
    curve.end_frame = seg.end_frame = frames
    seg.interpolation = InterpolationType.Linear
    seg.quantization = QuantizationType.StepLinear64
    for f, v in keys:
        seg.keys.append(StepLinear64Key(f, v))
    return curve


class Banner:
    """Everything of the banner: the scene, the layout, the textures (as stored), the CGFX."""
    def __init__(self, game_dir, bike_name=banner_scene.DEFAULT_BIKE):
        self.scene = banner_scene.build_scene(game_dir, bike_name)
        pages = banner_scene.bkf(game_dir, 'PAGES.BKF')
        self.tex, self.logo_size, self.atlas = textures(self.scene, pages)
        self.logo_quad, self.logo_box = layout(self.logo_size)
        length = BIKE_LENGTH
        while True:
            self.bike = Bike(self.scene, length)
            try:
                self.center = fit_bike(self.bike, self.logo_box)
                break
            except RuntimeError:
                if length < BIKE_LENGTH / 2:
                    raise
                length -= 0.25

    def cgfx(self, pycgfx_root):
        pyc = load_pycgfx(pycgfx_root)
        from cgfx import swizzler
        from cgfx.canm import CANM, CANMBoneTransform
        from cgfx.mtob import ColorFloat, FragmentLightingFlags
        from cgfx.primitives import VertexAttributeUsage
        from cgfx.shared import Vector3
        from cgfx.sobj import BillboardMode
        from cgfx.txob import TextureFormat

        gltf = build_gltf(self.bike, self.tex, self.atlas, self.logo_quad, self.center)
        cg = pyc.convert_gltf(gltf)
        model = cg.data.models['COMMON']
        if model is None:
            raise RuntimeError('no COMMON model')

        # textures as dithered here, in TEX_FORMAT (pycgfx makes RGBA4 of every picture, undithered)
        fmt = TextureFormat[TEX_FORMAT]
        for name, picture in gltf.pictures.items():
            txob = cg.data.textures[name]
            if txob is None:
                raise RuntimeError(f'no texture {name}')
            new = swizzler.to_txob(picture.transpose(Image.Transpose.FLIP_TOP_BOTTOM), fmt)
            txob.hw_format = new.hw_format
            txob.pixel_based_image.data = new.pixel_based_image.data

        # the logo faces the camera whatever the HOME Menu does with the view
        logo = model.skeleton.bones['name']
        if logo is None:
            raise RuntimeError('no logo bone')
        logo.billboard_mode = BillboardMode.YAxial

        # matte materials: no specular stage, no distribution lookup; emission (base) + the light's
        # diffuse term
        for name in model.materials:
            m = model.materials[name]
            m.material_color.constant[0] = ColorFloat(0, 0, 0, 1)
            stage = m.fragment_shader.texture_combiners[2]
            stage.src_rgb = 0xFFF
            stage.combine_rgb = 0
            m.fragment_shader.fragment_lighting.flags = FragmentLightingFlags(0)
            m.fragment_shader.fragment_lighting_table.distribution_0_sampler = None
            # the logo: emission 1 is its texture as it is; the diffuse term only matters if the
            # HOME Menu ignored emission (then 0.7 of it rather than black)
            e, d = (1.0, 1.0) if name == 'mt_logo' else (BIKE_EMISSION, BIKE_DIFFUSE)
            m.material_color.emission = ColorFloat(e, e, e, 1)
            m.material_color.ambient = ColorFloat(0, 0, 0, 1)
            m.material_color.diffuse = ColorFloat(d, d, d, 1)
        light = cg.data.lights['TheLight']
        if light is None:
            raise RuntimeError('no light')
        light.position_or_direction = Vector3(*_unit(LIGHT_DIRECTION))
        # (its ambient stays pycgfx's (1, 1, 1), as in v3 and ClouDS; the materials' ambient is 0)

        # rigid meshes, each bound to its bone by name; no skinning anywhere
        nodes = ('name',) + tuple(n for n, _ in BIKE_NODES)
        for mesh in model.meshes.data.contents:
            node = mesh.name.split('_')[0]
            if node not in nodes:
                raise RuntimeError(f'mesh {mesh.name} has no node')
            mesh.mesh_node_name = node
        names = [m.name for m in model.meshes.data.contents]
        if len(set(names)) != len(names):
            raise RuntimeError(f'mesh names not unique: {names}')
        if model.skeleton.bones['COMMON'] is None or model.skeleton.bones['world'] is None:
            raise RuntimeError('no COMMON / world bone')
        for shape in model.shapes.data.contents:
            for ps in shape.primitive_sets.data.contents:
                if ps.skinning_mode != 0:
                    raise RuntimeError(f'{shape.name}: skinning mode {ps.skinning_mode}')
            for attr in shape.vertex_attributes.data.contents:
                for s in (attr.vertex_streams.data.contents if hasattr(attr, 'vertex_streams') else (attr,)):
                    if s.usage in (VertexAttributeUsage.BoneIndex, VertexAttributeUsage.BoneWeight):
                        raise RuntimeError(f'{shape.name}: skin attributes')

        # the turn: an ordinary transform of each bike mesh node (all nine values; the y rotation going
        # once round; "world", their parent, holds the place), looping
        frames = TURN_SECONDS * 60
        anim = CANM()
        anim.name = 'COMMON'
        anim.target_animation_group_name = 'SkeletalAnimation'
        anim.frame_size = frames
        anim.looping = True
        steps = 24
        for name, _ in BIKE_NODES:
            if model.skeleton.bones[name] is None:
                continue
            bone = CANMBoneTransform()
            bone.bone_path = name
            bone.scale_x, bone.scale_y, bone.scale_z = (_const_curve(1.0, frames) for _ in range(3))
            bone.rot_x, bone.rot_z = _const_curve(0.0, frames), _const_curve(0.0, frames)
            bone.rot_y = _curve([(frames * k / steps, -2 * math.pi * k / steps) for k in range(steps + 1)],
                                frames)
            bone.pos_x, bone.pos_y, bone.pos_z = (_const_curve(0.0, frames) for _ in range(3))
            anim.member_animations_data.add(bone.bone_path, bone)
        cg.data.skeletal_animations.add(anim.name, anim)

        data = write_cgfx(cg)
        if len(data) > MAX_CGFX:
            raise RuntimeError(f'CGFX too large ({len(data)} bytes, at most {MAX_CGFX})')
        # only a structure that has loaded on a console (cgfx_dump.PROVEN); else no 3D banner
        import cgfx_dump
        deviations = cgfx_dump.proven(data)
        if deviations:
            raise RuntimeError('not the hardware-proven structure: ' + '; '.join(deviations))
        return data

    # --- preview ------------------------------------------------------------------------------------------
    def preview(self, yaw_deg, background=None, ss=3):
        """The top screen as the HOME Menu should draw the banner at one point of the turn: the stored
        (dithered) textures, bilinear (the one sampler, as v3), the lighting above per vertex (the GPU's
        is per pixel; mt_logo, the logo and the wheels, at 1: emission 1), back faces culled with the
        normals of the visible side (what pycgfx's double-sided copies do), and the rows outside the
        visible area and the hints greyed."""
        W, H = SCREEN
        bg = background.convert('RGB').resize(SCREEN) if background else banner_scene.backdrop(W, H)
        tris = []
        for (bx0, by0, bx1, by1), texels in self.atlas.logo_quads():
            ql = [logo_point(self.logo_quad, self.logo_size, x, y)
                  for x, y in ((bx0, by0), (bx0, by1), (bx1, by1), (bx1, by0))]
            for a, b, c in ((0, 1, 2), (0, 2, 3)):
                tris.append(([project(ql[i]) for i in (a, b, c)], [texels[i] for i in (a, b, c)], [1.0] * 3,
                             'atlas'))
        yaw = math.radians(yaw_deg)
        light = _unit(LIGHT_DIRECTION)
        to_light = tuple(-c for c in light)
        cx, cy, cz = self.center
        for pts, uvs, normals, kind in self.bike.tris:
            wp = [turn(q, yaw) for q in pts]
            wp = [(q[0] + cx, q[1] + cy, q[2] + cz) for q in wp]
            face = _cross(_sub(wp[1], wp[0]), _sub(wp[2], wp[0]))
            sign = 1.0 if _dot(face, _sub(CAMERA, wp[0])) > 0 else -1.0
            shade = []
            for n in normals:
                n = turn(n, yaw)
                shade.append(1.0 if kind == 'wheel' else
                             min(1.0, BIKE_EMISSION + BIKE_DIFFUSE * max(0.0, sign * _dot(n, to_light))))
            texels = [tex_texel(self.atlas, kind, u, v) for u, v in uvs]
            tris.append(([project(q) for q in wp], [t for _, t in texels], shade, texels[0][0]))
        im = _rasterize(tris, self.tex, bg, ss)
        # what the HOME Menu covers
        px = im.load()
        for y in range(H):
            for x in range(W):
                if (y < VISIBLE_ROWS[0] or y > VISIBLE_ROWS[1]
                        or (y >= HINTS[2] and not HINTS[0] <= x < HINTS[1])):
                    r, g, b = px[x, y]
                    px[x, y] = ((r + 2 * 200) // 3, (g + 2 * 200) // 3, (b + 2 * 205) // 3)
        return im


def _rasterize(tris, pics, bg, ss):
    """tris: (screen points (x, y, distance), texel uvs, vertex shades, texture); perspective-correct
    texturing, z-buffer, alpha test, bilinear (clamped)."""
    W, H = bg.width * ss, bg.height * ss
    zb = [math.inf] * (W * H)
    out = _pixels(bg.resize((W, H), Image.NEAREST))
    loaded = {k: (p.load(), p.width, p.height) for k, p in pics.items()}
    for pts, uvs, shades, kind in tris:
        tex, tw, th = loaded[kind]
        (x0, y0, d0), (x1, y1, d1), (x2, y2, d2) = [(p[0] * ss, p[1] * ss, p[2]) for p in pts]
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if abs(area) < 1e-9:
            continue
        iw = (1 / d0, 1 / d1, 1 / d2)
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
                p0, p1, p2 = w0 * iw[0], w1 * iw[1], w2 * iw[2]
                s = p0 + p1 + p2
                z = 1 / s
                i = y * W + x
                if z >= zb[i]:
                    continue
                u = (p0 * uvs[0][0] + p1 * uvs[1][0] + p2 * uvs[2][0]) / s
                v = (p0 * uvs[0][1] + p1 * uvs[1][1] + p2 * uvs[2][1]) / s
                c = _bilinear(tex, tw, th, u - 0.5, v - 0.5)
                if c[3] < 128:
                    continue
                zb[i] = z
                sh = (p0 * shades[0] + p1 * shades[1] + p2 * shades[2]) / s
                out[i] = tuple(int(ch * sh + 0.5) for ch in c[:3])
    im = Image.new('RGB', (W, H))
    im.putdata(out)
    return im.resize(bg.size, Image.BOX)


def _bilinear(tex, tw, th, u, v):
    x0, y0 = math.floor(u), math.floor(v)
    fx, fy = u - x0, v - y0
    acc = [0.0] * 4
    for dx, dy, w in ((0, 0, (1 - fx) * (1 - fy)), (1, 0, fx * (1 - fy)), (0, 1, (1 - fx) * fy), (1, 1, fx * fy)):
        c = tex[min(tw - 1, max(0, x0 + dx)), min(th - 1, max(0, y0 + dy))]
        for k in range(4):
            acc[k] += c[k] * w
    return acc


PREVIEW_YAWS = (0, -50, -90, -150)


def preview_sheet(banner, path, background=None):
    frames = [banner.preview(yaw, background) for yaw in PREVIEW_YAWS]
    sheet = Image.new('RGB', (frames[0].width * 2 + 4, frames[0].height * 2 + 4), (255, 255, 255))
    for i, im in enumerate(frames):
        sheet.paste(im, ((i % 2) * (im.width + 4), (i // 2) * (im.height + 4)))
    sheet.save(path)


def main():
    if len(sys.argv) not in (4, 5, 6):
        sys.exit(__doc__)
    root, game_dir, out = sys.argv[1:4]
    bike = sys.argv[4] if len(sys.argv) >= 5 and sys.argv[4] else banner_scene.DEFAULT_BIKE
    try:
        banner = Banner(game_dir, bike)
        data = banner.cgfx(root)
    except (banner_scene.GameDataError, OSError, ImportError, RuntimeError, ValueError, struct.error) as e:
        print(f'cgfx_banner: no 3D banner ({e})', file=sys.stderr)
        sys.exit(2)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, 'wb') as f:
        f.write(data)
    print(f'3D banner: {len(data)} bytes of CGFX, bike {bike}, logo {banner.logo_size[0]}x'
          f'{banner.logo_size[1]} px at rows {banner.logo_box[1]}-{banner.logo_box[3] - 1}, bike centre '
          f'y {banner.center[1]:.2f}, {banner.bike.length:g} long')
    if len(sys.argv) == 6:
        preview_sheet(banner, sys.argv[5])


if __name__ == '__main__':
    main()
