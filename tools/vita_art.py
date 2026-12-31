"""Makes the pictures the Vita shows for the app and writes them to build/art: the icon, the picture while the app starts, and the
background and start gate of its LiveArea page (laid out by vita/livearea/template.xml).

They are composed from the player's copy of the game, so the repository holds none of its art:
- The icon is the one of the Android port: the P and the 2 of the game's title, on the stone of the English version's day screens. Other
  languages of the Steam game replace Textures/P2Misc_Full.utx with one that lacks it; keep the English file in game_pc/english/Textures then.
- The others come from the pictures in Steam's library (library_hero.jpg, library_header.jpg, logo.png), taken from game_pc/art, or else from
  Steam's own cache.

The Vita refuses to install an app whose pictures have other sizes or more than 256 colours.

usage: python tools/vita_art.py          tools/vita_build.py calls it too
"""
import io
import os
import struct
from pathlib import Path

from PIL import Image, ImageEnhance, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
GAME = Path(os.environ.get("POSTAL2_GAME", "C:/Program Files (x86)/Steam/steamapps/common/POSTAL2Complete"))
LIBRARY = (ROOT / "game_pc/art", GAME.parents[2] / "appcache/librarycache/223470")
OUT = ROOT / "build/art"
TEMPLATE = ROOT / "vita/livearea/template.xml"
STONE = (78, 590, 950, 917)                     # below the day's name, inside the frame of the 1024 x 1024 picture
CONTENTS = "sce_sys/livearea/contents"
PLACES = {"icon0.png": "sce_sys/icon0.png", "pic0.png": "sce_sys/pic0.png", "bg.png": f"{CONTENTS}/bg.png", "startup.png": f"{CONTENTS}/startup.png"}
SIZES = {"icon0.png": (128, 128), "pic0.png": (960, 544), "bg.png": (840, 500), "startup.png": (280, 158)}


class Package:
    """The tables of an Unreal Engine 2 package, as far as a texture needs them."""

    def __init__(self, path):
        data = self.data = Path(path).read_bytes()
        _, names, name_at, exports, export_at, imports, import_at = struct.unpack_from("<7I", data, 8)
        self.names, at = [], name_at
        for _ in range(names):
            length, at = self.index(at)
            self.names.append(data[at:at + length - 1].decode("latin1"))
            at += length + 4
        self.imports, at = [], import_at
        for _ in range(imports):
            _, at = self.index(at)
            _, at = self.index(at)
            name, at = self.index(at + 4)
            self.imports.append(self.names[name])
        self.exports, at = [], export_at
        for _ in range(exports):
            kind, at = self.index(at)
            _, at = self.index(at)
            name, at = self.index(at + 4)
            size, at = self.index(at + 4)
            place = 0
            if size:
                place, at = self.index(at)
            self.exports.append((kind, self.names[name], place))

    def index(self, at):
        """A compact index: six bits, then seven more in each following byte."""
        first = self.data[at]
        at, value, shift, more = at + 1, first & 0x3F, 6, first & 0x40
        while more:
            byte = self.data[at]
            at, value, shift, more = at + 1, value | (byte & 0x7F) << shift, shift + 7, byte & 0x80
        return (-value if first & 0x80 else value), at

    def texture(self, name):
        """The largest picture of a DXT3 texture."""
        at = next((place for kind, own, place in self.exports
                   if own == name and kind < 0 and self.imports[-kind - 1] == "Texture"), None)
        if at is None:
            raise SystemExit(f"no texture {name}")
        properties = {}
        while True:
            key, at = self.index(at)
            if self.names[key] == "None":
                break
            info = self.data[at]
            at, kind, size = at + 1, info & 15, info >> 4 & 7
            if kind == 10:                      # a structure names itself
                _, at = self.index(at)
            if size < 5:
                length = (1, 2, 4, 12, 16)[size]
            else:
                width = 1 << (size - 5)
                length, at = int.from_bytes(self.data[at:at + width], "little"), at + width
            if kind == 3:                       # true or false, in the info byte itself
                continue
            if info & 0x80:
                at += 1
            properties[self.names[key]] = self.data[at:at + length]
            at += length
        if properties.get("Format") != b"\x07":
            raise SystemExit(f"{name} is not DXT3")
        _, at = self.index(at)                  # how many sizes; the first is the largest
        length, at = self.index(at + 4)
        pixels = self.data[at:at + length]
        width, height = struct.unpack_from("<2I", self.data, at + length)
        header = b"DDS " + struct.pack("<7I44x", 124, 0x81007, height, width, len(pixels), 0, 0) \
            + struct.pack("<2I4s5I", 32, 4, b"DXT3", 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0)
        return Image.open(io.BytesIO(header + pixels)).convert("RGBA")


def library(name):
    for folder in LIBRARY:
        if (folder / name).is_file():
            return Image.open(folder / name)
    raise FileNotFoundError(f"{name} is neither in game_pc/art nor in Steam's cache")


def stone():
    for folder in (GAME, ROOT / "game_pc/english"):
        file = folder / "Textures/P2Misc_Full.utx"
        if file.is_file():
            picture = Package(file).texture("loading5")
            if picture.size == (1024, 1024):
                return picture.convert("RGB").crop(STONE)
    raise FileNotFoundError("the icon's stone is only in the English game: put its Textures/P2Misc_Full.utx into game_pc/english/Textures")


def icon():
    """The Android port's icon with less room around the letters, because the Vita's round mask cuts less than Android's."""
    picture = stone()
    side = picture.height
    left = (picture.width - side) // 2
    ground = picture.crop((left, 0, left + side, side)).resize((432, 432), Image.LANCZOS)
    ground = ImageEnhance.Brightness(ground).enhance(.45).convert("RGBA")
    title = Package(GAME / "Textures/GameCustom.utx").texture("GameTitle_Big")
    letters = Image.new("RGBA", (200, 200))
    letters.alpha_composite(title.crop((84, 30, 216, 186)), (4, 34))
    letters.alpha_composite(title.crop((882, 4, 956, 92)), (116, 0))
    letters = letters.crop(letters.getbbox())
    scale = 205 / max(letters.size)
    letters = letters.resize((round(letters.width * scale), round(letters.height * scale)), Image.LANCZOS)
    ground.alpha_composite(letters, ((432 - letters.width) // 2, (432 - letters.height) // 2))
    return ground.convert("RGB").crop((71, 71, 361, 361)).resize(SIZES["icon0.png"], Image.LANCZOS)


def hero(size):
    """The wide library picture at full height, from near its left end, where the face is."""
    picture = library("library_hero.jpg").convert("RGB")
    width = round(picture.height * size[0] / size[1])
    left = picture.width // 32
    return picture.crop((left, 0, left + width, picture.height)).resize(size, Image.LANCZOS)


def add_title(picture, width, x, y):
    """The game's title around the point x, y, with a dark glow behind it."""
    title = library("logo.png").convert("RGBA")
    title = title.crop(title.getchannel("A").point(lambda v: 255 if v > 20 else 0).getbbox())
    title = title.resize((width, round(title.height * width / title.width)), Image.LANCZOS)
    place = (round(x - width / 2), round(y - title.height / 2))
    glow = Image.new("L", picture.size, 0)
    glow.paste(title.getchannel("A"), place)
    glow = glow.filter(ImageFilter.GaussianBlur(width / 45)).point(lambda v: min(255, int(v * 1.3)))
    picture.paste((15, 3, 0), (0, 0), glow)
    picture.paste(title, place, title)
    return picture


def scene(name):
    """The face and the title: the same for the LiveArea background and the picture while the app starts, so that one passes into the other."""
    width, height = SIZES[name]
    picture = ImageEnhance.Brightness(hero((width, height))).enhance(.8)
    return add_title(picture, round(width * .393), width * .762, height * .17)


def gate():
    width, height = SIZES["startup.png"]
    picture = library("library_header.jpg").convert("RGB")
    picture = picture.resize((round(picture.width * height / picture.height), height), Image.LANCZOS)
    return picture.crop((picture.width - width, 0, picture.width, height))


def make():
    OUT.mkdir(parents=True, exist_ok=True)
    for name, draw in (("icon0.png", icon), ("pic0.png", lambda: scene("pic0.png")), ("bg.png", lambda: scene("bg.png")), ("startup.png", gate)):
        picture = draw()
        if picture.size != SIZES[name]:
            raise ValueError(f"{name} is {picture.size}")
        picture.quantize(palette=picture.quantize(256), dither=Image.FLOYDSTEINBERG).save(OUT / name, optimize=True)


def files():
    """What goes into the package, as pairs of a file and its place; nothing if the pictures cannot be made."""
    made = [OUT / name for name in PLACES]
    if not all(p.is_file() and p.stat().st_mtime >= Path(__file__).stat().st_mtime for p in made):
        try:
            make()
        except (OSError, SystemExit) as e:
            print(f"WARNING: the package gets no icon and no LiveArea pictures: {e}")
            return []
    return [*((OUT / name, place) for name, place in PLACES.items()), (TEMPLATE, f"{CONTENTS}/template.xml")]


if __name__ == "__main__":
    make()
    for made in PLACES:
        print(OUT / made, (OUT / made).stat().st_size)
