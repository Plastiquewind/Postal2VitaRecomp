"""Makes the Vita's picture of the controls, "How to Play", in the look of the game's own: its picture for the Steam Deck with a Vita in place of the Deck.

The game's picture comes from the player's English files (game_pc/english/Textures/P2Misc.utx, or the installed game's), so the result stays in build/art like
the LiveArea pictures; nothing of it is in Git. Title, table, scene and most of the words are the game's; the Vita, its buttons and the touch buttons
(tools/corner_art.py) are drawn here. vita/host/how_to_play.c puts it in the place of the game's picture of a controller, a keyboard and a mouse.

usage: python tools/how_to_play.py          writes build/art/how_to_play.bin (1024 x 1024, DXT1) and build/art/how_to_play.png to look at
"""
import io
import struct
import sys

import cv2
import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

import corner_art as c
import vita_art

W, H = 1360, 768                            # places are in a picture of this size, in the shape of the screen
S = 3                                       # and it is drawn so much larger
OUT = c.ROOT / "build/art/how_to_play.bin"
FONTS = "C:/Windows/Fonts/"
YELLOW, WHITE = (238, 205, 62), (244, 244, 244)


def deck():
    """The game's picture for the Steam Deck, the one as DXT3; the other of the same name is a placeholder."""
    for path in (c.ROOT / "game_pc/english/Textures/P2Misc.utx", vita_art.GAME / "Textures/P2Misc.utx"):
        if not path.exists():
            continue
        package = vita_art.Package(path)
        for _, name, place in package.exports:
            if name.lower() != "vital_keys_steamdeck":
                continue
            size = (1024 * 1024).to_bytes(4, "little")
            at = package.data.find(b"\x40\x80\x80\x01", place, place + 200)         # the length 1048576, as the package writes it
            if at < 0:
                continue
            head = bytearray(128)
            struct.pack_into("<4s7I", head, 0, b"DDS ", 124, 0x81007, 1024, 1024, int.from_bytes(size, "little"), 0, 1)
            struct.pack_into("<2I4s", head, 76, 32, 4, b"DXT3")
            struct.pack_into("<I", head, 108, 0x1000)
            return Image.open(io.BytesIO(bytes(head) + package.data[at + 4:at + 4 + 1048576])).convert("RGB")
    sys.exit("the English P2Misc.utx with the picture for the Steam Deck is missing (game_pc/english/Textures)")


def font(name, size):
    return ImageFont.truetype(FONTS + name, round(size * S))


def box(x0, y0, x1, y1):
    return tuple(round(v * S) for v in (x0, y0, x1, y1))


def cleared(picture):
    """Without the Deck and the words that do not fit: the table goes on there. Only the scene on the Deck's screen stays."""
    a = np.asarray(picture.resize((W, H), Image.LANCZOS))
    away = np.zeros((H, W), np.uint8)
    for x0, y0, x1, y1 in ((355, 145, 530, 182), (830, 145, 930, 182),                   # menu, map
                           (28, 196, 228, 348), (1134, 196, 1326, 348),                  # the shoulder buttons and those on the back
                           (100, 424, 226, 570), (30, 468, 226, 570), (1134, 424, 1330, 570),
                           (838, 576, 876, 712),                                         # A, B, X, Y
                           (228, 194, 1134, 566)):
        away[y0:y1, x0:x1] = 255
    out = cv2.inpaint(a, away, 5, cv2.INPAINT_TELEA).astype(np.float32)
    # The filled places are smooth; the grain comes from a clean strip of the table.
    strip = a[600:712, 545:825].astype(np.float32)
    grain = strip - cv2.GaussianBlur(strip, (0, 0), 14)
    tile = np.concatenate([grain, grain[:, ::-1]], 1)
    tile = np.concatenate([tile, tile[::-1]], 0)
    tile = np.tile(tile, (H // tile.shape[0] + 1, W // tile.shape[1] + 1, 1))[:H, :W]
    soft = cv2.GaussianBlur(away.astype(np.float32) / 255, (0, 0), 3)[..., None]
    smooth = cv2.GaussianBlur(out, (0, 0), 9)
    out = out * (1 - soft) + (smooth + tile) * soft
    return Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)), Image.fromarray(meter_moved(a[238:503, 450:912].copy()))


def meter_moved(scene):
    """The wanted meter further left on a shorter line: the button for kicking has the corner, as in the game."""
    x0, x1, y0, y1, left = 408, 454, 204, 252, 88
    badge = scene[y0:y1, x0:x1].copy()
    light = (badge.min(axis=2) > 95).astype(np.uint8)
    outlines, _ = cv2.findContours(cv2.morphologyEx(light, cv2.MORPH_CLOSE, np.ones((5, 5), np.uint8)), cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_NONE)
    mask = np.zeros(light.shape, np.uint8)
    cv2.drawContours(mask, [o for o in outlines if cv2.contourArea(o) > 25], -1, 255, -1)
    away = np.zeros(scene.shape[:2], np.uint8)
    away[y0:y1, x0:x1] = cv2.dilate(mask, np.ones((7, 7), np.uint8))
    away[225:233, x0 - left - 4:x0 + 6] = 255                       # the line
    scene = cv2.inpaint(scene, away, 4, cv2.INPAINT_TELEA)
    soft = cv2.GaussianBlur(mask.astype(np.float32) / 255, (0, 0), .6)[..., None]
    place = scene[y0:y1, x0 - left:x1 - left]
    place[:] = (place * (1 - soft) + badge * soft).astype(np.uint8)
    return scene


def shade(size, top, bottom):
    ramp = np.linspace(0, 1, size[1])[:, None, None]
    return Image.fromarray(np.broadcast_to(np.array(top) * (1 - ramp) + np.array(bottom) * ramp, (size[1], size[0], 3)).astype(np.uint8))


def form(im, area, top, bottom, radius=None, rim=(150, 150, 154), width=2., shadow=0.):
    """A rounded piece, lighter above, with a rim and a shadow. radius None: round."""
    x0, y0, x1, y1 = box(*area)
    mask = Image.new("L", im.size, 0)
    d = ImageDraw.Draw(mask)
    draw = (lambda a, f: d.ellipse(a, fill=f)) if radius is None else (lambda a, f: d.rounded_rectangle(a, round(radius * S), fill=f))
    draw((x0, y0, x1, y1), 255)
    if shadow:
        dark = ImageChops.offset(mask, 0, round(shadow * S)).filter(ImageFilter.GaussianBlur(shadow * S)).point(lambda v: v * 3 // 4)
        im.paste((0, 0, 0), mask=dark)
    im.paste(rim, mask=mask)
    w = round(width * S)
    d.rectangle((0, 0, *im.size), fill=0)
    if radius is None:
        d.ellipse((x0 + w, y0 + w, x1 - w, y1 - w), fill=255)
    else:
        d.rounded_rectangle((x0 + w, y0 + w, x1 - w, y1 - w), max(round(radius * S) - w, 1), fill=255)
    face = Image.new("RGB", im.size)
    face.paste(shade((x1 - x0, y1 - y0), top, bottom), (x0, y0))
    im.paste(face, mask=mask)


SHAPES = {"cross": (120, 165, 240), "circle": (236, 96, 88), "square": (232, 140, 205), "triangle": (92, 214, 160)}


def button(im, x, y, r, what):
    form(im, (x - r, y - r, x + r, y + r), (78, 78, 82), (26, 26, 28), width=1.4, shadow=1.5)
    d, s, w, color = ImageDraw.Draw(im), r * .42, round(r * .15 * S), SHAPES[what]
    if what == "cross":
        for a in (-1, 1):
            d.line(box(x - s, y - a * s, x + s, y + a * s), fill=color, width=w)
    elif what == "circle":
        d.ellipse(box(x - s * 1.15, y - s * 1.15, x + s * 1.15, y + s * 1.15), outline=color, width=w)
    elif what == "square":
        d.rectangle(box(x - s, y - s, x + s, y + s), outline=color, width=w)
    else:
        p = [(x, y - s * 1.25), (x + s * 1.2, y + s * .85), (x - s * 1.2, y + s * .85)]
        d.line([(round(a * S), round(b * S)) for a, b in (*p, p[0], p[1])], fill=color, width=w, joint="curve")


def chip(im, x, y, text, wide=34, high=24):
    """A key with its name, like those of the game's picture."""
    form(im, (x - wide / 2, y - high / 2, x + wide / 2, y + high / 2), (112, 112, 114), (48, 48, 50), 5, (170, 170, 172), 1.2, 1.2)
    ImageDraw.Draw(im).text((x * S, y * S), text, font=font("arialbd.ttf", 13), fill=WHITE, anchor="mm")


def stick(im, x, y):
    form(im, (x - 27, y - 27, x + 27, y + 27), (52, 52, 54), (16, 16, 17), rim=(96, 96, 98), width=2, shadow=2)
    form(im, (x - 19, y - 19, x + 19, y + 19), (150, 150, 154), (60, 60, 64), rim=(30, 30, 32), width=2, shadow=3)
    form(im, (x - 12, y - 12, x + 12, y + 12), (84, 84, 88), (118, 118, 122), rim=(110, 110, 114), width=1)


def icon(im, x, y, side, which):
    k = which.resize((round(side * S),) * 2, Image.LANCZOS)
    im.paste(k.convert("RGB"), (round((x - side / 2) * S), round((y - side / 2) * S)), k.getchannel("A"))


def words(im, x, y, text, size=19, side="lm", color=WHITE, name="LatoWeb-Semibold.ttf"):
    at, f = (round(x * S), round(y * S)), font(name, size)
    dark = Image.new("L", im.size, 0)
    ImageDraw.Draw(dark).text((at[0] + S, at[1] + S), text, font=f, fill=255, anchor=side, stroke_width=S)
    im.paste((0, 0, 0), mask=dark.filter(ImageFilter.GaussianBlur(1.6 * S)))
    ImageDraw.Draw(im).text(at, text, font=f, fill=color, anchor=side)


def headline(im, x, y, text, side):
    """Worn typewriter letters, like "Left Stick" there."""
    mask = Image.new("L", im.size, 0)
    ImageDraw.Draw(mask).text((x * S, y * S), text, font=font("courbd.ttf", 21), fill=255, anchor=side, stroke_width=round(.45 * S))
    r = np.random.default_rng(7).random((H * S // 4, W * S // 4)).astype(np.float32)
    worn = cv2.resize(r, im.size, interpolation=cv2.INTER_CUBIC) * .6
    rough = cv2.GaussianBlur(np.asarray(mask, dtype=np.float32) / 255, (0, 0), 1.6) + worn - .3
    im.paste((0, 0, 0), mask=mask.filter(ImageFilter.GaussianBlur(2 * S)))
    im.paste(YELLOW, mask=Image.fromarray((np.clip((rough - .45) * 6, 0, 1) * 255).astype(np.uint8)))


def vita(im, scene, icons):
    x0, y0, x1, y1 = 262, 204, 1100, 546
    for a, b in ((x0 + 66, x0 + 196), (x1 - 196, x1 - 66)):                               # L and R
        form(im, (a, y0 - 12, b, y0 + 50), (96, 96, 100), (40, 40, 42), 22, (150, 150, 154), 1.6, 3)
    form(im, (x0, y0, x1, y1), (206, 44, 46), (138, 16, 22), 150, (214, 120, 118), 3, 9)
    form(im, (x0 + 9, y0 + 8, x1 - 9, y1 - 8), (186, 26, 32), (150, 16, 24), 142, (120, 10, 16), 1.2)
    form(im, (436, 218, 926, 530), (26, 26, 28), (8, 8, 9), 12, (54, 54, 58), 1.6, 2)
    im.paste(scene.resize((462 * S, 265 * S), Image.LANCZOS), (450 * S, 241 * S))
    for k, x, y, side in ((4, 480, 296, 46), (1, 480, 352, 46), (0, 480, 409, 46), (2, 480, 466, 46), (3, 880, 476, 46)):
        icon(im, x, y, side, icons[k])
    form(im, (322, 270, 344, 338), (60, 60, 63), (22, 22, 24), 5, (12, 12, 13), 1.4, 2)
    form(im, (299, 293, 367, 315), (56, 56, 59), (26, 26, 28), 5, (12, 12, 13), 1.4)
    form(im, (323.5, 291, 342.5, 317), (48, 48, 51), (32, 32, 34), 2, (44, 44, 47), .5)
    for what, a, b in (("triangle", 0, -27), ("circle", 27, 0), ("cross", 0, 27), ("square", -27, 0)):
        button(im, 1029 + a, 304 + b, 14, what)
    stick(im, 345, 390)
    stick(im, 1017, 390)
    form(im, (372, 474, 396, 498), (64, 64, 68), (22, 22, 24), width=1.4, shadow=1.5)
    for x in (966, 996):
        form(im, (x - 9, 477, x + 9, 495), (64, 64, 68), (22, 22, 24), width=1.2, shadow=1.5)
    d = ImageDraw.Draw(im)
    for side in (312, 1034):
        for y in range(3):
            for x in range(4):
                d.ellipse(box(side + x * 7, 446 + y * 7, side + x * 7 + 3, 449 + y * 7), fill=(60, 4, 8))


def draw():
    table, scene = cleared(deck())
    im = table.resize((W * S, H * S), Image.LANCZOS)
    icons = c.icons()
    vita(im, scene, icons)
    words(im, 472, 163, "Menu/Pause", side="rm")
    chip(im, 510, 163, "START", 58)
    chip(im, 856, 163, "SELECT", 62)
    words(im, 896, 163, "Map")
    chip(im, 202, 254, "L", 34, 26)
    words(im, 172, 244, "Alt Attack/", side="rm")
    words(im, 172, 264, "Rifle Zoom", side="rm")
    chip(im, 1160, 254, "R", 34, 26)
    words(im, 1190, 244, "Shoot/Piss/")
    words(im, 1190, 264, "Flip The Bird")
    headline(im, 172, 446, "Touch Screen", "rm")
    for i, (k, text) in enumerate(((1, "Next Weapon"), (0, "Previous Weapon"), (2, "Crouch"), (3, "Kick"))):
        icon(im, 202, 485 + 42 * i, 44, icons[k])
        words(im, 172, 482 + 42 * i, text, side="rm")
    icon(im, 1160, 449, 44, icons[4])
    headline(im, 1190, 446, "More", "lm")
    for i, (k, text) in enumerate(((5, "Flip The Bird"), (6, "Yell 'Get Down'"), (7, "Suicide"))):
        icon(im, 1160, 494 + 42 * i, 44, icons[k])
        words(im, 1190, 491 + 42 * i, text)
    words(im, 1190, 596, "R does it, L does not", 14)
    for y, what in ((591, "cross"), (626, "circle"), (660, "square"), (695, "triangle")):
        button(im, 857, y, 16, what)
    headline(im, 680, 582, "Rear Touch Pad", "mm")
    words(im, 680, 608, "Swipe: Previous / Next Weapon", 17, "mm")
    chip(im, 641, 653, "START", 58)
    words(im, 680, 653, "+", 19, "mm")
    chip(im, 721, 653, "SELECT", 62)
    words(im, 680, 680, "Quit without saving", 17, "mm")
    return im


def both_ways(data):
    """The same colors for a reader of DXT1 and of DXT3, which always has four colors in a block: the first color of each block is the larger one."""
    a = np.frombuffer(data, dtype=np.uint8).reshape(-1, 8).copy()
    colors, picks = a[:, :4].view("<u2"), a[:, 4:].view("<u4")
    assert not (colors[:, 0] < colors[:, 1]).any()                  # it would have three colors and black
    picks[colors[:, 0] == colors[:, 1]] = 0
    return a.tobytes()


def files():
    """What goes into the package, as pairs of a file and its place; nothing if the picture cannot be made: the game then shows its own."""
    if not OUT.is_file() or OUT.stat().st_mtime < c.Path(__file__).stat().st_mtime:
        try:
            main()
        except (OSError, SystemExit) as e:
            print(f"WARNING: the package gets no picture of the controls: {e}")
            return []
    return [(OUT, "how_to_play.bin")]


def main():
    OUT.parent.mkdir(parents=True, exist_ok=True)
    im = draw()
    im.resize((W, H), Image.LANCZOS).save(OUT.with_suffix(".png"))
    data = c.dxt(im.resize((1024, 1024), Image.LANCZOS).convert("RGBA"), "DXT3")
    OUT.write_bytes(both_ways(np.frombuffer(data, dtype=np.uint8).reshape(-1, 16)[:, 8:].tobytes()))
    print(OUT, OUT.stat().st_size)


if __name__ == "__main__":
    main()
