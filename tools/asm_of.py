"""Prints the original instructions of lifted functions, from the comments: python tools/asm_of.py 98B83390 ..."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
wanted = {"sub_" + a.upper() for a in sys.argv[1:]}
for path in sorted((ROOT / "generated").glob("*/functions_*.c")):
    text = path.read_text(encoding="utf-8")
    if not any(w + "(void)" in text for w in wanted):
        continue
    for m in re.finditer(r"\n(?:void|VOID\w*[^\n]*) (sub_[0-9A-F]{8})\(void\)\s*\{(.*?)\n\}\n", text, re.S):
        if m[1] in wanted:
            print("==", m[1], path.parent.name)
            for line in re.finditer(r"^(L_\w+):|/\* 0x98([0-9A-F]{6}): (.*?) \*/", m[2], re.M):
                print(line[1] + ":" if line[1] else "  " + line[2] + " " + line[3].replace("dword ptr ", ""))
