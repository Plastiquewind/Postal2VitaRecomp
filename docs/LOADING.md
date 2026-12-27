# How long the start takes

Sixth run on the Vita (2026-12-25), until the first picture: 169 s. Of this, 54 s went to reading 620 MB in 9,800 blocks of 64 KB (about
13 MB a second plus 0.8 ms for each read), 20 s to 10,600 questions whether a file exists, and most of the rest to the game's own code.

## What changed

| Cause | Now | Where |
| --- | --- | --- |
| Blocks of 64 KB for pieces of a few bytes, all over the packages | Blocks of 16 KB: 258 MB instead of 620 MB | `vita/host/blocks.c` |
| The game waits for each read | A second thread reads ahead by a list that an earlier start wrote (`save/start.list`) | `vita/host/blocks.c` |
| Each file is looked for in every folder | Folders are listed once and kept in memory | `vita/host/files.c` |
| 40 million calls of `ByteOrderSerialize`, each through three layers and an exception frame | Copied straight from the reader's buffer; 29 million of them did nothing at all | `vita/host/fast_load.c` |
| The log was written through to the card after each of 1,000 lines | Once a second, and always for faults | `vita/host/platform_vita.c` |

On the PC the start went from 33 s (with only the first and third change, and the first part of the fourth) to 22 s. On the Vita (seventh run) the first picture came after 84 s instead of 169 s: the game waited 7.5 s for blocks being read ahead, read 2.5 s itself, and spent 2 s on file lookups. The rest is the game's own work.

The list is the same for each start with the same game files. Only a start that needed much that is not in it (over 5 %) writes a new
one, as does a damaged list. The list never decides what the game gets, only what is read early: with `P2_VERIFY=1` the PC build compares
each block with the file (45,000 blocks, none wrong). A start straight into a level (`args.txt`) needs other files and has a list of its own (`save/level.list`). Until 27 December both
kinds shared one: the first start into the menu after a level read about 4,300 blocks itself instead of about 370, and the other way round 11,800 instead of 640.

## Volumes and zones (27 December, after run 48)

In the logs of run 48 a start straight into `suburbs-3` shows its first frame after 122 to 132 s. Waiting for files and looking for them is about 15 s of
that. Call stacks sampled on the PC named two pieces of work that can be left out:

- **Volumes.** When a level starts, the game asks for every actor in which volumes it lies. `fast_view.c` keeps the planes of the volumes, but had 256
  places, one for each volume, and `suburbs-3` has 480 volumes: they pushed each other out, over 850,000 times. Now there are 1,024 places and room for
  16,384 nodes, 0.3 MB more memory.
- **Zones.** `LoadMap` works out how many zones lie between each two in 255 rounds. In four levels nothing changed after 4 to 6 (1 for `Entry`).
  `zone_distances` in `fast_load.c` stops there.

A start into `suburbs-3` until its 60th frame takes 17 % less processor time on the PC with both (one run each, side by side). Compared with the original in
`suburbs-3`, `Hospital`, `ToraBora` and `library1` (`tools/scene_check.py` for the zones, `FAST_VIEW_CHECK` for the volumes): 3.4 million questions about
volumes and all distances, none wrong.

On the Vita, from the log's line every ten seconds, one start each with the right list (run 48 and run 49, a start straight into `suburbs-3`):

| | run 48 | run 49 |
| --- | --- | --- |
| First frame | 122 to 132 s | 112 to 122 s |
| Game runs, after the autosave (worked out from the count of frames) | about 156 s | about 139 s |

A start into the level without any list, as the first one after the change, ran after about 178 s. The menu's first picture came after 61 to 72 s; with a level's list, before, after 71 to 81 s.
Loading the automatic save from the menu shows no clear gain (about 65 s and 70 s).

## The splash picture

`vita/host/splash.c` shows the game's own `System/Postal2Splash.bmp` from the player's copy, and below it a bar with a moving light. It
stays until the first picture with something in it.

## Changes to the game's files

`blocks.c` changes a few bytes of `Shell.u` in memory while it is read: no advertisement and web buttons in the main menu, and menus in the
shape of the screen (`docs/CONTROLS.md`). The file on the card stays as it is. In another version of the file, where the bytes differ, nothing is
changed and the log says so.

## Tools

`P2_ENV="P2_SAMPLE=FILE"` for `tools/boot.py` notes where the processor is, `P2_LIST=FILE` gives a run a list, and
`tools/script_text.py` prints or searches the game's scripts.
