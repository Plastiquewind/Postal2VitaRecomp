"""Records which data the game and its renderer both touch, to see what could go to the Vita's second core (vita/tests/touch.c).

usage: python tools/touch_record.py [--build-only | --play NAME | --read]
  without a word: build, play three levels side by side, and write build/touch/report.txt
"""
import argparse
import bisect
import os
import re
import subprocess
import sys
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import boot
import difftest as d
import runtime_header
import vita_build as v

OUT = d.ROOT / "build/touch"
TRACE = ["-fsanitize-coverage=func,trace-pc-guard,trace-loads,trace-stores", "-fno-builtin-memcpy", "-fno-builtin-memmove", "-fno-builtin-memset"]
STEPS = "5:touch 48|2:pad 0 0 100 0 0 0|12:pad 0 0 0 80 0 0|12:pad 0 60 80 -60 0 2|12:pad 1000 0 100 0 0 0|14:end"
STACK_END = 0x991FF000
RUNS = {"home": "suburbs-3.fuk", "town": "suburbs-1.fuk", "mall": "EastMall.fuk"}


def build(jobs):
    include, cc = Path(runtime_header.write()), d.clang()
    work = [(s, OUT / "obj" / n / (s.stem + ".o"), v.lifted_options(include, d.code(n))) for n in d.files() for s in sorted(d.code(n).glob("*.c"))]

    def one(item):
        source, target, options = item
        if target.exists() and target.stat().st_mtime > max(source.stat().st_mtime, (include / "recomp_types.h").stat().st_mtime):
            return target
        target.parent.mkdir(parents=True, exist_ok=True)
        part = target.with_suffix(".part")
        r = subprocess.run([cc, *d.ARM, *map(str, options), "-O1", *TRACE, "-c", str(source), "-o", str(part)], capture_output=True, text=True, creationflags=d.PROCESS)
        if r.returncode:
            raise SystemExit(f"{source}: {r.stderr[:1500]}")
        part.replace(target)
        return target
    with ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(one, sorted(work, key=lambda w: -w[0].stat().st_size)))
    subprocess.run([cc, *d.ARM, "-O2", "-Wall", "-Wextra", "-fno-strict-aliasing", "-fno-builtin", f"-I{include}", f"-I{d.ROOT / 'generated'}", f"-I{d.ROOT / 'vita/host'}",
                    "-c", str(d.ROOT / "vita/tests/touch.c"), "-o", str(OUT / "touch.o")], check=True)
    boot.build(objects, OUT / "boot", [f"-Wl,--wrap={n}" for n in ("memcpy", "memmove", "memset", "gpu_draw")], [*TRACE, "-DTOUCH_RECORD"], [OUT / "touch.o"])


def play(name, steps=STEPS):
    env = {**os.environ, "P2_BOOT": str(OUT / "boot")}
    subprocess.run([sys.executable, str(d.ROOT / "tools/boot.py"), "--no-build", "--name", f"touch_{name}", "--draw", "--seconds", "2400", "--steps", steps, RUNS[name]],
                   capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    text = (d.ROOT / f"build/touch_{name}.txt").read_text(encoding="utf-8", errors="replace")
    print(name, re.findall(r"TOUCH drawings.*|TRAP.*|FAULT.*", text)[:4], flush=True)


def report():
    nm = d.clang().replace("clang.exe", "llvm-nm.exe")
    rows = sorted((int(w[0], 16) & ~1, w[2]) for w in (l.split() for l in subprocess.run([nm, str(OUT / "boot")], capture_output=True, text=True).stdout.splitlines())
                  if len(w) == 3 and w[1] in "tTwW" and not w[2].startswith("$"))
    starts = [r[0] for r in rows]

    def name(a):
        return rows[bisect.bisect_right(starts, int(a, 16)) - 1][1]
    lines = []
    for run in RUNS:
        path = d.ROOT / f"build/touch_{run}.txt"
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        text = text[max(text.rfind("TOUCH drawings"), 0):]
        n = re.search(r"TOUCH drawings (\d+).*", text)
        if not n:
            lines.append(f"{run}: no record")
            continue
        drawings = max(int(n[1]) - 1, 1)
        lines.append(f"\n==== {run}: {n[0]}")
        method = {}
        for i, va, count in re.findall(r"TOUCH_CALLS (\d+) (\w+) (\d+)", text):
            method[i] = va
            lines.append(f"  called {va} {int(count) / drawings:8.1f} a drawing")
        ran = sorted({name(a) for a in re.findall(r"TOUCH_RUNS (\w+)", text)})
        lines.append(f"  the renderer ran {len(ran)} functions: " + " ".join(ran))
        sums = defaultdict(lambda: [0, 0, set(), ""])
        for kind, m, phase, where, game, renderer, count, seen, example in re.findall(r"TOUCH_CLASH (\S+) (\d+) (\w+) (\w+) (\w+) (\w+) (\d+) (\d+) (\w+)", text):
            # The recorder only guesses where the stack is: the main thread's ends at STACK_END, where its thread block begins.
            at = int(example, 16)
            where = "thread" if at - STACK_END < 0x1000 and at >= STACK_END else "stack" if STACK_END - 0x100000 < at < STACK_END else "heap"
            s = sums[phase, kind, where, name(game), name(renderer)]
            s[0] += int(count)
            s[1] = max(s[1], int(seen))
            s[2].add(method.get(m, m))
            s[3] = example
        for key, s in sorted(sums.items(), key=lambda i: (i[0][:3], -i[1][0])):
            lines.append(f"  {key[0]:8}{key[1]:11}{key[2]:6} game {key[3]:26} renderer {key[4]:26} {s[0] / drawings:9.1f} words a drawing, in {s[1]:3} of {drawings}, "
                         f"at {s[3]}, by {' '.join(sorted(s[2]))}")
    (OUT / "report.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("wrote", OUT / "report.txt", len(lines), "lines")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--jobs", type=int, default=12)
    p.add_argument("--build-only", action="store_true")
    p.add_argument("--play", choices=RUNS)
    p.add_argument("--read", action="store_true")
    args = p.parse_args()
    if args.play:
        play(args.play)
    elif not args.read:
        build(args.jobs)
        if args.build_only:
            return
        with ThreadPoolExecutor(len(RUNS)) as pool:
            list(pool.map(play, RUNS))
    report()


if __name__ == "__main__":
    main()
