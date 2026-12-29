"""Prints the original code of a function tools/difftest.py reported and the first results that differ.

usage: python tools/show_difference.py <module> <address> [instructions] [1: with values on the x87 stack]"""
import json
import sys
import difftest as d

if __name__ == "__main__":
    name, address = sys.argv[1], int(sys.argv[2], 16)
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 60
    sys.path.insert(0, str(d.LIFTER / "tools"))
    from lift_game import BoundedDisassembler, analyze_pe, build_iat_map
    image = d.ROOT / "generated/input" / d.files()[name]
    info = analyze_pe(str(image))
    decoder = BoundedDisassembler(image.read_bytes(), info.image_base, info.sections, jump_tables={})
    function = decoder.disassemble_function(address, build_iat_map(info))
    code = [i for b in sorted(function.blocks) for i in function.blocks[b].instructions]
    for i in code[:count]:
        print(f"{i.address:X} {i.mnemonic} {i.op_str}")
    x87 = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    dumps = {}, {}
    x86, arm = (d.execute(f"{name}.{p}", name, [address], 16, x87, dump) for p, dump in zip(("x86", "arm"), dumps))
    shown = 0
    for key in [k for k in x86 if k in arm]:
        difference = d.compare(x86[key], arm[key], True)
        if difference and not difference.startswith("skipped") and shown < 3:
            shown += 1
            print(key[1], difference, "\n  x86", *x86[key], "\n  arm", *arm[key])
            if key[1] in dumps[0] and key[1] in dumps[1]:
                words = [(0x30000000 + 4 * i if i < 0x1000 else 0x31006004 + 4 * (i - 0x1000), a, b)
                         for i, (a, b) in enumerate(zip(dumps[0][key[1]], dumps[1][key[1]])) if a != b]
                for at, a, b in words[:10]:
                    print(f"  {at:08X}: x86 {a} arm {b}")
