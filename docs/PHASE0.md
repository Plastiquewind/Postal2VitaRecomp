# Phase 0: can Postal 2 be recompiled for the PS Vita?

> Phase 2 changed the module addresses: the ones used here overlapped. See [PHASE2.md](PHASE2.md).

State on 2026-12-25. Source: the Steam files pinned by SHA-256 in `config/modules.json`.

**Result: nothing found so far rules the port out.** All 13 modules lift to C and compile for a 32-bit ARM Cortex-A9.
Nothing has been linked or run yet, so correctness and speed are still unknown.

## Measured

| Item | Value |
| --- | --- |
| Lifted functions | 61,508 (37,865 in `Engine.dll`, 9,797 in `Core.dll`); 13 candidate starts rejected |
| Explicit lift traps | 8,062 sites: 5,178 are `int3`; most of the rest listed are 3DNow! in `D3DDrv.dll` |
| ARM code, all modules, `-Os`, Thumb-2 | 34.4 MB before linking; `Engine.dll` 20.5 MB; no file failed to compile |
| x87 instructions in `Engine.dll` | about 39,000, next to about 48,000 SSE ones |
| Host functions to supply | 167 MSVCR120, 150 user32, 136 kernel32, 38 MSVCP120, 25 gdi32, 25 wsock32, few others |
| Assets referenced directly by the two largest saves | about 85 MB of textures, static and skeletal meshes, about 600 MB of sounds (sizes on disk) |

The compile used the Android NDK's clang and a patched copy of the ARM64 runtime header (`tools/arm_probe.py`), not
VitaSDK's GCC. The code size will differ there.

## What follows from it

- **Traps.** 3DNow! code is only reached if the host's CPUID reports an AMD CPU with it. The `int3` sites look like
  padding after calls that never return; this is assumed from their kind, not checked one by one.
- **Memory.** Code takes about 35 MB. Asset numbers count direct references only (no animations or textures reached
  through materials), so they are a lower bound. Sounds must be loaded on demand; whether the engine already does this
  is to be confirmed in a running game.
- **Renderer.** `D3DDrv.dll` contains the D3DX8 shader assembler and assembles shaders at run time. Try reporting no
  pixel shader support first, to see whether its fixed-function path is good enough. Otherwise translate ps.1.x/vs.1.1.
- **Modules to drop later.** `OpenGLDrv` (unused by default), and probably most of `Window` (desktop UI) and `IpDrv`
  (multiplayer).

## Official requirements (Steam store, app 223470, read 2026-12-25)

| | Minimum | Recommended |
| --- | --- | --- |
| CPU | Pentium 3 1133 MHz or Athlon 733 MHz | 1.2 GHz |
| RAM | 128 MB | 384 MB |
| Graphics | 32 MB GeForce 2 or Radeon | 64 MB GeForce 3 or Radeon 8500 |

- **Renderer:** GeForce 2 has no programmable pixel shaders, so a fixed-function path should exist. Try it first.
- **RAM:** encouraging, but the listing may be older than the current build and its added content. Measure anyway.
- **CPU:** the main risk. A Vita core runs at 444 MHz, and lifted code adds overhead.
- **Other builds:** the store also lists Linux (and Mac). A Linux x86 build would probably use OpenGL and SDL instead
  of Direct3D 8 and Win32, which could shrink the host a lot. Unchecked: whether its files are still available, how old
  they are, and what the lifter needs for ELF and GCC exceptions.

## Lifter finding

`lift_game.complete_eh_owner` refuses a catch funclet over 4,096 instructions. In `Engine.dll` the funclet at
`0x104c6d64` ends in `_CxxThrowException`; the decoder does not know that call never returns and walks on into the
owner (4,986 instructions). `tools/trial_lift.py` raises the limit to 16,384 for this game only. The proper fix is in
the shared lifter: stop decoding after calls that never return.

## Still open

1. Real RAM use and frame CPU time of the running game (Suburbs, Hospital, a crowd). Needs the game on screen.
2. How much RAM a Vita homebrew application can get. Not confirmed from a source.
3. Correctness of the lifted code: compare functions with the originals on the PC.
4. Speed on a Cortex-A9. Only hardware can answer it.

## Repeat

```
python tools/trial_lift.py          # analysis and lift, about 10 minutes
python tools/summary.py             # functions and traps
python tools/code_profile.py        # instruction mix, imports, shader evidence
python tools/arm_probe.py -O s      # ARM code size
```

`game_pc/`, `analysis/`, `generated/` and `build/` derive from the game and must not be published.

## Measured on the Vita (2026-12-25)

`build/probe/portprobe.vpk` on the user's console, firmware 3.74, model 00010000; full log in `analysis/portprobe_log.txt`.

- Memory an app can allocate: 350 MB main, 112 MB video, 26 MB physically contiguous.
- kubridge gives 13 MB at 0x98000000, where the game's modules were lifted, and it can be written.
- Three cores run at full speed next to each other (444 MHz). Filling memory drops from 2.1 GB/s for one core alone to about
  0.3 GB/s for each of three at once.
- `libshacccg.suprx`, kubridge and CapUnlocker are installed. The card has 181 GB free.
