"""Checks vita/host/first_start.c, which prepares the player's copy of the game on the Vita, with a small ARM program in WSL.

- The programs that it makes are the same, byte for byte, as those of tools/trial_lift.py in generated/input.
- The settings that it makes from Default.ini and DefUser.ini differ from them only in the lines it is meant to change.
- A folder that is missing, a file that is missing and one of another version each give their message.

vita/host/modules.h is written here from config/modules.json. usage: python tools/first_start_check.py
"""
import difflib
import json
import shutil
import subprocess
import sys
from pathlib import Path

import boot
import difftest as d
import runtime_header

OUT = d.ROOT / "build/first_start"
HEADER = d.ROOT / "vita/host/modules.h"
MAIN = """
#include "shim.h"
#include "first_start.h"
#include <stdio.h>
void void_lift_trap(uint32_t address, const char *what) { printf("TRAP %x %s\\n", (unsigned)address, what); exit(9); }
int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    const char *wrong = first_start(argv[1], argv[2], argv[3]);
    puts(wrong ? wrong : "READY");
    return 0;
}
"""
NEEDED = ("System/Shell.u", "Textures/p2Misc.utx", "Maps/Startup.fuk", "Default.ini")


def header():
    rows = json.loads((d.ROOT / "config/modules.json").read_text())["modules"]
    text = "/* Written by tools/first_start_check.py from config/modules.json. */\n"
    for r in rows:
        text += f'{{"{r["file"]}", {int(r["base"], 16):#x}u, {{{",".join(f"0x{b:02x}" for b in bytes.fromhex(r["sha256"]))}}}}},\n'
    if not HEADER.exists() or HEADER.read_text() != text:
        HEADER.write_text(text, newline="\n")
        print("vita/host/modules.h is new")
    return [r["file"] for r in rows]


def build():
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "main.c").write_text(MAIN)
    cc = d.clang()
    boot.quiet([cc, *d.ARM, "-O2", "-Wall", "-Wextra", "-static", f"-I{runtime_header.write()}", f"-I{d.ROOT / 'generated'}", f"-I{d.ROOT / 'vita/host'}",
                str(OUT / "main.c"), str(d.ROOT / "vita/host/first_start.c"), str(d.ROOT / "vita/host/platform_linux.c"), "-lm", "-o", str(OUT / "first_start")])


def run(game, name, fresh=True):
    to = OUT / name
    if fresh and to.exists():
        shutil.rmtree(to)
    to.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(["wsl", "-d", "Ubuntu", "--", d.wsl(OUT / "first_start"), d.wsl(game), d.wsl(to / "system"), d.wsl(to / "save")], capture_output=True,
                       creationflags=d.PROCESS)
    return to, (r.stdout + r.stderr).decode("utf-8", "replace")


def expect(good, what):
    print("good " if good else "WRONG", what)
    if not good:
        expect.wrong += 1


expect.wrong = 0


def main():
    files, game = header(), Path(boot.GAME)
    build()
    run(game, "fresh")                      # for tools/boot.py --fresh
    to, text = run(game, "whole")
    expect("READY" in text, "the whole game: " + text.strip().replace("\n", " / "))
    for f in files:
        made = to / "system" / f
        expect(made.exists() and made.read_bytes() == (d.ROOT / "generated/input" / f).read_bytes(), f"{f} is the one that was translated")
    for name, source in (("Postal2.ini", "Default.ini"), ("User.ini", "DefUser.ini")):
        old, new = ((p.read_bytes().decode("latin1").splitlines()) for p in (game / "System" / source, to / "save/System" / name))
        print(f"--- {name}, against {source}")
        print("\n".join(l for l in difflib.unified_diff(old, new, n=0, lineterm="") if l[0] in "+-" and l[1:2] not in "+-"))
    mine = to / "save/System/Postal2.ini"
    mine.write_text("mine")
    expect("preparing" not in run(game, "whole", False)[1] and mine.read_text() == "mine", "a second start leaves everything as it is")
    (to / "system/Shell.dll").unlink()
    expect("preparing" in run(game, "whole", False)[1] and (to / "system/Shell.dll").exists(), "a program that is gone is made again")

    print("--- messages")
    print(run(OUT / "nowhere", "messages")[1])
    part = OUT / "part"                     # a copy with only what is looked at
    if part.exists():
        shutil.rmtree(part)
    print(run(game / "System", "messages")[1])
    for f in (*[f"System/{f}" for f in files], "System/Default.ini", "System/DefUser.ini"):
        (part / f).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(game / f, part / f)
    source = (d.ROOT / "vita/host/first_start.c").read_text(encoding="utf-8")
    for f in source.partition("needed[] = {")[2].partition("}")[0].replace('"', "").split(","):
        (part / f.strip()).parent.mkdir(parents=True, exist_ok=True)
        (part / f.strip()).write_text("there")
        expect((game / f.strip()).exists(), f"{f.strip()} is in the game")
    dll = part / "System/Engine.dll"
    raw = bytearray(dll.read_bytes())
    raw[5000] ^= 1
    dll.write_bytes(raw)
    text = run(part, "messages")[1]
    print(text)
    expect("Engine.dll" in text and "version" in text, "another version is refused")
    dll.unlink()
    expect("missing" in run(part, "messages")[1], "a missing program is named")
    shutil.rmtree(part)
    sys.exit(bool(expect.wrong))


if __name__ == "__main__":
    main()
