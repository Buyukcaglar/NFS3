"""App icons for every platform from one square picture the owner supplies.

    python tools/make_art.py [source.png]      (default: _work/art/icon_source.png)

Writes to _work/art (never shared, like the rest of _work):
    ps3_icon0.png       PS3 XMB icon, 320x176, the picture centred on transparency
    vita_icon0.png      Vita bubble, 128x128, 8-bit palette
    vita_startup.png    Vita LiveArea gate, 280x158, 8-bit palette (the emblem on a dimmed scene)
    vita_bg.png         Vita LiveArea background, 840x500, 8-bit palette (dark, no lettering: the
                        name and version are template text, as on VitaShell's card)
    nfs3.ico            PC exe and window icon (16 to 256 px)
The build scripts use these when present, and plain placeholders otherwise. Needs Pillow.
"""
import os
import sys

from PIL import Image, ImageChops, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ART = os.path.join(ROOT, '_work', 'art')


def fit(src, w, h, bg):
    """src scaled to fit w x h, centred on a background (an RGBA colour)."""
    k = min(w / src.width, h / src.height)
    pic = src.resize((max(1, round(src.width * k)), max(1, round(src.height * k))), Image.LANCZOS)
    out = Image.new('RGBA', (w, h), bg)
    out.alpha_composite(pic, ((w - pic.width) // 2, (h - pic.height) // 2))
    return out


def cover(src, w, h):
    """src scaled to fill w x h, centred, the overflow cut off."""
    k = max(w / src.width, h / src.height)
    pic = src.resize((max(w, round(src.width * k)), max(h, round(src.height * k))), Image.LANCZOS)
    x, y = (pic.width - w) // 2, (pic.height - h) // 2
    return pic.crop((x, y, x + w, y + h)).convert('RGBA')


def png8(im, path):
    """Opaque 8-bit palette PNG, which the Vita's LiveArea wants."""
    im.convert('RGB').quantize(256, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG).save(path, optimize=True)


def main():
    src_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ART, 'icon_source.png')
    src = Image.open(src_path).convert('RGBA')
    os.makedirs(ART, exist_ok=True)
    black = (0, 0, 0, 255)

    fit(src, 320, 176, (0, 0, 0, 0)).save(os.path.join(ART, 'ps3_icon0.png'), optimize=True)

    png8(fit(src, 128, 128, black), os.path.join(ART, 'vita_icon0.png'))
    # LiveArea, VitaShell's psmobile layout: the texts sit in frames over the background (name at the
    # bottom left), the gate on the right. So the background is a calm, dark scene with no lettering:
    # the middle of the picture (the cars), enlarged, softened and darkened, darkest at the bottom left.
    bg = cover(src.crop((230, 300, 1060, 790)), 840, 500).filter(ImageFilter.GaussianBlur(3))
    shade = Image.linear_gradient('L').resize((840, 500))                 # 0 at the top, 255 at the bottom
    horiz = Image.linear_gradient('L').rotate(90).resize((840, 500))      # 255 at the left
    mask = ImageChops.multiply(shade, horiz).point(lambda v: 110 + v * 130 // 255)
    bg = Image.composite(Image.new('RGBA', bg.size, black), bg, mask)
    png8(bg, os.path.join(ART, 'vita_bg.png'))
    gate = cover(src.crop((150, 230, 1110, 800)), 280, 158).filter(ImageFilter.GaussianBlur(2))
    gate = Image.blend(gate, Image.new('RGBA', gate.size, black), 0.55)
    pic = fit(src, 150, 150, (0, 0, 0, 0))
    gate.alpha_composite(pic, ((280 - 150) // 2, (158 - 150) // 2))
    png8(gate, os.path.join(ART, 'vita_startup.png'))

    sizes = [(s, s) for s in (16, 24, 32, 48, 64, 128, 256)]
    fit(src, 256, 256, (0, 0, 0, 0)).save(os.path.join(ART, 'nfs3.ico'), sizes=sizes)
    print('icons written to', ART)


if __name__ == '__main__':
    main()
