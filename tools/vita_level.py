"""Starts the game on the Vita over Wi-Fi and goes through the menu into Monday's first level, without the cutscene.

usage: python tools/vita_level.py [--update] [--menu]
  --update  ends the running game and installs build/vita/eboot.bin first
  --menu    stops at the menu
"""
import re
import subprocess
import sys
import time

import difftest as d
import vita_remote as r

IP = r.ADDRESS.read_text().strip()
LOG = d.ROOT / "build/console/remote_log.txt"


def press(*names, hold=250, rest=700):
    r.command(IP, "; ".join(f"press {n}; wait {hold}ms; release {n}; wait {rest}ms" for n in names))


def log():
    for _ in range(5):
        try:
            f = r.connect(IP)
            r.get(f, "ux0:data/postal2/log.txt", LOG)
            f.quit()
            return LOG.read_text(encoding="utf-8", errors="replace")
        except Exception:
            time.sleep(2)
    sys.exit("the Vita does not answer")


def until(pattern, seconds):
    end = time.time() + seconds
    while time.time() < end:
        text = log()
        if re.search(r"^(TRAP|FAULT)|the game ends", text, re.M):
            sys.exit("the game ended:\n" + "\n".join(text.splitlines()[-12:]))
        if re.search(pattern, text, re.M):
            return text
        time.sleep(4)
    sys.exit(f"no {pattern} after {seconds} s")


def main():
    began = time.time()
    if "--update" in sys.argv:
        r.command(IP, "quit PSTL00002; wait 4s")
        subprocess.run([sys.executable, d.ROOT / "tools/vita_remote.py", "update"], check=True)
    r.command(IP, "launch PSTL00002")
    time.sleep(60)
    until(r"graphics: frame 60,", 240)
    print("first frames after", round(time.time() - began), "s", flush=True)
    r.command(IP, "launch PSTL00002; wait 2s")     # to the front again: until then the plugin sends it no buttons
    for _ in range(6):                          # skips the films until the menu comes
        press("cross", rest=1500)
        if "shell menu - show menu" in log():
            break
    time.sleep(10)                              # the menu takes no buttons while it slides in
    r.command(IP, "launch PSTL00002; wait 2s")
    if "--menu" in sys.argv:
        return
    press("down")                               # nothing is selected at first
    press("cross", "cross", rest=2500)          # New Game, POSTAL 2
    press("down", "down", "down", "down")
    press("cross")                              # Skip Intro
    press("down", "cross")                      # Start
    began = time.time()
    until(r"LoadMap: suburbs-3[^\0]*\nframe \d+, \d+ ms a frame", 400)
    print("the level runs after", round(time.time() - began), "s")


if __name__ == "__main__":
    main()
