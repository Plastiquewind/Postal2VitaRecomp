"""Compares vita/host/vorbis.c with the game's own vorbis.dll on the files in the game's Music folder. Writes to build/vorbis.

usage: python tools/vorbis_check.py [NAME.ogg ...]
"""
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

import difftest as d
from boot import GAME

OUT = d.ROOT / "build/vorbis"
SHELL = r"C:\Windows\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"        # 32 bits, as the DLLs
SCRIPT = r'''
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System; using System.IO; using System.Runtime.InteropServices;
public static class V {
  [DllImport("kernel32", CharSet=CharSet.Unicode)] static extern bool SetDllDirectory(string p);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr R(IntPtr p, IntPtr s, IntPtr n, IntPtr u);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int S(IntPtr u, long o, int w);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int C(IntPtr u);
  [DllImport("vorbisfile.dll", CallingConvention=CallingConvention.Cdecl)] static extern int ov_open_callbacks(IntPtr u, IntPtr vf, IntPtr i, int n, R r, S s, C c, C t);
  [DllImport("vorbisfile.dll", CallingConvention=CallingConvention.Cdecl)] static extern int ov_read(IntPtr vf, byte[] b, int n, int e, int w, int g, out int at);
  public static void Go(string dir, string file, string to) {
    SetDllDirectory(dir);
    FileStream f = File.OpenRead(file), o = File.Create(to); byte[] b = new byte[65536];
    R r = (p, s, n, u) => { int want = (int)s * (int)n; byte[] q = new byte[want]; int g = f.Read(q, 0, want); Marshal.Copy(q, 0, p, g); return (IntPtr)(g / (int)s); };
    S k = (u, a, w) => { f.Seek(a, (SeekOrigin)w); return 0; }; C c = u => 0; C t = u => (int)f.Position;
    IntPtr vf = Marshal.AllocHGlobal(4096); int at;
    int e = ov_open_callbacks((IntPtr)1, vf, IntPtr.Zero, 0, r, k, c, t);
    if (e != 0) throw new Exception("ov_open_callbacks " + e);
    for (int n; (n = ov_read(vf, b, b.Length, 0, 2, 1, out at)) != 0; ) if (n > 0) o.Write(b, 0, n);
    o.Close(); GC.KeepAlive(r); GC.KeepAlive(k); GC.KeepAlive(c); GC.KeepAlive(t);
  }
}
"@
foreach ($n in '%(names)s'.Split('|')) { [V]::Go('%(system)s', '%(music)s\' + $n, '%(out)s\' + $n + '.ref') }
'''


def reference(names):
    todo = [n for n in names if not (OUT / f"{n}.ref").exists()]
    if not todo:
        return
    path = OUT / f"{todo[0]}.ps1"
    path.write_text(SCRIPT % {"system": Path(GAME) / "System", "music": Path(GAME) / "Music", "names": "|".join(todo), "out": OUT}, encoding="utf-8")
    r = subprocess.run([SHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(path)], capture_output=True, text=True, creationflags=d.PROCESS)
    if r.returncode or r.stderr:
        raise SystemExit(r.stderr[:2000])


def main():
    music = Path(GAME) / "Music"
    names = sys.argv[1:] or sorted((p.name for p in music.glob("*.ogg")), key=lambda n: (music / n).stat().st_size)
    OUT.mkdir(parents=True, exist_ok=True)
    program = OUT / "vorbis_test"
    subprocess.run([d.clang(), *d.ARM, "-O2", "-Wall", "-Wextra", "-static", f"-I{d.ROOT / 'vita/host'}", str(d.ROOT / "vita/host/vorbis.c"),
                    str(d.ROOT / "vita/tests/vorbis_test.c"), "-lm", "-o", str(program)], check=True, creationflags=d.PROCESS)
    groups = [g for g in (names[i::4] for i in range(4)) if g]

    def ours(group):
        words = " ".join(f"'{d.wsl(w)}'" for w in (program, OUT, *(music / n for n in group)))
        script = OUT / f"{group[0]}.sh"
        script.write_text(words + "\n", newline="\n")
        r = subprocess.run(["wsl", "-d", "Ubuntu", "--", "sh", d.wsl(script)], capture_output=True, text=True, creationflags=d.PROCESS)
        return (r.stdout + r.stderr).strip()
    with ThreadPoolExecutor(8) as pool:
        waiting = [pool.submit(reference, g) for g in groups]
        for text in pool.map(ours, groups):
            print(text)
        for w in waiting:
            w.result()
    bad = 0
    for n in names:
        a, b = (np.fromfile(OUT / (n + end), "<i2").astype(int) for end in (".raw", ".ref"))
        count = min(len(a), len(b))
        off = np.abs(a[:count] - b[:count])
        most = int(off.max()) if count else -1
        good = len(a) == len(b) and 0 <= most <= 1
        bad += not good
        print(f"{'same' if good else 'DIFFERENT'} {n}: {len(a)} and {len(b)} samples, largest difference {most}, first over 1 at {int(np.argmax(off > 1)) if most > 1 else '-'}")
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
