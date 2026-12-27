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
each block with the file (45,000 blocks, none wrong). A start straight into a level (`args.txt`) replaces the list.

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
