"""Measures the frame time in Monday's first level on the Vita: standing at the start, and turning round there.

usage: python tools/vita_measure.py NAME [--update] [--ini FILE] [--elf ELF] [--start "suburbs-3.fuk -everytick"]
  NAME      build/console/NAME_*.txt, .bin and .png are written
  --update  installs build/vita/eboot.bin first
  --ini     puts FILE in place of the game's Postal2.ini on the card
"""
import argparse
import ftplib
import io
import re
import shutil
import subprocess
import sys
import threading
import time

import difftest as d
import vita_level as v
import vita_remote as r

DATA = "ux0:data/postal2/"
OUT = d.ROOT / "build/console"


def store(remote, data):
    f = r.connect(v.IP)
    f.storbinary("STOR " + r.path(DATA + remote), io.BytesIO(data))
    f.quit()


def keep_autosave():
    """Starting a level from args.txt makes the game write its autosave (Save21) over the player's. A copy goes to build/console/saves/TIME."""
    folder = OUT / "saves" / time.strftime("%Y%m%d_%H%M%S")
    folder.mkdir(parents=True)
    for remote in ("save/Save/Save21.usa", "save/System/SavedGameInfo.ini"):
        local = folder / remote.rsplit("/", 1)[1]
        for attempt in range(5):
            try:
                f = r.connect(v.IP)
                try:
                    size = f.size(r.path(DATA + remote))
                except ftplib.error_perm:               # there is none yet
                    f.quit()
                    break
                with open(local, "wb") as out:
                    f.retrbinary("RETR " + r.path(DATA + remote), out.write)
                f.quit()
                if local.stat().st_size == size:
                    break
            except (OSError, EOFError) as error:
                print("copying the autosave, attempt", attempt + 1, "failed:", error, flush=True)
        else:
            sys.exit(f"the autosave could not be copied; {folder} is not complete")
    print("the autosave until now:", folder, flush=True)


def profile(name, elf):
    run = subprocess.run([sys.executable, d.ROOT / "tools/vita_profile.py", *(["--elf", elf] if elf else []), "--most", "60"], capture_output=True, text=True)
    (OUT / f"{name}.txt").write_text(run.stdout + run.stderr)
    shutil.copy(OUT / "profile.bin", OUT / f"{name}.bin")
    m = re.search(r"(\d+) frames in (\d+) ms.*?draws (\d+)", run.stdout)
    print(name, round(int(m[2]) / int(m[1]), 1) if m and int(m[1]) else run.stderr[-300:] or "no", "ms a frame, draws", int(m[3]) // 1000 if m else "", "ms", flush=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("name")
    p.add_argument("--update", action="store_true")
    p.add_argument("--ini")
    p.add_argument("--elf")
    p.add_argument("--start", default="suburbs-3.fuk", help="the level, and other words for the game (-everytick)")
    p.add_argument("--no-profile", action="store_true", help="only the frame times in the game's log: 35 s standing, 35 s turning")
    p.add_argument("--running", action="store_true", help="the level runs already")
    args = p.parse_args()
    if args.running:
        return measure(args)
    keep_autosave()
    r.command(v.IP, "quit PSTL00002; wait 4s")
    if args.update:
        subprocess.run([sys.executable, d.ROOT / "tools/vita_remote.py", "update"], check=True)
    if args.ini:
        store("save/System/Postal2.ini", open(args.ini, "rb").read())
    store("args.txt", (args.start + " -silent").encode())
    f = r.connect(v.IP)                     # or the last run's log would say that the level runs
    try:
        f.delete(r.path(DATA + "log.txt"))
    except Exception:
        pass
    f.quit()
    began = time.time()
    r.command(v.IP, "screen on; wait 2s; press ps; wait 200ms; release ps; wait 3s; launch PSTL00002")     # with the screen off nothing starts
    time.sleep(20)
    f = r.connect(v.IP)
    if not any(n.endswith("/log.txt") or n == "log.txt" for n in f.nlst(r.path(DATA))):
        r.command(v.IP, "launch PSTL00002")     # the first one after an update can go unheard
    f.quit()
    time.sleep(70)
    v.until(r"LoadMap: suburbs-3[^\0]*\nframe \d+, \d{2,3} ms a frame", 300)
    print("the level runs after", round(time.time() - began), "s", flush=True)
    r.command(v.IP, "press ps; wait 300ms; release ps; wait 3s; launch PSTL00002; wait 12s")   # without this it gets no buttons
    measure(args)
    f = r.connect(v.IP)
    f.delete(r.path(DATA + "args.txt"))
    f.quit()


def from_log(what, name):
    log = OUT / f"{name}_log.txt"
    with open(log, "wb") as out:
        f = r.connect(v.IP)
        f.retrbinary("RETR " + r.path(DATA + "log.txt"), out.write)
        f.quit()
    rows = re.findall(rb"\nframe \d+, (\d+) ms a frame", log.read_bytes())
    print(name, what, [int(x) for x in rows[-2:]], "ms a frame, 10 s each", flush=True)


def measure(args):
    if args.no_profile:
        time.sleep(22)
        from_log("standing", args.name)
        subprocess.run([sys.executable, d.ROOT / "tools/vita_remote.py", "shot", OUT / f"{args.name}.png"])
        r.command(v.IP, "press right-stick 255 128; wait 14s")
        r.command(v.IP, "wait 19s; release right-stick")
        from_log("turning", args.name)
        return
    profile(args.name + "_still", args.elf)
    subprocess.run([sys.executable, d.ROOT / "tools/vita_remote.py", "shot", OUT / f"{args.name}.png"])
    turn = threading.Thread(target=r.command, args=(v.IP, "press right-stick 255 128; wait 19s; release right-stick"))
    turn.start()
    time.sleep(1)
    profile(args.name + "_turning", args.elf)
    turn.join()


if __name__ == "__main__":
    main()
