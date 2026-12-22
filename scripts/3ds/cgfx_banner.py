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

WARNING: the first layout of this banner FROZE THE WHOLE CONSOLE on a New 3DS (2026-12-22: a turning
"world" mesh bone with two meshes, two 256x256 textures, a mono banner sound) as soon as the title was
highlighted; only a forced power-off got out of it. The layout was then brought to the structure of
the one pycgfx banner known to work on hardware (ClouDS Music's banner.cgfx); that one (v2, v3) loads
on the owner's New 3DS. Keep the structure below when changing the art.

Scene, in the HOME Menu banner camera's space (pycgfx's banner-camera.gltf: at (0, 1, 44.786), looking
down -z, 30 degree vertical field of view, 5:3, so about 40 x 24 units at z = 0; a hardware photo of v2
matched this projection to a pixel), the bones as in ClouDS Music's banner:
Scene root -> COMMON -> name, world -> body, wheels:
- "name": the title logo as one quad with its own texture, the whole logo drawn at the size it has on
  the screen (LOGO_PX wide, one texel per pixel, nearest sampling, edges on pixel boundaries), its
  placement baked into the vertices, the bone at identity and a Y-axis billboard (as in ClouDS Music's
  and Nintendo's banners); a little in front of z = 0, so it comes out of the screen with the 3D slider;
- "world": empty and still, at the bike's place (fit_bike: as low as the visible area allows);
- "body" / "wheels": the bike's triangles textured from the paint page / the wheel page, one mesh
  each, each turned about its vertical axis by the CANM (one turn in TURN_SECONDS, looping), rigid
  bone transforms (ordinary Transform members, as ClouDS Music's).
The visible area (measured on that photo): the HOME Menu draws the banner only on rows 29-234 of the
400x240 top screen, the status bar is above that, and the camera / Y and L+R hints cover the bottom
corners (x < 80 and x >= 320 from row 217). Everything is kept inside it with a margin, the bike at
every angle of its turn (end-on, its near end comes closer and lower).
Lighting (the HOME Menu's fragment lighting with this file's light "TheLight" and the material colours):
colour = texture x min(1, emission + diffuse x max(0, N.L)). The game's textures already carry their
shading, so the bike gets a high base (emission) and a gentle key light from the upper front left, with
smoothed normals (CREASE_DEGREES); the logo has emission 1 (its texture as it is).
What the HOME Menu is known to need or to choke on (ClouDS Music's convert_banner_cgfx.py, the GBAtemp
3D banner guide, pycgfx): the model and the skeletal animation both named COMMON; rigid meshes only
(soft skinning froze the HOME Menu on hardware although Azahar drew it); each mesh's mesh_node_name
set; textures at most 256 px and not RGBA8 (broken there); the CGFX at most 512 KiB; matte materials
(pycgfx's specular term washes the textures out). All of that is done and checked here;
scripts/3ds/cgfx_dump.py prints the result for a comparison with a known-good banner.
Exits with status 2 when something is missing (the caller then makes the flat banner).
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
LOGO_TEX = (256, 128)    # the logo picture (LOGO_PX wide) in its top left corner
PAINT_TEX = 128          # the bike's paint page, square (the game's is 256: little gain on the screen, and
                         # the banner that froze had two 256x256 textures; v3's 128 loads)
WHEEL_TEX = 64           # the part of the wheel page the bike uses
TEX_FORMAT = 'RGBA5551'  # 5 bits a colour (RGBA4 has 4) and the 1-bit colour key; dithered
BIKE_NODES = (('body', 'paint'), ('wheels', 'wheel'))   # rigid mesh nodes of the bike: (name, texture)
WHEEL_BOX = (256 + 136, 154, 512, 256)      # banner_scene's atlas: where the wheel page's part is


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
                       samplers=[G(magFilter=9729, minFilter=9729, wrapS=33071, wrapT=33071),
                                 G(magFilter=9728, minFilter=9728, wrapS=33071, wrapT=33071)],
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

    def texture(self, name, image, nearest=False):
        buf = io.BytesIO()
        image.save(buf, 'PNG')
        self.pictures[name] = image
        self.model.images.append(G(name=name, bufferView=self.view(buf.getvalue()), mimeType='image/png'))
        self.model.textures.append(G(source=len(self.model.images) - 1, sampler=1 if nearest else 0))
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
def textures(scene, pages):
    """{'logo': (picture, nearest), 'paint': ..., 'wheel': ...}, dithered to TEX_FORMAT; and the logo's size."""
    bits = {'RGBA5551': 5, 'RGBA4': 4}[TEX_FORMAT]
    logo, _ = banner_scene.logo_picture(pages, LOGO_PX)
    if logo.width > LOGO_TEX[0] or logo.height > LOGO_TEX[1]:
        raise RuntimeError(f'logo {logo.size} larger than its texture {LOGO_TEX}')
    sheet = Image.new('RGBA', LOGO_TEX, (0, 0, 0, 0))
    sheet.paste(logo, (0, 0))
    paint = scene.atlas.crop((0, 0, 256, 256))
    if PAINT_TEX != 256:
        paint = paint.convert('RGBa').resize((PAINT_TEX, PAINT_TEX), Image.LANCZOS).convert('RGBA')
    wheel = scene.atlas.crop(WHEEL_BOX).convert('RGBa').resize((WHEEL_TEX, WHEEL_TEX), Image.LANCZOS)
    wheel = wheel.convert('RGBA')
    out = {}
    for name, im, nearest in (('logo', sheet, True), ('paint', paint, False), ('wheel', wheel, False)):
        im = im.copy()
        im.putalpha(im.getchannel('A').point(lambda v: 255 if v >= 128 else 0))
        im = banner_scene.dither(im, bits)
        # colour of the keyed-out texels: their neighbours' (bilinear sampling at an edge mixes them in)
        out[name] = (_bleed(im), nearest)
    return out, logo.size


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


def tex_uv(kind, u, v):
    """Atlas texel position -> glTF uv (v from the top) of that texture."""
    if kind == 'paint':
        return u / 256.0, v / 256.0
    x0, y0, x1, y1 = WHEEL_BOX
    return (u - x0) / (x1 - x0), (v - y0) / (y1 - y0)


# --- the glTF object model ----------------------------------------------------------------------------------
def build_gltf(bike, tex, logo_quad, logo_size, center):
    """The scene as a glTF object model, laid out like the hardware-tested ClouDS Music banner: an empty
    COMMON root node; under it the logo node "name" (first) and an empty, unanimated "world" node at
    the bike's place; under "world" one rigid mesh node per texture ("body": the paint page,
    "wheels": the wheel page), the nodes the animation turns. One mesh and one material per node, so
    every SOBJ mesh has its own name and bone."""
    g = GltfShim()
    mats = {}
    for name in ('logo', 'paint', 'wheel'):
        picture, nearest = tex[name]
        index = g.texture({'logo': 'Logo', 'paint': 'BikePaint', 'wheel': 'BikeWheel'}[name], picture, nearest)
        g.model.materials.append(G(
            name='mt_' + name, alphaMode='MASK', alphaCutoff=0.5, doubleSided=True,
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

    # the logo: one quad facing the camera, texel corners on pixel corners
    x0, y0, x1, y1 = logo_quad
    tw, th = LOGO_TEX
    u1, v1 = logo_size[0] / tw, logo_size[1] / th
    corners = [((x0, y0, LOGO_Z), (0.0, 0.0)), ((x0, y1, LOGO_Z), (0.0, v1)),
               ((x1, y1, LOGO_Z), (u1, v1)), ((x1, y0, LOGO_Z), (u1, 0.0))]
    quad = [corners[i] for i in (0, 1, 2, 0, 2, 3)]          # counter-clockwise seen from the camera
    logo = mesh_node('name', 'logo', [p for p, _ in quad], [(0.0, 0.0, 1.0)] * 6, [t for _, t in quad])

    parts = []
    for name, kind in BIKE_NODES:
        pos, nrm, uv = [], [], []
        for pts, uvs, normals, k in bike.tris:
            if k != kind:
                continue
            pos += pts
            nrm += normals
            uv += [tex_uv(kind, u, v) for u, v in uvs]
        if pos:
            parts.append(mesh_node(name, kind, pos, nrm, uv))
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
        self.tex, self.logo_size = textures(self.scene, pages)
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

        gltf = build_gltf(self.bike, self.tex, self.logo_quad, self.logo_size, self.center)
        cg = pyc.convert_gltf(gltf)
        model = cg.data.models['COMMON']
        if model is None:
            raise RuntimeError('no COMMON model')

        # textures as dithered here, in TEX_FORMAT (pycgfx makes RGBA4 of every picture)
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
        light.ambient = ColorFloat(0, 0, 0, 1)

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

        data = pyc.write(cg)
        if len(data) > MAX_CGFX:
            raise RuntimeError(f'CGFX too large ({len(data)} bytes, at most {MAX_CGFX})')
        return data

    # --- preview ------------------------------------------------------------------------------------------
    def preview(self, yaw_deg, background=None, ss=3):
        """The top screen as the HOME Menu should draw the banner at one point of the turn: the stored
        (dithered) textures, bilinear for the bike and nearest for the logo, the lighting above per
        vertex (the GPU's is per pixel), back faces culled with the normals of the visible side (what
        pycgfx's double-sided copies do), and the rows outside the visible area and the hints greyed."""
        W, H = SCREEN
        bg = background.convert('RGB').resize(SCREEN) if background else banner_scene.backdrop(W, H)
        tris = []
        lx0, ly0, lx1, ly1 = self.logo_quad
        u1, v1 = self.logo_size
        ql = [(lx0, ly0), (lx0, ly1), (lx1, ly1), (lx1, ly0)]
        tl = [(0, 0), (0, v1), (u1, v1), (u1, 0)]
        for a, b, c in ((0, 1, 2), (0, 2, 3)):
            pts = [project((ql[i][0], ql[i][1], LOGO_Z)) for i in (a, b, c)]
            tris.append((pts, [tl[i] for i in (a, b, c)], [1.0] * 3, 'logo'))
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
                shade.append(min(1.0, BIKE_EMISSION + BIKE_DIFFUSE * max(0.0, sign * _dot(n, to_light))))
            sx = self.tex[kind][0].width / (256 if kind == 'paint' else WHEEL_BOX[2] - WHEEL_BOX[0])
            sy = self.tex[kind][0].height / (256 if kind == 'paint' else WHEEL_BOX[3] - WHEEL_BOX[1])
            ox, oy = (0, 0) if kind == 'paint' else WHEEL_BOX[:2]
            tris.append(([project(q) for q in wp], [((u - ox) * sx, (v - oy) * sy) for u, v in uvs], shade,
                         kind))
        im = _rasterize(tris, {k: v[0] for k, v in self.tex.items()}, bg, ss)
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
    texturing, z-buffer, alpha test; the logo nearest, the bike bilinear (clamped)."""
    W, H = bg.width * ss, bg.height * ss
    zb = [math.inf] * (W * H)
    out = _pixels(bg.resize((W, H), Image.NEAREST))
    loaded = {k: (p.load(), p.width, p.height) for k, p in pics.items()}
    for pts, uvs, shades, kind in tris:
        tex, tw, th = loaded[kind]
        nearest = kind == 'logo'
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
                if nearest:
                    c = tex[min(tw - 1, max(0, int(u))), min(th - 1, max(0, int(v)))]
                else:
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
