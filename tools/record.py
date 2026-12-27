"""Records which ways the translated code takes while the game runs on the PC, for clang to arrange the Vita's code by.

The code is compiled as for the Vita, plus counters, and played in WSL. Loading and playing are counted apart: loading runs some
loops so often that nothing else would seem to matter. The result, build/record/game.profdata, is used by tools/vita_build.py
from then on. After a change of the translated code or the lifter, record again: clang ignores counts of functions that changed.

usage: python tools/record.py [--build-only | --play NAME | --merge]
  without a word: build, play all runs side by side, merge
"""
import argparse
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import boot
import difftest as d
import runtime_header
import vita_build as v

OUT = d.ROOT / "build/record"
# Walks, turns, jumps and shoots in levels of different kinds. Steps are frames after the last one (vita/tests/scenario.c).
WALK = ("15:record|2:pad 0 0 100 0 0 0|50:pad 0 0 0 80 0 0|40:pad 0 60 80 -60 0 2|50:pad 1000 0 100 0 0 0|30:pad 0 -80 0 40 20 2|"
        "40:shot end|2:end")
RUNS = {"home": "suburbs-3.fuk", "town": "suburbs-1.fuk", "mall": "EastMall.fuk"}
NOT_COUNTED = {"core/functions_0031"}       # clang needs longer than five minutes for it with counters
PLAY_WEIGHT = 20                            # against 1 for loading


def compile_all(jobs):
    include, cc, work = Path(runtime_header.write()), d.clang(), []
    for name in d.files():
        folder = d.code(name)
        for source in sorted(folder.glob("*.c")):
            work.append((source, OUT / "obj" / name / (source.stem + ".o"), v.lifted_options(include, folder)))
    shared = max(p.stat().st_mtime for p in (include / "recomp_types.h", d.ROOT / "vita/host/no_loop_count.h"))

    def one(item):
        source, target, options = item
        if target.exists() and target.stat().st_mtime > max(shared, source.stat().st_mtime):
            return
        counters = [] if f"{target.parent.name}/{target.stem}" in NOT_COUNTED else ["-fprofile-instr-generate"]
        target.parent.mkdir(parents=True, exist_ok=True)
        part = target.with_suffix(".part")
        r = subprocess.run([cc, *d.ARM, *map(str, options), *counters, "-c", str(source), "-o", str(part)],
                           capture_output=True, text=True, creationflags=d.PROCESS)
        if r.returncode:
            raise SystemExit(f"{source}: {r.stderr[:1500]}")
        part.replace(target)
    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(one, sorted(work, key=lambda w: -w[0].stat().st_size)))
    return [w[1] for w in work]


def play(name):
    counts = OUT / "counts"
    counts.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "P2_BOOT": str(OUT / "boot"),
           "P2_ENV": f"LLVM_PROFILE_FILE={d.wsl(counts)}/{name}-load.profraw P2_COUNTS={d.wsl(counts)}/{name}-play.profraw"}
    r = subprocess.run([sys.executable, str(d.ROOT / "tools/boot.py"), "--no-build", "--name", f"rec_{name}", "--draw", "--seconds", "1500",
                        "--steps", WALK, RUNS[name]], capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    said = [line for line in r.stdout.splitlines() if line.startswith(("exit", "TRAP", "FAULT", "RECORD", "stopped"))]
    print(name, "; ".join(said) or r.stderr[-500:], flush=True)


def merge():
    files = sorted((OUT / "counts").glob("*.profraw"))
    if not files:
        sys.exit("nothing was recorded")
    tool = d.clang().replace("clang.exe", "llvm-profdata.exe")
    subprocess.run([tool, "merge", "-o", str(v.COUNTS), *[f"-weighted-input={PLAY_WEIGHT if f.stem.endswith('-play') else 1},{f}" for f in files]],
                   check=True)
    print(subprocess.run([tool, "show", str(v.COUNTS)], capture_output=True, text=True).stdout)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--jobs", type=int, default=12)
    p.add_argument("--build-only", action="store_true")
    p.add_argument("--play", choices=RUNS)
    p.add_argument("--merge", action="store_true")
    args = p.parse_args()
    if args.play:
        return play(args.play)
    if not args.merge:
        objects = compile_all(args.jobs)
        boot.build(objects, OUT / "boot", ["-fprofile-instr-generate"])
        print("built", (OUT / "boot").stat().st_size >> 20, "MB", flush=True)
        if args.build_only:
            return
        with ThreadPoolExecutor(len(RUNS)) as pool:
            list(pool.map(play, RUNS))
    merge()


if __name__ == "__main__":
    main()
