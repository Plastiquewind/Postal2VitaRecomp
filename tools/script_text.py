"""Prints the source text of a class from one of the game's script packages (.u), or searches all texts.

usage: python tools/script_text.py PACKAGE CLASS          e.g. Shell MenuMain
       python tools/script_text.py --find REGEX [PACKAGE]...
"""
import re
import struct
import sys
from pathlib import Path

from boot import GAME


class Package:
    def __init__(self, path):
        self.data = path.read_bytes()
        d = self.data
        version, _flags, names, name_at, exports, export_at, imports, import_at = struct.unpack_from("<8I", d, 4)
        self.version = version & 0xFFFF
        self.names, at = [], name_at
        for _ in range(names):
            text, at = self.string(at)
            self.names.append(text)
            at += 4
        self.imports, at = [], import_at
        for _ in range(imports):
            _, at = self.index(at)
            _, at = self.index(at)
            at += 4
            n, at = self.index(at)
            self.imports.append(self.names[n])
        self.exports, at = [], export_at
        for _ in range(exports):
            cls, at = self.index(at)
            sup, at = self.index(at)
            outer = struct.unpack_from("<i", d, at)[0]
            n, at = self.index(at + 4)
            at += 4
            size, at = self.index(at)
            offset = 0
            if size:
                offset, at = self.index(at)
            self.exports.append((self.names[n], cls, sup, outer, size, offset))

    def index(self, at):
        b = self.data[at]
        at += 1
        value, sign = b & 0x3F, b & 0x80
        if b & 0x40:
            shift = 6
            while True:
                b = self.data[at]
                at += 1
                value |= (b & 0x7F) << shift
                shift += 7
                if not b & 0x80:
                    break
        return (-value if sign else value), at

    def string(self, at):
        n, at = self.index(at)
        if n < 0:
            return self.data[at:at - 2 * n].decode("utf-16le").rstrip("\0"), at - 2 * n
        return self.data[at:at + n].decode("latin1").rstrip("\0"), at + n

    def name_of(self, i):
        return "" if not i else self.exports[i - 1][0] if i > 0 else self.imports[-i - 1]

    def texts(self):
        """(class, source text) of each class whose source is in the package."""
        for name, cls, _, outer, size, offset in self.exports:
            if self.name_of(cls) != "TextBuffer" or name != "ScriptText":
                continue
            at = offset
            _, at = self.index(at)                      # no properties: the name None
            text, _ = self.string(at + 8)
            yield self.name_of(outer), text


def main():
    folder = Path(GAME) / "System"
    if sys.argv[1] == "--find":
        paths = [folder / f"{p}.u" for p in sys.argv[3:]] or sorted(folder.glob("*.u"))
        for path in paths:
            for name, text in Package(path).texts():
                for n, line in enumerate(text.splitlines(), 1):
                    if re.search(sys.argv[2], line, re.I):
                        print(f"{path.stem}.{name}:{n}: {line.strip()[:200]}")
        return
    for name, text in Package(folder / f"{sys.argv[1]}.u").texts():
        if name.lower() == sys.argv[2].lower():
            print(text)


if __name__ == "__main__":
    main()
