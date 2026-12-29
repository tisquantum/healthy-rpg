"""Draw the port's icon: runtime/ringfit.ico (ringfit.exe, the launcher, the release) and docs/images/icon.png.

    .venv\\Scripts\\python tools\\make_icon.py [--check]

An original drawing, no game artwork: a golden training ring with two green grips on a night-forest tile, and a
heartbeat running through it. It is drawn at four times the size and scaled down, and the small sizes get a plainer
version with thicker strokes, since the heartbeat's detail does not survive 16 pixels. --check draws it into memory and
compares the sizes in the committed file. Needs Pillow.
"""
import argparse
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
ICO, PNG = ROOT / 'runtime' / 'ringfit.ico', ROOT / 'docs' / 'images' / 'icon.png'
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
SCALE = 4
TOP, BOTTOM = (44, 112, 82), (15, 44, 38)
GOLD, GOLD_HI, GOLD_LO = (240, 176, 44), (255, 222, 122), (176, 112, 20)
GRIP, GRIP_HI, PULSE = (108, 196, 82), (172, 232, 136), (255, 250, 236)


def lerp(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def draw(size):
    n = size * SCALE
    small = size <= 32
    u = n / 256
    tile = Image.new('RGBA', (n, n))
    d = ImageDraw.Draw(tile)
    for y in range(n):
        d.line((0, y, n, y), fill=(*lerp(TOP, BOTTOM, y / n), 255))
    mask = Image.new('L', (n, n))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, n - 1, n - 1), radius=54 * u, fill=255)

    c, r, w = 128 * u, (88 if small else 84) * u, (34 if small else 24) * u

    def circle(target, radius, width, fill, dy=0.0):
        target.ellipse((c - radius, c - radius + dy, c + radius, c + radius + dy), outline=fill, width=round(width))

    if not small:   # a soft shadow under the ring
        shadow = Image.new('RGBA', (n, n))
        circle(ImageDraw.Draw(shadow), r + w / 2, w, (0, 0, 0, 130), 7 * u)
        tile.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(6 * u)))
    d = ImageDraw.Draw(tile)
    circle(d, r + w / 2, w, GOLD_LO)
    circle(d, r + w / 2 - 2 * u, w - 4 * u, GOLD)
    if not small:
        circle(d, r + w / 2 - 6 * u, 5 * u, GOLD_HI)
    for start in (152, -28):   # the grips, left and right
        box = (c - r - w * 0.72, c - r - w * 0.72, c + r + w * 0.72, c + r + w * 0.72)
        d.arc(box, start, start + 56, fill=GRIP, width=round(w * 1.44))
        if not small:
            hi = (box[0] + 6 * u, box[1] + 6 * u, box[2] - 6 * u, box[3] - 6 * u)
            d.arc(hi, start + 6, start + 50, fill=GRIP_HI, width=round(5 * u))
    pulse = ([(72, 132), (104, 132), (122, 84), (142, 172), (156, 132), (184, 132)] if small else
             [(66, 132), (98, 132), (108, 116), (118, 132), (124, 78), (140, 178), (150, 132), (190, 132)])
    pts = [(x * u, y * u) for x, y in pulse]
    pw = (20 if small else 11) * u
    d.line(pts, fill=PULSE, width=round(pw), joint='curve')
    for x, y in pts:
        d.ellipse((x - pw / 2, y - pw / 2, x + pw / 2, y + pw / 2), fill=PULSE)
    out = Image.new('RGBA', (n, n))
    out.paste(tile, mask=mask)
    return out.resize((size, size), Image.LANCZOS)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--check', action='store_true', help='check the sizes of the committed icon, write nothing')
    args = ap.parse_args()
    if args.check:
        with Image.open(ICO) as ico:
            have = {w for w, _ in ico.ico.sizes()}
        return 0 if have == set(SIZES) else f'{ICO}: sizes {sorted(have)}, expected {list(SIZES)}'
    images = {s: draw(s) for s in SIZES}
    images[256].save(ICO, sizes=[(s, s) for s in SIZES], append_images=[images[s] for s in SIZES[:-1]])
    PNG.parent.mkdir(parents=True, exist_ok=True)
    images[256].save(PNG, optimize=True)
    print(f'{ICO.relative_to(ROOT)}: {ICO.stat().st_size:,} bytes; {PNG.relative_to(ROOT)}: {PNG.stat().st_size:,} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
