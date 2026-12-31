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

The list is the same for each start with the same game files. It only says what is read early; since run 50 the same file also has the small pieces
(below), which the game does get. It is not used when it is damaged or when a file of the game has another size or time, and the start then writes a new
one. A start that needed much that is not in it (over 5 %) removes it, and the next one writes it. With `P2_VERIFY=1` the PC build compares each block
and each piece with the game's file (none wrong). A start straight into a level (`args.txt`) needs other files and has a list of its own (`save/level.list`). Until 27 December both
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

## Small pieces kept together (run 50)

Until run 49 the game waited about 8 s for blocks in the first 20 s of every start. Before the first level it loads the entries of all sounds that people
can say (`Sounds/*Dialog.uax`). They lie far apart: of the first 4,832 blocks, 4,527 are needed for 1 KB or less, so 75 MB were read for about 5 MB, at about
2.7 ms a block, and reading ahead could not get in front of the game.

A start without a list now keeps what the game took of each block, and writes the pieces of up to 1 KB behind the list: about 6,600 pieces, 3.3 MB, read in
one go in half a second. Blocks with a piece are not in the list. The memory comes out of the 24 MB for blocks. `Shell.u` and `ButtonIcons.utx`, which
`blocks.c` changes, have no pieces.

Following the list was also corrected (`follow`): a block that the game read again could be taken for a later place in the list, and the reader then lost the game.

| On the Vita, one start each, worked out from the count of frames | run 48 | run 49 | run 50 |
| --- | --- | --- | --- |
| Menu, first picture | - | about 65 s | about 53 s |
| Straight into `suburbs-3`, game runs after the autosave | about 156 s | about 139 s | about 128 s |
| Waiting for blocks | 8.0 s | 7.8 to 8.2 s | 0.2 to 0.4 s |

The first start of each kind has no list and is slower: the menu after about 87 s. Writing the file took about 8 s in run 50, and 0.8 s with a larger buffer (run 51).

## Loading a save from the menu (runs 60 and 62)

Where the time goes, from the command to normal frames, with a clock around the steps in a build made for it. One save, in `suburbs-3`; three starts,
which agreed within about 1%:

| Part | Time |
| --- | --- |
| The first look at the save | 1.0 s |
| The copy of the save to `LoadMe_0.usa` (from the gap in the log, not timed itself) | about 3.7 s |
| Collecting garbage, for the menu's level | 8.2 s |
| Loading the level; 17 s of it the card | 29.5 s |
| Collecting garbage again | 12.9 s |
| The terrain | 4.0 s |
| 14 settings of the difficulty, each looked for in all objects | 3.0 s |
| The first picture, with 23,026 draws instead of about 320 | 5.8 s |

**The second collection is left out when it has nothing to clear** (`level_change.c`). `LoadMap` marks the new level's actors that are not in its
list, and the collection clears all references to them. Without a marked actor it only frees what nothing refers to: 40 to 64 objects after loading
a save on the PC, less than 100 KB, which go with the level instead. Saves had no marked actors (from `suburbs-3` and `ToraBora`). Levels
from the game's files often have some (`suburbs-3` 395, `library1` 181, `Hospital` 8, `RWSBlock` none), and with them the collection stays.

| Two starts each, taking turns | From the command to normal frames |
| --- | --- |
| With the second collection | 71.6 and 71.0 s |
| Without | 58.4 and 58.0 s |

On the PC a game that was loaded and saved again had the same 12,010 objects of the same classes both ways, and the next level change left the same
objects and references. Hours of play from a loaded save were not tried.

**The save is not copied** (`lend` in `files.c`). The engine loads `LoadMe_0.usa`, a copy, so that the next save can replace the file while the level
still reads from the old one. Now the copy's name only stands for the save. Before the save is written over, moved or deleted, it is renamed to
`LoadMe_0.usa`, and those who read it go on there.

**The settings of the difficulty** (`fast_settings.c`). For each of the 14 the engine also wrote all settings of the class to the configuration, and had
all classes that come from it read all of theirs again; that took most of the time. The first still does. The ones after it, in the same frame, write
and read only what they set.

| Run 65, two starts each, taking turns | Before | Now |
| --- | --- | --- |
| From the command to normal frames | 58.8 and 58.2 s | 52.4 and 51.8 s |
| `LoadMap` itself, with the copy | 4.3 and 4.8 s | 0.4 and 0.4 s |
| The 14 settings | 3.1 and 3.1 s | 0.8 and 0.8 s |

On the PC, starting from other values in `Postal2.ini`, the defaults of the 12 classes were the same after each setting, and so were the files at the
end. The save stayed the same byte for byte while it was loaded, and so did the renamed one. On the Vita a save was loaded, saved over and loaded
again twice in one run (run 66). A crash in the moment between the renaming and the new save's move was not tried: the old save is then
`System/LoadMe_0.usa`.

**The garbage collection marks faster** (`fast_collect.c`). It finds what is still in use by showing every object to an archive that only does
something with pointers to objects and with names, but it was shown every number, text, vertex and animation key too. Now a list for each class has
the variables that matter, a pointer to what is marked already is not followed again, and seven kinds of plain lists are left out. This is the same
for each collection, so also for changes of level. Script code is still gone through by the original.

| Run 68, one start, the save loaded four times, taking turns | Before | Now |
| --- | --- | --- |
| Marking | 7.1 and 7.1 s | 2.1 and 2.1 s |
| The whole collection from the menu / from a level | - / 8.6 and 8.6 s | 2.6 s / 3.6 s |
| From the command to normal frames, from the menu / from a level | - / 56.2 and 56.3 s | 49.0 s / 52.6 s |

The save is another one than in run 65, so the times from the menu cannot be compared with those above. The collection from the menu took 8.1 s there.
On the PC the check build let the original mark everything again after each collection: in 13 collections, with four levels, the menu and a loaded save, the
flags of all objects and names were the same, and so was the number of pointers. With an error put in on purpose it reported 37 differences.

**Reading ahead for later levels** (`blocks.c`, "loading a level"). Every read of two loads was recorded on the Vita (run 70): 7,430 blocks of 16 KB from
the game's files in 16.5 s, and 32 MB from a save of half that size in 4.7 s. The card gives 6 MB/s in scattered blocks of 16 KB and 12.8 MB/s in large
pieces. Both loads needed the same blocks but for a few (6,210 of 6,224).

So the first load of a level writes a list (`save/levels/NAME.list`, and `NAME+save.list` for its saved games), and later ones read ahead by it in the
second thread. A save tells its level by the address in it. The save itself is read whole into memory at the beginning, also without a list. This
borrows up to 24 MB until the first pictures, and only what leaves 10 MB free; a save without room there is read as before. A list that lacks more than
an eighth is written anew. Lists are only hints: a damaged one is refused, and a wrong one costs time.

| From the command to the first pictures or normal frames | Before | First load, no list | With a list |
| --- | --- | --- | --- |
| The save, from a level (run 72, to normal frames) | 50.8 s | 46.8 s | 40.5 and 39.3 s |
| `library1` from `Hospital` (run 73, to the first picture) | 63.1 s | - | 51.3 s |
| `Hospital` from `library1` (run 73, to the first picture) | - | 58.0 s | 46.7 s |

From the menu the save took 38.1 s in run 73 and 48.6 s the old way in run 72, once each. The game still waits about 6 s for blocks that are on their
way when a save loads, as only 4 to 6 MB are left for blocks beside the save. On the PC, `P2_VERIFY=1` with `--draw` compared 200,000 blocks and
100,000 parts of saves with the files, none wrong; without `--draw` the PC test shows no pictures and reads nothing ahead for levels.

**The first picture** took 5 to 16 s after a load. Its cause is the engine's own `UsePrecaching=True`: it draws the whole level once, 23,000 draws, so that
nothing has to be prepared later. With the setting off (run 76) the first picture came after 1.1 s in the save, 0.7 s in `Hospital` and 0.5 s in
`library1`, but walking and turning then stopped for up to 0.4 s in the save, and 4.1 s and 1.4 s in `library1`. So it stays on, and the two largest
calculations in it are done faster:

- **The light on the vertices** (`fast_light.c`), 9.7 s in `library1`. For each light the original brought every vertex of a thing into the world again,
  2.66 million times for 55,000 vertices, though the lights reach 13 % of them. Now each vertex is brought there once, and only the reached ones are lit.
- **The ground** (`fast_ground.c`), 4 s in each level of the town: textures with the weights of its layers, vertices, normals and triangles. The original
  asks for each pixel, height and index through functions of its own. The loops now read the memory directly.

| Run 80, one start, eight loads, old and new taking turns | Before | Now |
| --- | --- | --- |
| `library1`, first picture | 15.6 and 15.4 s | 2.7 and 2.5 s |
| - its things, mostly the light | 10.0 and 10.0 s | 0.7 and 0.6 s |
| - its ground | 4.2 and 4.1 s | 0.6 and 0.5 s |
| The save (`suburbs-3`), first picture | 6.5 and 5.8 s | 2.2 and 2.2 s |
| - its ground | 4.2 and 4.2 s | 0.7 and 0.6 s |

The sums and their order are the original's. The check build on the PC let the original do the same work in 51 levels and compared each byte: ground in 42
of them and lights in 27, none wrong, among them 1 million vertices with light, 2 million vertices of the ground and 36 million pixels. With errors put
in on purpose it reported them. After that, two kinds of light and the passes that blend by alpha maps, which no level showed, were given back to the
original, and 12 levels and a change of level were compared again. Pictures of `library1` and `suburbs-1` differ from the original's only in the clouds, the
text on the screen and a turning item, as two runs of one version do. Not checked: the night and multiplayer versions of the levels, and light in the levels that did not
get to their first picture within the test's 110 s.

**The scripts** took 9.9 s of the load of `library1` and 17.7 s of `suburbs-1`, 80 % of it in two things (found in run 83 with a timer for each script function; the times are from run 84):

- **The lines that people say.** Each kind of voice adds 500 to 2,000 sounds to lists, one call of a script for each. The list is an "out" parameter,
  so the script engine copied it with all its texts into the function and back out for each sound.
- **How people look.** For each person the scripts take the names of all skins and heads apart that it could have, and put together texts for a log
  that is switched off.

`fast_scripts.c` does the three functions `P2Dialog.AddTo`, `ParseSkin` and `ChameleonPlus.dlog` in place of the script engine. The sound is put at the
end of the list itself, and the texts for the log are left out from the second time on. Another version of the scripts goes the original way.

| Run 84, one start, six loads, old and new taking turns | Before | Now |
| --- | --- | --- |
| `library1`, `LoadMap` | 28.4 and 29.0 s | 21.0 and 21.5 s |
| - its scripts | 9.9 and 10.0 s | 3.3 and 3.3 s |
| `suburbs-1`, `LoadMap` (once each) | 41.9 s | 32.4 s |
| - its scripts | 17.7 s | 7.8 s |

`LoadMap` is not the whole wait: the first pictures come some seconds later. The check build on the PC let the original do the same work in 11 levels and
in two runs with two changes of level each, and compared the lists, what was read from the names and where the script goes on: none wrong. With errors
put in on purpose it reported them. No script of the game gives times for bleeps, so that part of `AddTo` was never run. Not checked: the other levels,
and loads with the filter for foul language on. What is left of the scripts is spread over hundreds of functions, the largest with 0.2 s in `library1`.

## The splash picture

`vita/host/splash.c` shows the game's own `System/Postal2Splash.bmp` from the player's copy, and below it a bar with a moving light. It
stays until the first picture with something in it.

## The first picture of a level

While the first picture after a load is drawn, the renderer puts everything of the level on the card (22,571 draws in `intro`, 25,316 in `suburbs-3`), and the picture
itself has a checkerboard or nothing for textures and black boxes round the icons. A PC shows it for a moment; on the Vita the first autosave follows, and `Hospital` still
showed it more than 7 seconds after it arrived. `d3d8.c` marks this picture when the renderer switches to that work (`SetPrecacheMode`), and `gxm.c` does not show it: the picture of
loading stays until the next one.

On 31 December the Vita loaded 49 levels one after another from the game's console, in the measuring build: 16 to 58 s for a level from another one, mostly without a list, and 94 to 144 s
for a start of the app straight into a level. The game stopped several times on the way, because the measuring code asked for names of scripts that had gone with the last level; `phases.c`
is not in the normal build. With that corrected, the 11 levels around these places loaded and ran on for 25 s each.
Not tried: the night versions of the levels, and finishing the errands.

## The first start

`vita/host/first_start.c` prepares the player's copy, so that nobody needs a PC with this repository for it. The translation expects the game's 13 programs at other addresses than
the files have, with one routine changed. The app compares each with the SHA-256 of the version that was translated (`vita/host/modules.h`), moves and changes it as
`tools/trial_lift.py` does, and writes it to `ux0:data/postal2/system`. `Postal2.ini` and `User.ini` are made from the game's `Default.ini` and `DefUser.ini`
with the settings for the Vita, unless they are there already. If the game, a file of it, the right version or the plugin kubridge is missing, the app says so on the screen
(`message_show` in `splash.c`, letters from `tools/message_font.py`) and ends.

`python tools/first_start_check.py` runs the same C file in WSL: all 13 programs are the same, byte for byte, as those the PC made, and a wrong or missing file gives its message.

## Icon and LiveArea

`tools/vita_art.py` makes the icon, the picture while the app starts (`pic0.png`) and the background and start gate of the LiveArea page, and
`tools/vita_build.py` packs them with `vita/livearea/template.xml`. All are composed from the player's copy of the game and Steam's library pictures, and
stay in `build/art`. With a game in another language than English, put the English `Textures/P2Misc_Full.utx` into `game_pc/english/Textures`: the
icon's stone is only there. The library pictures come from `game_pc/art`, or else from Steam's cache. If something is missing, the build warns and packs none
of them. They reach the console only by installing the package, not by replacing `eboot.bin`.
Over an app that was first installed without them, the Vita takes only the new icon: its own copy in `ur0:appmeta/PSTL00002` got no `livearea` folder
(30 December). Then delete the app on the home screen and install the package again. The game files and saves in `ux0:data/postal2` are not part of the app.

## Changes to the game's files

`blocks.c` changes a few bytes of `Shell.u` in memory while it is read: no advertisement and web buttons in the main menu, and menus in the
shape of the screen (`docs/CONTROLS.md`). The file on the card stays as it is. In another version of the file, where the bytes differ, nothing is
changed and the log says so.

## Tools

`P2_ENV="P2_SAMPLE=FILE"` for `tools/boot.py` notes where the processor is, `P2_LIST=FILE` gives a run a list, and
`tools/script_text.py` prints or searches the game's scripts.
