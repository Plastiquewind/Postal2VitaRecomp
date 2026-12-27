"""Phase 0: per module, the x87 / SSE mix (linear sweep, so data in .text adds slight noise), imports by DLL,
and signs of Direct3D 8 shader use. Read-only."""
import collections
import re
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import capstone
import pefile

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "game_pc"


def profile(file):
    pe = pefile.PE(str(GAME / file))
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.skipdata = True
    count = collections.Counter()
    names = collections.Counter()
    text = next(s for s in pe.sections if s.Name.startswith(b".text"))
    for _, _, m, ops in md.disasm_lite(text.get_data()[:text.Misc_VirtualSize], 0):
        count["all"] += 1
        if m.startswith("f") and m not in ("fs",):
            count["x87"] += 1
        elif "xmm" in ops:
            kind = "sse_pd_sd" if re.search(r"(pd|sd)$|2sd|2pd|sd2|pd2", m) else (
                "sse_packed" if m.endswith("ps") and not m.startswith(("mov", "xorps", "andps", "cvt")) else "sse_other")
            count[kind] += 1
        elif re.search(r"\bmm[0-7]", ops):
            count["mmx"] += 1
        if m in ("cpuid", "rdtsc", "int3", "syscall") or m.startswith("lock"):
            names[m.split()[0]] += 1
    imports = {d.dll.decode(): [(i.name or b"#%d" % i.ordinal).decode() for i in d.imports]
               for d in getattr(pe, "DIRECTORY_ENTRY_IMPORT", [])}
    return file, count, names, imports


def shaders():
    raw = (GAME / "D3DDrv.dll").read_bytes()
    print("\nD3DDrv.dll shader evidence")
    for version in (0xFFFF0101, 0xFFFF0102, 0xFFFF0103, 0xFFFF0104, 0xFFFF0200, 0xFFFE0101, 0xFFFE0200):
        token, n, i = version.to_bytes(4, "little"), 0, raw.find(version.to_bytes(4, "little"))
        while i >= 0:
            n += 1
            i = raw.find(token, i + 1)
        kind = "ps" if version >> 16 == 0xFFFF else "vs"
        print(f"  compiled {kind}.{version >> 8 & 255}.{version & 255} tokens: {n}")
    words = {w.decode("utf-16le") for w in re.findall(rb"(?:[ -~]\0){6,}", raw)}
    words |= {w.decode() for w in re.findall(rb"[ -~]{6,}", raw)}
    hits = sorted(w for w in words if re.search(r"shader|ps_|vs_|PixelSh|caps|DXT|hardware|bump|cube", w, re.I))
    print("  strings:", "; ".join(h[:70] for h in hits[:60]))


if __name__ == "__main__":
    files = sorted(p.name for p in GAME.iterdir() if p.suffix.lower() in (".dll", ".exe"))
    system = collections.defaultdict(set)
    with ProcessPoolExecutor(4) as pool:
        for file, c, names, imports in pool.map(profile, files):
            print(f"{file:14} insns {c['all']:7} x87 {c['x87']:6} sse-double {c['sse_pd_sd']:6} "
                  f"sse-packed {c['sse_packed']:5} sse-other {c['sse_other']:6} mmx {c['mmx']:4} {dict(names)}")
            for dll, functions in imports.items():
                if dll.lower() not in {f.lower() for f in files}:
                    system[dll.upper()] |= set(functions)
    print("\nFunctions the host must supply (union over modules)")
    for dll, functions in sorted(system.items(), key=lambda x: -len(x[1])):
        listed = " ".join(sorted(functions)) if dll.startswith(("STEAM", "D3D", "DINPUT", "XINPUT", "VORBIS")) else ""
        print(f"  {dll:16} {len(functions):4} {listed}")
    shaders()
    sys.stdout.flush()
