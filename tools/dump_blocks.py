"""Looks through a dump of the engine's blocks (boot.py --profile with P2_ENV="P2_DUMP=FILE") for memory that could be saved.
Usage: python tools/dump_blocks.py build/prof.dump"""
import struct
import sys
from collections import defaultdict
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
blocks, at = [], 0
while at < len(data):
    address, size = struct.unpack_from("<II", data, at)
    blocks.append((address, size, at + 8))
    at += 8 + size
where = {a: (s, p) for a, s, p in blocks}
print(len(blocks), "blocks,", sum(b[1] for b in blocks) >> 10, "KB")


def taken(size):
    """What newlib takes for a block."""
    return max(16, (size + 11) & ~7)


# FMotionChunk has lists of tracks, and a track three lists: rotations of 16 bytes, positions of 12, times of 4.
tracks = []
seen = set()
for address, size, p in blocks:
    if size % 40 and size % 44 and size % 48:
        continue
    for step in (40, 44, 48):
        if size % step or address in seen:
            continue
        good = []
        for i in range(0, size, step):
            w = struct.unpack_from("<%dI" % (step // 4), data, p + i)
            for first in range(0, step // 4 - 8):
                lists = [w[first + 3 * j:first + 3 * j + 3] for j in range(3)]
                if all(q in where and n <= room and n < 5000 and room * unit <= where[q][0] < room * unit + 64
                       for (q, n, room), unit in zip(lists, (16, 12, 4))) and lists[0][1]:
                    good.append(lists)
                    break
        if good and len(good) * 2 >= size // step:
            seen.add(address)
            tracks += good
print(len(tracks), "tracks in", len(seen), "lists")
total = defaultdict(lambda: [0, 0, 0])
unique = {}
for t in tracks:
    for name, (q, n, room), unit in zip(("rotations", "positions", "times"), t, (16, 12, 4)):
        size, p = where[q]
        text = data[p:p + n * unit]
        x = total[name]
        x[0] += 1
        x[1] += taken(size)
        if text not in unique:
            unique[text] = q
            x[2] += len(text)
for name, (count, now, once) in total.items():
    print(f"{name:10} {count:8} lists take {now >> 10:6} KB; each content once, without gaps {once >> 10:6} KB")
same = defaultdict(int)
for address, size, p in blocks:
    same[data[p:p + size]] += 1
again = sorted(((n - 1) * taken(len(t)), n, len(t)) for t, n in same.items() if n > 1)[::-1]
print("same content more than once, all blocks:", sum(a[0] for a in again) >> 10, "KB")
for a in again[:12]:
    print("   ", a)
