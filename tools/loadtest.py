"""Loads all of the game's modules with the Vita host's loader in a 32-bit ARM process (WSL) and checks the import
tables: an import from another module must be a lifted function or lie in one of its data sections. Lists the Windows
functions still to be written in build/imports_missing.txt."""
import bisect
import collections
import json
import struct
import subprocess
import sys

import difftest as d
import runtime_header


def code_ranges(path, base):
    raw = path.read_bytes()
    nt = struct.unpack_from("<I", raw, 0x3C)[0]
    count, optional = struct.unpack_from("<H", raw, nt + 6)[0], struct.unpack_from("<H", raw, nt + 20)[0]
    for i in range(count):
        at = nt + 24 + optional + 40 * i
        size, rva = struct.unpack_from("<II", raw, at + 8)
        if struct.unpack_from("<I", raw, at + 36)[0] & 0x20000000:
            yield base + rva, base + rva + size


def main():
    d.OUT.mkdir(parents=True, exist_ok=True)
    host, program = d.ROOT / "vita/host", d.OUT / "loadtest.arm"
    r = subprocess.run([d.clang(), *d.ARM, "-O2", "-Wall", "-Wextra", "-static", "-Wl,--image-base=0x70000000",
                        "-fno-strict-aliasing", f"-I{host}", f"-I{runtime_header.write()}", str(d.ROOT / "vita/tests/loadtest.c"),
                        *(str(host / f) for f in ("cpu.c", "pe_image.c", "imports.c", "platform_linux.c")), "-lm",
                        "-o", str(program)], capture_output=True, text=True, creationflags=d.PROCESS)
    if r.returncode or r.stderr:
        print(r.stderr[:4000])
    if r.returncode:
        sys.exit(1)
    files = d.files()
    r = subprocess.run(["wsl", "-d", "Ubuntu", "--", "sh", "-c", f"timeout 60 {d.wsl(program)} {d.wsl(d.ROOT / 'generated/input')} "
                        + " ".join(files.values())], capture_output=True, text=True, creationflags=d.PROCESS)
    if r.returncode:
        sys.exit(f"exit {r.returncode}: {r.stderr}")
    lifted, code, modules = set(), [], []
    for name, file in files.items():
        lifted |= {int(a, 0) for a in json.loads((d.ROOT / "generated" / name / "report.json").read_text())["dispatch_entries"]}
    missing, internal, bad = collections.defaultdict(set), 0, []
    for line in r.stdout.splitlines():
        words = line.split()
        if words[0] == "module":
            base, size, entry = (int(w, 16) for w in words[2:5])
            modules.append((base, base + size))
            code += code_ranges(d.ROOT / "generated/input" / words[1], base)
            if entry and entry not in lifted:
                bad.append(f"entry point of {words[1]} is not lifted")
        elif words[0] == "import":
            address = int(words[3], 16)
            if words[4] != "-":
                missing[words[2].upper()].add(words[4])
                continue
            internal += 1
            if not any(lo <= address < hi for lo, hi in modules):
                bad.append(line)
            elif any(lo <= address < hi for lo, hi in code) and address not in lifted:
                bad.append(line)
    out = d.ROOT / "build/imports_missing.txt"
    out.write_text("".join(f"{dll} {name}\n" for dll in sorted(missing) for name in sorted(missing[dll])))
    print(f"modules {len(modules)}, imports between them {internal}, wrong {len(bad)}, Windows functions to write "
          f"{sum(map(len, missing.values()))} in {len(missing)} DLLs")
    print("\n".join(bad[:20]))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
