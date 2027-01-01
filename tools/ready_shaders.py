"""Collects the shaders the game needs, so that the Vita can make them all once and the app can bring them along.

usage: python tools/ready_shaders.py collect [--jobs N] [MAP...]    plays every level on the PC without drawing; keys go to build/shaders
Without maps: the menu and all levels of the single game. A level takes one to four minutes, several run at once.

       python tools/ready_shaders.py list [--seen]     writes build/ready/todo.bin; with all mixes of lights, or only those that were seen
       python tools/ready_shaders.py send              gives the list to the Vita and starts the game, which compiles instead of playing
       python tools/ready_shaders.py fetch             gets the compiled shaders and packs them: build/ready/shaders.bin, for the app
Then tools/vita_build.py or tools/vita_remote.py update."""
import argparse
import collections
import ftplib
import itertools
import os
import struct
import subprocess
import sys
import threading
import queue
from pathlib import Path

import difftest as d
import vita_remote as r

GAME = Path(os.environ.get("POSTAL2", r"C:\Program Files (x86)\Steam\steamapps\common\POSTAL2Complete"))
WEAPONS = ("Inventory.ShotGunWeapon Inventory.MachineGunWeapon Inventory.GasCanWeapon Inventory.MolotovWeapon Inventory.GrenadeWeapon Inventory.ScissorsWeapon "
           "Inventory.LauncherWeapon Inventory.NapalmWeapon Inventory.PlagueWeapon Inventory.BatonWeapon Inventory.ShovelWeapon Inventory.MatchesWeapon "
           "Inventory.CowHeadWeapon Inventory.RifleWeapon Inventory.ShockerWeapon Inventory.PistolWeapon AWInventory.MacheteWeapon AWInventory.ScytheWeapon "
           "AWInventory.SledgeWeapon AWPStuff.ChainsawWeapon AWPStuff.BaseballBatWeapon AWPStuff.FlameWeapon AWPStuff.NukeWeapon EDStuff.AxeWeapon "
           "EDStuff.DynamiteWeapon EDStuff.MP5Weapon Inventory.UrethraWeapon Inventory.SawnOffWeapon").split()


def steps(number, shift=0):
    """Look around in a full circle, walk, and shoot with three weapons, others in each level."""
    out = ["5:pad 0 0 0 70 0 0", "30:pad 0 0 100 70 20 0"]
    for i in range(3):
        out += [f"25:give {WEAPONS[(3 * number + i + shift) % len(WEAPONS)]}", "8:pad 0 0 60 60 0 2", "20:pad 0 0 0 0 0 0", "4:pad 0 30 60 -70 -10 2", "20:pad 0 0 100 0 0 1"]
    return "|".join(out + ["20:end"])


def collect(maps, jobs, seconds, shift, world):
    (d.ROOT / "build/shaders").mkdir(parents=True, exist_ok=True)
    work, lock, bad = queue.Queue(), threading.Lock(), []
    for item in enumerate(maps):
        work.put(item)

    def worker(n):
        while True:
            try:
                number, name = work.get_nowait()
            except queue.Empty:
                return
            run = f"collect_{n}"
            command = [sys.executable, str(d.ROOT / "tools/boot.py"), "--no-build", "--draw", "--name", run, "--seconds", str(seconds), "--steps", "20:end" if world else steps(number, shift)]
            subprocess.run(command + ([name] if name else []), capture_output=True, creationflags=d.PROCESS, env={**os.environ, **({"P2_BOOT": str(d.ROOT / "build/boot/boot_world")} if world else {}), "P2_ENV": "P2_KEYS=1 " + os.environ.get("P2_ENV", "")})
            text = (d.ROOT / f"build/{run}.txt").read_text(encoding="utf-8", errors="replace")
            ended = "STEP 20:end" in text
            why = "" if ended else next((line for line in text.splitlines() if line.startswith(("FAULT", "TRAP", "out of memory"))), "ran out of time")
            with lock:
                bad.extend([] if ended else [name])
                if not ended:
                    (d.ROOT / f"build/collect_{name}.txt").write_text(text, encoding="utf-8")
                print(f"{name or 'menu'}: {'done' if ended else why[:120]}, {len(list((d.ROOT / 'build/shaders').glob('*.key')))} shaders", flush=True)
    threads = [threading.Thread(target=worker, args=(n,)) for n in range(jobs)]
    [t.start() for t in threads]
    [t.join() for t in threads]
    print("not to the end:", " ".join(bad) or "none")


KEYS, READY, THERE = d.ROOT / "build/shaders", d.ROOT / "build/ready", "ux0:data/postal2/shaders/"
DISSOLVES = 4                                   # SHADER_DISSOLVES in shaders.h: a level never has it, the renderer chooses it
LIGHTS, MOST = slice(15, 23), 8                 # in vertex_key; the lister checks the place


def mixes():
    """Every way to have up to eight lights of three types, the highest type first, as shader_keys() sorts them."""
    return [bytes([3] * a + [2] * b + [1] * c).ljust(MOST, b"\0") for a, b, c in itertools.product(range(MOST + 1), repeat=3) if a + b + c <= MOST]


def chosen(seen_only):
    """Keys to compile, what is surely needed first: all that were seen, then the lit materials with the other mixes."""
    vertex = [p.read_bytes() for p in sorted(KEYS.glob("v_*.key"))]
    pixel = [p.read_bytes() for p in sorted(KEYS.glob("f_*.key"))]
    rows = [b"\2" + bytes([i]) for i in range(4)] + [b"\1" + k for k in pixel] + [b"\0" + k for k in vertex]
    if not seen_only:
        fogs, tests = {k[1] for k in pixel}, {k[3] for k in pixel}          # a level may be without fog, a material have a test for transparency
        fogs |= {DISSOLVES} if 1 in fogs else set()
        rows += [b"\1" + bytes([k[0], fog, k[2], test]) + k[4:] for k in pixel for fog in sorted(fogs) for test in sorted(tests)]
        fogs = {k[3] for k in vertex}
        rows += [b"\0" + k[:3] + bytes([fog]) + k[4:] for k in vertex for fog in sorted(fogs)]
        rows += more(vertex)
    return list(dict.fromkeys(rows))


def more(vertex):
    """Materials seen with many mixes of lights get all of them, the rest the mixes most often seen."""
    with_mixes, seen = {}, collections.Counter()
    for key in vertex:
        if key[2]:
            with_mixes.setdefault((key[:LIGHTS.start], key[LIGHTS.stop:]), set()).add(key[LIGHTS])
            seen[key[LIGHTS]] += 1
    common = [mix for mix, _ in seen.most_common(40)]
    return [b"\0" + before + mix + after for (before, after), had in sorted(with_mixes.items(), key=lambda i: -len(i[1]))
            for mix in (mixes() if len(had) >= 5 else common)]


def write_list(seen_only):
    READY.mkdir(parents=True, exist_ok=True)
    program, host = READY / "shader_list", d.ROOT / "vita/host"
    subprocess.run([d.clang(), "--target=i686-linux-android24", "-O2", "-static", f"-I{host}", str(d.ROOT / "vita/tests/shader_list.c"), str(host / "shaders.c"),
                    "-lm", "-o", str(program)], check=True)
    wsl = ["wsl", "-d", "Ubuntu", "--"]
    sizes = subprocess.run([*wsl, d.wsl(program), "sizes"], capture_output=True, text=True, check=True).stdout.split()
    keys = [next(KEYS.glob(f"{kind}_*.key")).stat().st_size for kind in "vf"]
    if [int(x) for x in sizes] != [*keys, LIGHTS.start]:
        sys.exit(f"the keys have changed, collect again: {sizes} {keys}")
    rows = chosen(seen_only)
    (READY / "keys.bin").write_bytes(b"".join(rows))
    subprocess.run([*wsl, d.wsl(program), d.wsl(READY / "keys.bin"), d.wsl(READY / "todo.bin")], check=True)
    print(len(rows), "shaders,", (READY / "todo.bin").stat().st_size, "bytes")


def rows_of(data):
    at, out = 0, {}
    while at + 12 <= len(data):
        kind, hash_, size = struct.unpack_from("<3I", data, at)
        if at + 12 + size > len(data):
            break
        out[kind, hash_] = data[at + 12:at + 12 + size]
        at += 12 + size
    return out


def send():
    ip = r.ADDRESS.read_text().strip()
    f = r.connect(ip)
    with open(READY / "todo.bin", "rb") as data:
        f.storbinary("STOR " + r.path(THERE + "todo.part"), data, 65536)
    for old in ("todo.bin", "todo.done"):
        try:
            f.delete(r.path(THERE + old))
        except ftplib.error_perm:
            pass
    f.rename(r.path(THERE + "todo.part"), r.path(THERE + "todo.bin"))
    f.quit()
    print(r.command(ip, f"launch {r.TITLE}"))


def fetch():
    f = r.connect(r.ADDRESS.read_text().strip())
    print(r.get(f, THERE + "made.bin", READY / "made.bin"), "bytes")
    f.quit()
    made, wanted = rows_of((READY / "made.bin").read_bytes()), rows_of((READY / "todo.bin").read_bytes())
    refused = [k for k in wanted if made.get(k) == b""]
    made = {k: v for k, v in made.items() if v}
    missing = [k for k in wanted if k not in made]
    print(len(wanted), "wanted,", len(missing), "not made, of these the compiler refuses", len(refused))
    entries = sorted(made)                       # also those of earlier lists: which mixes of lights are the common ones changes with each collection
    at, index = 8 + 16 * len(entries), b""
    for k in entries:
        index += struct.pack("<4I", *k, at, len(made[k]))
        at += len(made[k])
    (READY / "shaders.bin").write_bytes(b"P2SH" + struct.pack("<I", len(entries)) + index + b"".join(made[k] for k in entries))
    print("shaders.bin:", len(entries), "shaders,", at, "bytes")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("action", choices=["collect", "list", "send", "fetch"])
    p.add_argument("maps", nargs="*")
    p.add_argument("--shift", type=int, default=0, help="other weapons in each level than the last time")
    p.add_argument("--world", action="store_true", help="what the renderer of our own needs (world_test.c): only the start of each level, with build/boot/boot_world")
    p.add_argument("--seen", action="store_true")
    p.add_argument("--jobs", type=int, default=7)
    p.add_argument("--seconds", type=int, default=240)
    args = p.parse_intermixed_args()
    if args.action != "collect":
        return {"list": lambda: write_list(args.seen), "send": send, "fetch": fetch}[args.action]()
    maps = args.maps or [""] + sorted(m.name for m in (GAME / "Maps").glob("*.fuk") if not m.name.startswith(("MP", "Startup-MP", "TestSub", "Entry")))
    collect(maps, args.jobs, args.seconds, args.shift, args.world)


if __name__ == "__main__":
    main()
