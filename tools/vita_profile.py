"""Shows where the game running on the Vita spends its time (see vita/host/sampler_vita.c).

build/vita/postal2.elf must be the build that runs, or name another with --elf.

usage: python tools/vita_profile.py [--elf ELF] [--file PROFILE] [--callers NAME]
"""
import argparse
import bisect
import collections
import io
import struct
import sys
import time

import difftest as d
import vita_log
import vita_remote

ADDRESS = vita_remote.ADDRESS.read_text().strip()

REMOTE = "ux0:data/postal2/"


def fetch(target):
    f = vita_remote.connect(ADDRESS)
    try:
        f.delete(vita_remote.path(REMOTE + "profile.bin"))
    except Exception:
        pass
    f.storbinary("STOR " + vita_remote.path(REMOTE + "profile.txt"), io.BytesIO(b"1"))
    f.quit()
    time.sleep(14)
    for _ in range(20):
        time.sleep(2)
        try:
            f = vita_remote.connect(ADDRESS)
            if vita_remote.get(f, REMOTE + "profile.bin", target) > 8:
                break
        except Exception:
            continue
    else:
        sys.exit("no profile came")
    log = d.ROOT / "build/console/remote_log.txt"
    vita_remote.get(f, REMOTE + "log.txt", log)
    lines = open(log, encoding="utf-8", errors="replace").read().splitlines()
    print([line for line in lines if line.startswith("PROFILE")][-1])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--elf")
    p.add_argument("--file")
    p.add_argument("--callers", help="who calls this function, by share")
    p.add_argument("--most", type=int, default=45)
    args = p.parse_args()
    if args.elf:
        vita_log.ELF = d.ROOT / args.elf
    file = args.file or d.ROOT / "build/console/profile.bin"
    if not args.file:
        fetch(file)
    raw = open(file, "rb").read()
    low, count = struct.unpack_from("<2I", raw)
    table, base = vita_log.symbols(), vita_log.code_base()
    starts = [a for a, _ in table]

    def name(address):
        at = (address & ~1) - low + base
        i = bisect.bisect_right(starts, at) - 1
        return table[i][1] if i >= 0 and 0 <= at - base < 0x4000000 else "?"

    alone, within, callers = collections.Counter(), collections.Counter(), collections.Counter()
    for n in range(count):
        row = struct.unpack_from("<24I", raw, 8 + 96 * n)
        chain = [name(row[0])]
        for word in row[1:]:
            if word and (caller := name(word)) != chain[-1]:
                chain.append(caller)
        alone[chain[0]] += 1
        for one in set(chain):
            within[one] += 1
        if args.callers in chain[:-1]:
            callers[chain[chain.index(args.callers) + 1]] += 1
    print(f"{count} samples\n  itself                                   | with what it calls (rough)")
    for (a, x), (b, y) in zip(alone.most_common(args.most), within.most_common(args.most)):
        print(f"  {100 * x / count:5.1f}% {a:<34}| {100 * y / count:5.1f}% {b}")
    for one, n in callers.most_common(12):
        print(f"  called from {one}: {100 * n / count:.1f}%")


if __name__ == "__main__":
    main()
