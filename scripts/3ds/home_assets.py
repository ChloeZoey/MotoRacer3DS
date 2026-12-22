r"""3DS HOME Menu icon, banner and banner sound made from the player's own game files (nothing of the
game is in the repository).

    python -I scripts/3ds/home_assets.py icon   <game dir> <out.png>    48x48 icon (the SMDH of the .3dsx / .cia)
    python -I scripts/3ds/home_assets.py banner <game dir> <out.png> [art]
                                                     256x128 banner picture (the .cia's flat banner);
                                                     art: bike (default: the title logo and a bike, see
                                                     banner_scene.py; bike=<speed|ktm|ktmpkt|speedpkt>)
                                                     or plain (the game icon on a dark band)
    python -I scripts/3ds/home_assets.py sound  <game dir> <out.wav> [sample]
                                                     a voice line of the game's announcer, as a WAV
    python -I scripts/3ds/home_assets.py sounds <game dir>              lists the samples of data/SFX.BKF

The icon (and the plain banner) is the icon inside game.EXE, the one Windows shows for the game (the "M"
on a checkered ellipse; read with pefile); without it Motoracer.ico (the same drawing), then the GOG
installer's goggame-*.ico. The sound is a sample of the game's sound bank data/SFX.BKF, as the
game stored it (see bkf_samples); [sample] is its index in the bank or its name (LETSGO, VOICES\GO,
16_BITS\VOICES\MENU\LETSGO.WAV, ...; the 16-bit copy is preferred), default DEFAULT_SOUND.
Exits with status 2 when the game folder has no icon / no such sample: the caller then builds without
it (the 3DS shows a default icon; the banner stays silent).
"""
import glob
import io
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))    # -I leaves the script's folder out

from PIL import Image, ImageDraw

# "Let's go!" (1.3 s, 11025 Hz 16-bit mono), the announcer's line when a race is chosen
DEFAULT_SOUND = r'16_BITS\VOICES\MENU\LETSGO.WAV'


def content(im):
    """im cropped to its visible part."""
    box = im.getchannel('A').getbbox()
    return im.crop(box) if box else im


def exe_icon(path):
    """The best image of an EXE's own icon (RT_GROUP_ICON / RT_ICON resources), as RGBA, or None: the
    one whose drawing (the visible part) is largest, then the one with the most colours. game.EXE's
    48 px image is its 32 px drawing (32x20) on a bigger, mostly empty canvas with 76 colours; the
    32 px image has the same drawing in 210 colours, so that one is taken. Needs pefile (the
    recompiler's Python has it)."""
    try:
        import pefile
    except ImportError:
        return None
    try:
        pe = pefile.PE(path, fast_load=True)
        pe.parse_data_directories([pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_RESOURCE']])
    except (OSError, pefile.PEFormatError):
        return None
    icons, groups = {}, []
    res = getattr(pe, 'DIRECTORY_ENTRY_RESOURCE', None)
    for rtype in res.entries if res else []:
        if rtype.id not in (3, 14):          # RT_ICON, RT_GROUP_ICON
            continue
        for entry in rtype.directory.entries:
            for lang in entry.directory.entries:
                data = pe.get_data(lang.data.struct.OffsetToData, lang.data.struct.Size)
                if rtype.id == 3:
                    icons.setdefault(entry.id, data)
                else:
                    groups.append(data)
    best = None
    for g in groups[:1]:                      # the first group is the one Windows shows
        for i in range(struct.unpack_from('<H', g, 4)[0]):
            w, h, colours, res, planes, bpp, size, iid = struct.unpack_from('<BBBBHHIH', g, 6 + 14 * i)
            if iid not in icons:
                continue
            data = icons[iid]
            ico = struct.pack('<HHHBBBBHHII', 0, 1, 1, w, h, colours, res, planes, bpp, len(data), 22) + data
            try:
                im = Image.open(io.BytesIO(ico))
                im.load()
            except (OSError, ValueError):
                continue
            im = im.convert('RGBA')
            drawn = content(im)
            key = (drawn.width * drawn.height, len(im.getcolors(1 << 16) or ()), im.width)
            if best is None or key > best[0]:
                best = (key, im)
    return best[1] if best else None


def game_icon(game_dir):
    """The game's icon, as RGBA, or None. In order: the icon inside game.EXE (the one Windows shows
    for the game: the checkered ellipse and the "M"), Motoracer.ico, the GOG installer's
    goggame-*.ico; the largest image of each."""
    names = {n.lower(): n for n in os.listdir(game_dir)} if os.path.isdir(game_dir) else {}
    for exe in ('game.exe', 'motoracer.exe'):
        if exe in names:
            im = exe_icon(os.path.join(game_dir, names[exe]))
            if im is not None:
                return im
    candidates = [os.path.join(game_dir, 'Motoracer.ico')] + \
        sorted(glob.glob(os.path.join(game_dir, 'goggame-*.ico')))
    for path in candidates:
        if not os.path.isfile(path):
            continue
        ico = Image.open(path)
        sizes = sorted(ico.info.get('sizes', [ico.size]))
        ico.size = sizes[-1]
        return ico.convert('RGBA')
    return None


def scaled(src, box):
    """The visible part of src fitted into box x box: by a whole number with nearest neighbour when
    one of at least 2 fits (crisp pixel art), else with Lanczos (on premultiplied alpha, no dark
    fringe)."""
    src = content(src)
    k = box // max(src.width, src.height)
    if k >= 2:
        return src.resize((src.width * k, src.height * k), Image.NEAREST)
    f = box / max(src.width, src.height)
    size = (max(1, round(src.width * f)), max(1, round(src.height * f)))
    return src.convert('RGBa').resize(size, Image.LANCZOS).convert('RGBA')


def icon_backdrop(w, h):
    # The SMDH icon has no alpha (RGB565): what is transparent in the game's icon would come out
    # black, so the icon sits on the banner's dark blue-grey gradient instead.
    band = Image.new('RGBA', (w, h))
    draw = ImageDraw.Draw(band)
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(a + (b - a) * t) for a, b in zip((44, 52, 76), (12, 14, 24)))
        draw.line([(0, y), (w, y)], fill=c + (255,))
    return band


def make_icon(src):
    # the 3DS shows 48x48; bannertool / smdhtool make the 24x24 small icon from it (2x2 averages; neither
    # takes a separate small one). game.EXE's 32x20 drawing becomes 44x28 (1.5x would be uneven with
    # nearest neighbour), 2 px from the edges.
    icon = scaled(src, 44)
    out = icon_backdrop(48, 48)
    out.alpha_composite(icon, ((48 - icon.width) // 2, (48 - icon.height) // 2))
    return out.convert('RGB')


def make_banner(src):
    # The banner is the upper-screen picture when the title is selected on the HOME Menu. bannertool
    # turns a 256x128 PNG into a flat CGFX banner. The icon on a dark gradient, with a stripe in the
    # icon's own dominant colour.
    w, h = 256, 128
    band = Image.new('RGBA', (w, h))
    draw = ImageDraw.Draw(band)
    for y in range(h):
        t = y / (h - 1)
        c = tuple(int(a + (b - a) * t) for a, b in zip((28, 32, 48), (6, 7, 12)))
        draw.line([(0, y), (w, y)], fill=c + (255,))
    px = src.load()
    opaque = [px[x, y][:3] for y in range(src.height) for x in range(src.width) if px[x, y][3] >= 128]
    opaque = opaque or [(128, 128, 128)]
    accent = tuple(sum(c[i] for c in opaque) // len(opaque) for i in range(3))   # the icon's own colour
    draw.rectangle([0, h - 10, w, h - 7], fill=accent + (255,))
    icon = scaled(src, 104)
    band.alpha_composite(icon, ((w - icon.width) // 2, (h - 10 - icon.height) // 2))
    return band.convert('RGB')


# --- sound bank ---------------------------------------------------------------------------------------
# data/SFX.BKF: u32 count, then count entries of 44 bytes (36-byte name, NUL-terminated; u32 offset;
# u32 size), then the files. Each file is a RIFF WAV (a 0x24-byte RIFF/WAVE/fmt header, the rest of the
# fmt chunk, an 8-byte "data" chunk header, the PCM) whose header, data chunk header and PCM are each
# scrambled when the file's first byte is 'r': byte i (counted from the start of that piece) was
# lowered by ((0xF8 - i) << 2) & 0xFF. The game's WAV reader (0x440d30, unscrambling in 0x440d00)
# reads only those three pieces; the PCM keeps its fmt (11025 / 16000 / 22050 Hz, 8 or 16-bit, mono).

def _unscramble(b):
    return bytes((x + (((0xF8 - i) << 2) & 0xFF)) & 0xFF for i, x in enumerate(b))


def bkf_samples(game_dir):
    """[(index, name, rate, bits, channels, seconds, fetch)] of data/SFX.BKF; fetch() -> a plain WAV."""
    path = os.path.join(game_dir, 'data', 'SFX.BKF')
    if not os.path.isfile(path):
        return []
    with open(path, 'rb') as f:
        bank = f.read()
    out = []
    count = struct.unpack_from('<I', bank, 0)[0]
    for k in range(count):
        o = 4 + 44 * k
        if o + 44 > len(bank):
            break
        name = bank[o:o + 36].split(b'\0')[0].decode('latin-1')
        off, size = struct.unpack_from('<II', bank, o + 36)
        e = bank[off:off + size]
        if len(e) < 0x2C:
            continue
        scrambled = e[0] == 0x72
        fix = _unscramble if scrambled else (lambda b: b)
        head = fix(e[:0x24])
        if head[:4] != b'RIFF' or head[8:16] != b'WAVEfmt ':
            continue
        fmt_size = struct.unpack_from('<I', head, 0x10)[0]
        p = 0x14 + fmt_size
        chunk = fix(e[p:p + 8])
        if chunk[:4] != b'data':
            continue
        data_size = struct.unpack_from('<I', chunk, 4)[0]
        channels, rate = struct.unpack_from('<HI', head, 0x16)
        bits = struct.unpack_from('<H', head, 0x22)[0]
        if not rate or not channels or not bits:
            continue
        secs = data_size / (rate * channels * bits / 8)

        def fetch(e=e, fix=fix, p=p, data_size=data_size, channels=channels, rate=rate, bits=bits):
            pcm = fix(e[p + 8:p + 8 + data_size])
            align = channels * bits // 8
            fmt = struct.pack('<HHIIHH', 1, channels, rate, rate * align, align, bits)
            return (b'RIFF' + struct.pack('<I', 36 + len(pcm)) + b'WAVEfmt ' + struct.pack('<I', 16) + fmt +
                    b'data' + struct.pack('<I', len(pcm)) + pcm)
        out.append((k, name, rate, bits, channels, secs, fetch))
    return out


def find_sample(samples, choice):
    """The sample named or numbered by choice (16-bit copy first), or None."""
    choice = choice.strip()
    if choice.isdigit():
        return next((s for s in samples if s[0] == int(choice)), None)
    want = choice.upper().replace('/', '\\')
    if not want.endswith('.WAV'):
        want += '.WAV'
    hits = [s for s in samples if s[1].upper() == want or s[1].upper().endswith('\\' + want)]
    hits.sort(key=lambda s: (s[3] != 16, s[0]))
    return hits[0] if hits else None


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == 'sounds':
        for k, name, rate, bits, ch, secs, _ in bkf_samples(sys.argv[2]):
            print(f'{k:4d}  {name:36s} {rate:5d} Hz {bits:2d}-bit {ch} ch {secs:5.2f} s')
        return
    if len(sys.argv) in (4, 5) and sys.argv[1] == 'sound':
        game_dir, out = sys.argv[2:4]
        choice = sys.argv[4] if len(sys.argv) == 5 and sys.argv[4] else DEFAULT_SOUND
        hit = find_sample(bkf_samples(game_dir), choice)
        if hit is None:
            print(f'home_assets: no sample "{choice}" in {game_dir}/data/SFX.BKF', file=sys.stderr)
            sys.exit(2)
        os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
        with open(out, 'wb') as f:
            f.write(hit[6]())
        print(f'banner sound: {hit[0]} {hit[1]} ({hit[5]:.2f} s, {hit[2]} Hz {hit[3]}-bit)')
        return
    if len(sys.argv) in (4, 5) and sys.argv[1] == 'banner':
        game_dir, out = sys.argv[2:4]
        art = sys.argv[4] if len(sys.argv) == 5 and sys.argv[4] else 'bike'
        if art != 'plain':
            import banner_scene
            bike = art.split('=', 1)[1] if art.startswith('bike=') else banner_scene.DEFAULT_BIKE
            try:
                img = banner_scene.flat_banner(banner_scene.build_scene(game_dir, bike))
            except (banner_scene.GameDataError, OSError, ValueError, struct.error) as e:
                print(f'home_assets: no logo / bike picture ({e}), the plain banner instead', file=sys.stderr)
            else:
                os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
                img.save(out, optimize=True)
                return
    if len(sys.argv) not in (4, 5) or sys.argv[1] not in ('icon', 'banner'):
        sys.exit(__doc__)
    kind, game_dir, out = sys.argv[1:4]
    src = game_icon(game_dir)
    if src is None:
        print(f'home_assets: no game icon in {game_dir}', file=sys.stderr)
        sys.exit(2)
    img = make_icon(src) if kind == 'icon' else make_banner(src)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    img.save(out, optimize=True)


if __name__ == '__main__':
    main()
