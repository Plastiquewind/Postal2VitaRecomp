"""Copies what the Vita needs to its memory card: the app, the game's own files, and the modules prepared from them.

The card shows up as a drive when VitaShell is in USB mode. Everything goes to data/postal2 there, the app to
data/postal2.vpk. The settings for the Vita's screen go to data/postal2/save, unless there are some already. Files that are already there, with the same size and time, are left alone; nothing is deleted.

usage: python tools/vita_copy.py DRIVE [--app-only] [--dry-run]        e.g. python tools/vita_copy.py E:
"""
import argparse
import shutil
import sys
import time
from pathlib import Path

import difftest as d
from boot import GAME, settings, user_settings

# The expansions (4 GB) are games of their own; movies do not play yet; saves and the cache belong to the PC.
FOLDERS = ("System", "Textures", "Maps", "StaticMeshes", "Animations", "Sounds", "Music", "KarmaData")


def plan(root, app_only):
    """(source, target) of each file."""
    yield d.ROOT / "build/vita/postal2.vpk", root / "data/postal2.vpk"
    for source in sorted((d.ROOT / "generated/input").iterdir()):
        yield source, root / "data/postal2/system" / source.name
    if app_only:
        return
    for name in FOLDERS:
        for source in sorted((Path(GAME) / name).rglob("*")):
            if source.is_file():
                yield source, root / "data/postal2/game" / source.relative_to(GAME)


def same(source, target):
    if not target.exists():
        return False
    a, b = source.stat(), target.stat()
    return a.st_size == b.st_size and abs(a.st_mtime - b.st_mtime) <= 2         # the card counts in steps of two seconds


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("drive")
    p.add_argument("--app-only", action="store_true", help="only the app and the prepared modules")
    p.add_argument("--dry-run", action="store_true", help="only say how much there is to copy")
    args = p.parse_args()
    root = Path(args.drive.rstrip("\\/") + "/")
    files = list(plan(root, args.app_only))
    todo = [(a, b) for a, b in files if not same(a, b)]
    size = sum(a.stat().st_size for a, _ in todo)
    print(f"{len(files)} files, {len(todo)} to copy, {size / 1e6:.0f} MB", flush=True)
    if args.dry_run:
        return
    if not (root / "data").is_dir():
        sys.exit(f"{root} has no folder named data: is this the Vita's card?")
    if shutil.disk_usage(root).free < size + 200_000_000:
        sys.exit("not enough room there")
    done, said = 0, time.time()
    for source, target in todo:
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
        if target.stat().st_size != source.stat().st_size:
            sys.exit(f"{target} came out wrong")
        done += source.stat().st_size
        if time.time() - said > 20:
            said = time.time()
            print(f"{done / 1e6:.0f} MB", flush=True)
    ini = root / "data/postal2/save/System/Postal2.ini"
    if not ini.exists():
        ini.parent.mkdir(parents=True, exist_ok=True)
        ini.write_bytes(settings(True))
    ini = ini.with_name("User.ini")
    old = ini.read_bytes() if ini.exists() else None
    if old is None or old[:2] not in (b"\xff\xfe", b"\xfe\xff"):
        new = user_settings(old.decode("latin1") if old is not None else None)
        if new != old:
            ini.write_bytes(new)
            print("User.ini: pictures of PlayStation buttons")
    print("done; take the drive out safely before the Vita leaves USB mode")


if __name__ == "__main__":
    main()
