"""Prints the original instructions at an address: python tools/disasm.py <address> [count]"""
import json, sys
from pathlib import Path
import capstone, pefile
ROOT = Path(__file__).resolve().parents[1]
address, count = int(sys.argv[1], 16), int(sys.argv[2]) if len(sys.argv) > 2 else 40
best = max((m for m in json.loads((ROOT / "config/modules.json").read_text())["modules"] if int(m["base"], 0) <= address),
           key=lambda m: int(m["base"], 0))
pe = pefile.PE(str(ROOT / "generated/input" / best["file"]))
base = pe.OPTIONAL_HEADER.ImageBase
imports = {i.address: (i.name or b"#").decode() for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports}
for i in list(capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32).disasm(pe.get_data(address - base, count * 15), address))[:count]:
    note = next((imports[a] for a in imports if f"{a:#x}" in i.op_str), "")
    print(f"{i.address:08X} {i.mnemonic} {i.op_str}" + (f"   ; {note}" if note else ""))
