"""Phase 0: rebase, analyse and trial-lift the pinned Postal 2 modules with the shared x86 lifter.

The game files in game_pc/ are read-only inputs. Everything written to analysis/ and generated/ derives from the
user's own copy of the game and must not be published. Runs at idle priority and opens no window.

usage: python tools/trial_lift.py [--jobs N] [--module NAME]... [--skip-analysis]
"""
import argparse
import bisect
import ctypes
import hashlib
import inspect
import json
import os
import re
import struct
import subprocess
import sys
import textwrap
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parents[1]
LIFTER = Path(os.environ.get("X86_RECOMP_LIFTER", "C:/AndroidPorts/x86-recomp-lifter"))
PCRECOMP = LIFTER / "reference/pcrecomp/tools"
IDLE, NO_WINDOW = 0x40, 0x08000000

# One block of addresses for all modules, in the range where a Vita program can place memory at a chosen address.
# The game's executable is large-address-aware, so it accepts addresses above 0x80000000.
MODULES = {
    "core": ("Core.dll", 0x98000000),
    "engine": ("Engine.dll", 0x98220000),
    "fire": ("Fire.dll", 0x988D0000),
    "ipdrv": ("IpDrv.dll", 0x98900000),
    "postal2": ("Postal2.exe", 0x98950000),
    "window": ("Window.dll", 0x989C0000),
    "windrv": ("WinDrv.dll", 0x98A70000),
    "alaudio": ("ALAudio.dll", 0x98AF0000),
    "basefx": ("BaseFX.dll", 0x98B20000),
    "d3ddrv": ("D3DDrv.dll", 0x98B60000),
    "fpsgame": ("FPSGame.dll", 0x98C40000),
    "opengldrv": ("OpenGLDrv.dll", 0x98C90000),
    "shell": ("Shell.dll", 0x98CE0000),
}


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def is_code(pe, va):
    s = pe.get_section_by_rva(va - pe.OPTIONAL_HEADER.ImageBase)
    return s is not None and bool(s.Characteristics & 0x20000000)


def plain_copy(raw):
    """The engine's memcpy jumps into the middle of rows of movs instructions when the processor has SSE. Make each
    copy of it (one per module) always take its other path, `rep movsd`. Returns the image and the number of copies."""
    changed, count = bytearray(raw), 0
    for row in re.finditer(rb"\xa5{15}\x8b\xcb", raw):
        at = max(raw.rfind(bytes((0x0F, 0x84, n, 1, 0, 0)), row.start() - 0x1D0, row.start()) for n in (0xD0, 0xD1))
        if at < 0:
            raise ValueError("the engine's memcpy looks different")
        changed[at:at + 2] = b"\x90\xe9"      # je -> nop, jmp
        count += 1
    return bytes(changed), count


def prepare():
    sys.path.insert(0, str(LIFTER / "tools"))
    from pe_rebase import rebase_image
    (ROOT / "generated/input").mkdir(parents=True, exist_ok=True)
    rows, spans = [], []
    for name, (file, base) in MODULES.items():
        size = pefile.PE(str(ROOT / "game_pc" / file), fast_load=True).OPTIONAL_HEADER.SizeOfImage
        spans.append((base, base + size, name))
    spans.sort()
    for (_, end, first), (start, _, second) in zip(spans, spans[1:]):
        if end > start:
            raise ValueError(f"{first} and {second} overlap")
    for name, (file, base) in MODULES.items():
        original = (ROOT / "game_pc" / file).read_bytes()
        raw, old = original, pefile.PE(data=original, fast_load=True).OPTIONAL_HEADER.ImageBase
        if old != base:
            raw = rebase_image(raw, base)[0]
            if rebase_image(raw, old)[0] != original:
                raise ValueError(f"{file}: reverse relocation differs")
        raw, copies = plain_copy(raw)
        if copies:
            print(f"{file}: {copies} copy routine changed")
        (ROOT / "generated/input" / file).write_bytes(raw)
        rows.append({"name": name, "file": file, "sha256": digest(original), "base": hex(base),
                     "exe": file.endswith(".exe"), "path": "System/" + file})
    (ROOT / "config/modules.json").write_text(json.dumps({"modules": rows}, indent=1) + "\n")


def roots_of(pe):
    """Exports, and relocated pointers into code from the non-code sections (vtables, callbacks)."""
    base, roots = pe.OPTIONAL_HEADER.ImageBase, set()
    exports = {base + e.address for e in getattr(getattr(pe, "DIRECTORY_ENTRY_EXPORT", None), "symbols", [])
               if not e.forwarder and is_code(pe, base + e.address)}
    for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for r in block.entries:
            s = pe.get_section_by_rva(r.rva) if r.type == 3 else None
            if s is None or s.Characteristics & 0x20000000:
                continue
            raw = pe.get_data(r.rva, 4)
            if len(raw) == 4 and is_code(pe, struct.unpack("<I", raw)[0]):
                roots.add(struct.unpack("<I", raw)[0])
    return exports, roots


def run(log, *command):
    with open(log, "w") as out:
        code = subprocess.run([sys.executable, *map(str, command)], stdout=out, stderr=subprocess.STDOUT,
                              cwd=ROOT, creationflags=NO_WINDOW | IDLE).returncode
    if code:
        raise RuntimeError(f"exit {code}, see {log}")


def analyse(name):
    image, a = ROOT / "generated/input" / MODULES[name][0], ROOT / "analysis"
    run(a / f"{name}.vt.log", PCRECOMP / "cpp/vtable_scan.py", image, "-o", a / f"{name}.vtables.json")
    run(a / f"{name}.dis.log", PCRECOMP / "disasm/disasm32.py", image, "-o", a / f"{name}.functions.json")
    run(a / f"{name}.aug.log", LIFTER / "tools/augment_catalog.py", image, a / f"{name}.functions.json",
        a / f"{name}.vtables.json", "-o", a / f"{name}.aug.json")
    run(a / f"{name}.gap.log", LIFTER / "tools/gap_seeds.py", image, a / f"{name}.aug.json",
        "-o", a / f"{name}.gaps.json")


def patch(function, old, new):
    """Changes one place of a lifter function for this process only; the shared lifter's files stay as they are."""
    source = inspect.getsource(function)
    if source.count(old) != 1:
        raise RuntimeError(f"{function.__name__} changed: check {old!r}")
    exec(textwrap.dedent(source).replace(old, new), function.__globals__)
    return function.__globals__[function.__name__]


UNSAFE_READS = {"*(float*)ADDR(": "MEMF(", "*(double*)ADDR(": "MEMD(",
                "*(float*)&MEM32(": "MEMF(", "*(double*)&MEM64(": "MEMD("}


def alignment_safe(folder):
    """Floats the lifter reads through a plain pointer go through MEMF and MEMD, which allow any address."""
    for path in folder.glob("*.c"):
        text = path.read_text()
        changed = text
        for plain, safe in UNSAFE_READS.items():
            changed = changed.replace(plain, safe)
        if changed != text:
            path.write_text(changed)


def guest_setjmp(pe, out):
    """Calls of the import _setjmp3 set the landing pad in the function that makes them (build/runtime/guest_setjmp.h)."""
    base, raw = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    slots = [i.address for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports if i.name == b"_setjmp3"]
    calls = [f"RECOMP_CALL(sub_{base + m.start():08X});" for s in slots
             for m in re.finditer(re.escape(b"\xff\x25" + struct.pack("<I", s)), raw)]
    for path in out.glob("functions_*.c"):
        text = path.read_text()
        changed = text
        for call in calls:
            changed = changed.replace(call, "RECOMP_GUEST_SETJMP();")
        if changed != text:
            path.write_text(changed.replace('#include "functions.h"\n', '#include "functions.h"\n#include "guest_setjmp.h"\n', 1))


def jump_stubs(pe, functions):
    """{address: target} of the linker's `jmp function` stubs. Lifted by itself, a stub would become a second copy of
    its function, and without the landing pad for exceptions; it is made another name of the function instead."""
    base, raw = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    direct = {}
    for a in functions:
        if raw[a - base] == 0xE9:
            target = a + 5 + struct.unpack_from("<i", raw, a - base + 1)[0]
            if target in functions and target != a:
                direct[a] = target
    stubs = {}
    for a in direct:
        target, seen = a, {a}
        while target in direct and direct[target] not in seen:
            target = direct[target]
            seen.add(target)
        if target not in direct:
            stubs[a] = target
    return stubs


def lift(name):
    sys.path.insert(0, str(LIFTER / "tools"))
    import lift_game
    from tools.lift import lift32, lift32_sse      # the copies lift_game uses
    # The compiler's 64-bit integer to double helper unpacks doublewords. The MMX helpers for the halves exist.
    lift32.lift_sse = patch(lift32_sse.lift_sse, "if m in ('punpcklbw', 'punpcklwd', 'punpckhbw', 'punpckhwd') and",
                            "if m in ('punpcklbw', 'punpcklwd', 'punpckhbw', 'punpckhwd', 'punpckldq', 'punpckhdq') and")
    from lift_game import collect_functions, emit_functions
    # ffree of the deepest used register empties it; the lifter ignores ffree, which leaks four registers per row in
    # Direct3D's matrix product.
    cls, method = next((c, f) for c in vars(lift32).values() if inspect.isclass(c) for f in vars(c).values()
                       if inspect.isfunction(f) and "no-op in fixed-window FPU stack" in inspect.getsource(f))
    setattr(cls, method.__name__, patch(
        method, 'lines.append(f"/* {m} (no-op in fixed-window FPU stack) */ {comment}")',
        'i = ops[-1].reg - X86_REG_ST0 if ops else 0; lines.append('
        'f"if (RECOMP_FP_TOP_GET() == {i + 1}) RECOMP_FP_TOP_SET({i}); {comment}")'))
    # A catch block that ends in `throw` has no return, so the decoder walks on into the rest of its (large) owner
    # and passes lift_game's 4096-instruction limit for a funclet. Allow what it allows an EH continuation.
    patch(lift_game.complete_eh_owner, "catch.num_instructions > 4096", "catch.num_instructions > 16384")
    file, _ = MODULES[name]
    image, out = ROOT / "generated/input" / file, ROOT / "generated" / name
    out.mkdir(parents=True, exist_ok=True)
    pe = pefile.PE(str(image))
    base = pe.OPTIONAL_HEADER.ImageBase
    rows = json.loads((ROOT / "analysis" / f"{name}.aug.json").read_text())["functions"]
    spans = [(base + d.VirtualAddress, base + d.VirtualAddress + d.Size) for d in pe.OPTIONAL_HEADER.DATA_DIRECTORY
             if d.VirtualAddress and d.Size and d.name != "IMAGE_DIRECTORY_ENTRY_SECURITY"]

    def data(va):
        return any(lo <= va < hi for lo, hi in spans)
    starts = {r["address"] for r in rows if r.get("entry_kind", "start") != "alias"}
    starts |= set(json.loads((ROOT / "analysis" / f"{name}.gaps.json").read_text()))
    exports, roots = roots_of(pe)
    starts = {s for s in starts | exports if not data(s)}
    extents = sorted((r["address"], r.get("end") or r["address"] + 1) for r in rows if not data(r["address"]))
    heads, reach = [lo for lo, _ in extents], []
    for _, hi in extents:
        reach.append(max(hi, reach[-1]) if reach else hi)

    def known(va):
        i = bisect.bisect_right(heads, va) - 1
        return va in starts or (i >= 0 and va < reach[i])
    kept = {r for r in roots if known(r)}
    _, imports, decoder, functions, rejected = collect_functions(
        image, [], (), label=file, compact=True, pointer_entries=kept | starts, jump_tables={}, max_entries=400000)
    stubs = jump_stubs(pe, functions)
    for stub in stubs:
        del functions[stub]
    report = emit_functions(out, imports, decoder, functions, label=file, header_name="functions.h",
                            chunk_prefix="functions", additional_entries=stubs)
    with open(out / "functions.h", "a") as header:
        header.write("".join(f"#define sub_{a:08X} sub_{b:08X}\n" for a, b in sorted(stubs.items())))
    for old in out.glob("functions_*.c"):
        if old.name not in report["sources"]:
            old.unlink()
    report.update(status="GENERATED", rejected_entries=rejected, dropped_roots=[hex(r) for r in sorted(roots - kept)],
                  jump_stubs=len(stubs),
                  dispatch_entries=[hex(f) for f in sorted([*functions, *stubs])])
    alignment_safe(out)
    guest_setjmp(pe, out)
    text = "".join(path.read_text() for path in out.glob("*.c"))
    for gap in ('"punpckldq xmm', "(no-op in fixed-window FPU stack)", *UNSAFE_READS):
        if gap in text:
            raise RuntimeError(f"still in the lifted code: {gap}")
    (out / "report.json").write_text(json.dumps(report, indent=1, default=str) + "\n")
    print(f"{name}: {len(functions)} functions, {len(stubs)} stubs, {len(rejected)} rejected, {len(roots - kept)} roots dropped")


def pipeline(name, skip):
    began = time.time()
    try:
        if not skip:
            analyse(name)
        log = ROOT / "analysis" / f"{name}.lift.log"
        run(log, __file__, "--lift-one", name)
        print(f"OK   {log.read_text().strip().splitlines()[-1]} ({time.time() - began:.0f}s)", flush=True)
        return True
    except Exception as error:
        print(f"FAIL {name}: {error}", flush=True)
        return False


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--jobs", type=int, default=5)
    p.add_argument("--module", action="append", choices=sorted(MODULES))
    p.add_argument("--skip-analysis", action="store_true")
    p.add_argument("--lift-one", choices=sorted(MODULES), help=argparse.SUPPRESS)
    args = p.parse_args()
    if args.lift_one:
        return lift(args.lift_one)
    kernel = ctypes.windll.kernel32
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.SetPriorityClass(ctypes.c_void_p(kernel.GetCurrentProcess()), IDLE)
    prepare()
    names = args.module or list(MODULES)
    names.sort(key=lambda n: n != "engine")   # the longest first
    with ThreadPoolExecutor(args.jobs) as pool:
        ok = list(pool.map(lambda n: pipeline(n, args.skip_analysis), names))
    sys.exit(0 if all(ok) else 1)


if __name__ == "__main__":
    main()
