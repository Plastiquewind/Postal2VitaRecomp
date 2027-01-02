# What fills the game's memory, and whether it fits

Measured on 2026-12-25 on the PC, in ARM form without picture or sound (`tools/boot.py --profile`). "As on a Vita" adds
the overhead of newlib's allocator to the blocks in use, by calculation; fragmentation is not included. Nothing was
measured on a Vita.

## Result

| | Before, in blocks of 64 KB | Now, as on a Vita |
| --- | --- | --- |
| `suburbs-3` (second largest map) | 329 MB | 233 to 239 MB |
| `Hospital` (largest map file) | | 217 MB |
| menu | 229 MB | 151 MB |
| after going from `suburbs-3` to `suburbs-1` | | 234 MB (299 MB before the fix) |

What was changed:

1. **Cache.** `CacheSizeMegs=64` reserves 64 MB at the start. `boot.py` sets 4 in the settings of its runs, and the game
   runs. The Vita port has to set it too. What the cache does once there is a picture is not tested.
2. **Allocator.** `vita/host/allocator.c` replaces the engine's allocator by the C library's. The engine's own wasted
   about 40 MB, half of it because each large block starts at a multiple of 64 KB.

## Budget for one level (estimate)

| Main memory | MB |
| --- | --- |
| Game, `suburbs-3` | 239 |
| Lifted code (`.text` of the PC build, not the Vita's) | 44 |
| Host's own data | 7 |
| The game's modules (variables, constants, original code) | 13 |
| Stacks | 4 |
| **Together** | **307** |
| Limit, measured on the Vita: 350 free next to a small app with an 8 MB heap | about 358 |

The limit was measured with `build/probe/portprobe.vpk` (`ATTRIBUTE2=12`) on 2026-12-25; the log is
`analysis/portprobe_log.txt`. Sound buffers and the renderer have to live in the remaining 51 MB and in 26 MB of physically
contiguous memory, textures in video memory (112 MB, measured).

Textures: `suburbs-3` has 1,610 texture objects loaded, 222 MB at full size in the packages (`tools/asset_sizes.py`).
Many are not drawn in a level (28.7 MB of fonts, 17.9 MB of achievement icons). At half resolution all of them
would take about 56 MB. How many a scene needs is unknown until there is a picture.

## Changing levels

The engine kept the old level next to the new one. Its `OBJ REFS` shows why: screens that live through the change
(`MapScreen`, `NewsScreen`, `LoadScreen` and others) keep `RawActor` and `FontInfo` objects of the old level, and
`SkeletalMeshInstance` objects keep their actor. One reference is enough to keep the whole level.

`vita/host/level_change.c` releases the old level before the new one loads. It takes over the import with which
`UGameEngine::LoadMap` loads `MyLevel`, clears the variables in other objects that point into the old level, and has the
engine collect garbage. The screens check for missing actors and create them again (read in their scripts). The engine's own
collection after the load is left out when it has nothing to clear (`docs/LOADING.md`).

| Change, in the bytes the engine asks for | Before | Released to | Most during the whole run |
| --- | --- | --- | --- |
| `suburbs-3` to `suburbs-1` | 236 MB | 142 MB | 238 MB |
| `suburbs-1`, from a save, to `rwsblock` | 220 MB | 128 MB | 221 MB |
| `Brewery` to the menu level and back | 175 MB | 128 MB | 177 MB |

(MB here are 1,000 KB.) With newlib's overhead, about 4%, the highest of these is about 246 MB. That is 7 MB more than
the 239 in the budget above, so about 314 MB of 358.

Tested on the PC, without picture or sound: the console's `open`; a real exit (the player touches a `Telepad`; the
inventory and the game's state arrive in the next level); loading a save and leaving it through an exit; a map that does
not exist (the old level goes on). Each time no old level was left. Not tested: the change of day, the end of the game,
and opening the map or the newspaper after a change.

From run 30 to run 35 none of this happened: `tune.py` had the engine call `StaticLoadObject` directly, past the hook, and changing the level or loading
a save ran out of memory. It is in `NOT_DIRECT` there now, and the log has a FAULT line if the hook is not used. Tried again on the PC: a
real exit, loading a save after it, and loading the save of the level one is in. After a change of `tune.py`, try an exit.

Only plain variables are cleared, not lists. A list that points into the old level would keep it loaded; the log then
says so ("still loaded"). None of the runs had one.

### After many changes

During the picture checks the game ran out of memory twice on the Vita, after 16 or more starts of a level in one run. The heap was nearly full
(263 and 266 of its 266 thousand KB), with 32 and 46 thousand KB of it free in pieces. One request that failed was for 2,837,844 bytes, the other for 524,288.

Measured on the PC with newlib's allocator, 24 changes between `library1`, `Hospital`, `rwsblock`, `library2` and `Greenbelt1`, sound and picture off
(KB of 1,024 bytes):

- **The heap grows from 214 to 239 MB (thousand KB), at most 241.6.** Most of that comes in the first five changes; then it is 2 to 3 MB for each round of four.
- **The engine keeps about 850 KB more with each round of four levels.** Nearly all of it are Karma's collision shapes of actors (`sub_9838D880`): 8,127
  blocks more after 12 changes. Whether the original does the same was not looked at. They are not released yet: what removes a shape from an actor is not understood well enough.
- **The list of the ground's vertices** grew by three eighths whenever it was full, with the old and the new one in memory, and the last step was the
  2,837,844 bytes above. `fast_ground.c` now makes room for the right number at the first sector. The steps of 2.0 and 2.8 MB are gone. In the long run the
  heap's highest point went from 241.6 to 240.1, so this removes one request that failed, not the growth. (That run still reckoned with sectors of 16
  squares in every level. Some have 8, which the code now reads from the sector.) Compared with the original in six levels: 0 of about 165,000 vertices wrong.

Tried and left out:

- **Large blocks from the other end of the heap**, in a list of their own: after 8 changes the heap had 247 MB with blocks from 32 KB on or from 4 KB on, and 255 MB from 1 KB on,
  against 235 MB without.
- **Collecting garbage once more after the start of a level**: frees 1 to 18 MB, but the heap is fullest during the load, and its size stayed the same.

Not tested on the Vita yet: how many changes it takes now until memory runs out.

`P2_GROWS=1` prints who makes the heap grow by 1 MB or more, and `P2_LEFT=TAG` with `--profile` prints the callers of blocks with that tag that former levels left.

## What is left in a level, and could shrink

| Class | MB in `suburbs-3` | Idea |
| --- | --- | --- |
| Animations | 64 | Rotations take 16 bytes a key; packed to 6 this could save about half (estimate). `Halloweeen_Anims.animAvg` and `Characters.animAvg` have the same size (8 MB each) and may be the same |
| Static meshes | 41 | On a Vita the GPU can read them where they are, so no second copy is needed |
| Level geometry | 20 | |
| Skeletal meshes | 12 | |
| Classes and other script objects | about 20 | |

None of this is needed for one level to fit by the estimate above. It is the reserve if sound and picture need more. (Run 48: sound takes 8 to 16 MB outside the heap, and 26 to 34 MB stay free, see `SOUND.md`.)

## Tools

- `python tools/boot.py --profile FRAMES [map]`: sizes by tag and class. `--travel MAP`, `--commands "OBJ LIST;..."`,
  and `--name NAME` for several runs at once.
- `--steps "60:exit|60:open ?load=21|60:end"`: plays steps, each so many frames after the last or after a level starts.
- `python tools/asset_sizes.py build/NAME.txt [class]`: size in the packages of the objects a run had loaded.

## Eighth run on the Vita: the first level runs out of memory

`suburbs-3` loaded and closed after a few frames with the heap of 260 MB full: 241 MB of the engine, 9 MB of buffers that keep changing,
and up to 17 MB of the shader compiler and the rest. Since then:

- **Keys of animations, each content once** (`vita/host/shared_keys.c`): 406,000 lists have 196,000 different contents. `suburbs-3` peaks at 228 MB
  instead of 241. At the end of a run on the PC the log says how many contents were changed, which must be 0.
- **The shader compiler has 20 MB of its own**, outside the heap (`gxm.c`). The log says how much it needs.

`tools/dump_blocks.py` looks through a dump of all blocks for content that is there more than once
(`P2_ENV="P2_DUMP=FILE" python tools/boot.py --profile 3 MAP`).

`tools/boot.py` links the Vita's allocator (newlib, from VitaSDK) into its runs, with a heap of the app's size (`vita/tests/newlib_heap.c`). Android's
allocator had hidden a mistake: newlib starts a block in the last 8 bytes of a unit of 64 KB, which `shared_keys.c` took for its own. A run on
the PC now fails like the ninth run on the Vita did. With the mistake corrected, `suburbs-3` takes 240 MB of the 260 MB heap.
