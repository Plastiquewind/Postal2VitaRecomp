"""Turns the addresses in a log from the Vita (ux0:data/postal2/log.txt) into function names.

The log's CODE line says where the app lay in memory; build/vita/postal2.elf must be the build that ran.

usage: python tools/vita_log.py LOG
"""
import argparse
import bisect
import re
import subprocess
import sys

import difftest as d

ELF = d.ROOT / "build/vita/postal2.elf"


def symbols():
    """Sorted (address, name) of every function."""
    nm = d.clang().replace("clang.exe", "llvm-nm.exe")
    r = subprocess.run([nm, "--defined-only", str(ELF)], capture_output=True, text=True, creationflags=d.PROCESS)
    if r.returncode:
        sys.exit(r.stderr[:2000])
    rows = (line.split() for line in r.stdout.splitlines())
    return sorted((int(x[0], 16) & ~1, x[2]) for x in rows if len(x) == 3 and x[1] in "tTwW" and not x[2].startswith("$"))


def code_base():
    """Where the ELF has its first loaded segment, which the CODE line's address stands for."""
    r = subprocess.run([d.clang().replace("clang.exe", "llvm-readelf.exe"), "-lW", str(ELF)], capture_output=True, text=True, creationflags=d.PROCESS)
    found = re.search(r"^\s*LOAD\s+\S+\s+(0x[0-9a-f]+)", r.stdout, re.M)
    if not found:
        sys.exit(f"no code in {ELF}")
    return int(found[1], 16)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("log")
    args = p.parse_args()
    table, elf_base, base, end = symbols(), code_base(), None, 0
    starts = [a for a, _ in table]

    def name(address):
        if base is None or not base <= address < end:
            return "-"
        at = (address & ~1) - base + elf_base
        i = bisect.bisect_right(starts, at) - 1
        return f"{table[i][1]}+0x{at - table[i][0]:X}" if i >= 0 else "?"

    for line in open(args.log, encoding="utf-8", errors="replace"):
        line = line.rstrip("\n")
        if m := re.match(r"CODE ([0-9A-F]{8}), (\d+) KB", line):
            base = int(m[1], 16)
            end = base + (int(m[2]) + 1) * 1024
        if m := re.match(r"TRACE ((?:[0-9A-F]{8} ?)+)", line):
            words = [int(w, 16) for w in m[1].split()]
            print("TRACE: where it stopped, the return address, then what the stack holds")
            for w in words:
                print(f"  {w:08X}  {name(w)}")
        else:
            print(line)


if __name__ == "__main__":
    main()
