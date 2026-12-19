"""Draws the app icon (a film strip under the scanner's light bar): make_icon.py out.iconset"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter

N = 1024
K = 2          # supersampling


def rounded(size, box, radius):
    m = Image.new('L', size, 0)
    ImageDraw.Draw(m).rounded_rectangle(box, radius, fill=255)
    return m


def gradient(size, top, bottom):
    g = Image.new('RGB', (1, size[1]))
    for y in range(size[1]):
        t = y / (size[1] - 1)
        g.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)))
    return g.resize(size)


def draw():
    s = N * K
    u = lambda v: round(v * K)
    size = (s, s)
    tile_box = (u(100), u(100), u(924), u(924))
    tile = rounded(size, tile_box, u(186))
    img = gradient(size, (38, 50, 66), (14, 19, 28))

    # film strip, upright, with a landscape in each frame
    x0, x1 = 262, 762
    film = Image.new('RGB', size, (24, 20, 20))
    d = ImageDraw.Draw(film)
    for y in range(116, 930, 82):
        for x in (x0 + 26, x1 - 26 - 44):
            d.rounded_rectangle((u(x), u(y), u(x + 44), u(y + 48)), u(11), fill=(205, 214, 224))
    fx0, fx1 = x0 + 96, x1 - 96
    for top in (-12, 352, 716):
        h = 320
        sky = gradient((u(fx1) - u(fx0), u(h)), (255, 178, 92), (255, 226, 170))
        sd = ImageDraw.Draw(sky)
        w = fx1 - fx0
        sd.ellipse((u(w * .60), u(58), u(w * .60 + 70), u(128)), fill=(255, 250, 232))
        sd.polygon([(u(0), u(235)), (u(w * .30), u(112)), (u(w * .62), u(h)), (0, u(h))],
                   fill=(94, 110, 150))
        sd.polygon([(u(w * .22), u(h)), (u(w * .68), u(160)), (u(w), u(250)), (u(w), u(h))],
                   fill=(52, 66, 104))
        film.paste(sky, (u(fx0), u(top)), rounded(sky.size, (0, 0, sky.width - 1, sky.height - 1), u(16)))
    img.paste(film, (0, 0), rounded(size, (u(x0), u(-60), u(x1), u(1084)), u(8)))

    # below the bar the film is still to be scanned: dimmer
    bar = 590
    dim = Image.new('L', size, 0)
    ImageDraw.Draw(dim).rectangle((0, u(bar), s, s), fill=120)
    img.paste(Image.new('RGB', size, (10, 14, 22)), (0, 0), dim)

    # light bar and its glow
    for width, blur, alpha in ((150, 46, 150), (54, 16, 220)):
        glow = Image.new('L', size, 0)
        ImageDraw.Draw(glow).rectangle((u(150), u(bar - width / 2), u(874), u(bar + width / 2)), fill=alpha)
        img.paste(Image.new('RGB', size, (96, 222, 255)), (0, 0), glow.filter(ImageFilter.GaussianBlur(u(blur))))
    ImageDraw.Draw(img).rounded_rectangle((u(150), u(bar - 11), u(874), u(bar + 11)), u(11), fill=(240, 253, 255))

    out = Image.new('RGBA', size, (0, 0, 0, 0))
    shadow = rounded(size, (tile_box[0], tile_box[1] + u(10), tile_box[2], tile_box[3] + u(10)), u(186))
    shadow = shadow.filter(ImageFilter.GaussianBlur(u(12))).point(lambda v: v * 80 // 255)
    out.putalpha(shadow)
    out.paste(img.convert('RGBA'), (0, 0), tile)
    return out.resize((N, N), Image.LANCZOS)


if __name__ == '__main__':
    os.makedirs(sys.argv[1], exist_ok=True)
    icon = draw()
    for p in (16, 32, 128, 256, 512):
        for k in (1, 2):
            name = 'icon_%dx%d%s.png' % (p, p, '@2x' if k == 2 else '')
            icon.resize((p * k, p * k), Image.LANCZOS).save(os.path.join(sys.argv[1], name))
