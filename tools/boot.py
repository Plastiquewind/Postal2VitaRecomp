"""Builds the whole game as a 32-bit ARM Linux program and runs it in WSL, without window, sound or input.

The installed game is only read. Everything the game writes goes to build/run. The log of the run is build/run.txt.

usage: python tools/boot.py [--seconds N] [--build-only] [--keep] [game argument]...
"""
import argparse
import bisect
import os
import re
import shutil
import subprocess
import sys
import wave
from pathlib import Path

from PIL import Image

import difftest as d
import runtime_header

GAME = os.environ.get("POSTAL2_GAME", "C:/Program Files (x86)/Steam/steamapps/common/POSTAL2Complete")
OUT, RUN = d.ROOT / "build/boot", d.ROOT / "build/run"
HOST = ("cpu", "first_start", "achievements", "how_to_play", "second_core", "pe_image", "imports", "memory", "text", "eh", "crt", "files", "kernel", "window", "misc", "threads", "input", "allocator", "texts", "shared_keys", "level_change", "d3d8", "world_test", "picture_size", "shaders", "blocks", "fast_load", "fast_save", "fast_settings", "fast_collect", "fast_view", "fast_light", "fast_ground", "fast_scripts", "fast_interpreter", "far_ticks", "fog_slides", "fast_updates", "shots", "fast_ragdoll", "hud_again", "fast_palette", "sound_later", "sound_heads", "helpers", "scene_objects", "scene_walk", "drawn_objects", "dead_actors", "of_class", "near_actors", "draw_states", "draw_calls", "later", "skin", "matrix", "line_checks", "line_actors", "mesh_checks", "corners", "weapon_strip", "clipped_text", "short_particles", "stale_links", "phases", "survey", "sound", "sound_actors", "sound_update", "sound_out", "music", "vorbis",
        "boot", "platform_linux")

# Functions of the game that vita/host/fast_load.c, fast_view.c, fast_collect.c, fast_light.c, fast_ground.c, fast_scripts.c, fast_interpreter.c and shared_keys.c stand in front of.
LIBC = Path("C:/vitasdk/arm-vita-eabi/lib/libc.a")
WRAPPED = ("sub_9802A540", "sub_9805BAF0", "sub_98965620", "sub_98029D80", "sub_9806C8F0", "sub_984A1660", "sub_984705D0", "sub_98474500", "sub_984413C0",
           "sub_980201A0", "sub_98023C80", "sub_98B73510", "sub_98B735F0", "sub_9845BD30", "sub_98B84580", "sub_98B856A0", "sub_98B74B70",
           "sub_98B741D0", "sub_98B73CB0", "sub_98B73F40", "sub_98B73A20", "sub_98B81220", "sub_98B80F90", "sub_98494180", "sub_982F4FB0", "sub_984003C0", "sub_984010B0", "sub_983FB350", "sub_984F25A0", "sub_984DD110", "sub_983A7C60",
           "sub_98B82F00", "sub_98B82730", "sub_98B85060", "sub_98B83390",
           "sub_983FB7A0", "sub_983FB9C0", "sub_983C8BB0", "sub_98459420", "sub_98476FF0", "sub_983FD680", "sub_98417CF0", "sub_983A7FB0", "sub_983A88C0", "sub_983A65D0",
           "sub_983A6E80", "sub_984B71B0", "sub_984B6380", "sub_984026B0", "sub_9842AA10", "sub_98AF6050", "sub_98AF7B70", "sub_98AFA720", "sub_98AF2D40", "sub_98406250",
           "sub_9806D030", "sub_984921F0", "sub_984AE370", "sub_984AE4F0", "sub_98470420", "sub_984703E0", "sub_9835E580", "sub_9835D060", "sub_9846DAB0", "sub_984E9AC0", "sub_984DC230", "sub_98056310", "sub_98057020", "sub_984EDC80", "sub_98B88A40", "sub_98486620", "sub_98B84B40")


def quiet(command, **more):
    r = subprocess.run(command, capture_output=True, text=True, creationflags=d.PROCESS, **more)
    if r.stderr:
        print(r.stderr[:6000])
    if r.returncode:
        sys.exit(1)
    return r.stdout


def heap_mb():
    """The size of the app's heap, as vita_main.c has it."""
    return int(re.search(r"_newlib_heap_size_user = (\d+) \*", (d.ROOT / "vita/host/vita_main.c").read_text(encoding="utf-8")).group(1))


def newlib_objects():
    """The Vita's allocator from VitaSDK's libc.a. Its files say that they pass numbers in other registers than ours do; none has any."""
    out, tool = OUT / "newlib", lambda n: d.clang().replace("clang.exe", f"llvm-{n}.exe")
    names = [f"lib_a-{n}.o" for n in ("mallocr", "callocr", "freer", "malignr", "reallocr", "msizer")]
    if not all((out / n).exists() for n in names):
        out.mkdir(parents=True, exist_ok=True)
        subprocess.run([tool("ar"), "x", str(LIBC), *names], cwd=out, check=True)
        for n in names:
            subprocess.run([tool("objcopy"), "--remove-section=.ARM.attributes", str(out / n)], check=True)
    return [out / n for n in names]


def build(lifted_objects=None, target=None, more=(), host_options=(), extra=()):
    """With lifted_objects, those are linked instead of the usual ones, into target. host_options: for compiling the host; extra: more objects."""
    OUT.mkdir(parents=True, exist_ok=True)
    names, cc = list(d.files()), d.clang()
    if not lifted_objects:
        d.compile_all(names, 12)
    entries = sorted((a, n) for n in names for a in d.entries_of(n))
    text = "".join(f'#include "{n}/functions.h"\n' for n in names) + \
        "const recomp_dispatch_entry_t recomp_dispatch_table[] = {\n" + \
        "".join(f"{{0x{a:08X}u, sub_{a:08X}}},\n" for a, _ in entries) + \
        f"}};\nconst uint32_t recomp_dispatch_count = {len(entries)};\n"
    table, include = OUT / "dispatch.c", [f"-I{runtime_header.write()}", f"-I{d.ROOT / 'generated'}", f"-I{d.ROOT / 'vita/host'}"]
    jobs = [(d.ROOT / f"vita/host/{f}.c", f) for f in HOST] + [(d.ROOT / f"vita/tests/{f}.c", f) for f in ("boot_linux", "memory_profile", "scenario", "soft3d", "small_calls")]
    table.write_text(text)
    jobs.append((table, "dispatch"))
    newlib = ["-include", str(d.ROOT / "vita/tests/newlib_names.h")]
    running = [subprocess.Popen([cc, *d.ARM, "-O2", "-g1", "-Wall", "-Wextra", "-fno-strict-aliasing", *include, *(newlib if name in HOST else ()), *(host_options if name in HOST else ()), "-c",
                                 str(source), "-o", str(OUT / f"{name}.o")], creationflags=d.PROCESS, stderr=subprocess.PIPE) for source, name in jobs]
    running.append(subprocess.Popen([cc, *d.ARM, "-O2", "-g1", "-Wall", "-Wextra", f"-DP2_HEAP_MB={heap_mb()}", "-c", str(d.ROOT / "vita/tests/newlib_heap.c"),
                                     "-o", str(OUT / "newlib_heap.o")], creationflags=d.PROCESS, stderr=subprocess.PIPE))
    messages = [p.communicate()[1] for p in running]        # their own window is hidden
    if any(p.returncode for p in running):
        sys.exit("\n".join(m.decode("utf-8", "replace")[:3000] for m in messages if m))
    objects = [OUT / f"{f}.o" for f in (*HOST, "boot_linux", "memory_profile", "scenario", "soft3d", "small_calls", "dispatch", "newlib_heap")] + newlib_objects()
    objects += lifted_objects or [d.OUT / "obj" / n / (c.stem + ".o") for n in names for c in sorted(d.code(n).glob("*.c"))]
    objects += extra
    if (OUT / "shader_texts.o").exists():      # tools/shader_check.py
        objects.append(OUT / "shader_texts.o")
    (OUT / "boot.rsp").write_text("\n".join(f'"{o.as_posix()}"' for o in objects))
    quiet([cc, *d.ARM, "-static", "-Wl,--image-base=0x70000000", *[f"-Wl,--wrap={n}" for n in WRAPPED], f"@{OUT / 'boot.rsp'}", *more, "-lm", "-o", str(target or OUT / "boot")])


def names_of():
    nm = d.clang().replace("clang.exe", "llvm-nm.exe")
    rows = sorted((int(w[0], 16) & ~1, w[2]) for w in (l.split() for l in quiet([nm, str(OUT / "boot")]).splitlines())
                  if len(w) == 3 and w[1] in "tTwW" and not w[2].startswith("$"))
    return [r[0] for r in rows], [r[1] for r in rows]


def quoted(name, value):
    """wsl hands its words to a shell. Words with a space already get double quotes on the way."""
    return f"{name}={value}" if " " in value else f"{name}='{value}'"


# Less to draw and compute than on the PC; the game's Performance menu changes them (docs/SPEED.md). 80 units are a metre.
# UsePrecache would load every sound of a level at its start, more than the memory holds.
VITA_SETTINGS = {"GeneralFogEnd": 1600, "GeneralFogStart": 240, "SliderPawnGoal": 0, "bUseProjectors": False, "UsePrecache": False}


def lighter(text):
    """The text of a Postal2.ini with VITA_SETTINGS."""
    for name, value in VITA_SETTINGS.items():
        text, found = re.subn(rf"(?m)^{name}=[^\r\n]*", f"{name}={value}", text)
        if found != 1:
            raise SystemExit(f"Postal2.ini: {name} is there {found} times")
    return text


def settings(draw):
    """The player's settings for the Vita's screen, with a renderer that draws nothing unless pictures are wanted. As bytes."""
    text = (Path(GAME) / "System/Postal2.ini").read_text(encoding="latin1")
    text = re.sub(r"(?m)^RenderDevice=.*$", f"RenderDevice={'D3DDrv.D3D' if draw else 'Engine.Null'}RenderDevice", text)
    text = re.sub(r"(?m)^(\w+Viewport)X=.*$", r"\1X=960", text)
    text = re.sub(r"(?m)^(\w+Viewport)Y=.*$", r"\1Y=544", text)
    text = re.sub(r"(?m)^StartupFullscreen=.*$", "StartupFullscreen=False", text)
    text = re.sub(r"(?m)^CacheSizeMegs=.*$", "CacheSizeMegs=4", text)
    return lighter(text).replace("\n", "\r\n").encode("latin1")


def user_settings(text=None):
    """The player's User.ini with the pictures of a PlayStation 3's buttons, which has START and SELECT like the Vita. As bytes.
    A choice other than the PC's usual one (Xbox) stays."""
    if text is None:
        text = (Path(GAME) / "System/User.ini").read_bytes().decode("latin1")
    if not re.search(r"(?m)^\[FPSGame\.FPSButtonInfo\]", text):
        return (text.rstrip() + "\r\n\r\n[FPSGame.FPSButtonInfo]\r\nJoystickType=3\r\n").encode("latin1")
    return re.sub(r"(\[FPSGame\.FPSButtonInfo\][^\[]*?\nJoystickType=)[01]\b", r"\g<1>3", text).encode("latin1")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--seconds", type=int, default=60)
    p.add_argument("--profile", type=int, default=0, metavar="FRAMES",
                   help="after so many frames, print what fills the memory and end")
    p.add_argument("--build-only", action="store_true")
    p.add_argument("--keep", action="store_true", help="go on with what earlier runs wrote")
    p.add_argument("arguments", nargs="*")
    p.add_argument("--name", default="run", help="writes to build/NAME and build/NAME.txt, so that several can run at once")
    p.add_argument("--commands", default="", help="console commands for the profile, separated by ;")
    p.add_argument("--steps", default="", metavar="FRAMES:STEP|...",
                   help="console commands, `exit` (through a level exit) or `end`, each so many frames after the last")
    p.add_argument("--draw", action="store_true", help="use the game's Direct3D renderer; the step `shot NAME` saves a frame as build/RUN/NAME.png")
    p.add_argument("--no-build", action="store_true")
    p.add_argument("--sound", action="store_true", help="with sound, which goes to build/NAME/sound.wav")
    p.add_argument("--fresh", action="store_true", help="with the settings of a first start on the Vita (tools/first_start_check.py makes them)")
    p.add_argument("--travel", metavar="MAP", help="go on to this map as soon as the first one runs")
    args, more = p.parse_known_args()
    global RUN
    RUN = d.ROOT / "build" / args.name
    if not args.no_build:
        build()
    if args.build_only:
        return
    if RUN.exists() and not args.keep:
        shutil.rmtree(RUN)
    (RUN / "System").mkdir(parents=True, exist_ok=True)
    if os.environ.get("P2_LIST"):           # what an earlier run wrote for reading ahead
        shutil.copy(os.environ["P2_LIST"], RUN / ("level.list" if args.arguments else "start.list"))
    (RUN / "System/Postal2.ini").write_bytes(settings(args.draw))
    (RUN / "System/User.ini").write_bytes(user_settings())
    if args.fresh:
        for name in ("Postal2.ini", "User.ini"):
            shutil.copy(d.ROOT / "build/first_start/fresh/save/System" / name, RUN / "System" / name)
    if args.travel:
        (RUN / "System/travel.txt").write_text(f"open {args.travel}\n")
        more.append("EXEC=travel.txt")
    line = " ".join(["Postal2.exe", *args.arguments, "-lazy", *([] if args.sound else ["-nosound"]), "-norunaway", *more])
    r = subprocess.run(["wsl", "-d", "Ubuntu", "--", "env", *os.environ.get("P2_ENV", "").split(), f"P2_SHOTS={d.wsl(RUN)}", f"P2_SHADERS={d.wsl(d.ROOT / 'build/shaders')}", f"P2_PROFILE={args.profile}", f"P2_HOW_TO_PLAY={d.wsl(d.ROOT / 'build/art/how_to_play.bin')}", *([f"P2_SOUND={d.wsl(RUN)}/sound.raw"] if args.sound else []), quoted("P2_COMMANDS", args.commands), quoted("P2_STEPS", args.steps), "timeout", "-k", "5", str(args.seconds), "prlimit", f"--nofile={os.environ.get('P2_FILES', '48')}", "nice", "-n", "19", d.wsl(os.environ.get("P2_BOOT") or OUT / "boot"),
                        d.wsl(d.ROOT / "generated/input"), d.wsl(GAME), d.wsl(RUN), line], capture_output=True,
                       creationflags=d.PROCESS)
    for shot in RUN.glob("*.ppm"):
        Image.open(shot).save(shot.with_suffix(".png"))
        shot.unlink()
    if (RUN / "sound.raw").exists():
        with wave.open(str(RUN / "sound.wav"), "wb") as out:
            out.setparams((2, 2, 44100, 0, "NONE", ""))
            out.writeframes((RUN / "sound.raw").read_bytes())
        (RUN / "sound.raw").unlink()
    text = (r.stdout + r.stderr).decode("utf-8", "replace")
    at, names = names_of()

    def trace(m):
        seen = []
        for word in re.findall(r"\b[0-9A-Fa-f]{1,8}\b", m.group(1)):     # the time limit can cut into the line
            i = bisect.bisect_right(at, int(word, 16)) - 1
            if i >= 0 and int(word, 16) and (not seen or seen[-1] != names[i]):
                seen.append(names[i])
        return "called from: " + " < ".join(seen[:40])
    text = re.sub(r"TRACE (.*)", trace, text)
    (d.ROOT / f"build/{args.name}.txt").write_text(text, encoding="utf-8")
    shown = [l for l in text.splitlines() if l.strip() and "LoadLibrary: no" not in l and "debug: Init" not in l]
    print("\n".join(l[:1000] for l in shown[-60:]))
    print("exit", r.returncode)
    log = next(RUN.glob("[Ss]ystem/[Pp]ostal2.log"), None)
    if log:
        raw = log.read_bytes()
        lines = raw.decode("utf-16" if raw[:2] == b"\xff\xfe" else "latin1", "replace").splitlines()
        print(f"--- the game's log, {len(lines)} lines, the last:")
        print("\n".join(l[:220] for l in lines[-25:]))


if __name__ == "__main__":
    main()
