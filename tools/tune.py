"""Makes the translated code faster without changing what it computes: build/tuned/MODULE is generated/MODULE with
- calls that pass only the registers and flags someone reads (x86-recomp-lifter's call_protocol.py and protocol_transform.py),
- the x87 stack in C variables instead of an array that every push and pop moves (x87_locals.py),
- calls to functions of the host in the middle of long loops (HOOKS),
- the elements of ALAudio.dll's lists written out where they are asked for (ELEMENTS),
- the smallest functions of Core.dll written out where they are called (SMALL, small_calls.h), and its others called directly,
- copies of memory at once (COPY_AT_ONCE),
- a memory of the last target at each call through a pointer, in the functions that run (CALLED, remember),
- the SSE registers in C variables instead of memory (xmm_locals.py),
- the level's time as it was when the drawing began, in the renderer (drawn_time),
- no readings of the clock for statistics in the renderer and in often called functions (without_clock).

Both need an analysis of the whole program, made here when it is missing (some minutes) and kept in build/proot/build. The
shared repository is only read. It expects a game repository of another shape, which build/proot imitates with links.

usage: python tools/tune.py
"""
import functools
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import xmm_locals

ROOT = Path(__file__).resolve().parents[1]
LIFTER = Path(os.environ.get("X86_RECOMP_LIFTER", "C:/AndroidPorts/x86-recomp-lifter"))
SHAPE = ROOT / "build/proot"
CALLS, X87 = SHAPE / "build/cp/summary.json", SHAPE / "build/cp/x87.json"
OUT = ROOT / "build/tuned"
os.environ["PORT_GAME_ROOT"] = str(SHAPE)
sys.path.insert(0, str(LIFTER / "tools"))


def modules():
    specs = json.loads((ROOT / "config/modules.json").read_text())["modules"]
    return [m for m in specs if (ROOT / "generated" / m["name"] / "report.json").exists()]


def shape():
    """Links to the translated code where the shared tools look for it."""
    (SHAPE / "config").mkdir(parents=True, exist_ok=True)
    (SHAPE / "generated").mkdir(exist_ok=True)
    shutil.copy(ROOT / "config/modules.json", SHAPE / "config/modules.json")
    (SHAPE / "generated/modules.inc").write_text("".join('{ "%s" },\n' % m["file"] for m in modules()))
    for name in ["input", *(m["name"] for m in modules())]:
        link = SHAPE / "generated" / name
        if not link.exists():
            subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(ROOT / "generated" / name)], check=True, stdout=subprocess.DEVNULL)


def replaced():
    """Functions of the game that the host replaces or gets in front of: calls to them keep passing everything."""
    import boot
    names = {*boot.WRAPPED, "sub_9845EE60"}     # the last one only in the checking build (scene_check.py)
    for source in (ROOT / "vita/host").glob("*.c"):
        names |= {f"sub_{int(a, 16):08X}" for a in re.findall(r"host_replace\(0x([0-9A-Fa-f]{8})", source.read_text(encoding="utf-8"))}
    return names


# Places in the translated code where a function of the host goes first: label, function. It may do part of the work of
# what follows, and changes the registers accordingly.
HOOKS = ((b"L_9847767A:", b"scene_objects"),           # vita/host/scene_objects.c
         (b"L_98477CE0:", b"scene_walk"), (b"L_984755DF:", b"scene_room"), (b"L_984DFD02:", b"ground_parts"),               # vita/host/scene_walk.c
         (b"L_9840C1D2:", b"quiet_ticks"), (b"L_9840C222:", b"quiet_later"), (b"L_983FEEB2:", b"volume_search"),             # vita/host/far_ticks.c, fast_updates.c
         (b"L_9848D2D3:", b"zombies_search"), (b"L_9848D340:", b"zombies_only"), (b"L_9848D390:", b"people_who_matter"), (b"L_983FDCC2:", b"destroy_search"),       # vita/host/shots.c
         (b"L_983C9080:", b"hud_tile"), (b"L_984732F0:", b"hud_any_tile"),           # vita/host/hud_again.c
         (b"L_9825E5D0:", b"ragdoll_sorted"),           # vita/host/fast_ragdoll.c
         (b"L_983EA78A:", b"zone_distances"), (b"L_983EB891:", b"level_done"),          # vita/host/fast_load.c
         # vita/host/fast_settings.c
         (b"L_980715E0:", b"settings_next"), (b"L_98075804:", b"settings_save"), (b"L_98072480:", b"settings_load"),
         (b"L_98075AB0:", b"settings_child"), (b"L_98075AF3:", b"settings_saved"),
         (b"L_9806A990:", b"mark_begins"), (b"L_98042442:", b"mark_variables"), (b"L_980738C0:", b"mark_ends"),       # vita/host/fast_collect.c
         (b"L_98075DDE:", b"save_begins"), (b"L_98076F24:", b"save_ends"), (b"L_98043480:", b"save_skip"),     # vita/host/fast_save.c
         # vita/host/fast_ground.c
         (b"L_984EB284:", b"ground_average"), (b"L_984EB402:", b"ground_mip"), (b"L_984E4F30:", b"ground_vertices"),
         (b"L_984D9B79:", b"ground_sector_vertices"), (b"L_984D9FB1:", b"ground_pass"), (b"L_984DA2A0:", b"ground_all"),
         (b"L_984821F0:", b"colliding_actors"),        # vita/host/line_checks.c
         (b"L_98488D00:", b"radius_actors"),           # vita/host/of_class.c
         (b"L_984B5310:", b"mesh_triangles"), (b"L_984B5341:", b"mesh_corners"),         # vita/host/line_actors.c
         (b"L_98AF54D2:", b"sound_film"), (b"L_98AF85B3:", b"sound_ambient"), (b"L_98AF8B62:", b"sound_voices"),              # vita/host/sound_actors.c, sound_update.c
         (b"L_98B80AF5:", b"resources_counted"))       # vita/host/second_core.c

# The elements of ALAudio.dll's lists: its update of the voices asks for one through these about 70 times a voice. Written out where they are called.
ELEMENTS = {b"98AF1DF0": b"eax = MEM32(esp) * 0x6Cu + MEM32(ecx); esp += 4;", b"98AF1E00": b"eax = (MEM32(esp) << 6) + MEM32(ecx); esp += 4;",
            b"98AF2C10": b"ecx = MEM32(ecx); eax = ecx + MEM32(esp) * 4u; esp += 4;"}


def elements(text):
    return re.sub(rb"RECOMP_CALL_P\(sub_(" + b"|".join(ELEMENTS) + rb"),[^;]*;([^\n]*)\r?\n *RECOMP_FLAGS_IN\(\);", lambda m: ELEMENTS[m[1]] + m[2], text)


# Functions of Core.dll that small_calls.h writes out. The second group gives a number on the x87 stack.
SMALL = {"??0FVector@@QAE@XZ": "EMPTY", "??0FPlane@@QAE@XZ": "EMPTY", "??0FQuat@@QAE@XZ": "EMPTY", "??0FName@@QAE@XZ": "EMPTY", "??0FMatrix@@QAE@XZ": "EMPTY",
         "??1FMatrix@@QAE@XZ": "NOTHING", "??0FArray@@QAE@XZ": "ZERO3", "??0FName@@QAE@W4EName@@@Z": "COPY1",
         "?GetStateFrame@UObject@@QAEPAUFStateFrame@@XZ": "STATE", "??8FName@@QBEHABV0@@Z": "SAME", "??9FName@@QBEHABV0@@Z": "OTHER",
         "??0FPlane@@QAE@MMMM@Z": "FOUR", "??0FSphere@@QAE@VFVector@@M@Z": "FOUR", "??0FPlane@@QAE@ABV0@@Z": "COPY4", "??0FSphere@@QAE@ABV0@@Z": "COPY4",
         "??0FPlane@@QAE@ABVFVector@@@Z": "COPY3", "??0FMatrix@@QAE@VFPlane@@000@Z": "PLANES", "??0FPlane@@QAE@VFVector@@ABV1@@Z": "THROUGH",
         "??DFVector@@QBE?AV0@M@Z": "TIMES", "?GetCenter@FBox@@QBE?AVFVector@@XZ": "MIDDLE", "?IsA@UObject@@QBEHPAVUClass@@@Z": "IS_A",
         "?PushBytes@FMemStack@@QAEPAEHH@Z": "PUSH", "?appFloor@@YAHM@Z": "FLOOR"}
SMALL_NUMBERS = {"?PlaneDot@FPlane@@QBEMABVFVector@@@Z": "DISTANCE", "?SizeSquared@FVector@@QBEMXZ": "SQUARED",
                 "?SinTab@FGlobalMath@@QAEMH@Z": "SINE", "?CosTab@FGlobalMath@@QAEMH@Z": "COSINE"}
SMALL_TEXT = ROOT / "tools/small_calls.h"


# Read through pointers, and answered by the host (vita/host/allocator.c, level_change.c).
NOT_DIRECT = {"?PointerHash@@YAKPBX@Z", "?CollectGarbage@UObject@@SAXK@Z", "?StaticLoadObject@UObject@@SAPAV1@PAVUClass@@PAV1@PB_W2KPAVUPackageMap@@@Z"}


def core_calls():
    """For each other module, where its table of imports holds a function of Core.dll: slot, name, the translated function."""
    import pefile
    text = (ROOT / "generated/core/functions.h").read_text(encoding="utf-8")
    known = {n: n for n in re.findall(r"^void (sub_[0-9A-F]{8})\(void\);", text, re.M)}
    known.update(re.findall(r"^#define (sub_[0-9A-F]{8}) (sub_[0-9A-F]{8})", text, re.M))
    core = next(m for m in modules() if m["name"] == "core")
    pe = pefile.PE(str(ROOT / "generated/input" / core["file"]))
    where = {e.name: known.get(f"sub_{int(core['base'], 0) + e.address:08X}") for e in pe.DIRECTORY_ENTRY_EXPORT.symbols if e.name}
    slots = {}
    for m in modules():
        pe = pefile.PE(str(ROOT / "generated/input" / m["file"]), fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
        moved = int(m["base"], 0) - pe.OPTIONAL_HEADER.ImageBase
        slots[m["name"]] = {i.address + moved: (i.name.decode(), where.get(i.name)) for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", ())
                            if d.dll.lower() == b"core.dll" for i in d.imports if i.name}
    return slots


def write_out(text, slots):
    """Calls into Core.dll without a look at the pointer: the smallest functions in place, the others directly."""
    called = set()

    def short(match):
        name, function = slots.get(0x100000000 - int(match[2], 16), (None, None))
        if name in SMALL:
            return b"SMALL_%s(%s);" % (SMALL[name].encode(), match[1]) + (match[4] or b"")
        if name in SMALL_NUMBERS and match[4]:
            return b"SMALL_NUMBER(%s, %s);" % (SMALL_NUMBERS[name].encode(), match[5])
        if name in SMALL_NUMBERS:
            return b"SMALL_PUSHED(%s);" % SMALL_NUMBERS[name].encode()
        if not function or name in NOT_DIRECT:
            return match[0]
        called.add(function.encode())
        return b"RECOMP_CALL_P(" + function.encode() + match[3] + b";" + (match[4] or b"")
    new = re.sub(rb"(RECOMP_ICALL_P\(MEM32\(\(-0x([0-9A-F]+)\)\)(, [^;]*\)));( X87_GPOP\(([^;]*)\);)?", short, text)
    new = re.sub(rb"while \(ecx\) \{ MEM(32|8)\(edi\) = MEM\1\(esi\);", lambda m: b"COPY_AT_ONCE(%du); " % (int(m[1]) // 8) + m[0], new)
    if new == text:
        return new
    head = b"".join(b"void %s(void);\n" % f for f in sorted(called)) + SMALL_TEXT.read_bytes().replace(b"\r\n", b"\n")
    return re.sub(rb'(/functions\.h"\r?\n)', lambda m: m[1] + head, new, count=1)


# The renderer reads the clock at the start and end of nearly every method, for the times on the game's "stat" pages: some
# thousand readings a frame, each a call of the system. Only those around Lock, Unlock and Present stay.
CLOCK_STAYS = {b"98B7E937", b"98B7EBA9", b"98B7EC8A", b"98B7ED49", b"98B80AD5", b"98B80C5E"}
RENDERER_CLOCK = b"""#ifdef P2_TRIAL
extern uint32_t renderer_trial;             /* vita/host/second_core.h */
static inline uint64_t renderer_clock(void) { return renderer_trial & 1 ? 0 : __rdtsc(); }
#else
static inline uint64_t renderer_clock(void) { return 0; }       /* a function, or clang no longer knows the recorded counts */
#endif
"""


# The game's own thread: readings for the "stat" pages in the 17 functions that make nearly all of its 1,270 a frame. What they
# add to is only reset, summed up and shown. Not among them: 983C3170 and others that work out the game's time.
STATISTICS = {
        "core": {b"98056E22", b"98056EDC"},
        "engine": {b"983BA990", b"983BAC5D", b"983C5EB9", b"983C5ED1", b"983C5F9E", b"983C5FA6", b"983CD6BD", b"983CD771", b"983FF13D", b"983FF595",
        b"983FFC75", b"983FFF00", b"9840B698", b"9840B9E5", b"9842DEF2", b"9842E41F", b"9842E486", b"98444AC1", b"98444BC7", b"98463217", b"984639BA",
        b"9846DF82", b"9846E046", b"9846E571", b"9846EEB1", b"9846F08E", b"9846F1CD", b"98480870", b"9848092D", b"984B71F7", b"984B7591", b"984DC8F1",
        b"984DCB32", b"984F29CD", b"984F2CFB", b"984F2E90", b"984F2EC0", b"984F2EE1"},
        "fpsgame": {b"98C4A113", b"98C4A239", b"98C4A285", b"98C4A2E2", b"98C4A404", b"98C4A433", b"98C4BE87", b"98C4C156"},
}
GAME_CLOCK = b"""#ifdef P2_TRIAL_GAME
extern uint32_t renderer_trial;             /* vita/host/second_core.h */
static inline uint64_t game_clock(void) { return renderer_trial & 1 ? 0 : __rdtsc(); }
#else
static inline uint64_t game_clock(void) { return 0; }
#endif
"""


# The renderer places moving textures by the level's time (LevelInfo.TimeSeconds). It may still draw while the game's next update sets the new one: it reads
# the time that held when the drawing began.
RENDERER_TIME = b"extern uint32_t renderer_time(uint32_t level_info);     /* vita/host/second_core.c */\n"


def drawn_time(text, module):
    new = re.sub(rb"MEM32\((e[a-d]x|e[sd]i) \+ 0x2C4\)", rb"renderer_time(\1)", text) if module == "d3ddrv" else text
    return new if new == text else re.sub(rb'(/functions\.h"\r?\n)', lambda m: m[1] + RENDERER_TIME, new, count=1)


def without_clock(text, module):
    renderer = module == "d3ddrv"
    left_out = STATISTICS.get(module, ())
    name = b"renderer_clock()" if renderer else b"game_clock()"
    new = re.sub(rb"__rdtsc\(\)([^\n]*/\* 0x([0-9A-F]{8}): rdtsc)",
                 lambda m: name + m[1] if (m[2] not in CLOCK_STAYS if renderer else m[2] in left_out) else m[0], text)
    if new == text:
        return new
    return re.sub(rb'(/functions\.h"\r?\n)', lambda m: m[1] + (RENDERER_CLOCK if renderer else GAME_CLOCK), new, count=1)


state = None


def start(full, slots):
    global state
    import protocol_transform
    import x87_locals
    state = protocol_transform.Protocol(CALLS, full=full), x87_locals.Plan(X87), slots


STAGE = ROOT / "build/tuned_stage"           # everything but the SSE registers


def one(job):
    import protocol_transform
    import x87_locals
    module, name = job
    source, target = ROOT / "generated" / module / name, STAGE / module / name
    calls, plan, slots = state
    plan.stats.clear()
    text = x87_locals.apply_x87(protocol_transform.apply_protocol(source.read_bytes(), calls, module), plan)
    text = text.replace(b'#include "functions.h"', b'#include "' + module.encode() + b'/functions.h"', 1)
    for label, function in HOOKS:
        if module in ("core", "engine", "alaudio", "d3ddrv"):
            text = text.replace(label, label + b" { void " + function + b"(void); RECOMP_PUBLISH(0xFFu); " + function + b"(); RECOMP_RELOAD(0xFFu); }")
    text = write_out(elements(text) if module == "alaudio" else text, slots[module])
    text = remember(drawn_time(without_clock(text, module), module))
    target.write_bytes(text)
    return dict(plan.stats), xmm_locals.outline(text, module)


def math_slots():
    """Where tables of imports hold a function of the C library that takes its numbers in SSE registers, and which: bits as in xmm_locals.py."""
    import pefile
    slots = {}
    for m in modules():
        pe = pefile.PE(str(ROOT / "generated/input" / m["file"]), fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
        moved = int(m["base"], 0) - pe.OPTIONAL_HEADER.ImageBase
        for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", ()):
            slots.update({i.address + moved: 0x33 if b"pow" in i.name or b"atan2" in i.name else 0x3 for i in d.imports if i.name and b"_libm_sse2_" in i.name})
    return slots


def start_registers(*facts):
    global registers
    registers = facts


def registers_of(job):
    text = xmm_locals.rewrite((STAGE / job[0] / job[1]).read_bytes(), *registers)
    target = OUT / job[0] / job[1]
    if not target.exists() or target.read_bytes() != text:
        target.write_bytes(text)


# The functions with calls through pointers that ran while the counts were recorded (tools/record.py; llvm-profdata show --all-functions). The memory takes
# code at each call, 2 MB if all 70,000 had it; these are an eighth of them. The others look the target up each time.
CALLED = ROOT / "tools/called.txt"


def remember(text):
    """The functions of CALLED with RECOMP_RESOLVE_SITE (tools/runtime_header.py)."""
    called = set(CALLED.read_bytes().split())
    on, off = (b"\n#undef RECOMP_RESOLVE\n#define RECOMP_RESOLVE RECOMP_RESOLVE_" + way for way in (b"SITE", b"PLAIN"))
    return re.sub(rb"\nvoid sub_(\w+)\(void\) \{.*?\n\}(?=\r?\n)", lambda m: on + m[0] + off if m[1] in called else m[0], text, flags=re.S)


def digest(full):
    h = hashlib.sha256(" ".join(sorted(full)).encode() + repr((HOOKS, ELEMENTS, SMALL, SMALL_NUMBERS, sorted(NOT_DIRECT))).encode() + SMALL_TEXT.read_bytes() + b"direct, copies, \r" + CALLED.read_bytes() + RENDERER_CLOCK + b"".join(sorted(CLOCK_STAYS)) + GAME_CLOCK + RENDERER_TIME + repr(sorted((m, sorted(a)) for m, a in STATISTICS.items())).encode())
    h.update((ROOT / "tools/xmm_locals.py").read_bytes())
    for tool in ("call_protocol", "protocol_transform", "x87_locals"):
        h.update((LIFTER / f"tools/{tool}.py").read_bytes())
    for m in modules():
        for source in sorted((ROOT / "generated" / m["name"]).glob("*.c")):
            s = source.stat()
            h.update(f"{source.name} {s.st_size} {s.st_mtime_ns}".encode())
    return h.hexdigest()


@functools.cache
def ensure():
    """The folder with the tuned modules, made again when something it comes from changed."""
    full, stamp = replaced(), OUT / "stamp"
    now = digest(full)
    if stamp.exists() and stamp.read_text() == now:
        return OUT
    shape()
    for tool, result in (("call_protocol", CALLS), ("x87_locals", X87)):
        newest = max(p.stat().st_mtime for m in modules() for p in (ROOT / "generated" / m["name"]).glob("*.c"))
        if not result.exists() or result.stat().st_mtime < newest:
            print(f"analysing the program: {tool}", flush=True)
            subprocess.run([sys.executable, str(LIFTER / f"tools/{tool}.py"), "--out", str(result)], check=True)
    jobs, total = [], {}
    for m in modules():
        (OUT / m["name"]).mkdir(parents=True, exist_ok=True)
        (STAGE / m["name"]).mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / "generated" / m["name"] / "functions.h", OUT / m["name"] / "functions.h")
        jobs += [(m["name"], p.name) for p in sorted((ROOT / "generated" / m["name"]).glob("*.c"))]
    with ProcessPoolExecutor(8, initializer=start, initargs=(full, core_calls())) as pool:
        outlines = []
        for counts, found in pool.map(one, jobs, chunksize=8):
            outlines += found
            for key, n in counts.items():
                total[key] = total.get(key, 0) + n
    print("x87 in variables:", total, flush=True)
    same = {}
    for m in modules():
        same.update(re.findall(r"^#define sub_([0-9A-F]{8}) sub_([0-9A-F]{8})", (OUT / m["name"] / "functions.h").read_text(encoding="utf-8"), re.M))
    math = math_slots()
    program = xmm_locals.Program(outlines, same, math)
    facts = program.finish()
    print(f"SSE registers in variables: {len(facts)} functions, values come into {sum(map(bool, program.comes_in.values()))} and go out of "
          f"{sum(map(bool, program.goes_out.values()))}, read after a call through a pointer in {len(program.pointers)}", flush=True)
    (OUT / "gives_xmm.json").write_text(json.dumps(sorted(n for n, mask in program.goes_out.items() if mask & 0xF)))       # for difftest.py
    for name, mask in program.pointers.items():
        print(f"  {name}: {mask:08X}", flush=True)
    with ProcessPoolExecutor(8, initializer=start_registers, initargs=(facts, program.comes_in, same, math)) as pool:
        list(pool.map(registers_of, jobs, chunksize=8))
    stamp.write_text(now)
    return OUT


if __name__ == "__main__":
    print(ensure())
