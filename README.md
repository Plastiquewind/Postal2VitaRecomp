# POSTAL 2 for the PlayStation Vita

A native port of POSTAL 2 (Steam PC build, app id 223470) to the PS Vita by static recompilation: the x86 code of the game's executable and libraries is
translated to C, compiled for the Vita's ARM processor, and linked with a host that stands in for Windows and Direct3D 8. No emulator runs on the console.
Players bring their own copy of the game; none of its files, and nothing translated from them, is in this repository.

Work in progress, not ready for players. The levels run, with effects, speech and music (`docs/SOUND.md`). The start of the first level takes 45 to 61 ms a frame with sound; other places and fights take longer (`docs/SPEED.md`).

## What is here

| Path | What |
| --- | --- |
| `vita/host/` | The host: Windows, Direct3D 8 on GXM, files, memory, controls, and hand-written replacements for slow parts of the engine |
| `vita/livearea/` | The layout of the app's LiveArea page; `tools/vita_art.py` makes its pictures from the player's copy |
| `vita/tests/` | The same game as a Linux program for ARM, run under QEMU to test without a console |
| `tools/` | Translating, tuning, building, testing, and working with a Vita over Wi-Fi |
| `config/modules.json` | The game's files that are translated, pinned by SHA-256 |
| `probe/` | A small app that asked the console what it allows |
| `docs/` | How each part came about, with measurements |

Not in Git, because they come from the game: `game_pc/`, `analysis/`, `generated/`, `build/`.

## Needed

Windows with Python 3.11 (`pefile`, `capstone`, `numpy`, `Pillow`), VitaSDK, clang and lld from the Android NDK, WSL with QEMU for the tests, and clones of
[x86-recomp-lifter](https://github.com/Plastiquewind/x86-recomp-lifter) and
[android-win32-d3d9-host](https://github.com/Plastiquewind/android-win32-d3d9-host) (its `runtime/`); `X86_RECOMP_LIFTER` and `ANDROID_HOST_RUNTIME` say where they are.
On the console: the kubridge plugin and Sony's shader compiler, `ur0:data/libshacccg.suprx`.

```powershell
python tools/vita_build.py          # build/vita/postal2.vpk
python tools/boot.py suburbs-3.fuk  # the PC test
```

## Licence

GPL-3.0, see `LICENSE`. POSTAL 2 belongs to Running With Scissors; see `THIRD_PARTY_NOTICES.md`.
