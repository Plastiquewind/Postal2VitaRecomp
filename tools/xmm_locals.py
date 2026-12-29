"""Keeps the SSE registers of the translated code in C variables, so that the compiler can hold them in the processor's own registers.

The lifter writes them as _xmm[n], which lies in the memory of the machine (g_xmm): each movss was three stores there and a load. Here
every function that uses them gets variables of its own, l_xmm[8]. They meet g_xmm only where a value really goes from one function to
another, which is rare: by the usual rules a call may destroy all of them. Which registers that concerns is worked out for the whole program:

  comes in     read by a function (or by one that it calls) before it is written
  goes out     read after a call of the function before it is written

Both are followed in parts of 32 bits, eight registers of four parts, as bits of one number. A call through a pointer is taken to read
nothing and to give nothing back, which is the rule of 32-bit Windows; the compiler had other ways only between functions that call each other
directly. Functions of the C library that take numbers in SSE registers (_libm_sse2_...) are known by their names.

A register that is combined with itself by XOR is written as 0: the variable may not have a value yet.
"""
import functools
import operator
import re

WHOLE = 15
ALL = 0xFFFFFFFF
SIZES = {"f32": 1, "u32": 1, "i32": 1, "f64": 3, "u64": 3}
FUNCTION = re.compile(rb"\nvoid sub_(\w{8})\(void\) \{(.*?)\n\}(?=\r?\n)", re.S)
COMMENT = re.compile(r"/\*.*?\*/")
USE = re.compile(r"_xmm\[(\d)\](?:\.(\w+)\[(\w+)\])?")
WRITE = re.compile(r"_xmm\[(\d)\](?:\.(\w+)\[(\w+)\])?\s*=(?!=)")
CALL = re.compile(r"\bRECOMP_(CALL_P|ICALL_P|TAIL_P|ITAIL_P|ITAIL|CALL|ICALL|TAIL)\(")
LABEL = re.compile(r"^\s*(L_\w+|_ljump):")
GOTO = re.compile(r"\bgoto (\w+);")
CLEARED = re.compile(r"\{ xmm_t _s = _xmm\[(\d)\]; for \(int _k = 0; _k < (\d); _k\+\+\) _xmm\[\1\]\.(\w+)\[_k\] = _xmm\[\1\]\.\3\[_k\] \^ _s\.\3\[_k\]; \}")
PLACE = re.compile(r"\s*(?:(?:__wrap_)?sub_|0x)([0-9A-F]{8})")
SLOT = re.compile(r"MEM32\(\(-0x([0-9A-F]+)\)\)")


def lanes(register, kind, index):
    if kind is None or not index.isdigit() or kind not in SIZES:
        return WHOLE << 4 * int(register)
    step = 2 if SIZES[kind] == 3 else 1
    return SIZES[kind] << (4 * int(register) + step * int(index))


def cleared(text):
    """The loop stays, or clang no longer knows the recorded counts of the function."""
    return CLEARED.sub(lambda m: f"{{ for (int _k = 0; _k < {m[2]}; _k++) _xmm[{m[1]}].{m[3]}[_k] = 0; }}", text)


def registers(mask):
    return [r for r in range(8) if mask >> 4 * r & WHOLE]


def sum_of(masks):
    return functools.reduce(operator.or_, masks, 0)


def crossing(mask):
    """Only registers whose lowest part is wanted cross the border of a function. The upper parts alone are leftovers: cvtsi2ss and the like leave them
    as they were, and a later instruction reads all four without using them."""
    return sum(mask & WHOLE << 4 * r for r in range(8) if mask >> 4 * r & 1)


def widen(mask):
    return sum(WHOLE << 4 * r for r in registers(mask))


def lines_of(body):
    """(what a line reads, what it certainly writes, its calls, labels it goes to, whether the next line follows) for each line."""
    rows, labels = [], {}
    for number, raw in enumerate(body.split("\n")):
        line = COMMENT.sub("", raw)
        label = LABEL.match(line)
        if label:
            labels[label[1]] = number
        reads = writes = 0
        if "_xmm[" in line:
            line = cleared(line)
            starts = {m.start() for m in WRITE.finditer(line)}
            for m in USE.finditer(line):
                bits = lanes(*m.groups())
                if m.start() in starts:
                    # a loop over _k writes the whole register, unless it stops earlier
                    if m[3] is None or m[3].isdigit() or re.search(r"_k < (\d+)", line)[1] == {"u8": "16", "u16": "8", "i16": "8", "u64": "2", "f64": "2"}.get(m[2], "4"):
                        writes |= bits
                    else:
                        reads |= bits
                else:
                    reads |= bits
        calls = []
        for m in CALL.finditer(line):
            rest = line[m.end():]
            target = PLACE.match(rest)
            slot = SLOT.match(rest.strip())
            calls.append((m[1], target[1] if target else "", 0x100000000 - int(slot[1], 16) if slot else 0))
        slot = re.search(r"_itail_tgt = \(uint32_t\)\(MEM32\(\(-0x([0-9A-F]+)\)\)\)", line)
        if slot:
            calls.append(("THROUGH", "", 0x100000000 - int(slot[1], 16)))
        conditional = bool(re.search(r"\bif \(|\bcase ", line))
        if conditional and (calls or GOTO.search(line)):
            writes = 0
        leaves = "return;" in line or any(c[0].startswith(("TAIL", "ITAIL")) for c in calls)
        goes = GOTO.findall(line)
        follows = conditional or not (goes or "return;" in line)
        if reads or writes or calls or goes or leaves or label or not follows:
            rows.append((number, reads, writes, calls, goes, leaves, follows))
    return rows, labels


def outline(text, module):
    """What the whole program needs to know of the functions in a file: address, whether it has SSE registers, its rows and labels."""
    found = []
    for m in FUNCTION.finditer(text):
        body = m[2].replace(b"\r", b"").decode("latin1")
        has = "_xmm[" in body
        if not has and not CALL.search(body) and "_itail_tgt = " not in body:
            continue
        found.append((m[1].decode(), has, *lines_of(body)))
    return found


class Program:
    """outlines: of all files; same: other names of functions; math: address of an import's slot -> registers that it reads."""

    def __init__(self, outlines, same, math):
        self.same, self.math = same, math
        self.functions = {}
        for name, has, rows, labels in outlines:
            at = {row[0]: i for i, row in enumerate(rows)}
            self.functions[name] = (has, rows, {k: at[v] for k, v in labels.items() if v in at})
        self.comes_in = dict.fromkeys(self.functions, 0)
        self.goes_out = dict.fromkeys(self.functions, 0)
        self.pointers = {}                  # function -> read after a call through a pointer: only unused parts of a register should be here
        self.writes = {}                    # what a function or those that it calls may write
        self.solve()

    def name(self, target):
        return self.same.get(target, target)

    def walk(self, name, leaving, keep=None):
        """What is wanted at the start, by the state of the others now, when `leaving` is wanted at the end. Tells the called ones what goes out of
        them. keep: gets what is read after each line's calls."""
        has, rows, labels = self.functions[name]
        before = [0] * (len(rows) + 1)
        changed, told = True, set()
        while changed:
            changed = False
            for i in range(len(rows) - 1, -1, -1):
                number, reads, writes, calls, goes, leaves, follows = rows[i]
                after = before[i + 1] if follows else 0
                for label in goes:
                    after |= before[labels[label]] if label in labels else 0
                if leaves:
                    after |= leaving
                live = after
                for kind, target, slot in reversed(calls):
                    live = crossing(live)
                    target = self.name(target) if target else ""
                    if kind == "THROUGH":
                        live |= self.math.get(slot, 0)
                        continue
                    if live:
                        if target:
                            wanted = crossing(live & self.writes.get(target, 0))
                            if wanted & ~self.goes_out.get(target, ALL):
                                self.goes_out[target] |= wanted
                                told.add(target)
                        elif slot not in self.math:
                            self.pointers[name] = self.pointers.get(name, 0) | live
                            live = 0
                    if keep is not None and live:
                        keep[number] = keep.get(number, 0) | live
                    # what a call cannot write stays what it was: it is still wanted before
                    live = live & ~self.writes.get(target, ALL) | self.comes_in.get(target, 0) if target else self.math.get(slot, 0)
                live = live & ~writes | reads
                if live != before[i]:
                    before[i] = live
                    changed = True
        return crossing(before[0]), told

    def solve(self):
        callers = {}
        for name, (has, rows, labels) in self.functions.items():
            for row in rows:
                for kind, target, slot in row[3]:
                    if target:
                        callers.setdefault(self.name(target), set()).add(name)
        self.writes = {name: ALL if any(not c[1] for row in f[1] for c in row[3]) else widen(sum_of(row[2] for row in f[1])) for name, f in self.functions.items()}
        waiting = [name for name in self.functions if self.writes[name]]
        while waiting:
            name = waiting.pop()
            for other in callers.get(name, ()):
                if self.writes[name] & ~self.writes[other]:
                    self.writes[other] |= self.writes[name]
                    waiting.append(other)
        waiting = list(self.functions)
        queued = set(waiting)
        while waiting:
            name = waiting.pop()
            queued.discard(name)
            comes, told = self.walk(name, 0)            # what is only handed through is no reason for a caller to keep it
            if self.goes_out[name]:
                told |= self.walk(name, self.goes_out[name])[1]
            again = set(told)
            if comes != self.comes_in[name]:
                self.comes_in[name] = comes
                again |= callers.get(name, set())
            for other in again - queued:
                if other in self.functions:
                    waiting.append(other)
                    queued.add(other)

    def finish(self):
        """name -> (registers that come in, that go out, {line: read after its calls})"""
        result = {}
        for name, (has, rows, labels) in self.functions.items():
            if has:
                keep = {}
                comes, _ = self.walk(name, self.goes_out[name], keep)
                result[name] = (comes, self.goes_out[name], keep)
        return result


def copies(mask, out):
    return "".join(f" g_xmm[{r}] = l_xmm[{r}];" if out else f" l_xmm[{r}] = g_xmm[{r}];" for r in registers(mask))


def closing(line, at):
    """The place after the bracket that belongs to the one before `at`."""
    depth = 1
    while depth:
        depth += {"(": 1, ")": -1}.get(line[at], 0)
        at += 1
    return at


def rewrite(text, facts, comes_in, same, math):
    """The file with the variables. facts: Program.finish(); comes_in: of all functions."""
    def one(m):
        name = m[1].decode()
        if b"_xmm[" not in m[2]:
            return m[0]
        comes, goes, keep = facts[name]
        out = []
        for number, line in enumerate(m[2].decode("latin1").split("\n")):
            line = cleared(line)
            if "RECOMP_REGS_LOCALS" in line:
                line = line.rstrip("\r") + " xmm_t l_xmm[8] = {0};" + copies(comes, False)
            code = COMMENT.sub(lambda c: " " * len(c[0]), line)
            edits = []
            for c in CALL.finditer(code):
                end = closing(code, c.end())
                target = PLACE.match(code[c.end():])
                slot = SLOT.match(code[c.end():].strip())
                reads = comes_in.get(same.get(target[1], target[1]), 0) if target else math.get(0x100000000 - int(slot[1], 16), 0) if slot else 0
                after = keep.get(number, 0)
                if "ITAIL" in c[1] and not target:      # to a place that is not known: it could be a part of a function
                    reads = ALL
                before = copies(reads | after | (goes if "TAIL" in c[1] else 0), True)
                back = "" if "TAIL" in c[1] else copies(after, False)
                if before or back:
                    edits.append((c.start(), end, f"do {{{before} {line[c.start():end]};{back} }} while (0)"))
            for start, end, new in reversed(edits):
                line = line[:start] + new + line[end:]
            if goes and not CALL.search(code):
                line = re.sub(r"\bRECOMP_(EXIT_P\([^)]*\)|REGS_OUT\(\));", lambda e: copies(goes, True).strip() + " " + e[0], line)
            out.append(line)
        body = re.sub(r"(?<!\w)_xmm\[", "l_xmm[", "\n".join(out))
        return b"\nvoid sub_" + m[1] + b"(void) {" + body.encode("latin1") + b"\n}"
    return FUNCTION.sub(one, text)
