r"""Prints the structure of a CGFX (a HOME Menu banner model) as text, to compare banners.

    python -I scripts/3ds/cgfx_dump.py <file.cgfx | banner.bnr | file.cia> [--full | --proven]

A .bnr / CBMD (or a .cia's ExeFS banner) is unpacked first (its common CGFX, LZ11). The layout follows
skyfloogle/pycgfx's cgfx.hexpat (EveryFileExplorer / Ohana3DS): DATA's dictionaries, the models
(animation groups, meshes, materials, shapes with their primitive sets, index and vertex streams,
skeleton), the textures, LUTs, lights, environments and the animations (CANM members and curves).
Also checks what the HOME Menu cannot survive or what would read past a buffer: indices beyond the
vertex count, a stream whose size does not match its vertex count, skinning, textures over 256 px or
not RGBA4/ETC1, a CGFX over 512 KiB. Lines starting with "!" are such problems. A debugging tool:
nothing of a game goes into the repository, the input is a file you made.
--proven: only compares the structure with what has loaded on a console (PROVEN below) and exits 1
when it is outside that; cgfx_banner.py refuses (flat banner instead) any CGFX this rejects.
"""
import struct
import sys

FMT = {0x1400: ('b', 1), 0x1401: ('B', 1), 0x1402: ('h', 2), 0x1403: ('H', 2), 0x1406: ('f', 4),
       5120: ('b', 1), 5121: ('B', 1), 5122: ('h', 2), 5123: ('H', 2), 5126: ('f', 4)}
TEXFMT = ['RGBA8', 'RGB8', 'RGBA5551', 'RGB565', 'RGBA4', 'LA8', 'HILO8', 'L8', 'A8', 'LA4', 'L4', 'A4',
          'ETC1', 'ETC1A4']
BPP = [32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8]
USAGE = ['Position', 'Normal', 'Tangent', 'Color', 'Tex0', 'Tex1', 'Tex2', 'BoneIndex', 'BoneWeight']
BILLBOARD = ['Off', 'World', 'WorldViewpoint', 'Screen', 'ScreenViewpoint', 'YAxial', 'YAxialViewpoint']
QUANT = ['Hermite128', 'Hermite64', 'Hermite48', 'UnifiedHermite96', 'UnifiedHermite48',
         'UnifiedHermite32', 'StepLinear64', 'StepLinear32']
TRANSFORM = ['scale_x', 'scale_y', 'scale_z', 'rot_x', 'rot_y', 'rot_z', None, 'pos_x', 'pos_y', 'pos_z']


def lz11(d):
    size = d[1] | d[2] << 8 | d[3] << 16
    p = 4
    if size == 0:
        size = struct.unpack_from('<I', d, 4)[0]
        p = 8
    out = bytearray()
    while len(out) < size:
        flags = d[p]
        p += 1
        for bit in range(8):
            if len(out) >= size:
                break
            if flags & (0x80 >> bit):
                b0 = d[p]
                ind = b0 >> 4
                if ind == 0:
                    ln = (((b0 & 0xF) << 4) | (d[p + 1] >> 4)) + 0x11
                    disp = ((d[p + 1] & 0xF) << 8 | d[p + 2]) + 1
                    p += 3
                elif ind == 1:
                    ln = (((b0 & 0xF) << 12) | (d[p + 1] << 4) | (d[p + 2] >> 4)) + 0x111
                    disp = ((d[p + 2] & 0xF) << 8 | d[p + 3]) + 1
                    p += 4
                else:
                    ln = ind + 1
                    disp = ((b0 & 0xF) << 8 | d[p + 1]) + 1
                    p += 2
                for _ in range(ln):
                    out.append(out[-disp])
            else:
                out.append(d[p])
                p += 1
    return bytes(out)


def cia_banner(b):
    hs, _, _, cs, ts, tm, ms = struct.unpack_from('<IHHIIII', b, 0)
    al = lambda x: (x + 63) & ~63   # noqa: E731
    n = b[al(hs) + al(cs) + al(ts) + al(tm):]
    if n[0x100:0x104] != b'NCCH':
        raise ValueError('no NCCH in the CIA')
    exo = struct.unpack_from('<I', n, 0x1A0)[0]
    e = n[exo * 0x200:]
    for i in range(10):
        name = e[i * 16:i * 16 + 8].rstrip(b'\0')
        o, s = struct.unpack_from('<II', e, i * 16 + 8)
        if name == b'banner':
            return e[0x200 + o:0x200 + o + s]
    raise ValueError('no banner in the ExeFS')


def load(path):
    with open(path, 'rb') as f:
        b = f.read()
    if b[:4] != b'CBMD' and b[:4] != b'CGFX' and len(b) > 0x2000:
        b = cia_banner(b)
    if b[:4] == b'CBMD':
        off = struct.unpack_from('<I', b, 8)[0]
        b = lz11(b[off:])
    if b[:4] != b'CGFX':
        raise ValueError('not a CGFX')
    return b


class Dump:
    def __init__(self, b, full=False):
        self.b, self.full, self.out, self.problems = b, full, [], []
        # what proven() compares with the hardware-tested banners
        self.facts = {'models': [], 'textures': [], 'materials': [], 'meshes': 0, 'lights': [], 'bones': [],
                      'anims': {}}

    # --- reading ---------------------------------------------------------------------------------
    def u32(self, o): return struct.unpack_from('<I', self.b, o)[0]
    def s32(self, o): return struct.unpack_from('<i', self.b, o)[0]
    def u16(self, o): return struct.unpack_from('<H', self.b, o)[0]
    def f32(self, o): return struct.unpack_from('<f', self.b, o)[0]
    def fs(self, o, n): return struct.unpack_from('<%df' % n, self.b, o)

    def ptr(self, o):
        r = self.s32(o)
        return None if r == 0 else o + r

    def str(self, o):
        p = self.ptr(o)
        if p is None:
            return None
        e = self.b.index(b'\0', p)
        return self.b[p:e].decode('latin-1')

    def lst(self, o):
        """ListPtr: (count, address of the array)."""
        return self.u32(o), self.ptr(o + 4)

    def ptrs(self, o):
        n, a = self.lst(o)
        return [self.ptr(a + 4 * i) for i in range(n)] if a is not None else []

    def dict(self, o):
        """DictInfo -> [(name, address)] in the DICT's order."""
        n = self.u32(o)
        rel = self.s32(o + 4)
        if rel == 0:
            return []
        d = o + 4 + rel
        if self.b[d:d + 4] != b'DICT':
            self.bad(f'DICT expected at {d:#x}')
            return []
        if self.u32(d + 8) != n:
            self.bad(f'DICT at {d:#x}: {self.u32(d + 8)} entries, DictInfo says {n}')
        out = []
        for i in range(self.u32(d + 8)):
            e = d + 0x1C + 16 * i
            out.append((self.str(e + 8), self.ptr(e + 12)))
        return out

    # --- printing --------------------------------------------------------------------------------
    def p(self, depth, text):
        self.out.append('  ' * depth + text)

    def bad(self, text):
        self.problems.append(text)
        self.out.append('! ' + text)

    @staticmethod
    def f(v):
        return '(' + ', '.join(f'{x:.4g}' for x in v) + ')'

    # --- objects ---------------------------------------------------------------------------------
    def run(self):
        b = self.b
        hsize, rev, fsize, nblk = self.u16(6), self.u32(8), self.u32(12), self.u32(16)
        self.p(0, f'CGFX rev {rev:#x} header {hsize:#x} size {fsize} ({len(b)} read) blocks {nblk}')
        self.facts['size'] = fsize
        if fsize > 0x80000:
            self.bad(f'CGFX is {fsize} bytes (HOME Menu limit 0x80000)')
        d = hsize
        if b[d:d + 4] != b'DATA':
            self.bad('no DATA')
            return
        names = ['models', 'textures', 'luts', 'materials', 'shaders', 'cameras', 'lights', 'fogs',
                 'scenes', 'skeletal_anims', 'material_anims', 'visibility_anims', 'camera_anims',
                 'light_anims', 'emitters']
        sect = {}
        for i, nm in enumerate(names):
            sect[nm] = self.dict(d + 8 + 8 * i)
            self.p(1, f'DATA[{i}] {nm}: {[n for n, _ in sect[nm]]}')
        imag = b.find(b'IMAG', d + self.u32(d + 4))
        self.p(1, f'DATA size {self.u32(d + 4)}; IMAG at {imag:#x}' if imag >= 0 else '; no IMAG')
        self.facts['models'] = [n for n, _ in sect['models']]
        for kind in ('skeletal_anims', 'material_anims', 'visibility_anims', 'camera_anims', 'light_anims'):
            self.facts['anims'][kind] = [n for n, _ in sect[kind]]
        for n, a in sect['models']:
            self.model(n, a)
        for n, a in sect['textures']:
            self.texture(n, a)
        for n, a in sect['luts']:
            tables = self.dict(a + 0x18)
            self.p(1, f'LUTS {n}: tables {[t for t, _ in tables]}')
        for n, a in sect['shaders']:
            self.p(1, f'SHDR {n} type {self.u32(a):#x}')
        for n, a in sect['lights']:
            # pycgfx's CFLT: enabled +0xB4, type +0xB8, ambient / diffuse / specular0 / 1 as floats from
            # +0xBC, the same as bytes from +0xFC, direction +0x10C
            cols = [self.fs(a + 0xBC + 16 * i, 4) for i in range(2)]
            self.facts['lights'].append((n, self.u32(a), self.u32(a + 0xB8)))
            self.p(1, f'CFLT {n} type {self.u32(a):#x} enabled {self.u32(a + 0xB4)} light type '
                      f'{self.u32(a + 0xB8)} ambient {self.f(cols[0])} diffuse {self.f(cols[1])} '
                      f'direction {self.f(self.fs(a + 0x10C, 3))}')
        for n, a in sect['scenes']:
            cams = len(self.ptrs(a + 0x18))
            sets = self.ptrs(a + 0x20)
            lights = [[self.str(l + 4) for l in self.ptrs(s + 4)] for s in sets]
            self.p(1, f'CENV {n}: {cams} cameras, light sets {lights}')
        for kind in ('skeletal_anims', 'material_anims', 'visibility_anims'):
            for n, a in sect[kind]:
                self.canm(kind, n, a)

    def model(self, name, a):
        b = self.b
        typ = self.u32(a)
        self.p(1, f'CMDL {name} type {typ:#x} magic {b[a + 4:a + 8]} rev {self.u32(a + 8):#x} '
                  f'name {self.str(a + 0xC)!r} flags1 {self.u32(a + 0x18):#x} flags2 {self.u32(a + 0x1C):#x} '
                  f'children {self.u32(a + 0x20)}')
        self.p(2, f'scale {self.f(self.fs(a + 0x30, 3))} rot {self.f(self.fs(a + 0x3C, 3))} '
                  f'trans {self.f(self.fs(a + 0x48, 3))} flags3 {self.u32(a + 0xD4):#x} '
                  f'cull {self.u32(a + 0xD8)} layer {self.u32(a + 0xDC)}')
        for gname, g in self.dict(a + 0x28):
            members = self.dict(g + 0x10)
            nb, ba = self.lst(g + 0x18)
            blend = [self.u32(ba + 4 * i) for i in range(nb)] if ba else []
            self.p(2, f'anim group {gname}: type {self.u32(g):#x} flags {self.u32(g + 4)} '
                      f'member type {self.u32(g + 0xC)} blend ops {blend} timing {self.u32(g + 0x20)} '
                      f'members {len(members)}')
            for mname, m in members if self.full else members[:3]:
                ft = self.u32(m + 0x1C)
                tail = (f'parent {self.str(m + 0x28)!r} field {self.u32(m + 0x2C)}' if ft <= 5
                        else f'parent index {self.u32(m + 0x28)}')
                self.p(3, f'{mname!r}: obj {self.u32(m):#x} path {self.str(m + 4)!r} member '
                          f'{self.str(m + 8)!r} off {self.u32(m + 0x10)} size {self.u32(m + 0x14)} '
                          f'unk {self.u32(m + 0x18)} field type {ft} value {self.u32(m + 0x20)} {tail}')
        mats = self.dict(a + 0xBC)
        for mname, m in mats:
            self.material(mname, m)
        shapes = self.ptrs(a + 0xC4)
        self.facts['meshes'] += len(self.ptrs(a + 0xB4))
        for i, m in enumerate(self.ptrs(a + 0xB4)):
            self.p(2, f'mesh {i} {self.str(m + 0xC)!r}: type {self.u32(m):#x} shape {self.u32(m + 0x18)} '
                      f'material {self.u32(m + 0x1C)} visible {b[m + 0x24]} priority {b[m + 0x25]} '
                      f'node vis index {self.u16(m + 0x26)} node {self.str(m + 0x70)!r}')
            if self.u32(m + 0x18) >= len(shapes):
                self.bad(f'mesh {i}: shape index out of range')
            if self.u32(m + 0x1C) >= len(mats):
                self.bad(f'mesh {i}: material index out of range')
        for i, s in enumerate(shapes):
            self.shape(i, s)
        nodes = self.dict(a + 0xCC)
        self.p(2, f'mesh node visibilities: {[(n, self.u32(x + 4)) for n, x in nodes]}')
        if typ & 0x80:
            self.skeleton(self.ptr(a + 0xE0))

    def material(self, name, m):
        flags = self.u32(m + 0x18)
        self.p(2, f'MTOB {name}: type {self.u32(m):#x} flags {flags:#x} texcoord cfg {self.u32(m + 0x1C)} '
                  f'translucency {self.u32(m + 0x20)} cull {self.u32(m + 0x104 + 4)} '
                  f'used coords {self.u32(m + 0x168)}')
        cols = [self.fs(m + 0x24 + 16 * i, 4) for i in range(11)]
        fact = {'name': name, 'mappers': 0, 'shader': None, 'lighting': None}
        self.facts['materials'].append(fact)
        self.p(3, 'colours emi/amb/dif/spec0/spec1 ' + ' '.join(self.f(c) for c in cols[:5]) +
               ' const0 ' + self.f(cols[5]))
        self.p(3, f'depth flags {self.u32(m + 0x118):#x} blend mode {self.u32(m + 0x12C)}')
        for i in range(4):
            t = self.ptr(m + 0x274 + 4 * i)
            if t is None:
                continue
            fact['mappers'] += 1
            tx = self.ptr(t + 8)
            linked = self.str(tx + 0x18) if tx is not None and self.u32(tx) == 0x20000004 else None
            samp = self.ptr(t + 0xC)
            self.p(3, f'texture mapper {i}: type {self.u32(t):#x} txob type '
                      f'{self.u32(tx) if tx else 0:#x} -> {linked!r} sampler '
                      f'{self.u32(samp) if samp else 0:#x} min filter {self.u32(samp + 8) if samp else "-"} '
                      f'cmds {self.u32(t + 0x10):#x}/{self.u32(t + 0x14):#x} {self.u32(t + 0x18):#x}/'
                      f'{self.u32(t + 0x1C):#x}')
        sh = self.ptr(m + 0x284)
        if sh is not None:
            st = self.u32(sh)
            ref = self.str(sh + 0x18) if st == 0x80000001 else None
            fact['shader'] = ref
            self.p(3, f'shader: type {st:#x} name {self.str(sh + 0xC)!r} reference {ref!r}')
        else:
            self.bad(f'{name}: no shader')
        fsh = self.ptr(m + 0x288)
        if fsh is not None:
            fact['lighting'] = self.u32(fsh + 0x10)
            self.p(3, f'fragment lighting flags {self.u32(fsh + 0x10):#x} layer {self.u32(fsh + 0x14)} '
                      f'fresnel {self.u32(fsh + 0x18)} bump tex {self.u32(fsh + 0x1C)} mode '
                      f'{self.u32(fsh + 0x20)}')
            lt = self.ptr(fsh + 0x28)
            if lt is not None:
                samplers = [self.ptr(lt + 4 * i) for i in range(6)]
                self.p(3, 'lighting LUTs ' + str(['-' if s is None else
                       (self.str(self.ptr(s + 8) + 4), self.str(self.ptr(s + 8) + 8))
                       if self.ptr(s + 8) else 'empty' for s in samplers]))
            for i in range(6):
                c = fsh + 0x2C + 28 * i
                const, srgb, salpha, head, ops, crgb, calpha = struct.unpack_from('<IHHIIHH', self.b, c)
                self.p(3, f'tev {i}: src {srgb:03x}/{salpha:03x} ops {ops:06x} comb {crgb}/{calpha} '
                          f'const {const}')
            at = fsh + 0x2C + 28 * 6
            self.p(3, f'alpha test cmd {self.u32(at):#x}')
        self.p(3, f'shader program index {self.u32(m + 0x28C)} params {self.u32(m + 0x290)} '
                  f'light set {self.u32(m + 0x298)} fog {self.u32(m + 0x29C)}')

    def shape(self, i, s):
        self.p(2, f'shape {i} {self.str(s + 0xC)!r}: type {self.u32(s):#x} flags {self.u32(s + 0x18):#x} '
                  f'offset {self.f(self.fs(s + 0x20, 3))} base {self.u32(s + 0x34):#x}')
        obb = self.ptr(s + 0x1C)
        if obb is not None:
            self.p(3, f'OBB type {self.u32(obb):#x} centre {self.f(self.fs(obb + 4, 3))} '
                      f'size {self.f(self.fs(obb + 0x34, 3))}')
        nverts = None
        nprim, pa = self.u32(s + 0x2C), self.ptr(s + 0x30)
        nattr, aa = self.u32(s + 0x38), self.ptr(s + 0x3C)
        for k in range(nattr):
            va = self.ptr(aa + 4 * k)
            typ, usage, flags = self.u32(va), self.u32(va + 4), self.u32(va + 8)
            uname = USAGE[usage] if usage < len(USAGE) else str(usage)
            if typ == 0x40000001:
                size, data = self.lst(va + 0x14)
                fmt, ncomp, scale = self.u32(va + 0x24), self.u32(va + 0x28), self.f32(va + 0x2C)
                ch, sz = FMT.get(fmt, ('?', 0))
                n = size / (sz * ncomp) if sz and ncomp else 0
                self.p(3, f'stream {uname}: fmt {fmt:#x} x{ncomp} scale {scale} {size} bytes = '
                          f'{n:g} vertices, flags {flags} buffer {self.u32(va + 0xC)} loc '
                          f'{self.u32(va + 0x10):#x} offset {self.u32(va + 0x30)} at {data or 0:#x}')
                if data is not None:
                    self.facts.setdefault('buffers', []).append(data)
                if n != int(n):
                    self.bad(f'shape {i} {uname}: size not a whole number of vertices')
                if nverts is None:
                    nverts = int(n)
                elif nverts != int(n):
                    self.bad(f'shape {i} {uname}: {int(n)} vertices, the others {nverts}')
                if usage in (7, 8):
                    self.bad(f'shape {i}: skin attribute {uname}')
                if data is not None and ch == 'f':
                    vals = struct.unpack_from('<%df' % (size // 4), self.b, data)
                    comps = [vals[c::ncomp] for c in range(ncomp)]
                    self.p(4, 'range ' + ' '.join(f'[{min(c):.3g}, {max(c):.3g}]' for c in comps))
                    if any(v != v or abs(v) > 1e6 for v in vals):
                        self.bad(f'shape {i} {uname}: NaN / huge values')
            elif typ == 0x40000002:
                size, _ = self.lst(va + 0x14)
                self.p(3, f'interleaved {size} bytes, entry {self.u32(va + 0x24)}')
                for sv in self.ptrs(va + 0x28):
                    self.p(4, f'{USAGE[self.u32(sv + 4)] if self.u32(sv + 4) < 9 else self.u32(sv + 4)} fmt '
                              f'{self.u32(sv + 0x24):#x} x{self.u32(sv + 0x28)} scale {self.f32(sv + 0x2C)} '
                              f'offset {self.u32(sv + 0x30)}')
            elif typ == 0x80000000:
                n, fa = self.lst(va + 0x18)
                self.p(3, f'param {uname}: fmt {self.u32(va + 0xC):#x} x{self.u32(va + 0x10)} scale '
                          f'{self.f32(va + 0x14)} values {self.f(self.fs(fa, n)) if fa else ()}')
            else:
                self.bad(f'shape {i}: vertex attribute type {typ:#x}')
        for k in range(nprim):
            ps = self.ptr(pa + 4 * k)
            nb, ba = self.lst(ps)
            bones = [self.u32(ba + 4 * j) for j in range(nb)] if ba else []
            skin = self.u32(ps + 8)
            self.p(3, f'primitive set {k}: related bones {bones} skinning {skin}')
            if skin:
                self.bad(f'shape {i}: skinning mode {skin}')
            for pr in self.ptrs(ps + 0xC):
                nbo, boa = self.u32(pr + 8), self.ptr(pr + 0xC)
                bos = [self.u32(boa + 4 * j) for j in range(nbo)] if boa else []
                self.p(4, f'primitive: buffer objects {bos} flags {self.u32(pr + 0x10)}')
                for ix in self.ptrs(pr):
                    fmt, mode, vis = self.u32(ix), self.b[ix + 4], self.b[ix + 5]
                    size, data = self.lst(ix + 8)
                    ch, sz = FMT.get(fmt, ('?', 1))
                    count = size // sz
                    idx = struct.unpack_from(f'<{count}{ch}', self.b, data) if data and ch != '?' else ()
                    self.p(5, f'index stream fmt {fmt:#x} mode {mode} visible {vis} {count} indices '
                              f'({count / 3:g} triangles) range [{min(idx) if idx else "-"}, '
                              f'{max(idx) if idx else "-"}] buffer {self.u32(ix + 0x10)} loc '
                              f'{self.u32(ix + 0x14):#x} at {data or 0:#x}')
                    if data is not None:
                        self.facts.setdefault('buffers', []).append(data)
                    if fmt not in (0x1401, 0x1403, 5121, 5123):
                        self.bad(f'shape {i}: index format {fmt:#x}')
                    if count % 3:
                        self.bad(f'shape {i}: index count not a multiple of 3')
                    if idx and nverts is not None and max(idx) >= nverts:
                        self.bad(f'shape {i}: index {max(idx)} >= {nverts} vertices')

    def skeleton(self, s):
        bones = self.dict(s + 0x18)
        root = self.ptr(s + 0x20)
        self.p(2, f'skeleton {self.str(s + 0xC)!r}: type {self.u32(s):#x} {len(bones)} bones, root '
                  f'{self.str(root) if root else None!r} scaling {self.u32(s + 0x24)} flags {self.u32(s + 0x28)}')
        addr = {a: n for n, a in bones}
        for n, a in bones:
            rel = lambda o: addr.get(self.ptr(a + o), None if self.ptr(a + o) is None else '?')  # noqa: E731
            bb = self.u32(a + 0xD4)
            self.facts['bones'].append((n, rel(0x10), BILLBOARD[bb] if bb < 7 else bb))
            self.p(3, f'bone {n!r}: flags {self.u32(a + 4):#x} joint {self.s32(a + 8)} parent id '
                      f'{self.s32(a + 0xC)} parent {rel(0x10)!r} child {rel(0x14)!r} prev {rel(0x18)!r} '
                      f'next {rel(0x1C)!r} billboard {BILLBOARD[bb] if bb < 7 else bb}')
            self.p(4, f'S {self.f(self.fs(a + 0x20, 3))} R {self.f(self.fs(a + 0x2C, 3))} '
                      f'T {self.f(self.fs(a + 0x38, 3))}')
            if self.full:
                for nm, o in (('local', 0x44), ('world', 0x74), ('invbase', 0xA4)):
                    self.p(4, f'{nm} {self.f(self.fs(a + o, 12))}')

    def texture(self, name, t):
        typ = self.u32(t)
        if typ != 0x20000011:
            self.p(1, f'TXOB {name}: type {typ:#x}')
            return
        h, w, glf, glt, mips, _, loc, fmt = struct.unpack_from('<8I', self.b, t + 0x18)
        img = self.ptr(t + 0x38)
        size, data = self.lst(img + 8)
        fname = TEXFMT[fmt] if fmt < len(TEXFMT) else fmt
        self.facts['textures'].append((name, w, h, fname, size, data))
        self.p(1, f'TXOB {name}: {w}x{h} {fname} gl {glf:#x}/{glt:#x} mips {mips} loc {loc:#x} '
                  f'{size} bytes (image {self.u32(img + 4)}x{self.u32(img)}, bpp {self.u32(img + 0x14)}) '
                  f'at {data:#x}')
        if w > 256 or h > 256:
            self.bad(f'texture {name} larger than 256')
        if fmt == 0:
            self.bad(f'texture {name} is RGBA8 (broken on the HOME Menu)')
        want = w * h * BPP[fmt] // 8 if fmt < len(BPP) else size
        if mips == 1 and size != want:
            self.bad(f'texture {name}: {size} bytes, {want} expected')

    def canm(self, kind, name, a):
        loop, frames = self.u32(a + 0x10), self.f32(a + 0x14)
        members = self.dict(a + 0x18)
        self.p(1, f'CANM ({kind}) {name}: magic {self.b[a:a + 4]} rev {self.u32(a + 4):#x} target '
                  f'{self.str(a + 0xC)!r} loop {loop} frames {frames:g} members {len(members)}')
        for mname, m in members:
            flags, ptype = self.u32(m), self.u32(m + 0x10)
            self.p(2, f'{mname!r}: path {self.str(m + 4)!r} type {ptype} flags {flags:#x}')
            if ptype != 5:
                continue
            for k, field in enumerate(TRANSFORM):
                if field is None:
                    continue
                o = m + 0x14 + 4 * k
                bit = k
                if flags & (0x10000 << bit):
                    continue
                if flags & (0x40 << bit):
                    self.p(3, f'{field} = {self.f32(o):.4g}')
                    continue
                c = self.ptr(o)
                if c is None:
                    self.bad(f'{mname} {field}: no curve and not ignored')
                    continue
                self.curve(field, c, frames)

    def curve(self, field, c, frames):
        start, end = self.f32(c), self.f32(c + 4)
        pre, post, flags, nseg = self.b[c + 8], self.b[c + 9], self.u32(c + 0xC), self.u32(c + 0x10)
        segs = []
        for k in range(nseg):
            s = self.ptr(c + 0x14 + 4 * k)
            ss, se, sf = self.f32(s), self.f32(s + 4), self.u32(s + 8)
            if sf & 1:
                segs.append(f'[{ss:g}..{se:g} single {self.f32(s + 12):.4g}]')
                continue
            q = (sf >> 5) & 7
            n, speed = self.u32(s + 12), self.f32(s + 16)
            ko = s + 20 + (0 if q in (0, 3, 6) else 12)
            ksz = {0: 16, 3: 12, 6: 8}.get(q)
            keys = [self.fs(ko + ksz * j, 2) for j in range(n)] if ksz else []
            kt = ' '.join(f'{f:g}:{v:.3g}' for f, v in (keys if self.full or n <= 4 else
                                                         keys[:2] + [(float('nan'), 0)] + keys[-1:]))
            segs.append(f'[{ss:g}..{se:g} interp {(sf >> 2) & 7} {QUANT[q]} {n} keys speed {speed:.4g} {kt}]')
            if keys and (keys[0][0] > ss or keys[-1][0] < se):
                self.bad(f'{field}: keys {keys[0][0]}..{keys[-1][0]} do not cover the segment {ss}..{se}')
        self.p(3, f'{field}: {start:g}..{end:g} repeat {pre}/{post} flags {flags:#x} ' + ' '.join(segs))


# --- the hardware-proven structure ---------------------------------------------------------------------------
# What the HOME Menu has shown on a console without freezing: our banners v2 and v3 (owner's New 3DS,
# 2026-12-22) and ClouDS Music's banner.cgfx (same pycgfx). Anything outside it has either frozen the
# whole console (v1: two 256x256 textures; v4: a 256x128 texture, three textures, RGBA5551) or has never
# been on one. Values (colours, light direction, vertex positions, normals, uvs, curve keys) are not
# structure and are not checked here.
PROVEN = {
    'max_size': 0x80000,            # 3dbrew CBMD; ClouDS's is 338 KB, v3's 141 KB
    'models': ['COMMON'],
    'max_textures': 2,              # v3 2, ClouDS 2 (v4's 3 froze)
    'tex_formats': {'RGBA4'},       # every loaded banner (v4's RGBA5551 froze; RGBA8 is broken)
    'max_tex_side': 128,            # v3 128x128, ClouDS 128x64 + 128x128 (v1's 256x256, v4's 256x128 froze)
    'max_tex_bytes': 0x10000,       # v3 64 KiB, ClouDS 48 KiB (v4 104 KiB, v1 256 KiB froze)
    'tex_align': 128,               # texture data offset in the file: 0 mod 128 in every banner that loaded
                                    # (v2, v3, ClouDS, bannertool's flat one), 48 / 96 in both that froze
                                    # (v1, v4); vertex / index buffers are 16-aligned in all of them
    'max_materials': 4,             # v3 2, ClouDS 4 (2 of them untextured)
    'max_mappers': 1,               # one texture per material
    'max_meshes': 4,                # v3 3, ClouDS 4
    'shader': 'DefaultShader',
    'lighting_flags': 0,            # matte, no LUTs (as ClouDS's converter leaves them)
    'lights': 1,                    # pycgfx's TheLight, directional
    'bone_chain': [('Scene root', None), ('COMMON', 'Scene root'), ('name', 'COMMON'), ('world', 'COMMON')],
    'anims': {'skeletal_anims': ['COMMON'], 'material_anims': [], 'visibility_anims': [], 'camera_anims': [],
              'light_anims': []},
}


def proven(b):
    """[deviations of the CGFX bytes b from PROVEN, and the dump's own problems]; empty = proven form."""
    d = Dump(b)
    d.run()
    f, P = d.facts, PROVEN
    out = list(d.problems)
    if f.get('size', len(b)) > P['max_size']:
        out.append(f"CGFX {f['size']} bytes > {P['max_size']}")
    if f['models'] != P['models']:
        out.append(f"models {f['models']} (proven: {P['models']})")
    tex = f['textures']
    if len(tex) > P['max_textures']:
        out.append(f'{len(tex)} textures (proven: at most {P["max_textures"]})')
    for name, w, h, fmt, size, data in tex:
        if fmt not in P['tex_formats']:
            out.append(f'texture {name}: {fmt} (proven: {sorted(P["tex_formats"])})')
        if data % P['tex_align']:
            out.append(f'texture {name}: data at {data:#x}, not a multiple of {P["tex_align"]}')
        if max(w, h) > P['max_tex_side']:
            out.append(f'texture {name}: {w}x{h} (proven: at most {P["max_tex_side"]} a side)')
    total = sum(t[4] for t in tex)
    if total > P['max_tex_bytes']:
        out.append(f'{total} bytes of textures (proven: at most {P["max_tex_bytes"]})')
    mats = f['materials']
    if len(mats) > P['max_materials']:
        out.append(f'{len(mats)} materials (proven: at most {P["max_materials"]})')
    for m in mats:
        if m['mappers'] > P['max_mappers']:
            out.append(f"material {m['name']}: {m['mappers']} textures")
        if m['shader'] != P['shader']:
            out.append(f"material {m['name']}: shader {m['shader']!r}")
        if m['lighting'] != P['lighting_flags']:
            out.append(f"material {m['name']}: fragment lighting flags {m['lighting']}")
    if f['meshes'] > P['max_meshes']:
        out.append(f"{f['meshes']} meshes (proven: at most {P['max_meshes']})")
    if len(f['lights']) != P['lights'] or any(t[2] != 0 for t in f['lights']):
        out.append(f"lights {f['lights']} (proven: one directional)")
    parents = {n: p for n, p, _ in f['bones']}
    for n, p in P['bone_chain']:
        if n not in parents or parents[n] != p:
            out.append(f'bone {n!r}: parent {parents.get(n, "missing")!r} (proven: {p!r})')
    for n, p, bb in f['bones']:
        if bb not in ('Off', 'YAxial') or (bb == 'YAxial') != (n == 'name'):
            out.append(f'bone {n!r}: billboard {bb}')
    if f['anims'] != P['anims']:
        out.append(f"animations {f['anims']} (proven: {P['anims']})")
    return out


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if len(args) != 1:
        sys.exit(__doc__)
    b = load(args[0])
    if '--proven' in sys.argv:
        dev = proven(b)
        print('proven structure' if not dev else 'NOT the proven structure:\n  ' + '\n  '.join(dev))
        sys.exit(1 if dev else 0)
    d = Dump(b, '--full' in sys.argv)
    d.run()
    print('\n'.join(d.out))
    print(f'{len(d.problems)} problem(s)' + (': ' + '; '.join(d.problems) if d.problems else ''))


if __name__ == '__main__':
    main()
