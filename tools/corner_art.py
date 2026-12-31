"""Draws the pictures of the buttons on the touch screen (vita/host/corners.c) and writes them to vita/host/corner_art.h.

All of it is drawn here, nothing comes from the game: clots of blood like those behind the game's own icons, with a pistol and an
arrow (previous, next weapon), a crouching man, a boot, three dots for more, what those open (a finger, a man on the ground, a grenade), and
magnifying glasses for when the weapon buttons zoom. The same pictures
take the places of L1, R1, L3 and R3 in the game's hints, because the Vita has none of those buttons. The hints with L1 and R1
are about zooming, so there these are the magnifying glasses.

usage: python tools/corner_art.py          also writes build/corner_art.png to look at
"""
import io
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
SIZE, FINE = 128, 4                         # each picture, and how much finer it is drawn
N = SIZE * FINE
BONE, INK = (226, 214, 184), (18, 6, 4)


def noise(seed, cells, size=N):
    r = np.random.default_rng(seed).random((cells + 1, cells + 1)) * 255
    return np.asarray(Image.fromarray(r.astype(np.uint8)).resize((size, size), Image.BICUBIC), dtype=np.float32) / 255


def clot(seed):
    """A clot of blood: nearly black inside, a wet red rim, drips below."""
    r = np.random.default_rng(seed)
    mask = Image.new("L", (N, N), 0)
    d = ImageDraw.Draw(mask)
    cx, cy, radius = N * .5, N * .43, N * .355
    waves = [(k, r.uniform(.004, .022), r.uniform(0, 6.3)) for k in (2, 3, 5, 7, 11, 17)]
    points = [(cx + radius * (1.06 + sum(a * math.sin(k * t + p) for k, a, p in waves)) * math.cos(t),
               cy + radius * (1 + sum(a * math.sin(k * t + p) for k, a, p in waves)) * math.sin(t)) for t in np.linspace(0, 2 * math.pi, 240)]
    d.polygon(points, fill=255)
    for i in range(14):                     # blisters along the rim
        t, s = r.uniform(0, 6.3), N * r.uniform(.022, .05)
        x, y = cx + radius * 1.04 * math.cos(t), cy + radius * math.sin(t)
        d.ellipse((x - s, y - s, x + s, y + s), fill=255)
    for x, long, wide in ((-.2, .30, .016), (-.07, .47, .021), (.06, .36, .015), (.17, .43, .019), (.26, .2, .013)):
        x = cx + N * (x + r.uniform(-.02, .02))
        top, end, w = cy + radius * .7, min(cy + radius * .7 + N * long * r.uniform(.75, 1), N * .96), N * wide
        d.polygon([(x - 2.6 * w, top), (x + 2.6 * w, top), (x + .6 * w, end), (x - .6 * w, end)], fill=255)
        d.ellipse((x - 1.25 * w, end - 2.2 * w, x + 1.25 * w, end + 1.2 * w), fill=255)
    mask = mask.filter(ImageFilter.GaussianBlur(N * .006)).point(lambda v: 255 if v > 127 else 0)
    inside = np.asarray(mask.filter(ImageFilter.GaussianBlur(N * .028)), dtype=np.float32) / 255
    depth = np.clip((inside - .5) * 2, 0, 1)                    # 0 at the rim, 1 inside
    grain = .55 * noise(seed + 1, 14) + .45 * noise(seed + 2, 40)
    red = 158 * (1 - depth) ** .8 + 90 * grain ** 2 * (1 - .55 * depth) + 8
    rgb = np.stack([red, red * .085, red * .06], -1)
    wet = np.asarray(ImageChops.offset(mask, int(N * .011), int(N * .013)), dtype=np.float32) / 255
    shine = np.clip(np.asarray(mask, dtype=np.float32) / 255 - wet, 0, 1) * (noise(seed + 3, 26) > .5)
    shine = np.asarray(Image.fromarray((shine * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(N * .004)), dtype=np.float32) / 255
    rgb = rgb * (1 - .75 * shine[..., None]) + np.array([255, 190, 180]) * .75 * shine[..., None]
    out = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).convert("RGBA")
    out.putalpha(mask)
    return out


def at(points, scale=1., dx=0., dy=0., mirror=False):
    """Points on a sheet of 100 x 100, on the clot's middle."""
    return [((N * .5 + (-1 if mirror else 1) * ((x - 50) * scale + dx) * N / 145), N * .43 + ((y - 50) * scale + dy) * N / 145) for x, y in points]


def pistol(d, mirror):
    p = lambda points: d.polygon(at(points, .82, 3, -9, mirror), fill=255)
    p([(12, 30), (84, 30), (88, 34), (88, 47), (12, 47)])                       # slide
    p([(8, 34), (13, 34), (13, 44), (8, 44)])
    p([(62, 45), (86, 45), (95, 84), (71, 86)])                                 # grip
    p([(36, 46), (64, 46), (64, 50), (40, 50)])
    d.line(at([(47, 49), (47, 60), (51, 64), (64, 64)], .82, 3, -9, mirror), fill=255, width=int(N * .02), joint="curve")
    d.line(at([(57, 49), (55, 58)], .82, 3, -9, mirror), fill=255, width=int(N * .016))


def arrow(d, mirror):
    d.polygon(at([(8, 81), (28, 65), (28, 75), (60, 75), (60, 87), (28, 87), (28, 97)], .8, -6, -2, mirror), fill=255)


def limb(d, points, wide, mirror=False, scale=1.):
    line = at(points, scale, mirror=mirror)
    w = N * wide
    d.line(line, fill=255, width=int(w), joint="curve")
    for x, y in line:
        d.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=255)


def croucher(d):
    x, y = at([(60, 21)])[0]
    s = N * .066
    d.ellipse((x - s, y - s, x + s, y + s), fill=255)
    limb(d, [(53, 38), (38, 60)], .105)                                         # back
    limb(d, [(38, 63), (64, 58)], .082)                                         # thigh
    limb(d, [(64, 58), (57, 83), (70, 84)], .06)                                # shin and foot
    limb(d, [(38, 63), (47, 79), (30, 85)], .062)                               # the other leg
    limb(d, [(55, 38), (66, 48), (80, 42)], .046)                               # arm
    d.polygon(at([(86, 20), (94, 20), (94, 31), (100, 31), (90, 44), (80, 31), (86, 31)], .9, 3, 0), fill=255)


def boot(d):
    d.polygon(at([(40, 10), (66, 14), (62, 42), (66, 52), (88, 60), (95, 69), (93, 76), (34, 72), (33, 52)], .92, 4, 2), fill=255)
    d.polygon(at([(33, 76), (94, 80), (93, 87), (60, 85), (56, 89), (32, 87)], .92, 4, 2), fill=255)
    for a, b in (((4, 34), (24, 38)), ((0, 52), (22, 54)), ((6, 71), (22, 71))):
        limb(d, [a, b], .026, scale=.92)


def laces(d):
    for y in (24, 33, 42):
        d.line(at([(50, y), (63, y + 3)], .92, 4, 2), fill=0, width=int(N * .013))
    d.line(at([(38, 58), (60, 61)], .92, 4, 2), fill=0, width=int(N * .012))


def grips(d, mirror):
    for y in (57, 64, 71, 78):
        d.line(at([(69 + y * .03, y), (87 + (y - 57) * .2, y - 1)], .82, 3, -9, mirror), fill=0, width=int(N * .011))
    for x in (68, 73, 78):
        d.line(at([(x, 33), (x, 43)], .82, 3, -9, mirror), fill=0, width=int(N * .010))


def icon(seed, draw, cuts=None):
    """Bone-coloured, scratched, with a dark edge, on a clot."""
    shape = Image.new("L", (N, N), 0)
    draw(ImageDraw.Draw(shape))
    if cuts:
        cuts(ImageDraw.Draw(shape))
    edge = shape.filter(ImageFilter.MaxFilter(13)).filter(ImageFilter.GaussianBlur(N * .006))
    grime = np.clip(.5 + .62 * noise(seed + 9, 11) + .34 * (noise(seed + 10, 60) - .5), 0, 1.05)
    rgb = np.array(BONE)[None, None] * grime[..., None]
    stain = np.clip(noise(seed + 11, 7) * 2.4 - 1.45, 0, 1)[..., None] * .75
    rgb = rgb * (1 - stain) + np.array([118, 12, 8]) * stain
    out = clot(seed)
    alpha = out.getchannel("A")
    out.paste(Image.new("RGBA", (N, N), INK + (255,)), mask=edge)
    out.paste(Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).convert("RGBA"), mask=shape)
    out.putalpha(ImageChops.lighter(alpha, edge))
    return out.resize((SIZE, SIZE), Image.LANCZOS)


def lens(d, plus):
    """A magnifying glass, with a plus for nearer and a minus for farther."""
    x, y = at([(44, 42)])[0]
    s, ring = N * .175, N * .045
    limb(d, [(62, 60), (84, 83)], .085)
    d.ellipse((x - s, y - s, x + s, y + s), fill=255)
    d.ellipse((x - s + ring, y - s + ring, x + s - ring, y + s - ring), fill=0)
    long, wide = N * .085, N * .02
    d.rectangle((x - long, y - wide, x + long, y + wide), fill=255)
    if plus:
        d.rectangle((x - wide, y - long, x + wide, y + long), fill=255)


def dots(d):
    for x in (24, 50, 76):
        a, b = at([(x, 50)])[0]
        s = N * .062
        d.ellipse((a - s, b - s, a + s, b + s), fill=255)


def cross(d):
    limb(d, [(28, 28), (72, 72)], .085)
    limb(d, [(72, 28), (28, 72)], .085)


def finger(d):
    """The back of a hand with the middle finger up."""
    d.rounded_rectangle((*at([(27, 48)])[0], *at([(75, 88)])[0]), N * .05, fill=255)
    for x, top in ((33, 41), (45, 4), (57, 40), (69, 44)):
        limb(d, [(x, top + 5), (x, 60)], .078)
    limb(d, [(25, 74), (17, 60), (27, 54)], .062)


def knuckles(d):
    for x in (39, 51, 63):
        d.line(at([(x, 46), (x, 62)]), fill=0, width=int(N * .010))


def get_down(d):
    """Someone lying on the ground under an arrow."""
    a, b = at([(14, 76)])[0]
    s = N * .058
    d.ellipse((a - s, b - s, a + s, b + s), fill=255)
    limb(d, [(29, 78), (60, 80)], .095)
    limb(d, [(60, 81), (92, 84)], .062)
    d.polygon(at([(43, 8), (61, 8), (61, 34), (76, 34), (52, 62), (28, 34), (43, 34)]), fill=255)


def grenade(d):
    a, b = at([(46, 62)])[0]
    s = N * .165
    d.ellipse((a - s, b - s * 1.12, a + s, b + s * 1.12), fill=255)
    d.polygon(at([(37, 22), (57, 22), (57, 40), (37, 40)]), fill=255)
    limb(d, [(50, 20), (70, 26), (78, 58)], .04)
    a, b = at([(24, 24)])[0]
    s = N * .062
    d.ellipse((a - s, b - s, a + s, b + s), outline=255, width=int(N * .022))


def grooves(d):
    for y in (52, 64, 76):
        d.line(at([(20, y), (72, y)]), fill=0, width=int(N * .012))
    for x in (36, 47, 58):
        d.line(at([(x, 42), (x, 90)]), fill=0, width=int(N * .012))


def icons():
    """In the order of the enum in corners.c; the two lenses stand in for the weapon buttons when those zoom."""
    return [icon(3, lambda d: (pistol(d, False), arrow(d, False)), lambda d: grips(d, False)),
            icon(21, lambda d: (pistol(d, True), arrow(d, True)), lambda d: grips(d, True)),
            icon(40, croucher), icon(57, boot, laces), icon(71, dots), icon(84, finger, knuckles), icon(95, get_down), icon(118, grenade, grooves),
            icon(3, lambda d: lens(d, False)), icon(21, lambda d: lens(d, True)), icon(71, cross)]


def dxt(picture, form):
    f = io.BytesIO()
    picture.save(f, "DDS", pixel_format=form)
    data = f.getvalue()[128:]
    assert len(data) == picture.width * picture.height // (2 if form == "DXT1" else 1)
    return data


def main():
    corners = icons()
    hints = [corners[8], corners[9], corners[2], corners[3]]
    atlas = Image.new("RGBA", (4 * SIZE, 4 * SIZE))
    for i, c in enumerate(corners):
        atlas.paste(c, (i % 4 * SIZE, i // 4 * SIZE))
    text = "/* Written by tools/corner_art.py: the buttons as DXT5, the hints as DXT3. */\n#include <stdint.h>\n"
    for name, data in (("corner_icons", [dxt(atlas, "DXT5")]), ("corner_hints", [dxt(h, "DXT3") for h in hints])):
        text += f"static const uint8_t {name}[{len(data)}][{len(data[0])}] = {{\n"
        for one in data:
            text += "{" + "\n".join("".join(f"{b}," for b in one[i:i + 48]) for i in range(0, len(one), 48)) + "},\n"
        text += "};\n"
    (ROOT / "vita/host/corner_art.h").write_text(text)
    sheet = Image.new("RGBA", (4 * SIZE, 4 * SIZE), (112, 100, 82, 255))
    for i, p in enumerate(corners):
        sheet.alpha_composite(p, (i % 4 * SIZE, i // 4 * SIZE))
    sheet.save(ROOT / "build/corner_art.png")


if __name__ == "__main__":
    main()
