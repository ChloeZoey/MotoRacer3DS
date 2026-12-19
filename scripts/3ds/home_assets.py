"""3DS HOME Menu images made from the player's own game files (nothing of the game is in the repository).

    python -I scripts/3ds/home_assets.py icon   <game dir> <out.png>    48x48 icon (the SMDH of the .3dsx / .cia)
    python -I scripts/3ds/home_assets.py banner <game dir> <out.png>    256x128 banner (the .cia's 3D banner)

The source is the GOG installer's game icon (goggame-*.ico has a 256 px image; Motoracer.ico, the
game's own, stops at 48 px). Exits with status 2 when the game folder has no icon: the caller then
builds without one (the 3DS shows a default icon).
"""
import glob
import os
import sys

from PIL import Image, ImageDraw


def game_icon(game_dir):
    """The largest image of the game's icon, as RGBA, or None."""
    candidates = sorted(glob.glob(os.path.join(game_dir, 'goggame-*.ico'))) + \
        [os.path.join(game_dir, 'Motoracer.ico')]
    for path in candidates:
        if not os.path.isfile(path):
            continue
        ico = Image.open(path)
        sizes = sorted(ico.info.get('sizes', [ico.size]))
        ico.size = sizes[-1]
        return ico.convert('RGBA')
    return None


def make_icon(src):
    # the 3DS shows 48x48 (smdhtool also makes the 24x24 one from it); the HOME Menu draws it on its own
    # tile, so a transparent background is fine
    icon = src.copy()
    icon.thumbnail((48, 48), Image.LANCZOS)
    out = Image.new('RGBA', (48, 48), (0, 0, 0, 0))
    out.alpha_composite(icon, ((48 - icon.width) // 2, (48 - icon.height) // 2))
    return out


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
    small = src.copy()
    small.thumbnail((1, 1), Image.LANCZOS)            # average colour of the icon
    accent = small.convert('RGB').getpixel((0, 0))
    draw.rectangle([0, h - 10, w, h - 7], fill=accent + (255,))
    icon = src.copy()
    icon.thumbnail((104, 104), Image.LANCZOS)
    band.alpha_composite(icon, ((w - icon.width) // 2, (h - 10 - icon.height) // 2))
    return band.convert('RGB')


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in ('icon', 'banner'):
        sys.exit(__doc__)
    kind, game_dir, out = sys.argv[1:]
    src = game_icon(game_dir)
    if src is None:
        print(f'home_assets: no game icon in {game_dir}', file=sys.stderr)
        sys.exit(2)
    img = make_icon(src) if kind == 'icon' else make_banner(src)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    img.save(out, optimize=True)


if __name__ == '__main__':
    main()
