"""Prints the compiled code of a function from one of the game's script packages (.u): where each statement is in the file and
in memory, its bytes, and what it says. The changes in vita/host/blocks.c were found with it.

usage: python tools/script_code.py PACKAGE CLASS FUNCTION          e.g. Shell MenuMain CreateMenuContents
"""
import struct
import sys
from pathlib import Path

from boot import GAME
from script_text import Package

UNARY = {0x04: "return", 0x0D: "goto label", 0x0E: "eat", 0x2D: "bool", 0x37: "length of"}
OBJECT = {0x00: "local", 0x01: "own", 0x02: "default", 0x20: "object", 0x29: "parameter"}
PLAIN = {0x08: "stop", 0x0B: "nothing", 0x16: ")", 0x17: "self", 0x25: "0", 0x26: "1", 0x27: "true", 0x28: "false", 0x2A: "none", 0x30: "pop", 0x31: "next"}


class Code:
    def __init__(self, package, export):
        self.p, d = package, package.data
        at = export[5]
        for _ in range(5):                          # super, next, source text, children, text for C++
            _, at = package.index(at)
        self.friendly, at = package.index(at)
        self.size = struct.unpack_from("<I", d, at + 8)[0]
        self.at, self.memory = at + 12, 0

    def byte(self):
        self.at, self.memory = self.at + 1, self.memory + 1
        return self.p.data[self.at - 1]

    def raw(self, form):
        n = struct.calcsize(form)
        self.at, self.memory = self.at + n, self.memory + n
        return struct.unpack_from(form, self.p.data, self.at - n)

    def index(self):
        value, self.at = self.p.index(self.at)
        self.memory += 4
        return value

    def parameters(self):
        out = []
        while (one := self.token()) != ")":
            out.append(one)
        return "(" + ", ".join(out) + ")"

    def token(self):
        t = self.byte()
        if t in PLAIN:
            return PLAIN[t]
        if t in OBJECT:
            return f"{self.p.name_of(self.index())}" if t != 0x20 else f"'{self.p.name_of(self.index())}'"
        if t in UNARY:
            return f"{UNARY[t]} {self.token()}"
        if t == 0x05:
            return f"switch size {self.byte()} {self.token()}"
        if t == 0x06:
            return f"jump {self.raw('<H')[0]:04X}"
        if t == 0x07:
            return f"unless jump {self.raw('<H')[0]:04X}: {self.token()}"
        if t == 0x09:
            return f"assert {self.raw('<H')[0]} {self.token()}"
        if t == 0x0A:
            to = self.raw("<H")[0]
            return "default" if to == 0xFFFF else f"case (else {to:04X}) {self.token()}"
        if t in (0x0F, 0x14, 0x45):
            return f"{self.token()} = {self.token()}"
        if t in (0x10, 0x1A):
            i = self.token()
            return f"{self.token()}[{i}]"
        if t == 0x11:
            return "new " + ", ".join(self.token() for _ in range(4))
        if t in (0x12, 0x19):
            of = self.token()
            self.raw("<HB")
            return f"{of}.{self.token()}"
        if t in (0x13, 0x2E):
            return f"{self.p.name_of(self.index())}<{self.token()}>"
        if t == 0x18:
            self.raw("<H")
            return self.token()
        if t in (0x1B, 0x38):
            return self.p.names[self.index()] + self.parameters()
        if t == 0x1C:
            return self.p.name_of(self.index()) + self.parameters()
        if t == 0x1D:
            return str(self.raw("<i")[0])
        if t == 0x1E:
            return f"{self.raw('<f')[0]:g}"
        if t == 0x1F:
            out = b""
            while c := self.byte():
                out += bytes((c,))
            return repr(out.decode("latin1"))
        if t == 0x21:
            return f"name {self.p.names[self.index()]}"
        if t in (0x22, 0x23):
            return str(self.raw("<3i" if t == 0x22 else "<3f"))
        if t in (0x24, 0x2C):
            return str(self.byte())
        if t == 0x2F:
            return f"each {self.token()} until {self.raw('<H')[0]:04X}"
        if t in (0x32, 0x33):
            self.index()
            return f"({self.token()} {'==' if t == 0x32 else '!='} {self.token()})"
        if t == 0x34:
            out = ""
            while c := self.raw("<H")[0]:
                out += chr(c)
            return repr(out)
        if t == 0x36:
            member = self.p.name_of(self.index())
            return f"{self.token()}.{member}"
        if t == 0x39:
            return f"cast {self.byte():02X}<{self.token()}>"
        if t in (0x40, 0x41):
            return ("insert " if t == 0x40 else "remove ") + ", ".join(self.token() for _ in range(3))
        if t >= 0x60:
            number = (t - 0x60) * 256 + self.byte() if t < 0x70 else t
            return f"native{number}{self.parameters()}"
        raise ValueError(f"token {t:02X} at {self.at - 1:X}")

    def statements(self):
        while self.memory < self.size:
            at, memory = self.at, self.memory
            text = self.token()
            yield at, memory, self.p.data[at:self.at], text


def find(package, owner, function):
    for e in package.exports:
        if e[0].lower() == function.lower() and package.name_of(e[1]) == "Function" and package.name_of(e[3]).lower() == owner.lower():
            return Code(package, e)
    raise SystemExit(f"no function {function} in {owner}")


def main():
    code = find(Package(Path(GAME) / "System" / f"{sys.argv[1]}.u"), sys.argv[2], sys.argv[3])
    print(f"{code.size} bytes in memory")
    for at, memory, data, text in code.statements():
        print(f"{at:7X} {memory:04X}  {data.hex(' ')[:96]}\n              {text[:200]}")


if __name__ == "__main__":
    main()
