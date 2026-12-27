"""Prints the original instructions between two addresses, as the lifter found them, with import names and texts.

usage: python tools/listing.py <module> <first address> <last address>
"""
import json
import re
import sys
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parent.parent


def main():
    name, first, last = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
    module = next(m for m in json.loads((ROOT / "config/modules.json").read_text())["modules"] if m["name"] == name)
    pe = pefile.PE(str(ROOT / "generated/input" / module["file"]))
    base, raw = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    imports = {i.address: (i.name or b"#%d" % (i.ordinal or 0)).decode() for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports}
    found = {}
    for source in (ROOT / "generated" / name).glob("functions_*.c"):
        for m in re.finditer(r"/\* 0x([0-9A-F]{8}): (.*?) \*/", source.read_text()):
            address = int(m[1], 16)
            if first <= address <= last:
                found[address] = m[2]
    for address, text in sorted(found.items()):
        notes = []
        for value in (int(v, 16) for v in re.findall(r"0x[0-9a-f]{8}", text)):
            if value in imports:
                notes.append(imports[value])
            elif base <= value < base + len(raw):
                words = raw[value - base:value - base + 160].decode("utf-16-le", "ignore").split("\0")[0]
                if len(words) > 1 and words.isascii() and words.isprintable():
                    notes.append(repr(words))
        print(f"{address:08X} {text}" + ("   ; " + " ".join(notes) if notes else ""))


if __name__ == "__main__":
    main()
