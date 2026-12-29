"""Compares lifted ARM code with the game's original x86 code, function by function, without a Vita.

Both programs are 32-bit Linux executables made with the Android NDK's clang and run in WSL: x86 directly, ARM through
the QEMU that Docker Desktop registers there. Only functions that can run alone are tested: they and everything they
call directly use no imports, no indirect calls, no fs/gs and no privileged instructions.

QEMU says nothing about speed.

usage: python tools/difftest.py [--inputs N] [--jobs N] [--limit N] [module]...
"""
import argparse
import collections
import glob
import hashlib
import json
import math
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import runtime_header

LIFTER = Path(os.environ.get("X86_RECOMP_LIFTER", "C:/AndroidPorts/x86-recomp-lifter"))
OUT = ROOT / "build/difftest"
PROCESS = 0x40 | 0x08000000    # idle priority, no window
CHUNK = 200                    # functions per process
# Two layouts: a result that changes with the place of the test program itself came through a wild pointer.
LAYOUTS = (("", "70000000"), ("2", "5C000000"))
ARM = ["--target=armv7a-linux-androideabi24", "-mcpu=cortex-a9", "-mfpu=neon", "-mthumb"]
OPTIONS = ["-Os", "-w", "-DRECOMP_LOCAL_REGS", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off",
           "-fno-asynchronous-unwind-tables"]
if os.environ.get("P2_GUIDED"):      # the Vita's options and the recorded counts (record.py), here and in boot.py
    COUNTS = ROOT / "build/record/game.profdata"
    OUT = ROOT / "build/difftest_guided"
    OPTIONS = ["-O2", "-w", "-include", (ROOT / "vita/host/no_loop_count.h").as_posix(), "-DRECOMP_LOCAL_REGS", "-fno-strict-aliasing", "-fwrapv",
               "-ffp-contract=off", "-fno-slp-vectorize", "-fno-math-errno", "-fno-asynchronous-unwind-tables",
               f"-fprofile-instr-use={COUNTS.as_posix()}"]
BAD = {"int", "int3", "into", "cpuid", "rdtsc", "in", "out", "hlt", "cli", "sti", "sysenter", "syscall", "femms",
       "ud2", "iretd", "retf", "bound", "arpl", "les", "lds", "popfd", "pushfd", "fnstenv", "fldenv", "fnsave",
       "frstor", "fxsave", "fxrstor", "ldmxcsr", "wait"}
FLAGLESS = {"mov", "lea", "push", "pop", "movzx", "movsx", "nop", "fld", "fst", "fstp", "movss", "movaps", "movups"}
FIELDS = ("eax", "ecx", "edx", "ebx", "esi", "edi", "ebp", "esp")


def clang():
    return sorted(glob.glob(os.path.expandvars(
        r"%LOCALAPPDATA%\Android\Sdk\ndk\29*\toolchains\llvm\prebuilt\windows-x86_64\bin\clang.exe")))[-1]


def files():
    return {m["name"]: m["file"] for m in json.loads((ROOT / "config/modules.json").read_text())["modules"]}


def entries_of(name):
    return [int(a, 0) for a in json.loads((ROOT / "generated" / name / "report.json").read_text())["dispatch_entries"]]


def select(name):
    """The addresses of a module's functions that can run alone, and which of them use reciprocal estimates."""
    sys.path.insert(0, str(LIFTER / "tools"))
    from lift_game import BoundedDisassembler, analyze_pe, build_iat_map
    image = ROOT / "generated/input" / files()[name]
    info = analyze_pe(str(image))
    imports = build_iat_map(info)
    decoder = BoundedDisassembler(image.read_bytes(), info.image_base, info.sections, jump_tables={})
    calls, estimates = {}, set()
    for address in entries_of(name):
        function = decoder.disassemble_function(address, imports)
        if function is None or not function.blocks:
            continue
        targets, good, returns = set(), True, False
        inside = {i.address for b in function.blocks.values() for i in b.instructions}
        for i in function.blocks[address].instructions if address in function.blocks else ():
            m = i.mnemonic
            if m[0] == "j" and m != "jmp" or m.startswith(("set", "cmov", "adc", "sbb")):
                good = False                    # the middle of a function: it needs its caller's flags
            if m not in FLAGLESS:
                break
        for block in function.blocks.values():
            for i in block.instructions:
                m = i.mnemonic.split()[-1]
                returns |= i.is_ret
                if m.startswith(("rcp", "rsqrt")):
                    estimates.add(address)
                if m in BAD or m.startswith("pf") or any(s in i.op_str for s in ("fs:", "gs:", " cs", " ss")):
                    good = False
                if i.is_call or i.is_jump:
                    t = i.get_branch_target()
                    if t is None or t in imports:
                        good = good and i.is_jump and "*4 +" in i.op_str     # a switch
                    elif i.is_call or t not in inside:
                        targets.add(t)
            if not good:
                break
        if good and (returns or targets):
            calls[address] = targets
    while dropped := [a for a, targets in calls.items() if any(t not in calls for t in targets)]:
        for a in dropped:
            del calls[a]
    while more := {a for a, targets in calls.items() if a not in estimates and targets & estimates}:
        estimates |= more
    return sorted(calls), estimates


def code(name):
    """The folder with a module's C code: the tuned one (tune.py), or with P2_PLAIN=1 the lifter's own."""
    if os.environ.get("P2_PLAIN"):
        return ROOT / "generated" / name
    import tune
    return tune.ensure() / name


def compile_all(names, jobs):
    """Objects are kept by the hash of what they were made from: a new lift rewrites many files unchanged."""
    include = runtime_header.write()
    cc, objects = clang(), OUT / "obj"
    base = hashlib.sha256(" ".join(ARM + OPTIONS).encode() + (include / "recomp_types.h").read_bytes())
    if os.environ.get("P2_GUIDED"):
        base.update(COUNTS.read_bytes())
    work = []
    for name in names:
        module = base.copy()
        module.update((code(name) / "functions.h").read_bytes())
        for source in code(name).glob("*.c"):
            target = objects / name / (source.stem + ".o")
            digest = module.copy()
            digest.update(source.read_bytes())
            stamp = target.with_suffix(".sha")
            if not target.exists() or not stamp.exists() or stamp.read_text() != digest.hexdigest():
                work.append((source.stat().st_size, source, target, digest.hexdigest()))

    def build(item):
        _, source, target, digest = item
        target.parent.mkdir(parents=True, exist_ok=True)
        target.with_suffix(".sha").unlink(missing_ok=True)
        r = subprocess.run([cc, *ARM, *OPTIONS, f"-I{include}", f"-I{ROOT / 'generated'}", f"-I{source.parent}",
                            "-c", str(source), "-o", str(target)], capture_output=True, text=True, creationflags=PROCESS)
        if r.returncode:
            raise SystemExit(f"{source}: {r.stderr[:1500]}")
        target.with_suffix(".sha").write_text(digest)
    if work:
        print(f"compiling {len(work)} files", flush=True)
    with ThreadPoolExecutor(jobs) as pool:
        list(pool.map(build, sorted(work, key=lambda w: -w[0])))


def hooks():
    """The host's functions that tune.py puts into the translated code. Here they do nothing, so the translated code does all by itself."""
    import tune
    return sorted({h.decode() for _, h in tune.HOOKS})


def link(name):
    """The module's lifted code as an ARM program, and an x86 program for its original code, in both layouts."""
    cc, host, tests = clang(), ROOT / "vita/host", ROOT / "vita/tests"
    common = ["-O2", "-Wall", "-Wextra", "-static", "-fno-strict-aliasing", f"-I{host}"]
    entries = sorted(entries_of(name))
    table = OUT / f"{name}.dispatch.c"
    table.write_text(f'#include "{name}/functions.h"\nconst recomp_dispatch_entry_t recomp_dispatch_table[] = {{\n' +
                     "".join(f"{{0x{a:08X}u, sub_{a:08X}}},\n" for a in entries) +
                     f"}};\nconst uint32_t recomp_dispatch_count = {len(entries)};\n" +
                     "".join(f"__attribute__((weak)) void {h}(void) {{}}\n" for h in hooks()))
    response = OUT / f"{name}.rsp"
    response.write_text("\n".join(f'"{(OUT / "obj" / name / (c.stem + ".o")).as_posix()}"'
                                  for c in sorted(code(name).glob("*.c"))))
    programs = {
        "arm": [cc, *ARM, *common, f"-I{runtime_header.OUT}", f"-I{ROOT / 'generated'}", str(tests / "difftest.c"),
                *(str(host / f) for f in ("cpu.c", "pe_image.c", "imports.c", "platform_linux.c")), str(table),
                f"@{response}", "-lm", "-Wl,--unresolved-symbols=ignore-all"],      # Core.dll's functions that others call directly: no function with such a call is tested
        "x86": [cc, "--target=i686-linux-android24", *common, "-mno-sse", "-fno-pic", f"-I{tests / 'oracle'}",
                str(tests / "difftest.c"), str(host / "pe_image.c"), str(host / "platform_linux.c")]}
    for kind, command in programs.items():
        for layout, base in LAYOUTS:
            r = subprocess.run([*command, f"-Wl,--image-base=0x{base}", "-o", str(OUT / f"{name}.{kind}{layout}")],
                               capture_output=True, text=True, creationflags=PROCESS)
            if r.returncode:
                raise SystemExit(r.stderr[:4000])
            if r.stderr:
                print(r.stderr[:2000])


def wsl(path):
    path = Path(path).resolve().as_posix()
    return f"/mnt/{path[0].lower()}{path[2:]}"


def execute(program, name, addresses, inputs, x87=0, dumps=None):
    """The rows of a program for these functions. A wild write can destroy the test program itself: such a function
    gets no row, and the ones after it run in a new process."""
    rows, addresses = {}, list(addresses)
    while addresses:
        with tempfile.NamedTemporaryFile("w", dir=OUT, suffix=".list", delete=False, newline="\n") as part:
            part.write("\n".join(f"{a:x}" for a in addresses) + "\n")
        command = (f"{'DUMP=1 ' if dumps is not None else ''}timeout -s KILL {20 + len(addresses) // 10} nice -n 19 {wsl(OUT / program)} "
                   f"{wsl(ROOT / 'generated/input')} {files()[name]} {wsl(part.name)} {inputs} {x87}")
        r = subprocess.run(["wsl", "-d", "Ubuntu", "--", "sh", "-c", command], capture_output=True, creationflags=PROCESS)
        os.unlink(part.name)
        if r.returncode in (2, 3, 4, 5):
            raise SystemExit(f"{program}: exit {r.returncode} {r.stderr.decode('utf-8', 'replace')[-300:]}")
        done = collections.defaultdict(dict)
        for line in r.stdout.decode("ascii", "replace").splitlines():
            words = line.split()
            if words[:1] == ["D"]:
                dumps[words[1]] = words[2:]
            elif len(words) > 2 and words[1].isdigit():
                done[words[0]][words[1]] = words[2:]
        finished = 0
        for a in addresses:
            got = done.get(f"{a:08X}", {})
            if len(got) < inputs:
                break
            rows.update(((f"{a:08X}", index), row) for index, row in got.items())
            finished += 1
        addresses = addresses[finished + 1:]
    return rows


def close(a, b):
    x, y = float.fromhex(a), float.fromhex(b)
    if math.isnan(x) or math.isnan(y):
        return math.isnan(x) == math.isnan(y)
    return x == y or abs(x - y) <= 1e-9 * max(abs(x), abs(y))


def nan32(text):
    words = [int(text[i:i + 8], 16) for i in range(0, len(text), 8)]
    return [0x7FC00000 if w & 0x7F800000 == 0x7F800000 and w & 0x7FFFFF else w for w in words]


def compare(x86, arm, gives_xmm):
    """What differs between two results, or None."""
    if x86[0] != "R" or arm[0] != "R":
        if "T" in (x86[0], arm[0]):
            return "skipped: a loop did not end"
        if x86[0] == arm[0]:
            if x86[1:] == arm[1:]:
                return None
            if x86[-1] != "wild" or arm[-1] != "wild":
                return f"another fault: {x86[1]} on x86, {arm[1]} lifted"
        if arm[0] == "R" and ("DEAD0000" in arm[1:8] or not 4 <= int(arm[8], 16) <= 4 + 4 * 16):
            return "skipped: the tail of a function, which returns through its caller's frame"
        if x86[:2] == ["F", "8"]:
            return "skipped: a division fault, which lifted code does not raise"
        if "wild" in (x86[-1], arm[-1]):
            return "skipped: a wild pointer hit memory that only one of the processes has"
        return f"{' '.join(x86[:2]) if x86[0] == 'F' else x86[0]} on x86, " \
               f"{' '.join(arm) if arm[0] == 'X' else ' '.join(arm[:2]) if arm[0] == 'F' else arm[0]} lifted"
    if int(arm[9]) < 0:
        return "skipped: the tail of a function, which returns through its caller's frame"
    eax, ax = int(x86[1], 16), int(arm[1], 16)
    if eax != ax and not ax & 0xB800 and ax & 0xFF in (0, eax & 0xFF) and eax & 0xFFFF4700 == ax & 0xFFFF4700:
        x86 = [x86[0], arm[1], *x86[2:]]            # fnstsw: the lift keeps only the condition bits of the status word
    if x86[9] == "8" and arm[9] == "0":
        x86 = [*x86[:9], *arm[9:11], *x86[11:]]     # MMX code marks all x87 registers as used
    differ = [f for f, a, b in zip(FIELDS, x86[1:9], arm[1:9]) if nan32(a) != nan32(b)]
    if x86[9] != arm[9]:
        differ.append("x87 depth")
    elif not close(x86[10], arm[10]):
        differ.append("st0")
    if gives_xmm and nan32(x86[11]) != nan32(arm[11]):         # else what is left there means nothing, and xmm_locals.py does not keep it
        differ.append("xmm0")
    differ += [f for f, a, b in zip(("memory", "stack", "module data"), x86[12:15], arm[12:15]) if a != b]
    return ", ".join(differ) or None


def both(name, layout, functions, inputs, pool, x87=0):
    parts = [functions[i:i + CHUNK] for i in range(0, len(functions), CHUNK)]
    futures = [[pool.submit(execute, f"{name}.{kind}{layout}", name, part, inputs, x87) for part in parts]
               for kind in ("x86", "arm")]
    return [{k: v for future in kind for k, v in future.result().items()} for kind in futures]


def check(name, functions, estimates, args, pool):
    if args.limit and len(functions) > args.limit:
        functions = functions[::len(functions) // args.limit]
    gives = {int(n, 16) for n in json.loads((code(name).parent / "gives_xmm.json").read_text())} if not os.environ.get("P2_PLAIN") else set(functions)
    skips, kinds, bad = collections.Counter(), collections.Counter(), {}
    equal, faults, ran, suspects = 0, 0, set(), {}
    x86, arm = both(name, "", functions, args.inputs, pool)
    # Helpers that take values on the x87 stack leave less than nothing on it: give those two.
    hungry = sorted({int(k[0], 16) for k, v in arm.items() if v[0] == "R" and int(v[9]) < 0})
    if hungry:
        for rows, more in zip((x86, arm), both(name, "", hungry, args.inputs, pool, 1)):
            for key in [k for k in rows if int(k[0], 16) in set(hungry)]:
                del rows[key]
            rows.update(more)
    for a in functions:
        for index in map(str, range(args.inputs)):
            key = (f"{a:08X}", index)
            if key not in x86 or key not in arm:
                skips["the function overwrote the test program" + (" (lifted only)" if key in x86 else "")] += 1
                continue
            difference = compare(x86[key], arm[key], a in gives)
            if x86[key][0] == "R":
                ran.add(a)
            if difference and difference.startswith("skipped"):
                skips[difference[9:]] += 1
            elif difference:
                suspects[key] = difference
            elif x86[key][0] == "R":
                equal += 1
            else:
                faults += 1
    again, x2, a2 = {int(k[0], 16) for k in suspects}, {}, {}
    for functions_again, x87 in ((sorted(again - set(hungry)), 0), (sorted(again & set(hungry)), 1)):
        for rows, more in zip((x2, a2), both(name, "2", functions_again, args.inputs, pool, x87)):
            rows.update(more)
    for key, difference in suspects.items():
        if x2.get(key) != x86[key] or a2.get(key) != arm[key]:
            skips["the result depends on where the test program is"] += 1
        elif int(key[0], 16) in estimates and set(difference.split(", ")) <= {"xmm0", "memory", "stack", "eax", "st0"}:
            skips["uses rcpps or rsqrtps, whose estimate each processor makes differently"] += 1
        else:
            kinds[difference] += 1
            bad.setdefault(key[0], []).append((key[1], difference))
    (OUT / f"{name}.differences.json").write_text(json.dumps(bad, indent=1))
    lines = [f"{name:10} functions tested {len(functions)}, returned at least once {len(ran)}, equal runs {equal}, "
             f"same fault in both {faults}, functions that differ {len(bad)}"]
    lines += [f"    {n:6} skipped: {reason}" for reason, n in skips.most_common()]
    for kind, n in kinds.most_common(12):
        lines.append(f"    {n:6} DIFFERENT: {kind}  e.g. "
                     + " ".join([a for a, rows in bad.items() if any(k == kind for _, k in rows)][:4]))
    return "\n".join(lines), len(bad)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inputs", type=int, default=16)
    p.add_argument("--jobs", type=int, default=12)
    p.add_argument("--limit", type=int, default=0, help="test only every Nth function so that about LIMIT remain")
    p.add_argument("modules", nargs="*")
    args = p.parse_args()
    names = args.modules or list(files())
    OUT.mkdir(parents=True, exist_ok=True)
    compile_all(names, args.jobs)
    with ProcessPoolExecutor(min(args.jobs, len(names))) as pool:
        chosen = dict(zip(names, pool.map(select, names)))
    with ThreadPoolExecutor(args.jobs) as pool, ThreadPoolExecutor(len(names)) as modules:
        list(pool.map(link, names))
        reports = list(modules.map(lambda n: check(n, *chosen[n], args, pool), names))
    for text, _ in reports:
        print(text)
    sys.exit(1 if any(bad for _, bad in reports) else 0)


if __name__ == "__main__":
    main()
