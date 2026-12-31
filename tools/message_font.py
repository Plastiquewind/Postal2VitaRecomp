"""Writes vita/host/message_font.h: the letters for the messages of the app before the game runs (vita/host/splash.c).

The letters are Aileron's, which comes with Pillow and is in the public domain (CC0). usage: python tools/message_font.py
"""
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SIZE, HEIGHT = 24, 30


def main():
    font = ImageFont.load_default(SIZE)
    if font.getname()[0] != "Aileron":
        raise SystemExit("another font than expected")
    widths, starts, data = [], [], []
    for code in range(32, 127):
        width = round(font.getlength(chr(code)))
        picture = Image.new("L", (width + width % 2, HEIGHT))
        ImageDraw.Draw(picture).text((0, 0), chr(code), 255, font)
        widths.append(width)
        starts.append(len(data))
        dots = [round(v / 17) for v in picture.tobytes()]
        data += [a | b << 4 for a, b in zip(dots[::2], dots[1::2])]
    text = "/* Written by tools/message_font.py: Aileron (CC0), two dots in a byte, the left one in the lower half. */\n#include <stdint.h>\n"
    text += f"#define LETTER_HEIGHT {HEIGHT}\n"
    for kind, name, values in (("uint8_t", "letter_width", widths), ("uint16_t", "letter_start", starts), ("uint8_t", "letter_dots", data)):
        text += f"static const {kind} {name}[{len(values)}] = {{\n"
        text += "".join(",".join(map(str, values[i:i + 48])) + ",\n" for i in range(0, len(values), 48)) + "};\n"
    (ROOT / "vita/host/message_font.h").write_text(text, newline="\n")
    print(len(data), "bytes of letters")


if __name__ == "__main__":
    main()
