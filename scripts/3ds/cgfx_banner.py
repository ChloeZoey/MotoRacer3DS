r"""The 3D HOME Menu banner: a CGFX scene with the game's bike turning slowly under the game's title logo,
made from the player's own game files at build time (banner_scene.py; nothing of the game is in the
repository).

    python -I scripts/3ds/cgfx_banner.py <pycgfx dir> <game dir> <out.cgfx> [bike] [preview.png]

<pycgfx dir> is skyfloogle/pycgfx (MIT; a glTF -> CGFX converter written for HOME Menu banners), fetched
at a pinned commit by get_cia_tools.sh. Its converter reads a glTF document through the gltflib package;
instead of a glTF file and that package, this script hands it the same object model built in memory
(GltfShim: only the fields the converter reads). bannertool then packs the CGFX and the sound into the
banner (makebanner -ci), as it does with its own flat CGFX.

WARNING: this banner FROZE THE WHOLE CONSOLE on a New 3DS (2026-12-22, the first layout: a turning
"world" mesh bone with two meshes, two 256x256 textures) as soon as the title was highlighted, and
only a forced power-off got out of it. The cause is not known. The layout was then brought to the
structure of the one pycgfx banner known to work on hardware (ClouDS Music's banner.cgfx); that
version has never been on a console. Keep N3DS_BANNER=2d unless you can afford a hard power-off.

Scene, in the HOME Menu banner camera's space (pycgfx's banner-camera.gltf: at (0, 1, 44.786), looking
down -z, 30 degree vertical field of view, 5:3, so about 40 x 24 units at z = 0), the bones as in
ClouDS Music's banner: Scene root -> COMMON -> name, world -> body, wheels:
- "name": the title logo (ellipse, MOTO, RACER), its placement baked into the vertices, the bone at
  identity and a Y-axis billboard (as in ClouDS Music's and Nintendo's banners); a little in front of
  z = 0, so it comes out of the screen with the 3D slider up;
- "world": empty and still, at the bike's place;
- "body" / "wheels": the bike's triangles textured from the paint page / the wheel page, one mesh
  each, each turned about its vertical axis by the CANM (one turn in TURN_SECONDS, looping), rigid
  bone transforms (ordinary Transform members, as ClouDS Music's).
What the HOME Menu is known to need or to choke on (ClouDS Music's convert_banner_cgfx.py, the GBAtemp
3D banner guide, pycgfx): the model and the skeletal animation both named COMMON; rigid meshes only
(soft skinning froze the HOME Menu on hardware although Azahar drew it); each mesh's mesh_node_name
set; RGBA4 textures (RGBA8 is broken there), kept small here (TEX_SIZE); the CGFX at most 512 KiB;
matte materials (pycgfx's specular term washes the textures out). All of that is done and checked
here; scripts/3ds/cgfx_dump.py prints the result for a comparison with a known-good banner.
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

TURN_SECONDS = 12.0      # one full turn of the bike
BIKE_LENGTH = 15.5       # units (the view is ~40 wide at z = 0)
BIKE_CENTER = (0.0, -4.6, -1.0)
LOGO_WIDTH = 15.0
LOGO_CENTER = (0.0, 4.9, 2.5)    # below the HOME Menu status bar (the old 7.4 / 19 wide was cut off at the top)
MAX_CGFX = 0x80000       # the HOME Menu does not load a larger CGFX
TEX_SIZE = 128           # each texture (the proven banner's are 128x64 and 128x128)
BIKE_NODES = (('body', 0), ('wheels', 1))   # rigid mesh nodes of the bike: (name, atlas half)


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
        self.model.images.append(G(name=name, bufferView=self.view(buf.getvalue()), mimeType='image/png'))
        self.model.textures.append(G(source=len(self.model.images) - 1, sampler=0))
        return len(self.model.textures) - 1


def _normal(p):
    ax, ay, az = (p[1][i] - p[0][i] for i in range(3))
    bx, by, bz = (p[2][i] - p[0][i] for i in range(3))
    n = (ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx)
    ln = math.sqrt(sum(c * c for c in n)) or 1.0
    return tuple(c / ln for c in n)


def layout(scene):
    """(place(group, point) -> banner-space point for the logo / bone-local point for the bike)."""
    (bx0, bx1), (by0, by1), (bz0, bz1) = banner_scene.bounds(scene.tris, 'bike')
    bscale = BIKE_LENGTH / (bx1 - bx0)
    bc = ((bx0 + bx1) / 2, (by0 + by1) / 2, (bz0 + bz1) / 2)
    (lx0, lx1), (ly0, ly1), _ = banner_scene.bounds(scene.tris, 'logo')
    lscale = LOGO_WIDTH / (lx1 - lx0)
    lc = ((lx0 + lx1) / 2, (ly0 + ly1) / 2)

    def place(group, p):
        if group == 'bike':
            return tuple((p[i] - bc[i]) * bscale for i in range(3))
        return ((p[0] - lc[0]) * lscale + LOGO_CENTER[0], (p[1] - lc[1]) * lscale + LOGO_CENTER[1],
                p[2] * lscale * 0.02 + LOGO_CENTER[2])
    return place


def build_gltf(scene):
    """The scene as a glTF object model, laid out like the hardware-tested ClouDS Music banner: an empty
    COMMON root node; under it the logo node "name" (first) and an empty, unanimated "world" node at
    the bike's place; under "world" one rigid mesh node per material ("body": the paint page,
    "wheels": the wheel / logo page), the nodes the animation turns. One mesh and one material per
    node, so every SOBJ mesh has its own name and bone. Textures TEX_SIZE square (RGBA4)."""
    g = GltfShim()
    halves = [scene.atlas.crop((0, 0, 256, 256)), scene.atlas.crop((256, 0, 512, 256))]
    halves = [h.resize((TEX_SIZE, TEX_SIZE), banner_scene.Image.LANCZOS) for h in halves]
    tex = [g.texture('BikePaint', halves[0]), g.texture('LogoWheel', halves[1])]
    for k, name in enumerate(('mt_paint', 'mt_logo')):
        g.model.materials.append(G(
            name=name, alphaMode='MASK', alphaCutoff=0.5, doubleSided=True,
            pbrMetallicRoughness=G(baseColorTexture=G(index=tex[k], texCoord=0), roughnessFactor=1.0,
                                   metallicFactor=0.0)))
    place = layout(scene)

    def node(name, children=None, mesh=None, translation=None):
        g.model.nodes.append(G(name=name, mesh=mesh, children=children,
                               translation=list(translation) if translation else None))
        return len(g.model.nodes) - 1

    def mesh_node(name, group, half):
        pos, nrm, uv = [], [], []
        for pts, uvs, grp in scene.tris:
            if grp != group or ((uvs[0][0] + uvs[1][0] + uvs[2][0]) / 3 >= 256) != bool(half):
                continue
            p = [place(group, q) for q in pts]
            n = _normal(p)
            for q, (u, v) in zip(p, uvs):
                pos.append(q)
                nrm.append(n)
                uv.append(((u - 256 * half) / 256.0, v / 256.0))   # glTF: v from the top
        if not pos:
            return None
        attrs = G(POSITION=g.accessor('3f', 'VEC3', pos), NORMAL=g.accessor('3f', 'VEC3', nrm),
                  TEXCOORD_0=g.accessor('2f', 'VEC2', uv))
        prim = G(attributes=attrs, indices=g.accessor('H', 'SCALAR', list(range(len(pos)))),
                 material=half, mode=4)
        g.model.meshes.append(G(name=name, primitives=[prim]))
        return node(name, mesh=len(g.model.meshes) - 1)

    if any(grp == 'logo' and (uvs[0][0] + uvs[1][0] + uvs[2][0]) / 3 < 256 for _, uvs, grp in scene.tris):
        raise RuntimeError('the logo uses the paint page')
    logo = mesh_node('name', 'logo', 1)
    parts = [n for n in (mesh_node(nm, 'bike', half) for nm, half in BIKE_NODES) if n is not None]
    if logo is None or not parts:
        raise RuntimeError('no logo or no bike triangles')
    world = node('world', children=parts, translation=BIKE_CENTER)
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
    from cgfx.canm import FloatAnimationCurve, FloatSegment, InterpolationType, QuantizationType, \
        StepLinear64Key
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


def build_cgfx(pycgfx_root, game_dir, bike=banner_scene.DEFAULT_BIKE):
    pyc = load_pycgfx(pycgfx_root)
    from cgfx.canm import CANM, CANMBoneTransform
    from cgfx.mtob import ColorFloat, FragmentLightingFlags
    from cgfx.primitives import VertexAttributeUsage
    from cgfx.sobj import BillboardMode

    scene = banner_scene.build_scene(game_dir, bike)
    cg = pyc.convert_gltf(build_gltf(scene))
    model = cg.data.models['COMMON']
    if model is None:
        raise RuntimeError('no COMMON model')

    # the logo faces the camera whatever the HOME Menu does with the view
    logo = model.skeleton.bones['name']
    if logo is None:
        raise RuntimeError('no logo bone')
    logo.billboard_mode = BillboardMode.YAxial

    # matte materials: no specular stage, no distribution lookup; the light's diffuse term stays
    for name in model.materials:
        m = model.materials[name]
        m.material_color.constant[0] = ColorFloat(0, 0, 0, 1)
        stage = m.fragment_shader.texture_combiners[2]
        stage.src_rgb = 0xFFF
        stage.combine_rgb = 0
        m.fragment_shader.fragment_lighting.flags = FragmentLightingFlags(0)
        m.fragment_shader.fragment_lighting_table.distribution_0_sampler = None

    # rigid meshes, each bound to its bone by name; no skinning anywhere
    for mesh in model.meshes.data.contents:
        node = mesh.name.split('_')[0]
        if node not in ('name',) + tuple(n for n, _ in BIKE_NODES):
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
    return data, scene


def preview(scene, yaw_deg, w=400, h=240):
    """The banner as the HOME Menu camera should see it at one point of the turn (a software render;
    flat textures, no lighting)."""
    place = layout(scene)
    a = math.radians(yaw_deg)
    cam = (0.0, 1.0, 44.786)
    f = (h / 2) / math.tan(math.radians(15))
    tris = []
    for pts, uvs, grp in scene.tris:
        out = []
        for p in pts:
            q = place(grp, p)
            if grp == 'bike':
                x, y, z = q
                x, z = x * math.cos(a) + z * math.sin(a), -x * math.sin(a) + z * math.cos(a)
                q = (x + BIKE_CENTER[0], y + BIKE_CENTER[1], z + BIKE_CENTER[2])
            d = cam[2] - q[2]
            out.append((w / 2 + (q[0] - cam[0]) * f / d, h / 2 - (q[1] - cam[1]) * f / d, d))
        tris.append((out, uvs))
    return banner_scene.rasterize(tris, scene.atlas, (w, h), banner_scene.backdrop(w, h), ss=2)


def main():
    if len(sys.argv) not in (4, 5, 6):
        sys.exit(__doc__)
    root, game_dir, out = sys.argv[1:4]
    bike = sys.argv[4] if len(sys.argv) >= 5 and sys.argv[4] else banner_scene.DEFAULT_BIKE
    try:
        data, scene = build_cgfx(root, game_dir, bike)
    except (banner_scene.GameDataError, OSError, ImportError, RuntimeError, ValueError, struct.error) as e:
        print(f'cgfx_banner: no 3D banner ({e})', file=sys.stderr)
        sys.exit(2)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, 'wb') as f:
        f.write(data)
    print(f'3D banner: {len(data)} bytes of CGFX, bike {bike}')
    if len(sys.argv) == 6:
        frames = [preview(scene, yaw) for yaw in (0, -35, -90, -150)]
        sheet = banner_scene.Image.new('RGB', (frames[0].width * 2, frames[0].height * 2))
        for i, im in enumerate(frames):
            sheet.paste(im, ((i % 2) * im.width, (i // 2) * im.height))
        sheet.save(sys.argv[5])


if __name__ == '__main__':
    main()
