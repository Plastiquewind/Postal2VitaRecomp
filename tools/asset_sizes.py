"""Adds up the size in the game's packages of the objects a run had loaded, for one class. With -lazy the engine leaves
texture pixels and sound samples in the files, so its own list of objects does not show them.

usage: python tools/asset_sizes.py <log of boot.py --profile> [class]
"""
import collections
import os
import re
import struct
import sys
from pathlib import Path

GAME = Path(os.environ.get("POSTAL2_GAME", "C:/Program Files (x86)/Steam/steamapps/common/POSTAL2Complete"))
FOLDERS = ("Textures", "Sounds", "StaticMeshes", "Animations", "System", "Maps")


def index(data, at):
    """The packages' compact integers: a sign, then 6 bits, then 7 bits a byte."""
    first = data[at]
    at += 1
    value, shift, more = first & 0x3F, 6, first & 0x40
    while more:
        value |= (data[at] & 0x7F) << shift
        more = data[at] & 0x80
        shift += 7
        at += 1
    return (-value if first & 0x80 else value), at


def exports(path):
    """{path of the object in the package, lower case: size in the file}"""
    data = path.read_bytes()
    tag, _, _, names, names_at, count, at = struct.unpack_from("<IIIIIII", data)
    if tag != 0x9E2A83C1:
        return {}
    texts = []
    for _ in range(names):
        length, names_at = index(data, names_at)
        if length < 0:
            texts.append(data[names_at:names_at - 2 * length].decode("utf-16-le").rstrip("\0"))
            names_at -= 2 * length
        else:
            texts.append(data[names_at:names_at + length].decode("latin1").rstrip("\0"))
            names_at += length
        names_at += 4
    rows = []
    for _ in range(count):
        _, at = index(data, at)
        _, at = index(data, at)
        outer = struct.unpack_from("<i", data, at)[0]
        name, at = index(data, at + 4)
        size, at = index(data, at + 4)
        if size:
            _, at = index(data, at)
        rows.append((outer, texts[name], size))

    def full(i):
        outer, name, _ = rows[i]
        return (full(outer - 1) + "." if outer > 0 else "") + name
    return {full(i).lower(): rows[i][2] for i in range(count)}


def main():
    wanted = sys.argv[2] if len(sys.argv) > 2 else "Texture"
    names = {m[1].lower() for m in re.finditer(rf"debug: Log: +{wanted} (\S+\.\S+) +\d+ +\d+",
                                               Path(sys.argv[1]).read_text(encoding="utf-8"))}
    files = {f.stem.lower(): f for folder in FOLDERS if (GAME / folder).is_dir() for f in (GAME / folder).iterdir() if f.is_file()
             and f.suffix.lower() in (".utx", ".uax", ".usx", ".ukx", ".u", ".fuk")}
    by_package, missing, sizes = collections.Counter(), [], []
    for package, group in _group(names).items():
        table = exports(files[package]) if package in files else {}
        for name in group:
            size = table.get(name)
            if size is None:
                missing.append(f"{package}.{name}")
            else:
                by_package[package] += size
                sizes.append((size, f"{package}.{name}"))
    print(f"{wanted}: {len(sizes)} objects, {sum(s for s, _ in sizes) / 2**20:.1f} MB in the packages; {len(missing)} not found")
    print("by package:", ", ".join(f"{p} {s / 2**20:.1f}" for p, s in by_package.most_common(15)))
    print("largest:", ", ".join(f"{n} {s / 2**20:.2f}" for s, n in sorted(sizes, reverse=True)[:10]))
    if missing:
        print("not found, for example:", ", ".join(sorted(missing)[:6]))


def _group(names):
    groups = collections.defaultdict(list)
    for name in names:
        package, _, rest = name.partition(".")
        groups[package].append(rest)
    return groups


if __name__ == "__main__":
    main()
