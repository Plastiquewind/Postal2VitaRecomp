# Phase 2: 32-bit ARM runtime, module loader, comparison with the original code

Everything here runs on the PC. Nothing has run on a Vita yet.

## What exists

| Part | File |
|---|---|
| Machine model for lifted code, made from the shared ARM64 header | `tools/runtime_header.py`, output in `build/runtime/` |
| CPU state, call dispatch, x87 remainder, CPUID, C++ exception frames | `vita/host/cpu.c` |
| PE loader: maps the modules, binds imports to each other and to the host | `vita/host/pe_image.c` |
| Import table; a function nobody wrote yet stops with its name when it is called | `vita/host/imports.c` |
| Platform layers | `vita/host/platform_linux.c`, `vita/host/platform_vita.c` |
| Loader test with all 13 modules | `tools/loadtest.py`, `vita/tests/loadtest.c` |
| Original x86 code against lifted ARM code | `tools/difftest.py`, `vita/tests/difftest.c`, `tools/show_difference.py` |

Both tests run 32-bit Linux programs in WSL: x86 directly, ARM through the QEMU that Docker Desktop registers. QEMU
checks results and alignment, not speed.

```powershell
python tools/trial_lift.py --skip-analysis   # lift again after a change to the driver
python tools/loadtest.py
python tools/difftest.py                     # all modules; or name some
python tools/show_difference.py engine 98222900
```

## Decisions

- **A guest address is a native address** (guest base 0). All modules form one 13 MB block at `0x98000000`, the address
  published Vita ports load Android libraries at through kubridge. The probe app now tests this allocation.
  `Postal2.exe`, Core, Engine and Fire are marked large-address-aware, so addresses above 2 GB are valid for the game.
- If kubridge turns out to be a problem, NFSUG2_VITA shows the other way: one ordinary memory block and a guest base
  added to every address. The lifted code supports it through `VOID_GUEST_BASE`, at some cost in speed.
- **Guest data may be unaligned.** Integer loads work at any address on ARM, but `vldr`, `ldrd` and `ldm` fault. The
  memory macros therefore tell the compiler to assume no alignment, except on the stack. `RECOMP_ALIGNED_DATA` restores
  the faster loads, to measure the difference on hardware.
- CPUID reports an Intel processor with SSE2 and nothing newer, so the 3DNow! and SSSE3 code, which is not lifted, is
  never chosen.

## Faults found and fixed

1. The module addresses chosen in phase 0 overlapped: Engine is 6.6 MB and covered Fire, IpDrv and Postal2. All
   modules were lifted again; `trial_lift.py` now refuses overlaps.
2. `punpckldq`/`punpckhdq` on xmm registers were not lifted (65 places), among them the compiler's helper that turns a
   64-bit integer into a double.
3. `ffree` was ignored, which leaked x87 registers in Direct3D's matrix product.
4. Floats and doubles at unaligned addresses faulted.

2 and 3 are gaps in the shared lifter. `trial_lift.py` patches them in memory; the shared repository is unchanged.

## Result of 2026-12-25

`loadtest.py`: 13 modules load together, 3,161 imports between them are bound, none wrong. 590 functions of 18 Windows
DLLs are still to be written (`build/imports_missing.txt`; many are imported but may never be called).

`difftest.py`: 9,505 functions with 16 inputs each. 109,513 runs returned with equal registers, stack, memory and module
data; in about 40,000 more both versions stopped at the same address. 10 functions differ, on few inputs each:

| Function | Reason |
|---|---|
| Engine `98224034`, `98259E20`, `9825F070`, `982A6020`; in the tuned code (`tools/tune.py`) also Core `9801FFD0` and D3DDrv `98B61E37` | two NaNs meet and each processor keeps another one |
| Engine `982A4550`, D3DDrv `98B6253D` | sine of a number beyond 2^63, which x86 leaves as it is |
| Engine `982A4872`, `98251200` | pieces from the middle of a function, run without their caller's stack |
| Engine `982BB8B0` | probably an overflow: x87 registers hold larger exponents than a double |
| Engine `982BEFD0` | one input of 16 gives 0 instead of NaN; not traced |

A full run after changing one source file takes about a minute and a half; compiling everything takes about five.

Code size: 52 MB for all modules with `-Os` and `RECOMP_LOCAL_REGS`, against 34 MB in phase 0 without that option. Every
return and call writes all registers back; the analyses NFSUG2_VITA uses should bring this down.

## Known differences that are accepted

- `rcpps` and `rsqrtps` give an estimate that differs between processor makers, so results differ in the last digits.
- A division by zero raises a fault on x86; lifted code carries on.
- The sign and payload of a NaN can differ.
- After `fnstsw` only the condition bits are right.

## What the comparison does not cover

Functions that call imports, call through pointers or use `fs:` (C++ exception frames) are not tested; those are most of
the game. The inputs are random, so many runs end early at a null or wild pointer.

## NFSUG2_VITA as a reference

<https://github.com/danos-x5/NFSUG2_VITA> (MIT) is a static recompilation of a PC game for the Vita, playable, so it is the
closest model for this port. Read on 2026-12-25 at commit af47072; what is worth taking over:

- clang 22 with ThinLTO, `-O2` for game code and a recorded profile (PGO), linked against VitaSDK;
- the game on core 0, rendering on core 1, audio and helpers on core 2, and core 3 when CapUnlocker allows it (tested at
  start by running a thread there);
- Direct3D calls recorded by the game thread and replayed by a render thread, on GXM directly instead of vitaGL;
- analyses that keep x87 values, flags and stack slots in local variables, each with a run-time check mode;
- `--float-align`, the same alignment question as above, also with a check mode that logs misaligned places;
- 96 to 192 MB of game memory with 64 MB kept back for graphics and the system.
