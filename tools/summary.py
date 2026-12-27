"""Phase 0: functions, rejected starts and explicit lift traps per module, from generated/."""
import collections, json, re
from pathlib import Path
root = Path(__file__).resolve().parents[1] / "generated"
kinds = collections.Counter()
total = [0, 0, 0, 0]
for report in sorted(root.glob("*/report.json")):
    r = json.loads(report.read_text())
    sites = size = 0
    for c in report.parent.glob("*.c"):
        text = c.read_text(encoding="utf-8")
        size += len(text)
        for line in re.findall(r".*void_lift_trap\(.*", text):
            sites += 1
            m = re.search(r"/\* 0x[0-9A-Fa-f]+: (\S+)", line) or re.search(r'"([^"]*)"', line)
            kinds[m.group(1) if m else line.strip()[:90]] += 1
    row = [len(r["dispatch_entries"]), len(r["rejected_entries"]), len(r["functions_containing_traps"]), sites]
    total = [a + b for a, b in zip(total, row)]
    print(f"{report.parent.name:10} functions {row[0]:6} rejected {row[1]:4} functions with traps {row[2]:4} "
          f"trap sites {row[3]:4} C {size / 2**20:6.1f} MB")
print("TOTAL functions %d rejected %d with traps %d sites %d" % tuple(total))
for kind, n in kinds.most_common(30):
    print(f"  {n:5} {kind}")
