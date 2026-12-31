# POSTAL 2 for the PlayStation Vita

A native port of POSTAL 2 (Steam PC build, app id 223470) to the PS Vita by static recompilation: the x86 code of the game's executable and libraries is
translated to C, compiled for the Vita's ARM processor, and linked with a host that stands in for Windows and Direct3D 8. No emulator runs on the console.
Players bring their own copy of the game; none of its files, and nothing translated from them, is in this repository.

> **Work in progress.** This is a very first version for the curious. It is slow in fights, it has glitches, and nobody has played it through to the end yet.
> Save often.

This is an unofficial fan project, not affiliated with or endorsed by Running With Scissors or the other rights holders of POSTAL 2. The game and its content belong to
their respective owners.

## What to expect

- About 30 frames a second in quiet places. In the fights that were measured, in four levels, a frame took 27 to 45 ms on average, which is 22 to 37 frames a second, with stutters of up to 0.1 s.
- A short view: the fog ends 20 to 40 m away, nearer when the picture gets slow. Performance in the options can set it further away, at the cost of speed.
- Loading takes long, about a minute to the menu, up to two and a half for the first level, half a minute to a minute between levels.
- No movies, no multiplayer, no Steam: the Workshop, achievements and Paradise Lost are left out. What one of them opens in the game, the choice of holidays, can still be earned.
- Known glitches: some objects dissolve or appear at the end of the fog; the fog can look wrong through some windows.
- The whole campaign has not been played on the Vita. All 49 levels that were tried load there one after another, also the change of day and the statistics at the end; whether every errand can be finished is not known.

## Playing

You need:

- A PS Vita with [HENkaku or h-encore](https://vita.hacks.guide/) and VitaShell, and 4 GB free on its memory card. Tried on one Vita only.
- The plugin [kubridge](https://github.com/bythos14/kubridge/releases): put `kubridge.skprx` into `ur0:tai`, add the line `ur0:tai/kubridge.skprx` below `*KERNEL` in
  `ur0:tai/config.txt`, and start the console anew.
- Sony's shader compiler, `libshacccg.suprx` in `ur0:data`. The app [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D/releases) puts it there.
- Your own copy of POSTAL 2 from [Steam](https://store.steampowered.com/app/223470/POSTAL_2/), version 5100. Other versions, also those of other shops, do not work: the port holds the
  code of exactly this one.

Then:

1. Install `postal-2-0.1.0.vpk` from the [releases](https://github.com/Plastiquewind/Postal2VitaRecomp/releases) with VitaShell.
2. On the PC, open the game's folder (in Steam: right click on POSTAL 2, Manage, Browse local files). Copy these folders to `ux0:data/postal2/game` on the Vita, over USB or FTP
   with VitaShell: `Animations`, `KarmaData`, `Maps`, `Music`, `Sounds`, `StaticMeshes`, `System`, `Textures`. That is 3.5 GB. `ux0:data/postal2/game/System/Postal2.exe` must exist then.
3. Start the app. The first time it checks the game's files and prepares them, which takes a few seconds more. If something is missing, it says what.

Saves and settings are in `ux0:data/postal2/save`. The folder of the game is only read.

| Vita | In the game |
| --- | --- |
| Left stick, right stick | Walk, look |
| R, L | Fire, second attack |
| Cross, circle, square, triangle | Jump, zipper, use item, hands / last weapon |
| Left, right, up, down | Previous item, next item, drop item, drop weapon |
| START, SELECT | Menu, map |
| Touch screen | Next and previous weapon, crouch, kick; the three dots open: flip off, "Get down!", suicide (R does it, L does not) |
| Swipe over the back panel | Previous, next weapon |
| START and SELECT together | Quits at once, without saving |

`docs/CONTROLS.md` has the details. If the game stops, `ux0:data/postal2/log.txt` says where; please add it to a report.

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
