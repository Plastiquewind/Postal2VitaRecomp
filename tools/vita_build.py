"""Builds the whole game as a Vita app: build/vita/postal2.vpk.

clang (Android NDK) compiles, lld links with VitaSDK's libraries, VitaSDK's tools package. The recipe for clang and lld
(flags, start files, changes to the linker script) follows NFSUG2_VITA (MIT, github.com/danos-x5/NFSUG2_VITA).

usage: python tools/vita_build.py [--jobs N] [--lifted-only]
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import difftest as d
from boot import WRAPPED
import runtime_header
import how_to_play
import vita_art

SDK = Path(os.environ.get("VITASDK", "C:/vitasdk"))
# P2_LOOKUP=plain: calls through pointers look their target up each time, without the memory at each call; built in build/vita_plain, to compare.
PLAIN = os.environ.get("P2_LOOKUP") == "plain"
OUT = d.ROOT / ("build/vita_plain" if PLAIN else "build/vita")
SYSROOT = SDK / "arm-vita-eabi"
TITLE, NAME, VERSION = "PSTL00002", "POSTAL 2", "00.10"
# VitaSDK gcc's ABI: Thumb-2, small enums, no position independent code, emulated thread-local storage.
TARGET = ["--target=armv7a-none-eabihf", "-mcpu=cortex-a9", "-mfpu=neon", "-mfloat-abi=hard", "-mthumb", "-fshort-enums", "-fno-pic",
          "-fno-pie", "-femulated-tls", "-D__vita__=1", f"--sysroot={SYSROOT.as_posix()}", "-ffunction-sections", "-fdata-sections",
          "-fno-unwind-tables"]
HOST = ("cpu", "first_start", "achievements", "how_to_play", "second_core", "pe_image", "imports", "memory", "text", "eh", "crt", "files", "kernel", "window", "misc", "threads", "input",
        "allocator", "texts", "shared_keys", "level_change", "world_test", "blocks", "fast_load", "fast_save", "fast_settings", "fast_collect", "fast_view", "fast_light", "fast_ground", "fast_scripts", "fast_interpreter", "far_ticks", "fog_slides", "fast_updates", "shots", "fast_ragdoll", "hud_again", "fast_palette", "sound_later", "sound_heads", "helpers", "scene_objects", "scene_walk", "drawn_objects", "dead_actors", "of_class", "near_actors", "draw_states", "draw_calls", "later", "skin", "matrix", "line_checks", "line_actors", "mesh_checks", "corners", "weapon_strip", "clipped_text", "short_particles", "stale_links", "phases", "survey", "sound", "sound_actors", "sound_update", "sound_out", "music", "vorbis", "splash", "clock", "pad_vita", "sampler_vita", "d3d8", "picture_size", "boot", "platform_vita", "gxm", "shaders", "vita_main")
STUBS = ("SceGxm", "SceAudio", "SceDisplay", "SceCtrl", "SceTouch", "SceSysmodule", "ScePower", "SceRtc", "SceLibKernel", "SceKernelThreadMgr", "SceSysmem",
         "SceProcessmgr", "SceKernelModulemgr", "SceIofilemgr", "SceNet", "SceNetCtl", "SceAppMgr")


# Which ways the translated code took in recorded runs (tools/record.py). P2_NO_COUNTS=1 builds without.
COUNTS = d.ROOT / "build/record/game.profdata"


# P2_PHASES=1: the times of a frame's parts in the log (vita/host/phases.c).
PHASES = bool(os.environ.get("P2_PHASES"))
PHASES_TEXT = (d.ROOT / "vita/host/phases.c").read_text(encoding="utf-8") if PHASES else ""
OWN = re.findall(r"X\((\w+), \"", PHASES_TEXT.partition("#define OWN(X)")[2])       # have a cover of the host's, which phases.c calls in turn
TIMED = re.findall(r"X\((\w+), \"", PHASES_TEXT.partition("#define OWN(X)")[0])
PHASES_FLAGS = ["-DPHASES", *(f"-D__wrap_{n}=own_{n}" for n in (*OWN, "sub_98056310"))] if PHASES else []
if os.environ.get("P2_WORLD"):              # with P2_PHASES: vita/host/world_test.c
    PHASES_FLAGS.append("-DWORLD_TEST")
    if os.environ["P2_WORLD"] == "2":       # our renderer draws from the start, without the command "do noscene 2": for playing
        PHASES_FLAGS.append("-DWORLD_ON")
    WORLD = ("sub_98B84B40", "sub_98B88A40", "sub_98417890", "sub_9847F3B0", "sub_984D7340", "sub_983AF030")
else:
    WORLD = ()
# P2_TRIAL=renderer or game: the old and new ways of the renderer, or of the game's own clock readings, take turns, with their times
# in the log (vita/host/second_core.c).
TRIAL = os.environ.get("P2_TRIAL", "")
TRIAL_HOST = {"": [], "renderer": ["-DP2_TRIAL"], "game": ["-DP2_TRIAL", "-DP2_TRIAL_GAME"]}[TRIAL]
TRIAL_LIFTED = {"renderer": {"d3ddrv": ["-DP2_TRIAL"]}, "game": dict.fromkeys(("core", "engine", "fpsgame"), ["-DP2_TRIAL_GAME"])}.get(TRIAL, {})


def run(command, **more):
    r = subprocess.run([str(c) for c in command], capture_output=True, text=True, creationflags=d.PROCESS, **more)
    if r.stdout.strip() or r.stderr.strip():
        print((r.stdout + r.stderr)[:8000], flush=True)
    if r.returncode:
        sys.exit(f"failed: {Path(str(command[0])).name}")


def compile_all(work, jobs):
    """work: (source, object, flags, what else it depends on). Objects are kept by the hash of what they were made from."""
    todo = []
    for source, target, flags, extra in work:
        whole = hashlib.sha256(" ".join(map(str, flags)).encode())
        for part in (*extra, source.read_bytes()):       # not joined: the counts are large, and there are 485 files
            whole.update(part)
        digest = whole.hexdigest()
        stamp = target.with_suffix(".sha")
        if not target.exists() or not stamp.exists() or stamp.read_text() != digest:
            todo.append((source.stat().st_size, source, target, flags, digest))

    def build(item):
        _, source, target, flags, digest = item
        target.parent.mkdir(parents=True, exist_ok=True)
        target.with_suffix(".sha").unlink(missing_ok=True)
        r = subprocess.run([d.clang(), *TARGET, *map(str, flags), "-c", str(source), "-o", str(target)], capture_output=True, text=True,
                           creationflags=d.PROCESS)
        if r.stderr:
            print(r.stderr[:3000], flush=True)
        if not r.returncode:
            target.with_suffix(".sha").write_text(digest)
        return r.returncode
    if todo:
        print(f"compiling {len(todo)} files", flush=True)
    with ThreadPoolExecutor(jobs) as pool:
        if any(pool.map(build, sorted(todo, key=lambda t: -t[0]))):
            sys.exit(1)


def lifted_options(include, folder):
    return ["-O2", "-gline-tables-only", "-w", "-include", d.ROOT / "vita/host/no_loop_count.h", "-DRECOMP_LOCAL_REGS", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off", "-fno-slp-vectorize", "-fno-math-errno",
            f"-I{include}", f"-I{d.ROOT / 'generated'}", f"-I{folder}", *(["-DRECOMP_PLAIN_LOOKUP"] if PLAIN else [])]


SCENE = "sub_984774B0"


def marked(source):
    """The C file with the scene's function, for phases.c: its calls to timed functions of the same file go through the timer, and its readings of
    the clock divide it into steps. The functions keep their names, or clang no longer knows the recorded counts."""
    text = source.read_text(encoding="utf-8")
    begin = text.find(f"\nvoid {SCENE}(void) {{")
    if begin < 0:
        return source
    end = text.index("\n}\n", begin)
    steps = iter(range(1, 99))
    body = re.sub(r"__rdtsc\(\)([^\n]*)", lambda m: f"phase_step({next(steps)}){m[1]}", text[begin:end])
    here = [n for n in TIMED if n != SCENE and f"\nvoid {n}(void) {{" in text]
    for n in here:
        body = body.replace(f"RECOMP_CALL_P({n},", f"RECOMP_CALL_P(__wrap_{n},")
    copy = OUT / "marked" / source.name
    copy.parent.mkdir(parents=True, exist_ok=True)
    text = text[:begin] + "\nuint64_t phase_step(int);" + "".join(f"\nvoid __wrap_{n}(void);" for n in here) + body + text[end:]
    if not copy.exists() or copy.read_text(encoding="utf-8") != text:
        copy.write_text(text, encoding="utf-8")
    return copy


def lifted(include):
    counts = COUNTS.read_bytes() if COUNTS.exists() and not os.environ.get("P2_NO_COUNTS") else b""
    guided = [f"-fprofile-instr-use={COUNTS.as_posix()}"] if counts else []
    types = (d.ROOT / "vita/host/no_loop_count.h").read_bytes() + (include / "recomp_types.h").read_bytes() + (include / "guest_setjmp.h").read_bytes()
    for name in d.files():
        folder = d.code(name)
        extra = types + (folder / "functions.h").read_bytes()
        for original in sorted(folder.glob("*.c")):
            source = marked(original) if PHASES and name == "engine" else original
            by_counts = guided if name != "alaudio" else []      # the counts are from runs without sound, and what never ran is built small and slow
            yield source, OUT / ("obj" if source == original else "obj_marked") / name / (source.stem + ".o"), [*lifted_options(include, folder), *by_counts, *(TRIAL_LIFTED.get(name, []) if b"P2_TRIAL" in source.read_bytes() else [])], (extra, counts if by_counts else b"")


def host(include):
    folder = d.ROOT / "vita/host"
    extra = b"".join(p.read_bytes() for p in sorted(folder.glob("*.h"))) + (include / "recomp_types.h").read_bytes()
    flags = ["-O2", "-g1", "-Wall", "-Wextra", "-fno-strict-aliasing", "-ffp-contract=off", f"-I{include}", f"-I{d.ROOT / 'generated'}", f"-I{folder}", *PHASES_FLAGS, *TRIAL_HOST]
    names = list(d.files())
    entries = sorted((a, n) for n in names for a in d.entries_of(n))
    table = OUT / "dispatch.c"
    text = "".join(f'#include "{n}/functions.h"\n' for n in names) + \
        "const recomp_dispatch_entry_t recomp_dispatch_table[] = {\n" + "".join(f"{{0x{a:08X}u, sub_{a:08X}}},\n" for a, _ in entries) + \
        f"}};\nconst uint32_t recomp_dispatch_count = {len(entries)};\n"
    if not table.exists() or table.read_text() != text:
        table.write_text(text)
    yield table, OUT / "obj/dispatch.o", flags, (extra,)
    for name in HOST:
        yield folder / f"{name}.c", OUT / f"obj/host/{name}.o", flags, (extra,)


def linker_script():
    script = original = (SYSROOT / "lib/ldscripts/armelf.xc").read_text()
    script = script.replace("ALIGN(ALIGNOF(NEXT_SECTION))", "ALIGN(8)")
    script = re.sub(r"\n  \.stack[ ]+0x80000 :[^}]*}", "", script)
    script = re.sub(r"\n  \.preinit_array[ ]+:[^}]*}", "", script)
    script = script.replace("    PROVIDE_HIDDEN (__init_array_start = .);",
                            "    PROVIDE_HIDDEN (__preinit_array_start = .);\n    KEEP (*(.preinit_array))\n"
                            "    PROVIDE_HIDDEN (__preinit_array_end = .);\n    PROVIDE_HIDDEN (__init_array_start = .);")
    if "NEXT_SECTION" in script or "__preinit_array_end" not in script or script == original:
        sys.exit("VitaSDK's linker script changed")
    path = OUT / "vita-lld.ld"
    path.write_text(script)
    return path


def link(objects):
    gcc = next((SDK / "lib/gcc/arm-vita-eabi").iterdir())
    lib = SYSROOT / "lib"
    listed = OUT / "objects.rsp"
    listed.write_text("\n".join(f'"{o.as_posix()}"' for o in objects))
    run([d.clang(), *TARGET, "-fuse-ld=lld", "-nostdlib", "-Wl,-q", "-Wl,-z,nocopyreloc", *[f"-Wl,--wrap={n}" for n in (*WRAPPED, *WORLD, *(t for t in TIMED if t not in WRAPPED))], "-Wl,-z,norelro", "-Wl,-z,max-page-size=0x1000",
         "-Wl,--no-rosegment", "-Wl,--no-eh-frame-hdr", "-Wl,--pic-veneer", "-Wl,--defsym=__sce_headroom=0x2000", "-Wl,--gc-sections", "-Wl,-z,nostart-stop-gc",
         "-Wl,--undefined=sceUserMainThreadStackSize", "-Wl,--undefined=_newlib_heap_size_user", f"-Wl,-T,{linker_script().as_posix()}",
         f"-Wl,-Map,{(OUT / 'postal2.map').as_posix()}", f"-L{gcc.as_posix()}", f"-L{lib.as_posix()}", gcc / "crti.o", gcc / "crtbegin.o", lib / "crt0.o",
         f"@{listed}", "-Wl,--start-group", "-lpthread", "-lkubridge_stub_weak", "-lSceShaccCg_stub_weak", *[f"-l{s}_stub" for s in STUBS],
         "-lstdc++", "-lm", "-lgcc", "-lc", "-Wl,--end-group", gcc / "crtend.o", gcc / "crtn.o", "-o", OUT / "postal2.elf"])


READY = d.ROOT / "build/ready/shaders.bin"       # tools/ready_shaders.py


def package():
    tool = SDK / "bin"
    stripped = OUT / "postal2.stripped.elf"
    run([d.clang().replace("clang.exe", "llvm-objcopy.exe"), "--strip-debug", OUT / "postal2.elf", stripped])
    run([tool / "vita-elf-create.exe", stripped, OUT / "postal2.velf"])
    run([tool / "vita-make-fself.exe", "-c", "-na", OUT / "postal2.velf", OUT / "eboot.bin"])
    run([tool / "vita-mksfoex.exe", "-s", f"TITLE_ID={TITLE}", "-s", f"APP_VER={VERSION}", "-d", "ATTRIBUTE2=12", NAME, OUT / "param.sfo"])
    run([tool / "vita-pack-vpk.exe", "-s", OUT / "param.sfo", "-b", OUT / "eboot.bin", *(["-a", f"{READY}=shaders.bin"] if READY.exists() else []),
         *(part for source, place in (*how_to_play.files(), *vita_art.files()) for part in ("-a", f"{source}={place}")), OUT / "postal2.vpk"])
    for name in ("eboot.bin", "postal2.vpk"):
        print(name, (OUT / name).stat().st_size)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--jobs", type=int, default=12)
    p.add_argument("--lifted-only", action="store_true")
    args = p.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    include = Path(runtime_header.write())
    game = list(lifted(include))
    compile_all(game, args.jobs)
    if args.lifted_only:
        return
    own = list(host(include))
    compile_all(own, args.jobs)
    link([w[1] for w in own + game])
    package()


if __name__ == "__main__":
    main()
