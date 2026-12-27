"""Compares the Vita's shaders with the PC's reference renderer, pixel by pixel, in the game's own scenes.

First every scene runs once and writes the text of each shader it needs to build/shaders. Those compile as C++ into the
test program, and the scenes run again: soft3d.c draws with its own arithmetic and runs the shaders next to it.

usage: python tools/shader_check.py [--scene NAME=MAP]... [--compare-only]
"""
import argparse
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import boot
import difftest as d

TEXTS = d.ROOT / "build/shaders"
SCENES = {"menu": "", "street": "suburbs-3.fuk", "hospital": "Hospital.fuk", "brewery": "Brewery.fuk"}
PLACES = {"aPosition": 0, "aNormal": 1, "aColor0": 2, "aColor1": 3, "vPosition": 0, "vColor0": 1, "vColor1": 2, "vFog": 3}


def place(name):
    return PLACES[name] if name in PLACES else 4 + int(name[4:])


def cplusplus():
    """All texts as one C++ file: each main in a namespace, with a wrapper that hands it numbers in fixed places."""
    out, table = ['#include "shader_check.h"\n'], []
    for path in sorted(TEXTS.glob("*.cg")):
        kind, code = path.stem.split("_")
        text, call, before, after = path.read_text(), [], [], []
        # Where the fog goes with a coordinate (FOG_WITH_COORDINATE in shaders.c), that one's last number is the fog.
        carrier = re.search(r"float vFog = (vTex\d)\.", text) if kind == "f" else re.search(r"(vTex\d) = float\d\(.*, vFog\);", text)
        for what, inside in re.findall(r"\b(IN|FROM|OUT|UNIFORMS|SAMPLER)\(([^)]*)\)", text[:text.index("{")]):
            words = [w.strip() for w in inside.split(",")]
            if what == "UNIFORMS":
                call.append("u")
            elif what == "SAMPLER":
                call.append(f"static_cast<const {words[0]} &>(s[{words[1][1:]}])")
            else:
                type_, name = words[:2]
                n = int(type_[-1]) if type_[-1].isdigit() else 1
                if what == "OUT":
                    before.append(f"    {type_} {name};\n")
                    where = "out" if name == "oColor" else f"out[{place(name)}]"
                    after += [f"    {'out[3][0]' if carrier and name == carrier[1] and i == n - 1 else f'{where}[{i}]'} = {name}{'.' + 'xyzw'[i] if n > 1 else ''};\n" for i in range(n)]
                    call.append(name)
                else:
                    values = ", ".join("in[3][0]" if carrier and name == carrier[1] and i == n - 1 else f"in[{place(name)}][{i}]" for i in range(n))
                    call.append(f"make{n}({values})" if n > 1 else values)
        space = f"{kind}_{code}"
        out.append(f"namespace {space} {{\n{text.replace('void main(', 'static void main_(', 1)}\n")
        if kind == "v":
            out.append("static void run(const float (*in)[4], const float4 *u, float (*out)[4])\n{\n    (void)in; (void)u;\n")
            table.append(f"{{0x{code}u, {space}::run, 0}},")
        else:
            out.append("static void run(const float (*in)[4], const float4 *u, const sampler2D *s, float *out)\n{\n    (void)in; (void)u; (void)s;\n"
                       "    out[0] = out[1] = out[2] = out[3] = 0;\n")
            table.append(f"{{0x{code}u, 0, {space}::run}},")
        out += before + [f"    main_({', '.join(call)});\n"] + (["    if (shader_killed) return;\n"] if kind == "f" else []) + after + ["}\n}\n"]
    out.append('extern "C" const shader_entry shader_table[] = {\n' + "\n".join(table) + "\n};\n"
               f'extern "C" const uint32_t shader_count = {len(table)};\n')
    source = boot.OUT / "shader_texts.cpp"
    source.write_text("".join(out).replace("samplerCUBE &>(s[", "samplerCUBE &>(s["))
    r = subprocess.run([d.clang().replace("clang.exe", "clang++.exe"), *d.ARM, "-std=c++17", "-O2", "-fno-exceptions", "-fno-rtti", "-w",
                        f"-I{d.ROOT / 'vita/tests'}", "-c", str(source), "-o", str(boot.OUT / "shader_texts.o")], capture_output=True, text=True,
                       creationflags=d.PROCESS)
    if r.returncode:
        sys.exit(r.stderr[:6000])
    return len(table)


def run(scenes, seconds):
    def one(item):
        name, map_ = item
        command = [sys.executable, str(d.ROOT / "tools/boot.py"), "--no-build", "--draw", "--name", f"check_{name}", "--seconds", str(seconds),
                   "--steps", "20:shot shot|3:end"] + ([map_] if map_ else [])
        subprocess.run(command, capture_output=True, creationflags=d.PROCESS)
        return name, (d.ROOT / f"build/check_{name}.txt").read_text(encoding="utf-8")
    with ThreadPoolExecutor(4) as pool:
        return list(pool.map(one, scenes.items()))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--scene", action="append", metavar="NAME=MAP")
    p.add_argument("--compare-only", action="store_true", help="the texts of the last run still hold")
    p.add_argument("--seconds", type=int, default=400)
    args = p.parse_args()
    scenes = dict(s.split("=", 1) for s in args.scene) if args.scene else SCENES
    if not args.compare_only:
        TEXTS.mkdir(parents=True, exist_ok=True)
        for old in TEXTS.glob("*.cg"):
            old.unlink()
        (boot.OUT / "shader_texts.o").unlink(missing_ok=True)
        boot.build()
        for name, text in run(scenes, args.seconds):
            if "SHOT shot" not in text:
                sys.exit(f"{name}: no picture\n{text[-1500:]}")
    print(cplusplus(), "shaders", flush=True)
    boot.build()
    for name, text in run(scenes, args.seconds):
        print(f"--- {name}")
        print("\n".join(line for line in text.splitlines() if line.startswith(("CHECK", "SHOT", "TRAP", "FAULT"))))


if __name__ == "__main__":
    main()
