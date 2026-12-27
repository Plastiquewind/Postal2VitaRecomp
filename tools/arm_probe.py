"""Phase 0: compile the trial lift for a Cortex-A9 (Thumb-2, NEON) with the Android NDK's clang, only to learn
whether it compiles and how big the code gets. Objects are never linked or run. Idle priority, no window.

The ARM64 runtime header is copied to build/arm_probe/inc and patched there; the shared host is not touched.
usage: python tools/arm_probe.py [-O LEVEL] [--jobs N] [module]...
"""
import argparse
import collections
import glob
import json
import os
import re
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = Path("C:/AndroidPorts/android-win32-d3d9-host/runtime")
OUT = ROOT / "build/arm_probe"
FLAGS = 0x40 | 0x08000000


def header():
    (OUT / "inc").mkdir(parents=True, exist_ok=True)
    for path in RUNTIME.glob("*.h"):
        text = path.read_text(encoding="utf-8")
        if path.name == "recomp_types.h":
            for old, new in (
                    ("#if defined(_MSC_VER) || !defined(__aarch64__)", "#if 0"),
                    ("0x2000000000ull", "0u"),
                    ("#if defined(__aarch64__)\n#include <arm_neon.h>", "#if 1\n#include <arm_neon.h>"),
                    ('__asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));', "ticks = 0;"),
                    ("(unsigned __int128)ticks", "ticks")):
                if old not in text:
                    raise SystemExit(f"header changed, not found: {old}")
                text = text.replace(old, new)
        (OUT / "inc" / path.name).write_text(text, encoding="utf-8")


def sizes(path):
    """Bytes of code and of read-only data in an ELF32 object."""
    d = path.read_bytes()
    off, = struct.unpack_from("<I", d, 32)
    step, count, _ = struct.unpack_from("<HHH", d, 46)
    code = other = 0
    for i in range(count):
        _, kind, flags, _, _, size = struct.unpack_from("<6I", d, off + i * step)
        if flags & 2 and kind != 8:
            if flags & 4:
                code += size
            else:
                other += size
    return code, other


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("-O", dest="level", default="2")
    p.add_argument("--jobs", type=int, default=5)
    p.add_argument("modules", nargs="*")
    args = p.parse_args()
    clang = sorted(glob.glob(os.path.expandvars(
        r"%LOCALAPPDATA%\Android\Sdk\ndk\29*\toolchains\llvm\prebuilt\windows-x86_64\bin\clang.exe")))[-1]
    header()
    names = args.modules or [r.parent.name for r in (ROOT / "generated").glob("*/report.json")
                             if json.loads(r.read_text()).get("status") == "GENERATED"]
    work = [(n, s) for n in names for s in sorted((ROOT / "generated" / n).glob("*.c"))]
    work.sort(key=lambda w: -w[1].stat().st_size)
    objects = OUT / f"O{args.level}"

    def build(item):
        name, source = item
        target = objects / name / (source.stem + ".o")
        target.parent.mkdir(parents=True, exist_ok=True)
        try:
            r = subprocess.run([clang, "--target=armv7a-linux-androideabi24", "-mcpu=cortex-a9", "-mfpu=neon", "-mthumb",
                                f"-O{args.level}", "-w", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                                "-fno-strict-aliasing", f"-I{OUT / 'inc'}", f"-I{ROOT / 'generated'}",
                                f"-I{source.parent}", "-c", str(source), "-o", str(target)],
                               capture_output=True, text=True, creationflags=FLAGS, timeout=1200)
        except subprocess.TimeoutExpired:
            return name, source.name, None, ["timeout after 1200 s"]
        if r.returncode:
            return name, source.name, None, re.findall(r"error: (.*)", r.stderr)[:3] or [r.stderr[-200:]]
        return name, source.name, sizes(target), []

    total, failed = collections.defaultdict(lambda: [0, 0, 0]), []
    with ThreadPoolExecutor(args.jobs) as pool:
        for name, source, size, errors in pool.map(build, work):
            if size is None:
                failed.append((name, source, errors))
            else:
                total[name][0] += size[0]
                total[name][1] += size[1]
                total[name][2] += 1
    for name, (code, other, files) in sorted(total.items(), key=lambda t: -t[1][0]):
        print(f"{name:10} -O{args.level} files {files:4} code {code / 2**20:6.2f} MB  rodata {other / 2**20:5.2f} MB")
    print(f"TOTAL code {sum(t[0] for t in total.values()) / 2**20:.2f} MB, failed files: {len(failed)}")
    for row in failed[:12]:
        print("  FAIL", *row)


if __name__ == "__main__":
    main()
