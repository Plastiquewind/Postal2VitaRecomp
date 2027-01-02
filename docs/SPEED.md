# Speed on the Vita

Measured on 2026-12-25 over Wi-Fi with `tools/vita_level.py` and `tools/vita_profile.py`, in `suburbs-3` (Monday, Home).

| | before (run 12) | tuned (run 14) |
|---|---|---|
| New game: loading the level | about 270 s | 108 s |
| Map screen at the start of the level | 150 ms a frame | 121 ms |
| View at the start | not measured | 145-154 ms |
| Yard with the house (510 draws, 63,000 triangles) | not measured | 340-370 ms |
| Loading the automatic save | - | about 115 s; 90 to 95 s since run 15 |
| Heap in use in the level | 251.5 MB (run 11) | 234.6 MB |

Run 11 showed 410-425 ms a frame, but its place in the level is not known, so it cannot be set against one of these views.

A frame is processor time: drawing takes 9 to 15 ms of it, waiting for the graphics chip nothing. The clocks are at the
highest official setting (444 MHz).

## What was changed

- `tools/tune.py` rewrites the lifted code: calls save only the registers they need, and x87 values live in C variables
  instead of an array that moved on every push. `P2_PLAIN=1` uses the lifter's own code. `difftest.py` finds two more
  differing functions, both with two NaNs (see PHASE2.md).
- The translated code is compiled with `-O2`, and loops no longer count their iterations (`vita/host/no_loop_count.h`).
  Threads give way when the game asks for messages, sleeps or waits.
- The first five libraries that `LoadLibrary` does not find are logged, not hundreds.
- Saved games are read through 16 buffers of 16 KB (`read_piece` in `vita/host/files.c`).

- `vita/host/fast_view.c` (run 16) replaces the test whether a box is in view. In the shed next to the start, facing the
  wall, that test and `PlaneDot` took 30% of 324 ms a frame; afterwards a frame there took 231 ms. The two views were
  not quite the same (the walk is steered by time), so part of the gain may come from that. On the PC 393,216 calls in the
  level gave the same answer as the original (`#define FAST_VIEW_CHECK`).

## Second round (runs 17 and 18)

`tools/vita_measure.py`, 12 s of samples each, started directly in `suburbs-3`. "Turning" holds the right stick and so
averages the views around the start. The profiler runs during all of them.

| | standing at the start | turning |
|---|---|---|
| run 17, unchanged settings | 164 ms | not measured (the stick did not reach the game) |
| run 18, unchanged settings | 160 ms | 273 ms |
| run 18, medium settings | 135 ms | 156 ms |
| run 17, light settings | 107 ms | 154 ms |

The code changes since run 17 gain about 4 ms at the start view, which is close to the spread between runs. The settings gain far more.
One run per row; in the medium run the camera had moved a little (`build/console/settings_compare.png`), so its 135 ms is approximate.

- Medium (`build/console/ini/Postal2.medium.ini`): fog ends at 4800 (60 m) instead of 8000 (100 m) and starts at 720 instead of 1000,
  8 people at most instead of 15, no projectors (projected shadows and lights; this setting most likely does nothing, since the marks of bullets are still drawn). The trees at the start stay.
- Light (`Postal2.light.ini`): fog from 600 to 4000 (50 m), and less detail in the world. The trees behind the shed and the bush disappear.
- Medium was the default from 2026-12-26 to 2026-12-30 (`VITA_SETTINGS` in `tools/boot.py`; the PC test runs use it too). Since then: fog at 30 m, no passers-by (run 141 below).
  The game's Performance menu changes it. `build/console/ini/Postal2.original.ini` holds the earlier settings. Fog distance applies only where a zone uses the general fog.

Check with medium as the default (2026-12-26): 162 ms turning. The level can begin in another place: this time it was the yard
with the dog house, 176 ms standing. Compare "standing" numbers only when the pictures show the same view.

New in `vita/host/fast_view.c`: spheres in view, points in volumes, matrix products, the actor filter's answer for hidden
objects, an array set-up that called an empty function 128 times and more for every draw, and the renderer's memory copy.
The first four were compared with the original on the PC in the level, without a wrong answer (565,248 calls for hidden
objects). The last two have no such comparison; the level runs and looks right with them.

## Code arranged by recorded runs (run 19)

`tools/record.py` compiles the translated code with counters, plays three levels on the PC (home, town, mall: walking, turning,
jumping, shooting) and writes `build/record/game.profdata`; `tools/vita_build.py` uses it when it is there (`P2_NO_COUNTS=1` without).
Repeat it after the translated code changes. `core/functions_0031.c` has no counts: clang takes over five minutes for it.

| medium settings | run 18 | run 19 |
|---|---|---|
| standing at the shed, with the profiler | 135 ms (camera slightly moved) | 132 ms |
| standing at the shed, from the log | 135 to 142 ms (two values) | 129 to 134 ms |
| turning | 156 and 162 ms | 172 ms |
| memory pages (4 KB) that hold 80% of the samples | 94 | 53 |

A gain of a few percent at most when standing. The turning numbers depend on where the camera points when, and show no gain. So where
the code lies and how branches fall is not what limits a frame. Functions that no recording ran are now compiled for size and may be a
little slower, should they matter elsewhere.

Checks: `P2_GUIDED=1` makes `difftest.py` and `boot.py` use the same options and counts. 9,556 functions tested, the same 12 known
differences as before; `suburbs-3` runs on the PC and the Vita.

## Far objects are updated less often (run 22)

`vita/host/far_ticks.c`. The game updates about 2,000 times a frame: some 1,000 idle things, mostly in people's pockets and twice each
frame, and some 60 people. An object that is over 30 m from the player, was not drawn for a second and stands or walks now gets its
update every second to fourth frame, with the time in between added, at most 0.4 s, which is the game's own limit. Falling and flying
objects, doors, the player and what the player carries are left alone. `-everytick` in `args.txt` or on the command line turns it off.

Same build and same view, without the profiler, medium settings, one run each:

| | every update | far ones less often |
|---|---|---|
| standing at the shed | 109 to 119 ms | 104 ms |
| turning | 163 and 172 ms | 147 and 148 ms |

`FAR_TICKS_CHECK` compares the time that the game had for each object with what the object got: 1.7 million updates in three levels
on the PC, nothing lost. The same people, objects and pictures as without it, apart from the weapons that the game deals at random.
Not tried: fights with people over 30 m away behind the player's back. They think in steps of up to 0.4 s there.

The first version was wrong and hid it well: the game also updates an empty level, Entry, in each frame, which the code took for a
frame of its own. It lost time and never updated some objects.

## All objects before each scene (run 25)

`vita/host/scene_objects.c`. Before it draws, `984774B0` goes over all 4,193 objects of the level, asks which are wanted and hangs them
on the lists of the level's parts. The loop is now written by hand, with the memory of the next objects fetched ahead; under 1% of the
objects (rare flags) still go through the translated code. `tools/tune.py` puts the call into the translated loop (`HOOKS`).

Medium settings, same view, normal build, one run each: standing 104 to 90-92 ms, turning 147 to 120-125 ms. Inside the timing build
`scene` itself went from 14.3 to 5.4 ms.

With `SCENE_OBJECTS_CHECK` the translated code does everything again and the lists are compared byte by byte: 2.4 million objects in
three levels on the PC, no difference. Pictures of two runs cannot be compared for this: people walk about at random.

## Preparing the draws (run 26)

Before each of its about 330 draws the game's renderer (D3DDrv) works out a material's settings, compares all of Direct3D's settings
with those already sent, and our side makes shaders' numbers and chip states of them. Three parts of that are new:

- `vita/host/draw_states.c`: writing a material's pass into the wanted settings (`98B84580`), sending what changed (`98B856A0`), an
  empty stage (`98B74B70`), and the six questions which kind of material it is (`98B741D0` and others). A class's kinds are kept.
  Left out: the times and counts for the game's "stat" pages, which stay at zero for these parts.
- `vita/host/d3d8.c` counts changes to its state by what depends on them (`version` in `d3d8.h`).
- `gpu_draw` in `vita/host/gxm.c` makes shader keys, programs, uniforms, textures and states only when that count or the thing itself
  changed. Uniforms go straight into the ring.

| medium settings, same view, one run each | run 25 | run 26 |
|---|---|---|
| standing | 92, 90 ms | 78, 77 ms |
| turning | 125, 120 ms | 111, 100 ms |

Checked: with `DRAW_STATES_CHECK` the original did all of it too, in two outdoor levels and the mall on the PC, with no difference
(in the two outdoor levels each more than 80,000 passes, 80,000 sendings and 490,000 questions; in the mall about a fifth of that).
With `DRAW_CHECK`, on the Vita, everything kept from the draw before was made anew and compared: 262,000 draws, no difference. That
check does not cover the pixels' uniforms, textures and chip states; for those there is only the picture, which looks right.

Timing build, standing, 88 ms: D3DDrv's draw with our side 10.6 ms (was 16.6), its material step 7.7 ms (was 9.2). The timers inside
our draw are part of the first number. Of the material step 2.7 ms are terrain (`98B7AA20`) and 1.1 ms plain textures (`98B7A3C0`).

## The loop over the level's objects (run 27)

`vita/host/far_ticks.c`, `quiet_ticks()` and `quiet_later()`. `ULevel::Tick` (`9840BF70`) updates about 1,850 objects in each frame. Some
375 of them get no update at all, and 500 to 550 are plain things (carried weapons, telephones, doors) that run through six virtual
functions, mostly to find that nothing is to be done. Both of its loops now do these by hand with the memory of the next ones fetched
ahead: the one over all objects, and the one over things that waited for whoever carries them. People, minds and the player still go
through the translated code. `-owntick` leaves the loops to the game, and updates everything as `-everytick` does.

Runs differ by several ms because people walk at random, so both ways were measured in one run, in turns of 50 frames (timing build):

| standing | the game's loops | by hand |
|---|---|---|
| level's update without the parts named elsewhere | 14.4, 14.4 ms | 12.5, 12.1, 11.9 ms |
| frame | 84.3, 84.6 ms | 83.0, 82.4, 82.0 ms |

So it gains about 2 ms of 80, far less than hoped. The normal build, one run: standing 78, 77 ms (run 26: 78, 77), turning 102, 101 ms
(run 26: 111, 100). Timers around every update had made the loop look like 10 ms; most of that was the timers.

Checked on the PC: with `QUIET_TICKS_CHECK` the game's own function does every plain object again and the objects are compared byte by
byte: about 418,000 objects in three levels, no difference. The order of the updates is the game's by reading, not by a test.

This check found a mistake of run 22: an owner that gets no updates itself (a volume, a person whose mind sleeps) lets its things have
theirs only in every other frame. When far things were updated in every second frame, these could miss it each time, and the check of
run 22 counted time as given that the thing never got. A turn that is missed now comes as soon as it can. `FAR_TICKS_CHECK` again: no time
lost in three levels (515,000 updates in `suburbs-3`, 320,000 in the mall, 253,000 in `suburbs-1`).

### What the scripts cost

Timed on the Vita by function, standing, in a frame of 77 ms:

| script | ms |
|---|---|
| `AWWrapHUD.PostRender`, the texts and pictures over the scene, one call | 12.0 |
| `AWDudePlayer`: its state, `PlayerTick` | 1.6, 0.8 |
| `SoundThing.Timer` | 0.5 |
| `Pawn.UpdateEyeHeight`, `DoorMover.Tick` (57 calls) | 0.3 each |
| all others | under 0.3 each |

`PostRender` includes the drawing that it asks for. It is the largest single thing found in a frame so far, and was hidden in "drawing a
frame" and the lines for D3DDrv.

## The HUD and the vertices of skeletal meshes (run 28)

The call `AWWrapHUD.PostRender` took 12.4 ms a frame. Timed by script function, native function and part of the engine, standing:

| part of the call | ms |
|---|---|
| the weapon in hand (`P2Weapon.RenderOverlays`) | 7.5 |
| - of it moving the vertices of its one mesh with the bones, and the rest of `9849F440` | 4.2 |
| - of it 11 line checks | 1.4 |
| the real HUD: icons, numbers, messages (`P2HUD.DrawHUD`) | 4.1, in about 100 small pieces, none above 0.5 |
| the console command `get ... bWidescreenStretch`, whose answer nothing uses | 0.2 |

So the largest piece was not the HUD but the engine's `98494180`, which moves the vertices of every skeletal mesh: also those of people.
`vita/host/skin.c` does it with the vector unit, in the same order of sums. `9849F440` by itself went from 4.2 to 0.9 ms.

Both ways in one run, in turns of 50 frames (timing build):

| | the game's | vector unit |
|---|---|---|
| standing, drawing the skeletal mesh by itself | 4.2, 4.2 ms | 0.9, 0.9 ms (the first turn, 1.1, was just after loading) |
| standing, frame | 86.9, 83.3 ms | 77.9, 78.0 ms (first turn 83.8) |
| turning, drawing the skeletal meshes by itself | 5.0, 4.8, 4.6 ms | 1.1, 1.1 ms |

Normal build, one run: standing 71, 71 ms (run 27: 78, 77), turning 88, 85 ms (run 27: 102, 101). The vertices explain 3 to 4 ms of
that; the rest is the difference between runs.

Checked on the PC with `SKIN_CHECK`: the original moves every mesh too and the results are compared bit for bit: 8.3 million vertices of
14,500 meshes in three levels, no difference. Meshes that keep a copy of their vertices (`+19C`) go to the original; none did.

`host_replace` had room for 32 functions and dropped any further one silently. It now has room for 96 and says so in the log.

## Small calls, copies and turns (run 30)

Step 4 of the plan, surfaces, people and objects, has no single slow part: timers and samples show it spread over dozens
of functions. What they share are calls to tiny functions of Core.dll through a pointer: about 44,000 a frame in the yard,
13,500 of them to the empty constructor of a vector. The way there and back cost far more than the few instructions.

`tools/tune.py` now changes the translated code of all modules:

- 27 of the smallest functions stand where they are called (`SMALL`, `SMALL_NUMBERS`, written in `tools/small_calls.h`).
- The other calls into Core.dll name the function directly (25,538 places in the engine), without a look at the pointer.
- `rep movsd` and `rep movsb` went word by word. From 32 bytes on, and without overlap, they are one `memcpy`.

`vita/host/matrix.c` makes the matrix of a turn (`982F4FB0`, a hundred a frame) with the vector unit.

Checked on the PC: the small functions against the originals on random numbers, infinite and NaN among them (step `small` of
`vita/tests/scenario.c`: 877,741 compared, 0 wrong); the turns with `MATRIX_CHECK` in three levels (200,000 compared, 0 wrong);
the copies only by running three levels, without a trap or fault. The way counts were recorded anew (`tools/record.py`), since
clang ignores the counts of changed functions; do that after each change of `tune.py`.

| ms a frame, two windows of 10 s | run 28 | run 30 | run 30, again |
| --- | --- | --- | --- |
| standing | 71, 71 | 64, 67 | 68, 64 |
| turning | 88, 85 | 80, 75 | 90, 82 |

Standing, 3 to 7 ms are gained. Turning differs as much between two runs of the same build as from run 28, so no gain is
shown there. All changes and the new counts were measured together; how much each gives is not known.

## Line checks (run 31)

Step 5 of the plan. A line check (`ULevel::MultiLineCheck`, `984003C0`) asks what lies between two points: 20 a frame
standing, 60 to 70 turning. Much of its time went by before anything was checked. `vita/host/line_checks.c`:

- The check itself prepared room for 256 answers (12 KB) and called a function for each of 256 zones to find terrain (18 KB
  of memory), each time. Now an answer is prepared when needed, and only the zones the model has are looked at.
- The walk through a model's tree (`984F25A0`) by hand.
- A square of terrain (`984DD110`, some 900 instructions) is passed over when the line stays above or below its corners.
- The search for actors near a place (`983A7C60`, once a frame with a radius of 2,048) by hand, with memory fetched ahead.

Checked with `LINE_CHECK_CHECK` in three levels on the PC, 0 wrong: 132,000 checks, 1.18 million walks, 240,000 squares, 600
searches (those only in suburbs-3). Two fields of an answer are not the same: the original leaves primitive or item unset for
some hits, so that they hold what other calls left on the stack. Here they are 0 and "none". The check marks the stack
first, so it shows that only fields which were never set differ.

Old and new taking turns within one run, build with timers, ms a frame:

| | standing, old | new | turning, old | new |
| --- | --- | --- | --- | --- |
| line checks with all they call | 4.0 | 1.7 to 1.9 | 10.4 to 11.6 | 5.5 to 6.4 |
| search for actors near | 1.5 to 1.8 | 0.8 to 1.1 | 1.8 | 1.4 |

So 2.5 to 3 ms are gained standing and 4.5 to 6 turning.

Normal builds, two windows of 10 s:

| | standing | turning |
| --- | --- | --- |
| run 30, three runs | 64, 67; 68, 64; 66, 64 | 80, 75; 90, 82; 90, 83 |
| run 31, first run | 74, 74 | 91, 78 |
| run 31, again, right after run 30's third | 64, 61 | 82, 83 |

The first run was slower as a whole, with the same draws and as many updates. Why is not known. Whole runs of one build can
thus lie 10 ms apart: trust the comparison within a run.

Left over: moving characters (`MoveActor`, about 20 a frame when turning) takes 6 to 7.7 ms by itself, without its line checks.

## Where a frame goes, by the clock

`vita/host/phases.c` (`P2_PHASES=1 python tools/vita_build.py`) times whole parts, and any translated function added to its list `LIST` (rewritten since; see "Busy places"). Standing at the shed, before the change above, 116 ms:

| part | ms |
|---|---|
| level's update | 33 |
| - of it people | 11 |
| - of it things | 7 |
| - of it the player | 6 |
| drawing | 82 |
| - of it D3DDrv, about 330 draws | 26 |
| - of it choosing what to draw, scene and screen texts | 37, not divided further |
| line checks (30 of them, in both) | 10 |

The log's own lines of that run show half of these values, because it counted each of the two level updates as a frame. This table
replaces shares taken from the profiler's column "with what it calls", which are guesses.

In run 25 (timing build, 92 ms, standing), the parts by themselves:

| part | ms | calls |
|---|---|---|
| `98B81B40`, D3DDrv's draw, with our Direct3D and GXM below it | 16.6 | 330 |
| `98B83EB0`, D3DDrv | 9.2 | 330 |
| level's update without the parts named elsewhere | 13.4 | 2 |
| drawing a frame, not divided further | 6.9 | 1 |
| line checks | 6.3 | 21 |
| level's surfaces `984DFA20` | 5.7 | 1 |
| scene `984774B0` | 5.4 | 1 |
| objects `9846E520`, people `9849F440` | 4.7, 4.2 | |

## What similar ports do

Read on GitHub for ideas, no code taken. NFSCVita (Need for Speed Carbon, github.com/Swisha33/NFSCVita, `docs/STATUS.md`,
`docs/OVERLAP-PLAN.md`) went from 2-6 to about 29 frames a second at 500 MHz: hot functions by hand, sound on a thread of its own,
Direct3D calls replayed by a render thread, and the game's display call beside the next step of the game. Its way to the last one:
record which memory both sides touch, first run the display call on the other core while the game waits, then let them overlap.
No public Half-Life 2 or Fallout: New Vegas port was found there.

## An open question

Run 13 stopped once, without a trace in the log, some 20 s after an automatic save was loaded and just after a shader was
compiled. Runs 14 to 16 loaded the save without that, run 15 also with the same shader compiled anew. Cause unknown.

Run 18 stopped once too (2026-12-26, medium settings, `build/console/r18default_log.txt`): the log ends in the second in which
`vita_profile.py` started, with no FAULT, TRAP or STANDSTILL line and no crash dump, and the app was gone. The next, identical
run went through both profiles. The profiler takes a page of memory away from the game and is the first suspect, not proven.

It happened again in run 21 (`build/console/r21p_log.txt`), once more in the second in which the profiler started. The two runs after
it without the profiler went through. `vita_measure.py --no-profile` measures from the game's log alone; prefer it.

## Where the time goes now

In the yard no function takes more than about 7%. The largest besides the box test are small geometry functions: `98032990` (`FPlane::PlaneDot`), `980235A0` (moves a point through a matrix), `984F3260` (collision), then
the renderer's `984774B0` and `9845BD30`. Candidates for the next round: write the small ones by hand with NEON and call
them directly, and do less work per frame (view distance, detail, how often things far away think). Facing the shed's wall
the game still draws the yard behind it: 647 draws, so leaving out what is hidden is worth a look.

## How to repeat

```
python tools/vita_measure.py NAME --ini FILE --elf ELF    # about 5 minutes, most of it loading
python tools/vita_level.py --update      # installs build/vita/eboot.bin and enters the level
python tools/vita_profile.py             # 12 s of samples; --callers NAME, --elf for another build's symbols
```

The profiler's column "with what it calls" is rough: it reads old words on the stack too.

## The renderer on the second core: what both sides touch (step 6, first stage)

`tools/touch_record.py` builds the game with a recorder (`vita/tests/touch.c`) that notes each word of memory which the renderer (`D3DDrv`) and the
rest of the game both use, and would use in another order if the renderer ran later. Recorded: town (24 drawings), mall (48), home (5, only half
the walk within the time limit). Report: `build/touch/report.txt`. Home adds nothing to the other two but memory used again by the allocator.
Not recorded: crowds and fights.

The renderer is entered through one table of 26 methods at 98B8E4BC and the device's lock, unlock and present, about 2200 calls a drawing. If it
has caught up before the next update begins, these are shared while drawing:

- arguments and temporaries on the stack: copy with each call
- one record of about 80 bytes that world sections write anew (984DFA20) and 98B7AA20 reads: copy with SetMaterial
- changing vertices, about 550 words, through SetVertexStreams (98B83560); index lists through SetIndexBuffer (98B83390)
- a few flags of materials (984103B0, 984EF570, 984EDC10, 98B73A20, 98B77370)
- the allocator, the lookup of functions, exception frames; counters for statistics, which do not matter

Time on the Vita (run32m, with timers), in ms:

| | Update | Drawing | of it the renderer |
| --- | --- | --- | --- |
| Standing | 18 | 57 | 28-29 |
| Turning | 30-35 | 58-62 | 28 |

So the drawing splits almost evenly. Estimate, not measured: standing 61-64 to about 40-45, turning 83 to about 60-70, with 2-3 ms for handing
the calls over and some for both cores using the memory at once. 33 ms needs more after that.

## The renderer on the second core: how it works (step 6, run 35)

`vita/host/second_core.c`. Between Lock and Unlock the game's thread writes the renderer's calls into a ring of 2 MB, and a thread on core 1 makes
them in the same order. Unlock waits for the ring to run empty, so the renderer never works during the update. `-onecore` on the command line
(or in `args.txt`) turns it off.

- **Registers.** Each thread's are found through TPIDRURW (`recomp_cpu()` in `tools/runtime_header.py`), a thread register that programs may write
  and the Vita keeps for each thread. A thread that runs translated code sets it first. Exception frames and the cache of found functions are
  per thread too (`host_processor`). While both work, the caches at call sites (`void_resolve_site`) are not filled.
- **Vertices, indices:** the game's thread asks the engine's objects and passes stand-ins with the answers, and the contents when they changed.
- **Materials:** objects in the engine's `GGlobalTempObjects` and every ParticleMaterial are copied with SetMaterial. ParticleMaterials are not in
  that list but emitters share them; without the copy, 33 pixels of `suburbs-1` were wrong.
- **Answers** of four methods are worked out ahead. The second thread compares: a "wrong answers" count in the log other than 0 is a fault here.
- Anything else waits for the ring and runs in the game's thread. In steady play that is about one call a frame. The log has a line every
  300 frames.
- **Contents larger than announced** (1 January 2027). Each record has as much room as the object says its contents need. One kind of object, the triangles of a volume (`98462D00`), can write more than it says: in `Estates` 360 bytes instead of
  288, over the head of the next record. That does nothing while the renderer keeps up, but with the ring full the next record is one that it has not read yet. It then did old calls again ("SavedStateIndex+1 < MAX_STATESTACKDEPTH") or stood
  still for good. Our own renderer fills the ring when a level starts, and there 5 of 10 starts of `Estates` failed on the PC; with the usual renderer 5 of 5 went well, but nothing in it rules the fault out. `volume_triangles` now writes as many
  triangles as were announced, which are also all that are drawn. Afterwards 6 of 6 starts went well. A temporary guard that compared the 1,024 bytes behind every record found no other writer in the first 20 frames of 92 levels. Against the
  original the new method was compared for only the 2 calls that `Estates` makes; five other levels make none.
- The game's 8 MB at 99200000 must be claimed before the thread starts, or the thread's stack may land there (the first try of run 35).

Checked on the PC with the game paused, so that both ways draw the same moment (steps `core 1` and `core 2` of `vita/tests/scenario.c`): every draw's
state and vertices equal in 12 views of four levels, and pictures equal to the last pixel in `suburbs-1`, `Brewery` and the menu (the final build), and
`suburbs-3` and `EastMall` (an earlier one).

Measured on the Vita (run 35, ms a frame): standing 54 to 58 (was 61 to 66), turning 65 to 67 (was 77 to 83); left alone for 18,900 frames it stayed at
50 to 52, with no fault and no wrong answer. Run 36, the same renderer with the level change repaired, was slower: standing 69 then 61, turning 71 then 69 (10 s each), for no known reason. The second thread is busy for 34 to 36 ms a frame and the game's thread waits 7 to 10 ms for it. So
the renderer's own time is now the longer half of drawing: less work there, or letting it go on during the update, is what helps next.

## Less work for the renderer (run 39)

A build that measures (`P2_TRIAL=renderer python tools/vita_build.py`) changes between the old and the new way every 64 frames, times each of the
renderer's methods in half of them, and writes "TRIAL" lines to the log every 512 frames.

- **The clock.** One reading (`sceKernelGetProcessTimeWide`) takes 0.7 microseconds on the Vita. D3DDrv reads it at the start and end of nearly
  every method, for the times on the game's "stat" pages. `tools/tune.py` (`without_clock`) leaves out all but the six places around
  Lock, Unlock and Present. `gxm.c` notes its own times only while the profiler runs. The "stat" pages show nonsense for these times.
- **By hand** (`vita/host/draw_calls.c`): keeping the state (`98B82F00`), taking it back (`98B82730`), vertices (`98B85060`), indices that change
  (`98B83390`). Anything unusual goes to the original. With `DRAW_CALLS_CHECK` the original runs too and everything is compared.

| standing in `suburbs-3`, two rounds of about 120 frames each | old | new |
|---|---|---|
| a frame, ms | 61.4, 57.4 | 51.8, 52.5 |
| the game's thread waits for the renderer, ms | 8.2, 9.8 | 1.3, 2.2 |
| the second core is at work or waits for calls, ms | 34.7, 33.9 | 31.0, 30.8 |
| of that waiting for calls, ms | 11.6, 11.0 | 14.6, 14.0 |

Microseconds a frame: vertices 2900 to 880, taking back 1630 to 570, changing indices 1410 to 580, keeping 590 to 350, draw 8770 to 7140,
material 7410 to 6710.

The installed build, ms a frame: standing 47 to 49 (run 37: 49 to 57), turning 66 to 67 (run 35: 65 to 67, so no gain shown there; old and new were
not compared within one run while turning). No fault and no wrong answer.

Checked on the PC: about 160,000 calls in `suburbs-3` and `Suburbs-1`, through a level exit, with no difference.

The renderer now has nothing to do for almost half of its time, so making it faster still would give at most the 1 to 2 ms that are left of the
waiting. The game's own thread decides the frame time.

A replaced piece of code must stay a call of a function: with a plain `0` in place of the reading, clang reported that it no longer used the recorded counts
of three functions.

## The game's own clock readings (run 40)

After run 39 the notes said 4,600 readings a frame, about 3 ms. That was wrong: the count included the frames in which the level still loaded. In steady
play it is 1,270 a frame on the PC. On the Vita 560 were counted as the mean of the old and the new way, so the old one makes some 1,000: about 0.7 ms.

17 functions make nearly all of them, for the "stat" pages (`STATISTICS` in `tools/tune.py`, 48 places). Checked in the original code: what they add
to is only reset, added up and handed to those pages; nothing else uses it. They are left out. `983C3170`, which works out the game's time, and all others stay.

`P2_TRIAL=game python tools/vita_build.py` builds the comparison: old and new take turns every 16 frames within one run. Means of 220 frames each, ms:

| | rounds | old less new |
|---|---|---|
| standing in `suburbs-3` | 5 | 1.6, 0.5, 0.7, 0.7, 0.9 |
| turning there | 3 | 0.5, -0.7, 1.3 (too uneven to show a gain) |

The installed build: standing 49 to 53, turning 61 to 63, no fault and no wrong answer. Run 39 had 47 to 49 and 66 to 67: separate runs differ by more than
this gain. A first try stood elsewhere, by the car, and had 63 to 65; look at the picture before comparing.

On the PC a walk and a level exit to `Suburbs-1` ran without a fault. All changed functions still get their recorded counts.

## Busy places (measured after run 40)

The yard at the start of `suburbs-3` has 6 people within 30 m, the town up to 44. Untimed, the slowest of eight views in town took 66 to 75 ms, the others 50 to 65. With a
pistol fired in the street and the police coming it was 97 to 107 ms, as in ordinary play (90 to 150). The renderer is not the limit: the game's thread waits 1 to 3 ms for it.

Whole times in ms on the game's thread, from one run (`run41s`, about 2,000 timed calls a frame, which add some 3 ms):

| | start | street, quiet | street, shooting |
|---|---|---|---|
| frame, timed | 49 to 53 | 79 | 85 to 105 |
| level's update | 17 | 26 | 38 to 49 |
| - scripts in it, by themselves | 5.7 | 6.2 | 10 to 16 |
| - people (`AFPSPawn::Tick`) | 2 to 3 | 9.6 | 11 to 13 |
| - their minds (`AController::Tick`) | 0.2 | 0.5 | 2 to 9 |
| - line checks | 1.7 | 3.9 | 5 to 6 |
| - search for actors near (`983A7C60`) | 0.7 | 1.6 | 2 to 7 |
| drawing | 32 to 35 | 52 | 56 to 58 |
| - the scene | 21 | 39 | 28 to 36 |
| -- deciding what is seen (98477B79 to 98478230) | 5.6 | 12.9 | 10 to 13 |
| -- list of objects (`scene_objects.c`) | 5.7 | 6.0 | 6.0 |
| - `AWWrapHUD.PostRender` | 7 | 6.9 | 8, with a hint on the screen 20 |
| - `InteractionMaster.Process_PostRender` | 2.4 to 3.6 | 3.5 | 3.5 to 6 |
| `InteractionMaster.Process_Tick` | 3.0 | 3.0 | 3.0 |

What stands out:

- Targets of calls through pointers are looked up (`void_resolve`) 45,000 times a frame at the start, 54,000 to 59,000 in the street, up to 84,000 with shooting. One takes 72 ns at best: 3.2 to
  6 ms a frame. The caches at the call sites are not filled while both threads work.
- `P2WeaponSelector` works out where its cells go, and draws them, in every frame, also when it is out of sight below the screen. It is what its script shows to be the
  main work of `Process_Tick` and `Process_PostRender` (not timed by itself): up to 5 to 8 ms.
- The screen's texts are dear: a hint on the screen costs some 12 ms a frame.

`tools/vita_profile.py` blamed `void_resolve` with 10 % and `scene_objects` with 9 %. It counts time for whatever next touches the guest's registers, so it only gives
hints. `phases.c` was rewritten: the linker puts the timers in front of the functions (`--wrap`), so nothing is recompiled but one file; `go.txt` puts the player at a place, hands out a
weapon or gives a line to the console. `python tools/vita_busy.py NAME` repeats the street. (On the PC the step `shot` gives black pictures at the moment; cause not looked for.)

## Calls that remember, and the hidden weapon strip (run 42)

- **Calls through pointers** (`RECOMP_RESOLVE_SITE`, `cpu.c`): each place in the code keeps where in `recomp_calls` the entry of its last target is. An entry never changes and the
  place is one word, so both threads may use it at any time. With shooting, 11,000 calls a frame still look their target up; it was up to 84,000. Only the 2,425 functions of `tools/called.txt` have it, those that ran
  while the counts were recorded: with it at all 70,000 places the code grew by 2.7 MB, now by 0.3.
- **The strip of weapons** (`weapon_strip.c`) gets no turn while it waits below the screen. `-ownstrip` leaves it to the game. Pictures with and without are the same.

Old and new took turns every 8 frames in one scene (`do trial 1`, `tools/vita_trial.py`; 60 frames each a round, without the first round after a jump), ms a frame:

| | new | strip as before | calls as before |
|---|---|---|---|
| town street, looking east (2 rounds) | 58.8 | 62.6 | 62.5 |
| town street, looking north (2 rounds) | 72.0 | 75.9 | 77.5 |
| other end of town (3 rounds) | 50.9 | 55.4 | 55.7 |

So about 4 ms each, some 8 together. "Calls as before" is slightly too slow, because the check that fails comes on top. With shooting, rounds differ by 40 ms and
show nothing. Comparing two runs does not work either: the same code gave 58 and 64 ms in the same view.

`vita_build.py` needed 25 GB of memory, a copy of the counts for each of 485 files; fixed.

## What is in view (run 43)

`vita/host/scene_walk.c` does the walk through the tree of the level (984774B0, from 98477CE0 on), which finds the parts of the level and the objects that are in view. The
original looked at an object anew in each room that it is in: 2,100 looks and 5,700 tests against a volume a frame in the street. Now it is remembered within a frame that an object is
seen, or out of view through a zone; a volume's planes are tested four at a time, with the same sums. Mirrors, portals, sky, terrain, see-through objects and lights stay with the
translated code, one at a time (`HOOKS` in `tools/tune.py`).

New and original in turns within one scene (`tools/vita_trial.py NAME 2`, 60 frames each a round, without the first round), ms a frame:

| | new | original |
|---|---|---|
| town street, looking east (4 rounds) | 56.0 | 60.8 |
| town street, looking north (4 rounds) | 64.6 | 69.3 |
| other end of town (5 rounds) | 49.7 | 53.1 |

So 3 to 5 ms. In all these rounds the new one was faster. With shooting there is no clear difference (105 and 107, rounds from 98 to 143). Looking north, the walk still takes 7 ms, and 2.7 ms more go
into 75 records of moving objects (98459420, 35 us each: matrix, box and ball of each one, made anew in each frame).

Checked on the PC (`tools/scene_check.py`): the original does each walk again, and all lists are compared: objects seen, walls, lights, open
zones, further scenes, objects on their way down the tree. Ten levels, 1,800 walks with 61,000 objects, 0 wrong. Left out on purpose, walls were reported as different.

## Records of objects that may move (run 44)

For each object in view that is allowed to move the game makes a record in every frame (98459420: matrix, box, ball, light), some 75 in town. On the PC 95 % of those with a static mesh
(pickups, doors, bottles, windows) came out as in the frame before. `vita/host/drawn_objects.c` takes matrix, box and ball again while place, turn, size, pivot and mesh are the
same. The light is computed each time, since pickups glow. People, and what they carry, are left to the original.

By the clock: 2.7 ms a frame before, 1.3 to 1.7 now. In turns within one scene (`tools/vita_trial.py NAME 3`, 51 rounds in three places, without the very first one) the new way was 1.2 ms faster on
average, and in 38 rounds of 51. Checked with `tools/scene_check.py` in ten levels: 0 wrong of at least 46,000 records taken again.

## Why fights are slow (measured after run 44)

Four fights in the street of `suburbs-3` with a pistol, police coming (`tools/vita_fight.py`, logs `run45m`, `n`, `p`, `q`). The measuring build now also lists the slowest frames one by one (`SLOW`), how
frame times spread (`FRAMES`), searches for actors by radius and by who asked (`NEAR`), and the stack when a frame lasts over 380 ms (`PAUSE`). A mean of 106 to 145 ms a frame, timed, hides three things:

| | how often | cost |
|---|---|---|
| Clean-up of dead actors, `ULevel::CleanupDestroyed` (`983FD680`) | once 128 have died (sparks, marks, shells), every 75 to 150 frames of a fight | 570 ms at once |
| A shot, `DudePlayer.Fire` | each shot | 60 to 200 ms, most of it searches |
| Searches for actors near (`983A7C60`), shots included | 2 to 3 a frame, 7 to 19 in the frame of a shot | 12 to 20 ms a frame on average, 50 to 140 in a shot's frame |

- **The clean-up** goes through every variable of every actor in the level, with several calls through pointers for each reference, to clear those that point to the dead.
- **A search** with a radius of 2,048 takes 12 to 13 ms, with 2,000 about 7.5: it visits 4,000 to 5,000 cells of 256 units and finds some 390 actors, of which the scripts then want only people. A shot tells
  everybody near about the noise and about the hit (`TimedMarker.NotifyControllersStatic`), and each police officer who is told may search as well.
- Next: line checks 10 to 13 ms a frame (60 to 90 of them), scripts 11, putting the log through to the card up to 17 ms once a second on the game's own thread.
- Not the game: stalls of 500 ms in `Viewport::Present` were the pictures taken by the script, one each.

Proposed: (1) the clean-up by hand, with a list of the places of references for each class; (2) searches over one dense list of actors with their places, in the order that the game gives; (3) the log put through
by the watching thread only. All three are done in run 45, see below.

## Dead actors and searches for actors near (run 45)

- **`vita/host/dead_actors.c`** clears references to dead actors by lists of the places where each class keeps them, and looks what is held there up among the dead without touching the objects.
- **`vita/host/near_actors.c`** keeps the actors that can be found by place in one table, with the cells they entered and a number that grows with each entry, which gives the order of the original's answers.
- The log is put through to the card by the watching thread. Writing a line still took some 9 ms on the thread that writes it, five of them every ten seconds, until run 46.

| on the Vita, `run45t` against `run45n` and `run45q` | before | now |
|---|---|---|
| clean-up of dead actors | 566 to 575 ms | 45 to 47 ms |
| search, radius 2,048 | 12 to 14 ms | 0.8 to 0.9 ms |
| searches, a frame on average while shooting | 12 to 20 ms | 0.4 to 1.3 ms |
| `DudePlayer.Fire`, one shot, in the slowest frames | 84 to 169 ms | 26 to 74 ms |
| stretches of 150 frames with at least one shot in ten frames, timed | 114 to 145 ms a frame | 76 to 117 ms |
| frames over 200 ms in those | 11 to 28 | 0 to 3 |

Fights are never the same twice, so the last two rows are only a rough comparison. What a shot costs now is mostly line checks (up to 60 ms in one frame) and scripts.

Checked on the PC in fights: 1,200 searches in `suburbs-3` and `EastMall` gave the same actors in the same order (the other levels made no large searches). In play the clean-up hardly finds a reference, because a dying actor has them taken back at once, so the check also
makes up an object for each class with nothing but dead references in it, and lists with two: original and plan cleared the same 64,000 words in fights in four levels.

**The cause of the crash in run 41** showed up on the way. An actor that leaves the lists looks into the cells that its present size and place give. If those are not the ones it entered, links to it stay, and point
at freed memory once it is dead. The table knows the cells it entered, and the count of links tells whether any are left; they are taken out on the spot, with a line `STALE ... left N links behind`. That
happened three times in about three minutes of timed fighting on the Vita (police), and on the PC to a passer-by and a projector.

## Line checks, the log's stutter and the flash of guns (run 46)

- **`vita/host/line_actors.c`** does by hand the walk through the cells that a line meets, and remembers the box around each static mesh in the level. A line that passes the box by is answered at once; before, a line with extent made a table of all the mesh's triangles first.
- **`sub_984026B0` in `vita/host/line_checks.c`** remembers whether a lamp is in sight of a figure (4,096 answers). A line that was clear or blocked is asked again only when its ends move.
- **The log** is written by the watching thread only (`platform_vita.c`). The game's own thread used to write its lines every ten seconds, and waited each time the card was busy.
- **`vita/host/short_particles.c`** repairs the missing flash at the barrel of a gun, see the head of that file: particles that live shorter than a frame were gone before they were drawn.

| on the Vita, one fight each, `run46t` against `run46u` | before | now |
|---|---|---|
| line checks against static meshes, a frame while shooting | 3.2 to 5.2 ms | 1.4 to 2.1 ms |
| the walk to the actors on a line, with what it asks | 5.2 to 7.6 ms | 2.8 to 3.4 ms |
| lamps in sight, a frame | 3.6 to 9.7 ms | 1.0 to 1.9 ms |
| log lines, in the slow frames that had any | mostly 35 to 65 ms, at most 283 | 0 ms (`run46v`) |

The two fights are not the same fight, so the frame times are only a rough comparison: 91 to 188 ms before, 68 to 167 now. Single checks against a static mesh that the line does come near still take up to 50 ms in one frame.

Checked on the PC in fights in `suburbs-3`, `EastMall`, `parade` and `Industry`: actors on a line, static meshes, lamps, the level's tree and the first actor hit were compared with the original, 0 wrong.

**Long frames in the user's own walk** (measuring build, about two minutes, 40 slow frames): 14 had the log's stutter. The rest are scripts at a shot or a change of weapon (30 to 100 ms; not sounds, which were off then), textures on their way to the screen (`Viewport::Unlock`, 20 to 100 ms), and the clean-up of dead actors (45 ms, once in half a minute or more). Those are still there.

**The game's thread tied to the first processor (run 48)** brought more than the parts above: at the start of `suburbs-3`, without sound, 36 to 38 ms a frame instead of 48 to 51. Before, the system put
the game on the renderer's processor at times. The times in this file from before run 48 are without this and without sound. `SOUND.md` has the table.

## Fewer looks at memory, and numbers in registers (runs 87 to 93, 29 December)

Measured first: a value takes 9 ns from the first cache, 49 from the second, 285 from main memory (a chain of pointers, 444 MHz). Memory aligned to 64 KB or 1 MB, or contiguous, is no faster. So most of
what helps is to touch fewer objects; faster arithmetic gives little.

- **SSE registers in C variables** (`tools/xmm_locals.py`, called by `tools/tune.py`). They lay in the machine's memory: each `movss` was three stores there and a load. 2,747 functions now have variables of
  their own. Only 38 functions read such a register that another one set, and 27 give one back; that is worked out for the whole program.
- **x87 stack** (`tools/runtime_header.py`): a function that gives a number moved all 16 values of the stack. With an empty stack nothing is moved.
- **The interpreter of scripts by hand** (`vita/host/fast_interpreter.c`): 75 operations as C functions that call each other. All else goes through the original. `-ownscripts` turns it off.
- **Objects by room** (`scene_objects.c`): three quarters of the 4,200 objects never move. They are sorted into the rooms of the level once, and looked at only when their room is in view.
- **The lights of an object** and two tests whether something is in view, by hand (`scene_walk.c`).
- **Sound positions** in every third frame, at least ten times a second (`sound_actors.c`).
- **Updates of people and what they carry** (`far_ticks.c`): out of sight every second frame from 10 m on (was: from 30 m), in sight every second frame from 25 m on.

Old and new in turns within one scene (`tools/vita_trial.py NAME 6 7 8 9`, 60 frames each a round, three places in town), ms a frame:

| | gained |
|---|---|
| sound positions (6) | 1.9 to 3.6 |
| updates of people (7) | 0.9 to 3.3 |
| scripts (8) | 3.6 to 5.5 |
| objects by room (9) | 2.8 to 3.7 |

The changes to the translated code cannot take turns within one run. Whole runs, timed build, `tools/vita_busy.py` for run 87 and a similar walk for run 92; people walk at random, so the rows are only roughly the same scene:

| ms a frame | before (run 87) | now |
|---|---|---|
| start of the level | 50 to 55 | 39 to 45 |
| street, quiet, looking north | 71 to 76 | 51 to 54 |
| street, shooting | 78 to 105 | 73 to 80 |

The installed build (run 93), means of 10 s: standing at the start 36 and 39 ms (run 48, with sound: 45 to 49), turning 45 and 47 (53 to 61). Then some eleven minutes of walking, turning, jumping and single shots, muted: 31 to 70 ms,
no fault.

30 frames a second (33 ms) are not reached.

Tried without a gain, and taken out again: a thread that fetches the objects into the shared cache ahead of the game (0 to 0.4 ms), and drawing the texts over the picture from a record in every other frame (0 ms, scripts are
cheap enough now). Fog that ends at 35 m instead of 60 gains 2 to 3 ms and looks much worse, so it stays.

Checked: `difftest.py` had not linked since the first hooks in Core.dll; it runs again. Of 9,500 functions four differ that did not before: two in the unused upper half of a register, two in which of two NaNs is kept. On the PC
(`scene_check.py`) in seven levels (not each check in each): up to 3.4 million script expressions a level, all rooms' lists, lights and view tests against the original, 0 wrong. That check compares expressions that only read; calls and assignments are covered only by
the game running. Changes to what is updated how often (sound, people) are differences to the original by intent.

`-silent` in `args.txt` mutes the console while all sound is still worked out. The measuring tools set it.

## 500 MHz (run 94)

An app may set at most 444 MHz: `scePowerSetArmClockFrequency(500)` is refused (802B0000). The plugin PSVshell 1.1 can, from the kernel. `python tools/vita_clock.py 500` writes its profile for this game only,
`444` removes it; its own menu (SELECT and UP) does the same. It takes effect at the next start or return to the game. The log says every ten seconds at what clock a timed loop really ran (`vita/host/clock.c`), with the battery's charge and temperature.

Both clocks in turns within one run, means of 150 frames, ms a frame:

| | 444 MHz | 500 MHz |
|---|---|---|
| town street, looking north | 48.5 to 50.0 | 44.0 to 50.1 |
| town street, looking east | 46.5 | 39.3 to 40.3 |
| in `police` (the user was playing, not the same view) | 22.6 to 26.9 | 23.8 to 27.8 |

The second street view has one mean at 444 MHz left; after that the user took over. The gain was between nothing and 15 %, as waiting for main memory does not get shorter. Not measured: heat and battery over a longer time, and fights.

## Fights again (runs 96 to 98)

`python tools/vita_fight.py` and the trial `do trial 10`. What made single frames of a fight long, and what was done:

| what | before | now |
|---|---|---|
| clean-up of dead actors, the search for links left behind (`stale_links.c`) | 48 ms | not done: the table in `near_actors.c` knows who has left; only if it is not whole, or still holds one of the dead |
| the same, references in all actors (`dead_actors.c`) | 46 ms | about 15: the other two processors help while the game waits, as this only reads |
| looking for a way to run: 57 checks of a place, `MultiPointCheck` (`line_checks.c`) | 24 ms | under 2 a frame: it asked all 256 possible zones for terrain, now only those that there are |
| the table of a mesh's triangles, for lines with extent (`line_actors.c`) | 45 to 84 ms in the slowest frames | at most 12 (one fight) |
| the script's `RadiusActors`, for a device that hardly any level has (`of_class.c`) | 2.6 ms a call | 0.6 |
| the script's `CollidingActors` (`line_checks.c`, `near_actors.c`) | sorts and returns some 380 things of which it wants the people | only those of the wanted class |
| a stick that rests at zero (`of_class.c`) | told to all scripts each frame, 0.13 ms each time | told once |

In turns within one fight (run 98, 19 rounds of 60 frames each way, all seven together): 66.4 ms a frame on average, as before 69.0; faster in all 19. Two earlier fights with part of the changes: 67.9 against 70.4 and 75.8 against 78.1.
As the turns last 8 frames, this shows the average and not the rare long frames, which the table above is about. The 15 ms are the 60 measured less the 46 of the comparison that the measuring build adds.

Checked on the PC in fights with `LINE_CHECK_CHECK` and `P2_SCENE_CHECK_BUILD`: 0 wrong, but there were few checks of places (some 50 a run). That the three processors find the same references as one alone was
compared on the Vita: four times, the same.

Left over in the slowest frames: a shot itself (30 to 60 ms: scripts of everybody near), and a sound that is loaded when it is first heard (10 to 54 ms).

## Streets: work for the other two cores (runs 101 to 103)

The game's own core limits a street frame: the renderer's core is busy for 26 to 35 ms of 40 to 50, the sound takes 4 of every 23 ms of the third. So work that only reads went over there.

- **Contents made later** (`later.c`). For each draw of a see-through mesh its triangles were sorted by distance, for the ground index lists were put together, and people's vertices were moved with their bones. The game now
  notes only what that takes (eye, bones, lists). The third core begins at once, the renderer does what nobody has begun when it needs it, and the game does the rest before it waits.
- **Which objects are wanted** (`scene_objects.c`, `helpers.c`): the thousand objects that may move are asked by all three cores, 64 numbers at a time.
- **The ground's parts** (`ground_parts` in `scene_walk.c`): 16 in a row are tested by one box around them first. There are 1,024, of which some 60 to 70 are in view.

Old and new in turns within one scene, ms a frame gained (60 frames each way a round, two runs):

| | start | street, east | street, north | other end of town |
|---|---|---|---|---|
| contents made later | -0.7 to 0.6 | 1.2 to 1.4 | -0.5 to 3.1 | -0.3 to 0.1 |
| objects by all cores | 0.9 to 1.4 | 0.9 to 1.8 | 0.6 to 1.2 | 0.7 to 1.5 |

The ground's test had no turns of its own. In the profile the tests took 0.9 ms before it. Whole runs: standing at the start 40 to 42 ms in the first half minute (42 to 44 in runs 98, 100 and 101), then 36 to 37 (run 101: 38 to 39); street looking east 40 to 41 (run 101: 43 to 45).
Run 102 was 5 ms slower than the others at the start and in the street, old and new way alike, and as fast as the others at the end; why is not known.

A first version left all contents to the renderer's core. It gained 1 to 4 ms in the street and lost 1 elsewhere: that work comes last in a frame, and the game waited for it.

Checked on the PC (`scene_check.py`, now with `--draw`, since without it nothing is given to the renderer) in four levels, not each check in each: 73,000 contents, 2.7 million objects and 150 views of the ground against the
original, 0 wrong. The check of the walk reports a difference in the third walk of `suburbs-3` and `suburbs-1`; it did so on 27 December already.

30 frames a second (33 ms) are still not reached.

## Updates of objects (run 105)

In the street the updates took 8.2 of 47 ms (profile of run 101). Most of that was looking at objects only to find that nothing is to be done, and three questions asked again and again:

- **Objects whose turn is later are not touched** (`far_ticks.c`). When a far thing had its turn, the frame of the next one is known; until then only a note by its place in the
  level's list is read. Objects that never get an update are looked at every 16th frame. An object whose things ask whether it had its turn is looked at in every frame, as before.
- **Fewer turns for what nobody sees.** Things and particles out of sight get theirs only every so many frames (at most every fourth) from 10 m on; it was every second one up to 30 m, and
  particles had one in every frame. They are given the time of the frames in between.
- **The level's list** is put together only after somebody died, not in every frame (`dead_actors.c`).
- **The rooms that a box is in**, **the volume that a place is in** and **the animation of a name** are answered by hand (`fast_updates.c`). The volumes are looked at anew after 500 questions, so
  one that moves or changes its rank is known that much later.

Old and new took turns every 8 frames in one scene (`do trial 13`, 60 frames each a round), ms a frame:

| place in `suburbs-3` | new | as before |
| --- | --- | --- |
| start | 36.3, 35.7 | 37.4, 37.2 |
| street east | 39.7, 39.0 | 41.6, 42.0 |
| street north | 51.8 | 55.8 |
| C0 | 42.3, 40.3 | 44.8, 41.9 |
| a fight, 18 rounds | 67.0 | 70.4 |

In the fight 16 of the 18 rounds were faster. 30 frames a second are not reached in these places. What is left in a fight, from four timed fights: the picture on
top (`AWWrapHUD.PostRender`) 6.2 ms, particles 3.6 ms, `DudePlayer.Fire` 2.7 ms on average and 15 to 80 ms in the frame of a shot.

The check build compared the answers with the original in `suburbs-3`, `parade`, `EastMall` and `suburbs-1`, with fights in the first three: none wrong. With `FAR_TICKS_CHECK` the objects
were given all of their time; in `EastMall` one was once 0.17 s off, which happens with the old rules as well. Not measured: how much each part of this brings alone.

## Shots (runs 107 to 111)

The measuring build writes the frame of a shot as a tree of scripts and engine functions (`SHOT` lines, `phases.c`). In run 107 `DudePlayer.Fire` took 24 ms on average (101 shots in
`suburbs-3`), and 27 to 76 ms in the slowest of each report. Two things were cut:

- **Sounds heard for the first time** were read from the card while the game waited, 6 to 12 ms each. Now only the head of the file and what follows the samples are read at once; a thread on the
  third core reads the samples in pieces of 16 KB, and the sound begins when they are there (`sound_later.c`, `files.c`). A sound that is only asked for its length is not kept. What is left
  for the game was 4 to 6 ms, once 17 ms, for the sounds in the slowest shots. The thread took some 10 to 30 ms a sound, once 271 ms: that sound came as much later.
- **The search for zombies** (`ZombiePerimeterCheck`), done by everybody who hears a shot, looked along a line to each person near, about 2.2 ms each for 3 to 7 people a shot. Now only zombies are looked at,
  and if there are none, the next one who asks in the same frame gets the same answer (`shots.c`): about 0.4 ms each.

In run 110 `DudePlayer.Fire` took 18 ms on average (91 shots), and 23 to 59 ms in the slowest. These are different fights, so the numbers of single shots cannot be compared. With the
old and new way in turns every 8 frames (`do trial 14`, run 108, before the pieces of 16 KB) whole frames of a fight took 59.5 instead of 60.6 ms; 18 of 21 rounds were faster.

The highest peaks were still there: a shot that kills took 60 to 85 ms (see the next section). `P2Pawn.Died` was 65 ms of one in run 109: half of it the weapons and things that fall
(`P2GameInfo.DiscardInventory`), half `AWPerson.PlayDying`. `RecognizeAttacker.AskWhereAttackerIs` takes 3 to 4 ms.

The check build compared 141 sounds with what is in the files and looked for samples that were never read, and asked for zombies some 1200 times, 710 of them with zombies there, in fights in `suburbs-3`,
`EastMall` and `parade`: none wrong. Not measured: levels other than `suburbs-3` on the console, and how a late sound seems to the ear.

## Deaths (runs 112 to 121)

`P2Pawn.Died`, the script of every death, took 64 ms in the measured shots that killed: 29 ms for what falls (`P2GameInfo.DiscardInventory`), 13 ms to make the body limp, 16 ms for the first
moment of the state `Dying`. Three things were cut:

- **Taking an actor out of the level** (`ULevel::DestroyActor`, 12 for a death) looked through all actors for those that belong to it or touch it, about 2 ms each. Now the search is
  written by hand and reads ahead (`destroy_search` in `shots.c`): 0.6 to 0.7 ms each.
- **People around a dead one**: the script looks along a line to each person near, and then does something only for the player, for people who watch for violence and for those the dead one led. Only
  they are looked at now (`people_who_matter` in `shots.c`): 3 lines instead of 24.
- **The boxes of a limp body** (`fast_ragdoll.c`): Karma keeps the ends of all boxes sorted on three axes, and each of the 12 new ones walked from the far end past all others. A new box now looks once
  through the list of all boxes, and goes straight to its place. Boxes next to one that is inside out (some levels have a few) still walk. 6.4 ms for a body became 4.6. The same walk written by hand
  gained only half a millisecond: it waits for memory at every step.

`do kill` lets the nearest person die through the script, as from the player's shot. In run 120 it did so every 1.5 seconds in a street of `suburbs-3`, with the old and new way in turns every 8 frames
(`do trial 14`):

| | Deaths | Mean | Longest |
|---|---|---|---|
| as before | 24 | 53.8 ms | 70.1 ms |
| new | 20 | 32.8 ms | 38.0 ms |

In run 121, only the new way, one of 10 took 40.5 ms. That one was 10.5 ms for what falls, 10.6 ms for the body and 10.5 ms for the state `Dying`; nothing big is left in any of them. The measuring build's own clocks
are in these numbers. The rest of the frame comes on top, and for a shot also the shot itself, so a kill is still seen as one long frame. Not measured: other levels on the console, and explosions that kill several at once.

The check build repeated the work after the original in 118 deaths in `suburbs-3`, `suburbs-1`, `EastMall`, `industry`, `Police` and `parade` (one death there): people kept, actors found and the state of all boxes were the same every time,
the boxes for some 2800 new shapes.

## Icons and numbers over the scene (runs 130 to 132)

`do hud 1` adds up the calls of `AWWrapHUD.PostRender` as a tree (`HUD` lines, `phases.c`). In a street of `suburbs-3` with the pistol, run 130, it took 5.0 ms a frame: 1.3 ms the weapon in hand, 2.9 ms
`P2HUD.DrawHUD` for about a dozen small pictures, 0.25 ms a console command whose answer nothing uses. Nearly all of `DrawHUD` is the interpreter of scripts, not drawing.

`hud_again.c` keeps the pictures that the script draws. When it draws the same twice in a row, the next three frames draw what was kept, and the script runs in the fourth. Health, armor, weapon, ammunition, the chosen
thing and its amount, messages and hints are looked at in every frame, and the script runs at once when one of them is new. The size of the beating heart is worked out in every frame. The rest, as the badge of the wanted level,
can be on the screen three frames later. The console command is passed over.

| ms a frame, measuring build | before (run 130) | now (run 132) |
|---|---|---|
| `AWWrapHUD.PostRender` | 5.0 | 3.3 |
| - of it `P2HUD.DrawHUD` | 2.9 | 1.2 |

The two runs held different pistols, one and a pair. In turns within one run (`do trial 15`) whole frames of 51 to 70 ms showed little of it: 9 of 14 rounds were faster, half of all rounds by about 0.5 ms or more; the rounds differ
among themselves by more than the gain. Not measured: indoors, where a frame is shorter.

The check build lets the script run and compares, some 1500 times in `suburbs-3`, `EastMall` and `Police`, with shots and deaths: 26 times other pictures, mostly the badge sliding in; the heart was at most
0.00006 of a pixel off, and the canvas was left in the same state every time.

## What lighter settings gain (run 141, 30 December)

`do survey 1` (`survey.c`, measuring build) lets settings take turns every 100 frames in one running scene, and leaves out the first 20 frames of each. `suburbs-3`, the clocks of single functions off, mean frame in ms: two quiet views of a street with
3 rounds each, and a fight with the pistol with 12 rounds. In brackets how many rounds were faster than the present settings in the same round.

| setting | view 1 | view 2 | fight |
|---|---|---|---|
| as now: fog ends at 60 m, 8 passers-by; 46 people awake | 47.8 | 36.7 | 57.5 |
| no passers-by (`SliderPawnGoal=0`), 38 awake | 46.1 (3 of 3) | 35.5 (3) | 55.6 (6 of 12) |
| only the 20 nearest people awake | 45.5 (3) | 34.1 (3) | 55.5 (7) |
| only the 10 nearest people awake | 43.1 (3) | 32.7 (3) | 51.6 (10) |
| fog ends at 40 m | 46.0 (2) | 33.9 (3) | 54.9 (7) |
| fog ends at 30 m | 41.7 (3) | 32.8 (3) | 50.1 (12) |
| fog ends at 30 m, no passers-by | 38.9 (3) | 32.2 (3) | 48.5 (11) |

The setting for passers-by is only about 8 of the 46 people who are awake there; the level places the others itself. The rows with the nearest people are not a setting of the game: they show what a limit written for this port could gain, and what
it would do to errands and to people who are needed far away was not looked at. In fights single rounds of one setting differ by up to 20 ms, so differences of 2 ms there mean little. The fog of 30 m gains more here than was measured for 35 m
before (2 to 3 ms, see above). Not measured: other levels, indoors, and a sniper's view.

The last row is the default since 30 December (`GeneralFogEnd=2400`, `GeneralFogStart=360`, `SliderPawnGoal=0`), in the test runs on the PC and on the Vita. `suburbs-3`, `EastMall` and `industry` start with it on the PC without a fault, with
38, 21 and 8 people awake. A level takes the values when it starts. A saved game keeps the fog and the people it was saved with until the next level; the fog of the player's zone also changes when a sniper's rifle is put away, and all of it when
the slider of the Performance menu is moved. That slider begins at 40 m, so the menu can not set 30 m again. With a sniper's rifle in the hands the game uses its other fog, 100 m, as before.
To repeat the survey with passers-by, set `SliderPawnGoal=8` first.

While the settings take turns the game must not wake others to have its 8 again; in run 140 it did, and the street filled up from 46 to 64 people.

## Rooms of a box, and resources counted for nobody (runs 144 and 145, 30 December)

With the fog at 30 m a frame of the fight with the pistol in `suburbs-3` still took 52 to 62 ms (run 144, measuring build). Two parts of it are smaller now:

- **In which rooms of the level a box is** (`UModel::BoxLeaves`). The engine asks this for each thing that moved, and a cloud of particles moves all the time. A node of the level's tree has 144 bytes, and the question needs three
  lines of the cache from it. `fast_updates.c` keeps a second tree with one line a node, without the branches that lead to no room: 3766 of 5489 nodes, 171 KB in `suburbs-3`.
- **Counting the resources in use.** At the end of each frame the renderer walked over every texture and mesh that it ever loaded, to count for a debug page which were used. The walk is left out (`resources_counted` in `second_core.c`).

Both together against the way before, in turns of 8 frames within one run (`do trial 16`), mean frame in ms:

| `suburbs-3` | before | now | rounds that were faster |
|---|---|---|---|
| quiet street | 30.9 | 29.7 | 5 of 5 |
| fight with the pistol | 59.0 | 56.5 | 7 of 7 |

The check build asks the original for the rooms too: no different answer in 39,500 questions in `suburbs-3`, 36,000 in `EastMall` and 7,500 in `parade`, with fights in all three. The resources were not compared, as the count goes only to the debug
page; the levels ran without a fault. Not measured: the two parts one by one, and other levels on the Vita.

What is left of a fight frame is spread thin. The largest parts (run 145): the scene's own work 8 ms, scripts of the update 4.5, the loop over some 275 things that tick 3.3, the list of objects 2.9, pictures and numbers over the scene 2.2, the sound's
update 2.1, poses 1.9, terrain 1.7. Karma, the engine's physics, is only 0.5. A shot adds 13 to 27 ms to its frame (run 144).

## The update of the sound (runs 147 to 149, 30 December)

`UALAudioSubsystem::Update` runs in every third frame, or ten times a second. It goes over all objects of the level, some 4,200 in `suburbs-3`, for those that
have a sound of their own, and then over the voices. `sound_update.c` does both loops. The third processor looks for the objects that sound while the
game's updates run, so an object that gets its sound within that frame is heard one update later. The voices stay on the game's thread, written by hand.
Music and voices that fade are left to the original.

On the PC the original did each voice again and the records and the mixer's numbers were compared bit by bit: 21,400 voices in fights in `suburbs-3`, `EastMall`
and `parade`, with one change of level and one loaded save, none different. In 100 updates of each level no room was missed and no object was late; the PC looks for
the objects at once, not beside the game, so what the third processor misses was not counted.

On the Vita in `suburbs-3` (run 149), both ways took turns every 8 frames, and the update itself was timed. Rows with 50 updates each, or nearly:

| | new | as before |
| --- | --- | --- |
| quiet street, 2 rows | 4.3, 4.4 ms | 6.4, 6.3 ms |
| shooting, hunted by the police, 7 rows, mean | 6.6 ms | 7.6 ms |

The new way was faster in both quiet rows and in 6 of the 7 others. Over all frames that is 0.7 ms a frame in the quiet street and 0.3 ms in the fight. The time of whole
frames shows the first only weakly (0.4 ms on average, 4 of 5 rounds) and the second not at all: single rounds of the fight differ by up to 11 ms either way. The player
looked at the sky in that fight, so its frame times say nothing about a usual one. The fight of run 148 is not used, because a car blew up next to the player.

Fetching the memory of objects ahead with the third processor (run 147) gave nothing that could be measured, and was taken out again.

## Icons and numbers in a fight (run 152, 30 December)

`hud_again.c` kept the pictures only when two frames in a row were the same, but the red edges after a hit fade in every frame, so the script ran each time while they
showed. Their color is now worked out by hand from the time that is left. The bar in the badge of the wanted level may lag behind by up to three frames, as the badge did already.

The check build compared with the script in `suburbs-3`, `EastMall` and `Police`. Nobody hits the player in the PC tests, so the step `hurt` of `scenario.c` sets the times of the edges and the wanted
level: 1,527 edges, none in another color. The bar was up to 22 pixels off for those frames, when the level jumped.

On the Vita in `suburbs-3`, hunted by the police, both ways took turns (`do trial 18`), and `P2HUD.DrawHUD` itself was timed: 1.4 ms a frame instead of 2.2, faster in 8 of 8 rounds. The kept pictures were
drawn in 60 to 75 % of the frames instead of 37 to 65 %. In whole frames of 43 to 59 ms the gain does not show. Without a fight nothing changed: 1.0 ms.

What is left of `AWWrapHUD.PostRender`, 2.8 ms in the quiet street and 3 to 4 ms in the fight, with the tree's own clock in it: the weapon in hand 1.3 to 1.9 ms, which moves in every frame, `DrawHUD`, and some 0.3 ms of small scripts.

## Finding a way past a wrecked car (runs 154 to 157, 30 December)

The longest frame in play that the logs of runs 145 to 152 show, 1,174 ms in run 148, came when a car blew up near the player: 988 ms of it went into 882 checks of static meshes. A person who
looks for a way past the wreck tries some 500 small moves in one frame, and each asks whether a box of the person's size meets the wreck's triangles.

For an actor that is not `bStatic` the engine keeps none of the triangles it has turned into the world, since the actor could have moved. It made each one again for every check, and its corners twice.
`mesh_checks.c` now does the walk through the mesh and the test of a triangle by hand, and keeps the triangles of the last 8 such actors for as long as their matrix stays the same.

The check build did both on the same question and compared hit, time, direction, triangle and material: 136,000 checks around every static mesh of `suburbs-3`, `EastMall` and `Police` that stops the player,
half of those that can move turned a little in between, and 45,500 in a fight next to cars blown up in `suburbs-3`. None were different.

On the Vita in `suburbs-3`, the time of one check:

| | new | as before |
| --- | --- | --- |
| 701 meshes that stay, 32 checks each (run 154, earlier version) | 0.20 ms, dearest mesh 2.3 | 0.50 ms, dearest 5.8 |
| 294 meshes that can move, 32 checks each (run 154, earlier version) | 0.53 ms, dearest 3.2 | 3.27 ms, dearest 18.3 |
| in a fight next to a wreck, only the walk (run 156) | 0.19 to 0.31 ms, at most 1.7 | 1.4 to 1.9 ms, at most 6.3 |

Whole frames, both ways in turns of 8 frames within one run (`do trial 19`):

| Fight, hunted by the police | new | as before | faster in |
| --- | --- | --- | --- |
| next to a wreck | 56.6 ms | 71.2 ms | 10 of 10 rounds |
| at another place | 57.0 ms | 59.8 ms | 7 of 8 rounds |

The earlier version emptied the engine's table each time a moving actor was checked, by thin lines too, and in 4 of 4 rounds its frames were longer than the original's, by 2 to 11 ms. That was not looked into further; the final
version does not touch the table's marks.

Not measured: the frame of 1.2 s itself, which did not come again. At the new cost of a check its 988 ms would be about 200 ms or less, so it can still be felt.

Of the other long frames in these logs, those with 500 ms in `Viewport::Present` come about as often as the tests take pictures (4, 7 and 12 pictures, 3, 9 and 13 such frames), and the clean-up of dead
actors with 57 ms is mostly the measuring build, which does it a second time to compare. Real ones that are left: a weapon used for the first time (79 ms, 54 of them for the heads of five sounds) and textures on
their way to the screen (`Viewport::Unlock`, 33 ms, once 128).

## The heads of sounds, read ahead (runs 158 to 165, 30 December)

What was left of a sound heard for the first time were the requests for its head and for what follows the samples, up to three for each sound. A weapon used for the first time has several such sounds in one
frame: 54 ms for five of them in run 154, 20 to 27 ms for three or four in run 156.

After a level has been loaded the game's thread now goes through the engine's objects, 2,000 in each picture, and writes down the sounds that were not read yet. The thread on the third core that reads samples
gets their heads and ends when it has nothing else to do, and rests 2 ms after each (`sound_heads.c`). A sound whose rest is below 12 KB is read whole. When the game asks for a head that is there, it is
copied. What people say is left out: that is some 4,500 of the 4,934 sounds in `suburbs-3`, and they come one at a time.

On the PC it was 442 sounds and 585 KB in `suburbs-3`, 397 and 541 KB in `Police`, 380 and 500 KB in `EastMall`, 375 and 477 KB in `parade`. The check build compared what the game got from there with the files, in fights with
several weapons in these four levels and across a change from `suburbs-3` to `EastMall`: none wrong. The samples that come later were compared too: none wrong.

On the Vita (run 158, `suburbs-3`) all 444 heads, 600 KB, were there 1.7 s after the reading began. The search through 83,000 objects took 37 ms, spread over some 40 pictures.

A gain in frame time is not shown. In runs 158 (new) and 158o (`do oldheads`) five weapons were given and fired, but few new sounds came up: the slowest shot took 55 ms in the one and 51 ms in the other,
and both read about 8 ms from the card in it. Which sound that was, and why its head was not there, was not looked into. In the fights of runs 159 to 165 some 100 pieces of a run came from the heads and some 150 were still
read from the card. What people say is among the latter, as it is left out on purpose; how much of them it is was not counted.

## Tracers, and what did not help (runs 159 to 165, 30 December)

The same view of the street in `suburbs-3`, without a fight and in one, with all parts timed (run 160): 40 and 59 ms, although the fight was out of sight. The 19 ms are spread over some thirty parts. The largest was
`AActor::UpdateRenderData`, 0.5 ms before and 4.0 in the fight.

**Tracers.** Most of that was `BulletTracer`: its box reaches from the gun to where the bullet went, through up to 750 rooms of the level, and one search for them took 2.5 ms. Clouds of particles whose box measures more than 50 m
(the three sides together) now get no rooms, and the engine takes them down the level's tree when it draws, as it does with every object that is in no room. For all others, a room that was found already is
recognized by a mark and no longer by a search through the list (`fast_updates.c`).

In turns of 8 frames within one fight (`do trial 20`, run 165, 8 rounds of 60 frames each way): 60.0 ms a frame instead of 62.7, faster in all 8. The check build asked the original too, some 85,000 times in fights in `suburbs-3`, `EastMall`,
`parade` and `Police`: no other answer. Tracers were not compared, as they have no rooms on purpose, and whether they look the same was not checked in pictures.

**Tried and taken out again:**

- **People and what they carry, every second frame** while frames take longer than 34 ms, in sight too (run 159). 0.5 to 1 ms in the fight, less than the rounds differ among themselves, and people would move less smoothly.
- **Rooms kept** while an actor stays in a somewhat larger box (runs 161 and 162). The lists were right, but the walk through the level's tree took 19 ms instead of 7, even without a fight.
- **24 voices instead of 64** (`Channels`, run 162). All of them are in use in either case. An update of the sound took 7.6 ms instead of 8.1, in every third frame; the mixer on the third core 1.9 instead of 4.9 of every 23 ms.

Also looked at: the view ends at the fog already, at 30 m, so nothing behind it is walked through. The walk through the tree takes 5 to 7 ms in the street for some 300 to 900 nodes and 500 to 1,300 walls.
A fight is still at 55 to 65 ms.

## Saving a game

The engine writes 16 MB, 4 KB at a time. `files.c` puts the pieces together to 256 KB: about 60 writes instead of 4000, and the autosave at the start of a day went
from about 50 s to 27 s. What is left is mostly the processor's work in Core's SavePackage, which goes through all objects three times. The recorded runs that
decide what is compiled for speed (`tools/record.py`) should include a save.

`fast_save.c` (runs 52 to 54) shortens that in two ways. The bytes, about 1.5 million small pieces and 1.8 million packed numbers, go straight into the
file's buffer. Of 3.8 million properties, the two thirds that have the same bytes as the default are passed over with a list per class. The autosave at
the start of `suburbs-3` on the Vita, from marks put between the parts for the measurement:

| Part | before (two starts) | with both (one start) |
| --- | --- | --- |
| names and objects | 5.1, 5.1 s | 3.8 s |
| what they refer to | 5.0, 5.1 s | 3.7 s |
| writing | 11.1, 11.3 s | 8.4 s |
| whole | 22.4, 22.8 s | 17.1 s |

The finished version took 17.0 to 17.2 s in four starts, two of them with the measuring build (the log has a line `save: N ms`). With the file's buffer alone it was 19.6 s, one start.

The check build (`P2_SCENE_CHECK_BUILD`) lets the original write each piece and number again and compares each property that is passed over: none wrong
in `suburbs-3`, `Hospital`, `ToraBora` and `library1` (5.0 million pieces, 8.8 million numbers, 8.5 million properties). A save written on the Vita was loaded there and on the PC; there the versions before and
after this change had the same 1750 actors from it.

**The card beside the game (run 56).** The card needs 3.4 to 3.5 s for the 15.8 MB. `files.c` now gives each full buffer of 256 KB to a second thread, and the game
goes on with another one. Same place, four starts, both ways taking turns:

| | save | the game waited for the card |
| --- | --- | --- |
| the game writes | 17.1, 17.1 s | 3.4, 3.4 s |
| the thread writes | 15.3, 15.3 s | 1.6, 1.6 s |

The rest of the wait comes when the engine fills buffers faster than the card empties them. So a save gets 4 MB more of them (run 58), which go back when it
ends; without that memory it goes on with the two. Two starts each, taking turns:

| more buffers | save | the game waited for the card |
| --- | --- | --- |
| none | 15.3, 15.3 s | 1.7, 1.6 s |
| 4 MB | 14.3, 14.4 s | 0.6, 0.6 s |
| 8 MB | 14.3, 14.3 s | 0.6, 0.6 s |

The two buffers that are always there take 512 KB. When a
write fails, the game hears of it some writes later, at the latest when it closes the file. On the PC, with a card made to be full at 4 MB or in the last piece, the
game ended itself, as it does without the thread; after a failure in the last piece the old save was still there. The build with two buffers took 14.9 s in one more start (run 57).

## Faults found by playing every level (after run 36)

`ready_shaders.py collect` was the first run through all levels. Three did not get through:

- **Light maps on the second core** (`MilitaryBase`, `TrainingCamp3`; about every second start). When the renderer first asks for a light map, the engine puts it
  together in the frame's memory (9883F5E0), where the game's thread keeps its lists at the same time. `98B81F40` now runs in the game's
  thread when its light map is new or changed. Found by write-protecting that memory and letting only the game's thread through; all levels
  were then played with this trap, and nothing else came up.
- **The touch buttons during a change of level** (since run 33): `corners_draw` looked for the player of a level that was gone already.
  `far_ticks_forget()` is called before the old level goes.
- **`LowerParadise3`**: the engine ends itself after a million steps of scripts in one frame, and starting this level takes more when all of its people
  are there. The command line now has the engine's own `-norunaway`.

## Faults found by playing (run 41)

- **`TRAP 82102AE0` after 23 minutes** (`build/console/crash_run41_20261227.txt`): a timer's script asked who is near (`AActor::execCollidingActors`), and the search gave an actor that had been freed. Actors are
  freed between frames, so it must have stayed in the lists of `FCollisionHash` when it was deleted: leaving, an actor looks into the cells of its present size and place. This is a conclusion from the
  code; it could not be made to happen again. `stale_links.c` takes deleted actors out of the lists before they are freed and writes a line `STALE` with the kind of actor. No such line has come up yet.
- **Half letters in the weapon strip**: `clipped_text.c`. The engine compares the height of a letter in its font with the box, not the height on the screen. Seen on the PC test too.

## Two larger steps looked into and not taken (30 December)

**Drawing at the same time as the next update.** `python tools/touch_record.py --scene` records on the PC which words of memory the drawing of the camera's view reads or writes and the next update then
writes or reads. In `EastMall`, 7 pictures of a fight: some 360 pairs of functions outside the objects of the level, about 4,000 words a picture, and fields of the objects themselves (flags in 114 classes, places, rooms,
boxes of particles). Among them are the engine's allocator, lists that both sides fill, and scripts that run while drawing. That is not a handful of things to copy, so the view is not drawn beside the update.
`suburbs-3` was recorded too, but did not get to the end within 28 minutes. The recorder does not see copies of structures that clang makes without memcpy.

**Objects behind walls.** The PC test's step `shot` now says how many draws lie wholly behind what else is in the picture (lines `HIDDEN`, `vita/tests/soft3d.c`). With the level's own solid surfaces as cover alone, in three views of a fight
each: 66 % of the draws with a place of their own in `suburbs-3`, 51 % in `parade`, 32 % in `EastMall`, 10 % in `Police`.

So the walls that `scene_walk.c` finds and a coarse ground were drawn into a picture of 160 x 90 distances ahead of the objects, and an object whose box lay behind it was passed over. Pictures of the paused game with and without
it were the same in 11 views of the four levels, but for the moving water in two of `EastMall`. On the Vita (run 166, `suburbs-3`, both ways in turns in one fight, 9 rounds of 60 frames each): 62.2 ms a frame instead of 54.8, slower in all 9.
The cover took 7.6 ms, for some 390 walls and the ground, and passing over 24 of 58 objects saved nothing that could be measured. So the cover on another core would not have helped either, and it was taken out again.
In that view the hidden objects are mostly small meshes that never move. Whether it would pay where many people stand behind a wall was not measured.

## The fog at 25 m, and sounds out of range (runs 168 to 172, 30 December)

**Fog.** `do survey 1` with other settings, in turns in one scene of `suburbs-3`, measuring build, clocks of single functions off. Mean frame in ms; in brackets how many rounds were faster than the fog at 30 m in the same round.

| setting | quiet street, two views, 8 rounds | fight with the pistol, 17 rounds |
|---|---|---|
| fog ends at 30 m, the default until now | 35.5 | 49.2 |
| fog ends at 25 m | 32.8 (8) | 45.6 (15) |
| fog ends at 20 m | 31.9 (7) | 43.5 (16) |
| fog at 30 m, only the 10 nearest people awake | 32.8 (7) | 43.9 (14) |

In an earlier run (169, 3 quiet rounds and 9 in a fight) the fog at 20 m together with the 10 nearest people took 29.1 and 39.7 ms, against 38.2 and 51.2 with neither.

The default is now 25 m (`GeneralFogEnd=2000`, `GeneralFogStart=300`). In a picture of the street it hardly differs from 30 m, while 20 m hides the end of the street. People beyond the nearest 10 are not left out: they would vanish
within the player's sight. Not measured: other levels, and indoors.

**People behind the fog.** 23 of the 38 people awake in that street stand behind the end of the fog. A rule that puts them aside in the game's own way (`GoIntoSliderStasis`) found nobody in `suburbs-3`, `EastMall` and `Police` on the PC:
most of them sleep already by the game's own rule for those who are not seen, and the others have a name of their own, by which a level can call them. It was taken out again.

**Sounds out of range.** For each constant sound of a place that does not play, the game first asked whether walls are in between, and only then whether it is near enough. Walls make the radius smaller by 0.85 to the power of a square, never larger,
so `sound_actors.c` looks at the distance first. The check build asked the original as well: 85,000 sounds in `suburbs-3`, `EastMall` and `parade`, 43,000 out of range, none of them wrong. On the Vita (`do trial 21`, fight in `suburbs-3`) an update of the sound
took about 8.3 ms instead of 8.9, in every third frame, so 0.2 ms a frame. Whole frames were faster in 7 of 10 rounds, which is too little to tell.
Of the rest of such an update, some 2 ms go into starting sounds and 2 into the voices that play.

## A renderer of our own beside the game: the test (runs 174 to 176, 30 December)

The original drawing cannot run beside the update, as both use the same objects. A renderer of our own could: it would read a copy that the game's thread makes, and draw it on the second core
while the next update runs. The picture would then be one frame behind the game. The test asks whether that is worth building. All numbers are from `suburbs-3` on the Vita, fog at 25 m,
clocks of single functions off, old and new in turns of 8 frames.

**What the game's thread still needs** without the scene (`do trial 22`, run 174). HUD, menus and the weapon's part of them stay, and what was last on the screen is noted as drawn all the same,
as the game updates less often what nobody sees.

| | quiet street, 8 rounds | fight with the pistol, 15 rounds |
|---|---|---|
| as now | 34.0 ms (32.8 to 34.9) | 46.1 ms (40.1 to 54.9) |
| without the scene | 15.6 ms (15.4 to 16.1) | 27.1 ms (22.3 to 35.0) |

**With the fixed world drawn on the second core** at the same time (`do trial 23`, `vita/host/world_test.c`, builds with `P2_PHASES=1 P2_WORLD=1`):

| | quiet street | fight with the pistol |
|---|---|---|
| run 175, as now and with the test | 33.8 and 16.2 ms, 5 rounds | 45.7 and 25.6 ms, 10 rounds |

Run 176 stood here as a second measurement of the same. It was not: its log says that there was no memory for the lists, so nothing of the world was drawn, and its 16.3 and 26.2 ms are those of
a game without the scene but with the copy.

- The second core needs 1.1 ms to pick what is in view and 3.3 ms to draw it (run 175): 466 draws, 72,500 triangles. The longest frame took 4.7 ms. The game's thread waited 0.01 ms for it.
- The copy of 46 things and of memory as large as the bones of five people takes 0.25 to 0.28 ms (run 176; in run 175 the compiler had left the copy out).
- Memory: 8.1 MB for the lists, which have much room to spare, and 1.2 MB for indices. The vertices are the ones that the game has loaded anyway, so nothing had to be merged.
- The pieces come from the first frame after a load, in which the engine draws the whole level in six directions: 31,341 draws, 5,406 different pieces. Collecting them took 0.5 s.

On the PC the test's picture of the start of `suburbs-3` was laid beside the game's: shapes, places and light agree. **What the numbers leave out:**

- Sky, people, objects that move, particles, marks on walls, moving textures. On the second core they come on top of the 4.6 ms, beside the 5 to 10 ms that HUD and weapon take there.
- Many textures were not loaded when the pieces were collected, so the engine's checked stand-in was drawn. With the real ones there are more changes of texture.
- The poses of people, about 1.6 ms a frame in the fight, were not made while the scene was out. They may have to stay on the game's thread.
- With the clocks on, the update itself was 2.9 ms shorter without the scene in the fight. Why was not looked into; some of that may come back.
- Whether the original drawing changes anything else that the game needs, beyond the time of the last drawing, was not searched for systematically. Bones for hits and for things in hands are the first to check.
- Other levels, and frames with a shot, whose extra time is spent in the update.

## The renderer of our own: textures, sky, and the order of the picture (runs 178 to 185, 30 December)

The world is now drawn as the game draws it, with these parts in `vita/host/world_test.c` (still only in builds with `P2_PHASES=1 P2_WORLD=1`):

- **Textures.** While the engine shows the whole level it replaces all materials by a plain one. That is turned off for this one frame. A texture that is not loaded yet gets a stand-in, and the real
  one is loaded when a piece with it comes into view.
- **Fog.** Layers that add light or darken have a fog color of their own, black or grey, which has to stay. Only the level's color, start and end are replaced.
- **Sky.** It is a small room elsewhere in the level, drawn first, from the place of its `SkyZoneInfo` with the camera's rotation.
- **Walls that are never drawn** (windows to the sky, invisible ones). The frame that shows the whole level draws them like others. They are found by comparing triangles with the planes of such surfaces.
- **Large walls.** The engine keeps all walls with one material and light map as one section. They are cut into blocks of 30 m; blocks in view that lie one behind the other are drawn as one.
- **The order.** The game shows a picture only when the next `UGameEngine::Draw` begins. With the world from here in it, the picture is shown at the end of `Draw`: the world, then weapon and HUD, then the screen.

On the PC, at the start of `suburbs-3`, 6.3 % of the pixels differ from the game's picture by more than 8 of 255, 2.4 % by more than 40. The HUD, which the test's picture lacks there, is part of that.

`do trial 23` on the Vita, `suburbs-3`, turns of 8 frames, averages of the rounds. In runs 181 and 182 the world was painted over HUD and weapon, which was wrong to look at.

| run | quiet street (5 rounds), as now and new | fight with the pistol (10 rounds), as now and new | second core, picking and drawing | draws |
|---|---|---|---|---|
| 181 | 33.7 and 19.0 ms | 44.1 and 26.8 ms | 3.4 + 9.0 ms | 1,009 |
| 182, pieces in drawing order, neighbors joined | 33.3 and 17.3 ms | 43.2 and 25.4 ms | 2.1 + 8.1 ms | 552 |
| 185, the right order | 34.3 and 17.8 ms | 43.7 and 26.3 ms (24.2 to 32.3) | 2.1 + 8.2 ms | 552 |

Real materials cost: the test with stand-ins needed 4.4 ms on the second core for 52 looks, now it is 10.3 ms for 248. The numbers of the new way are without people, moving objects, particles and marks on walls, as before.

Runs that measured nothing of this: 178 and 180 (no pieces collected), 183 (the drawing never began), 179 (crashed: loading a texture changed a register that the game's next function reads).

**Known to be wrong or not looked at** at that time: things that move stay where they were when the level was loaded (a small pistol hangs before a wall; solved in the next section); moving textures stand still; a change of level, and textures
that the game throws away, are not handled; no other level was tried. The lists take 5.4 MB and have room for 14,336 pieces, of which `suburbs-3` needs 10,904.

## The renderer of our own: objects that move (run 187, 31 December)

Doors, bottles, pickups and the like, all with a static mesh, are no longer part of the fixed world (`vita/host/world_test.c`):

- **Which piece belongs to which object.** In the frame that shows the whole level, the matrix of a draw is bit for bit what the object's `LocalToWorld` returns. The pieces with that matrix become a
  model, one for each mesh and set of skins. In `suburbs-3` 268 of 423 objects are found so, with 68 models.
- **Each frame** the game's thread writes down the matrix and the light from around of the objects near enough, and the second core draws them. The lamps that shine on an object stay those of the
  first frame.
- **What the engine left out** because it was small and far away, and what comes into being later: when such an object comes into view, the game draws one frame itself, and the draws with that object's
  matrix become its model. If there are none, because a wall hides it, this is tried again later, each time after a longer wait.
- Pieces that belong to no object of the level, such as weapons and hats of people, are left out.

Three faults of the first step were found on the way:

- **Stencil.** The engine marks the views behind portals in the stencil and tests for them. This test was kept with the pieces, so what an earlier picture had left in the stencil hid posters. It is
  now taken out, together with the states of texture stages that are not used: 683 looks instead of 1,132.
- **Mirrored directions.** Some of the directions in which the whole level is drawn are mirrored, with the other side of the triangles left out. That is turned back.
- **Repeated walls.** For each direction the engine sends those triangles of a section that it thinks are in view. A third of all wall triangles (80,051 of 246,290) came more than once and were drawn
  more than once. Only the first is kept: 6,781 pieces instead of 11,002, and the lists have room to spare.

Walls are drawn with all their passes before meshes, as in the game, since a poster lies in the very plane of its wall.

On the PC, five spots in `suburbs-3` were compared with the game's picture by eye and by pixels. Without people in view 5 % of the pixels differ by more than 8 of 255, the HUD included, which the test's
picture lacks; in the street it is 20 to 23 %, with a policeman and the moving clouds in it. For a test 29 objects were lifted and turned while the game ran: the bottles among them stood alike in both pictures.

`do trial 23` on the Vita, as before, averages of 5 rounds in the quiet street and 9 in the fight:

| run | quiet street, as now and new | fight with the pistol, as now and new | second core: picking, world, objects | draws |
|---|---|---|---|---|
| 187 | 33.1 and 17.6 ms | 47.9 and 28.2 ms (25.7 to 30.0) | 1.3 + 4.9 + 0.9 ms | 348 + 28 |

The second core needs 7.1 ms instead of 10.3, although it draws more. On the game's thread the objects cost 0.8 ms a frame. This fight was heavier than that of run 185 in both ways of drawing, so the
new times of the two runs cannot be compared with each other. People, particles and marks on walls are still missing from the new numbers.

**Not handled yet:** a change of level, textures that the game throws away, moving textures, things that people wear or carry, lamps that change while an object moves. No other level was tried.

## The renderer of our own: people (runs 189 to 195, 31 December)

Everything with bones is drawn too, with what hangs on it: heads, glasses, weapons (`vita/host/world_test.c`).

- **The game's thread** lets the game pose each person that can be seen, copies the bones, the matrix and the lamps, and picks the level of detail as the game does. What hangs on a bone is put there by the
  game's own function, and is then treated like a person or an object.
- **The second core** moves the vertices (`skin.c`) and draws them.
- **Looks** are learnt from one frame that the game draws itself, one for each material of a mesh, so they are good for all levels of detail.
- **Lamps** are those of the rooms the person is in, the strongest first, with the fall-off fitted to the person's size as the game's renderer does it.

**Hidden people are not posed.** In the quiet street 18 bodies and heads were posed each frame, 14 of them behind walls: 5.4 ms of 6.8 (run 189). Now the graphics chip draws an unseen box around each person after
the world and counts the pixels that nothing hides; the game's thread reads the answer three pictures later. That leaves 4 poses, 1.7 ms of 2.5 (run 190). For a test (run 193) the hidden were drawn as well
and their own pixels counted: of 2,793 times that a person could be seen, the box or its age hid none. Before answers were given an age limit, 10 of 871 came out late (run 192).

**Sliding textures.** The user saw the textures of the ground and the rocks move. The coordinates of terrain, and of some reflections, come from the place as the camera sees it, with a matrix that leads back from
the camera to the world. That matrix was kept from the time when the pieces were collected. Now the way from the world to the texture is kept, and the camera's part is put in front for each frame.
The spots compared before had no terrain in view, which is why it was missed.

`do trial 23` on the Vita, averages of 5 rounds in the quiet street and 9 or 10 in the fight:

| run | quiet street, as now and new | fight with the pistol, as now and new |
|---|---|---|
| 189, all people in the direction of view posed | 34.7 and 25.3 ms (4 rounds) | 46.6 and 36.0 ms (9 rounds) |
| 190, hidden ones not posed | 34.0 and 20.3 ms | 43.5 and 27.9 ms (26.4 to 32.0) |
| 194, with the terrain put right | 33.2 and 19.8 ms | 46.2 and 30.8 ms (27.0 to 39.7) |

The fight of run 194 was heavier in both ways of drawing. The second core needs 0.2 to 1.0 ms for the people it draws.

On the Vita the shop owner, close by, and four directions near the rocks looked the same in the game's picture and in ours (runs 191 and 195). In the street, the picture of ours had the policeman in 2 of 4
pairs and the game's in 4 of 4; he moves between the two pictures, and the count of pixels above found nobody missing.

**Flicker (runs 197 to 199).** The clouds stood still, as their moving textures were kept from the first frame, and the sky was drawn in another order than the game's. Both are put right (`moves_now`, and three groups in the
sky): on the PC 0.14 % and 0.004 % of the sky differ at two places. Windows and painted signs were drawn twice, because their meshes come with their own indices from one direction and with sorted ones from another; 395 such meshes
are dropped in `suburbs-3`. `soft3d` pictures then agree there but for up to about 10 of 255 in a window. On the Vita the rocks were steady at two places (run 198: 0 of 800 sample points changed from frame to frame). Run 197 proved
nothing, as the player was never moved. In the street a frame that the game draws for learning still flashed in run 198; whether the last changes end that is not known, as run 199 ended in a fault while the player walked about.

**Parked on 31 December.** The user saw many more glitches, and the first release goes out with the game's own drawing. This renderer is only in builds with `P2_WORLD=1`. Open when it is taken up again: the fault of run 199
(status 000000F5 at C0A5BA6D, not traced), a crash at the third of six places in a first sweep on the PC that compares the same frame in both ways of drawing (not traced, may be the sweep's own), and what follows.

**Still missing at that time:** particles (added on 1 January, see the end of this file), marks on walls, shadows. **Not handled:** the flash of a shot as a lamp on people, lamps that flicker, a change of level, textures that the game throws away.
No other level was tried, and no crowd or dead body was looked at closely.

## Fog at 20 m, and people behind it (run 200, 31 December)

The first release keeps the game's own drawing. `do survey 1`, settings in turns in one scene of `suburbs-3`, measuring build. Mean frame in ms; in brackets how many rounds were faster than the first row in the same round.

| setting | quiet street, two views, 8 rounds | fight with the pistol, 23 rounds |
|---|---|---|
| fog ends at 25 m, the default until now | 33.5 | 44.3 |
| fog ends at 20 m | 30.5 (8) | 40.8 (19) |
| fog at 20 m, rare updates behind it | 29.8 (7) | 38.7 (22) |
| fog at 20 m, only the 10 nearest people awake | 28.5 (7) | 37.2 (23) |

**The third row is the default now** (`GeneralFogEnd=1600`, `GeneralFogStart=240`, and `sight` in `far_ticks.c`). People, their minds and what they carry, a metre or more behind the end of the fog, get an update in every eighth frame
at most and at least every 0.4 s, with the time in between added. Nobody is taken away, unlike in the last row, and all 38 stay awake. The rule reads the fog of the player's zone in every frame, so it follows a sniper's rifle, and does
nothing where there is no fog. In a fight single rounds still took up to 44 ms with it. The pictures of the street differ little: the houses at its end are paler.

`FAR_TICKS_CHECK` in `suburbs-3`, `EastMall`, `parade` and `Industry` on the PC, with the fog still at 25 m: nobody lost time by the rule. In `EastMall` one head misses 0.18 s at the start of the level, with the rule and without it.
Not measured: the speed in other levels and indoors, and what a person behind the fog does when shot at from afar.
A saved game keeps the fog it was saved with until the next level.

## Sixteen levels (runs 202 to 215, 31 December)

`do tour 1` in a measuring build puts the player at 12 places of a level, far apart and away from its exits, and measures two views at each, 35 frames after 25 to settle. Then the player shoots the pistol at the slowest one
(`do tour 3`, 8 times 100 frames; the player is not hurt). Milliseconds a frame; 16.7 is the screen's limit. The last column is after the three changes below: mean of the tour / slowest view / fight. Empty: not measured again.
The tours are not turns of old and new in one scene, and people walk about, so differences of a few milliseconds in them mean nothing.

| level | tour, mean | slowest view | fight there | after |
|---|---|---|---|---|
| `suburbs-3` | 24.3 | 28.9 | 39 to 42 | 24.3 / 29.1 / 39 to 42 |
| `suburbs-1` | 21.9 | 32.3 | 44 to 48 | 22.4 / 31.7 / 41 to 47 |
| `suburbs-2` | 20.9 | 25.8 | 33 to 35 |  |
| `suburbs-4` | 25.9 | 38.0 | 33 to 34 |  |
| `Greenbelt1` | 21.5 | 58.3 | 64 to 77 | 20.3 / 29.1 / 40 to 43 |
| `Greenbelt2` | 18.4 | 32.8 | 20 to 23 |  |
| `EastMall` | 21.2 | 41.8 | 54 to 56 | 21.9 / 43.6 / 51 to 53 |
| `Hospital` | 22.2 | 42.8 | 49 to 50 | 21.5 / 28.0 / 35 to 41 |
| `Industry` | 17.0 | 18.5 | 24 to 29 |  |
| `parade` | 17.3 | 30.6 | 17 to 18 |  |
| `police` | 17.5 | 22.4 | 24 to 25 |  |
| `library1` | 21.3 | 30.5 | 29 to 30 |  |
| `Church` | 17.0 | 20.7 | 25 to 26 |  |
| `Highlands` | 18.1 | 31.6 | 24 to 28 |  |
| `Junkyard` | 16.9 | 19.2 | 28 to 39 | 17.1 / 21.8 / 26 to 31 |
| `parcelcenter` | 17.5 | 32.5 | 23 to 24 |  |

**Smoke, and a smaller picture.** In `Greenbelt1` (-6925 -1724 -1797, looking at 32768) thick green smoke covers the screen several times, and the frame waits 32 of its 56 ms for the graphics chip. When a frame takes more than 28 ms and
3.5 of them were spent waiting for the chip, three times in a row, the picture is now drawn an eighth smaller each way, down to 5/8, into a texture of its own that is stretched over the screen (`choose_size` in `gxm.c`). It grows again after 90 calm frames; if
that was too early, the next try waits twice as long. In turns (run 206): full size 57 ms, 6/8 43, 5/8 31, chosen by itself 32. At 5/8 the picture is a little softer, the icons too. In other slow places the chip is hardly behind and the size stays whole.

**Water in puddles and drains.** `Hospital` and `EastMall` had views where the second core was busy 31 ms with only 100 draws. One texture of 256 by 256 took 22 of them. The game computes such a texture anew in every frame, one byte a pixel with a palette, and the
renderer loads it again: the lock read the old picture back out of the chip's memory, the translated code looked up one pixel at a time, and the unlock put the pixels in the chip's order. `fast_palette.c` writes them straight into place, and the renderer's own loading no longer
reads old pictures back. The second core needs 14.3 ms now (runs 209 and 210, same place). On the PC the colours equal the original's in both levels; on the Vita what lies in the chip's memory was read back and compared, 12 textures, no pixel wrong.

**Specks.** A shop in `EastMall` (6506 132 -5432, looking at 0) has 220 films on its shelves, each an object that can move and costs 0.1 ms, though a wall hides many. While frames take longer than 34 ms, loose things less than some pixels across are left out; the limit goes up step by
step to at most 20 and down again when frames take less than 22 (`speck` in `scene_walk.c`). Things that hang on something that can move, like heads and weapons, stay. In turns (run 214): 61 ms without, 57.6 with 10 pixels, 43.9 with 16; the pictures looked the same.
The slowest place of `EastMall` is still this shop, with 43.6 ms in the last tour. `Hospital` was measured again before this change was there, the other five with all three.
In other places something small on the floor or a shelf may vanish some 10 m away while the frame rate is low.

## Fights under 40 ms (runs 218 to 222, 31 December)

**The tail.** Until now the game's thread waited at the end of each drawing (`Viewport::Unlock`) for the renderer on the second core to catch up: about 9 ms in the film shop. Now Unlock and Present go into the ring like the other calls,
and the renderer ends the picture while the game's next update runs (`second_core.c`). The next Lock waits for it, and so do reading files, loading objects, throwing them away, the end of the game and any other method of the renderer.
In the first 60 drawings of a level Unlock waits as before. Two calls that come in every frame would have ended the tail early and are answered without waiting: the film over the picture when there is none, and the question for the resolution.
What the renderer needs crosses as copies, as during the drawing.

**Smaller:** specks are left out before the record of what is drawn of them is made (`scene_walk.c`), and that cache has 2048 entries instead of 512, 360 KB (`drawn_objects.c`). Whether the eye sees a lamp, for its glow, is asked every 0.1 to 0.15 s instead of in every frame (`line_checks.c`).

In turns in the film shop of `EastMall` (6506 132 -5432, looking at 0) while the pistol was fired, new and as before, two rounds each:

| change | trial | ms a frame |
|---|---|---|
| the tail (run 220) | 27 | 36.8 / 46.0, 36.8 / 46.5 |
| specks (run 218) | 25 | 46.8 / 48.1, 47.4 / 48.2 |
| glows (run 218) | 26 | 47.5 / 46.1, 47.4 / 47.3: no gain there |

Fights with the pistol at the slowest place of each tour, 8 times 100 frames, measuring build. The place is not the same as in the tours before for each level, and people walk about:

| level | before (runs 202 to 215) | run 220 or 222 |
|---|---|---|
| `EastMall`, film shop | 51 to 53 | 37.6 to 42.8, the last five at most 37.9 |
| `suburbs-1` | 41 to 47 | 35.0 to 38.3 |
| `Greenbelt1` | 40 to 43 | 26.7 to 29.4 |
| `suburbs-3` | 39 to 42 | 37.5 to 40.6 |

Single frames still take 58 to 99 ms in those fights. The game's thread is the limit now: in the fight of `suburbs-3` the second core has nothing to do for 22 of 39 ms.

**What both use in the tail.** `touch_record.py` with its steps changed to a fight with deaths, in `EastMall` on the PC, 16 drawings: apart from what crosses as copies, counters and the lookup of functions, one word a drawing, `LevelInfo.TimeSeconds`. The renderer places
moving textures by it, so those of the sky or of water could jump by one update in the middle of a picture. The renderer now gets the time that held when the drawing began (`drawn_time` in `tools/tune.py`, `renderer_time` in `second_core.c`).
The same recording in `suburbs-3` hit its time limit and gave nothing.

**Also tried on the Vita:** four level changes with five autosaves and two loads of a saved game (run 223, measuring build, some of them in the first drawings of a level), and five minutes of walking and shooting in `suburbs-1` (run 224, normal build, before the time was held; the player spent
much of it against a rock): no fault.

**Flicker.** The user asked about flicker. `do burst 1` (measuring build) keeps 24 frames in a row. Standing still at four places in `suburbs-1` and `suburbs-3`, with the tail and without, at most 55 of 130,560 pixels differed in one frame only, and slow turns looked steady.
What the user saw was not found.

## The end of the fog slides (runs 225 to 227, 31 December)

With the fog at 20 m, rocks and trees stand up suddenly against the bright sky; the user noticed. `do survey 1`, the distances in turns, measuring build with the tail, mean frame in ms:

| fog ends at | start of `suburbs-1`, quiet | fight | street of `suburbs-3`, quiet | fight |
|---|---|---|---|---|
| 20 m | 22.9 | 27.2 | 28.7 | 40.2 |
| 25 m | 23.4 | 28.4 | 31.6 | 44.2 |
| 30 m | 24.9 | 29.9 | 34.5 | 49.1 |
| 40 m | 29.7 | 35.6 | 38.1 | 52.6 |

No single distance fits both. Now the end moves out by 2 m a second while frames take less than 28.5 ms on average, up to 40 m, and back by 6 m a second when they take more than 32.5, down to 20 m (`fog_slides.c`). It does so only while `GeneralFogEnd` is 1600: a distance chosen in the
Performance menu, which begins at 40 m, stays. Zones with a fog of their own and the sniper's rifle are left alone. On the PC it is off, so that pictures of two runs can be compared.

Run 227: at the start of `suburbs-1` 40 m at 29.5 ms when quiet, 28 to 33 m at 29 to 30 ms in a fight, 38 m again 15 s later. In the street of `suburbs-3` 21 to 37 m when quiet and 20 m in the fight, which took 36 to 45 ms.
Things still stood up suddenly where the fog ends, only farther away when there was time for it; the next section is about that.

## Things dissolve where the fog ends, and the fog holds still in rooms (runs 230 to 236, 31 December)

A mesh is left out once all of it lies behind the end of the fog. One that comes in has the fog's color, but the sky behind it has others, so it still stood out. Now the pixels of meshes dissolve in a fine
pattern over the last 30 % of the fog (`dissolves` in `gxm.c`, `SHADER_DISSOLVES` in `shaders.c`, 140 more ready-made shaders).

The first way, blending with what is behind, was wrong: the log of one picture's draws (command `draws`) shows that the game draws the sky after the level, and only where nothing stands in front. What shone
through was black or left from an earlier picture. Pixels that are left out write no depth, so the sky fills them. Walls and terrain are never left out by distance and stay whole.

Its time, in turns of new and old within one scene with the fog at 20 m (`do trial 28`, three rounds of 60 frames each way a place): 23.0 and 23.0 ms at the start of `suburbs-1`, 26.6 and 26.9, 24.1 and 24.3 at two places in `suburbs-3`.
No difference beyond what the rounds vary. A pistol fight in the street of `suburbs-3` took 36.9 to 41.1 ms (8 times 100 frames, run 236).

In rooms the sliding end was wrong too: they are drawn quickly, so the view out of a window ran away to 40 m. Now five lines go up from the player, one straight and four slanting, one each frame. When at least three meet a wall or a
mesh, the end does not move out; it may still come back. In two rooms of `EastMall` all five met something and the end stayed at 20 m; at four places outside none or one did. The mall's hall with its
skylights has two and counts as outside. Not looked at: every other level.

That did not help the room the user stood in. Its zone had no fog at all: `suburbs-3` has 36 such zones, `suburbs-2` 11, `suburbs-1` 4, `EastMall` 3, and from them everything behind a window was drawn. The log of the
user's game says 76 to 77 ms a frame at the window with the fence. Now a zone without fog that would take the game's general one (`bUseGlobalFog`) gets it when the level starts, in the color of the level's own zone, as long as the
distance in the menu is the nearest. Under a roof the fog begins at half of its end instead of 15 %, in all zones, and changes there within a second, so that rooms stay clear. At the same window: 23 to 26 ms, measuring build
(run 243). Zones with a fog of their own are left alone; `suburbs-3` has three that end at 75 m.

## Long frames in fights: waiting for the mixer, and speech (runs 247 to 250b, 1 January 2027)

A timed pistol fight in the street of `suburbs-3` (run 247) named two causes that are gone now:

- **The game waited for the mixer's lock**, up to 12 ms at once. See `SOUND.md`.
- **The heads of what people say** were read from the card in the frame in which somebody spoke for the first time: 5 to 19 ms in 14 of the 39 slow frames listed. `sound_heads.c` now reads them ahead too, after all other sounds.
  On the Vita that is 6,472 heads and 5.1 MB or a little more, in a block of 6 MB outside the game's heap. The thread needs about a minute for them, during which a line can still be read from the card. The search through the
  objects takes 38 ms, spread over some 40 pictures. The run had room for 5 MB only, which was full after some 5,900 heads.

The check build compared 127 pieces with the files in fights in `suburbs-3`, `EastMall`, `Police` and `parade`, and across a change from `suburbs-3` to `EastMall`: none wrong.

Stretches of 150 frames with at least 4 shots, all parts timed, which makes every frame longer than in play. Two different fights, so only a rough comparison; both counts include a few frames in which the test took a picture:

| | frames | over 60 ms | over 70 ms |
| --- | --- | --- | --- |
| before (run 247) | 1,043 | 44 (4.2 %) | 21 (2.0 %) |
| now (run 250b) | 1,937 | 65 (3.4 %) | 13 (0.7 %) |

None of the slow frames of run 250b listed a sound read from the card. What is left in them, in this order: a shot (20 ms on average in 39 of 61 frames, at most 28, spread over many scripts), police who look for a way
(`RunToTarget`, 22 to 39 ms, 9 frames), and the clean-up of dead actors (18 to 59 ms, 3 frames; part of that is the measuring build, which does it twice to compare).

## The renderer of our own, taken up again: particles (runs 251 and 252, 1 January 2027)

Still only in builds with `P2_PHASES=1 P2_WORLD=1`. The fault of run 199 did not come back in these two runs, which were fights at one place; the user asked not to look for it unless it does. The symbols of both builds are kept.

**Particles.** Smoke, fire, blood and glass are drawn by the game itself, over the world from here and before weapon and HUD (`world_test_particles`). Emitters, sprites and fluids are kept in a list; those that may be seen are drawn with
the game's own function for one object, the farthest first, with the camera of the world on the screen, which is one update old.

On the PC `P2_ENV="P2_PAIR=FOLDER,EVERY"` with `--draw` now draws one frame in so many three ways at the same moment of the game. Runs that are compared with each other differ by chance, as fire does. At the start of `suburbs-3` after a car blew up, 9.8 % of the pixels
differed from the game's by more than 16 of 255 without particles and 1.8 % with them; this is one frame. What is left there: a flying part of the car, whose mesh was new and has to be learnt from a frame of the game, and hills beyond the end of the fog, which are drawn from here and not by the game.

`do trial 23` on the Vita, `suburbs-3`, averages of the rounds, ours faster in every round:

| run | quiet street, as now and new | fight with the pistol, as now and new |
|---|---|---|
| 251, without particles; fog 36 to 40 m when quiet, 20 m in the fight | 39.0 and 20.3 ms, 4 rounds | 38.8 and 27.0 ms, 11 rounds |
| 252, with particles; fog held at 34 m | 38.0 and 21.7 ms, 4 rounds | 52.5 and 31.6 ms, 8 rounds |

The fog moves out while frames are quick, so in run 251 both ways drew farther than the game does in play: 39 ms is not what the quiet street takes now (29.6 ms in run 244). In run 252 `do keep fog 1` held it.
Particles cost the game's thread 0.9 to 1.4 ms for 5 to 8 of them. The copy of what moves costs 2.2 to 6.3 ms in the fight and is the next thing to make cheaper. The pictures of run 252 show the broken window, the glass, the blood and the dead body.

Marks made by projectors were missing too at that time (see "Compared pictures at 60 m" below; an earlier version of this line said that the port turns them off, which is wrong). **Open:** the flash of a shot as a lamp on people, lamps that flicker, a change of level, textures that the game throws away, other levels, crowds.

### In the club "Fire in the Hole" (runs 253 to 255, 1 January 2027)

The user named it as a place to look for glitches. It is in `suburbs-3`, about -4650 -12950 -3650, with six people dancing. On the PC, `P2_PAIR` at four directions inside: at most 0.07 % of the pixels differ from the game's at all.
On the Vita the pictures of both ways laid side by side showed one fault:

- **The glow around lamps was missing.** The game puts the lamps in view on a list while it walks through the scene, and one function at the end draws their glows. The list is now filled from here and the same function called (`glows_add`).
  On the PC, with the game's own list emptied before, 0.01 % of the pixels or fewer differ by more than 16 at two places with lamps, and 2.6 and 5.6 % did without glows.

Run 255, both ways taking turns of 60 frames with the glows in: at the bar 21.0 to 22.4 ms a frame against 28.5 to 29.7 (5 rounds), in the corner that sees the spotlights 26.5 to 28.0 against 32.7 to 34.2 (4 rounds).
Particles and glows together take 1.2 to 1.3 ms with four glows in the picture. There was no fault or trap in the log. Glows were looked at in this club only.

**No fault:** the count of blocks that differ in one frame only is high on the dance floor. A log of the bones (`do poses 60`) shows smooth movement in both ways of drawing; the count rises where a bobbing body turns round.
The bottles behind the bar are missing in the game's own drawing on the Vita, where they are left out as specks, and are there in ours.

**A picture shown twice while turning, fixed (runs 257 and 258).** An object that our renderer does not know is learnt from a frame that the game draws itself. The game draws with the newest camera, while the world from here was made with
the camera of the update before. So the picture went ahead by one update, and the next one showed the same view once more. Now the game still walks through its scene, but what it draws on the picture is only looked at and not drawn
(`world_test_mute`); the world from here stays, and particles and glows go over it as always. The game's draws run on another core and later, so its queue has to be empty before the switch in either direction; without that, part of the
sky and some chairs came through. Specks are not left out in such a frame, or they could never be learnt.

`do learn 8` makes every eighth frame such a frame, and `do loud 1` brings the old way back. The table has the mean change (0 to 255) from one picture to the next while turning, 24 pictures in a row:

| Place | Old way | Now |
|---|---|---|
| Dance floor | 8.2 to 12.3, and 0.0 three times | 7.5 to 8.8 |
| Bar | 7.7 to 13.2, and 0.0 three times | 8.0 to 11.2 |

Such a frame still costs the time of the game's walk through the scene. With every eighth frame one of them, the corner view took 27.4 to 29.0 ms a frame (3 rounds) against 28.0 to 28.2 (2 rounds) without; that is the mean, the single frame was not timed.
Many of these frames still learn nothing: the log names the objects now (`WORLD not learnt`), and those in the club lie in other rooms, behind walls. Each waits twice as long after a failure, up to 1,920 frames.

### A change of level (runs 260 and 261, 1 January 2027)

Everything that our renderer keeps belongs to one level: buffers, textures, objects, people, looks. Until now it went on with that after the level was gone. `world_test_forget` now runs before the old level is released
(`level_change.c`): it waits until the thread that draws the world is done, lets go of everything, and the next level is collected like the first. This holds for an exit, a loaded save and the same level once more, since all take that way;
loaded saves were not tried. Two limits were wrong for other levels:

- The frame that shows the whole level was known by its more than 5,000 draws. `library1` has 4,841 and `parade` 2,923. It is now known by the renderer's own switch to that work (`SetPrecacheMode`).
- There was room for 256 sets of lights, and `EastMall` has 387. There is room for 1,024 now.

On the PC, seven changes in five runs (an exit, and `open`) between `suburbs-3`, `suburbs-1`, `Police`, `EastMall`, `library1` and `parade`: no fault, and `P2_PAIR` after each finds no pixel off by more than 16 in the last four, apart from these in the
two outdoor ones: 1.3 % at the start of `suburbs-3`, the hills behind the fog, the same as without a change; 0.4 % in the clouds of `suburbs-1`, and there in one earlier picture 7.6 %, because the game's own had no sky yet.

On the Vita each run made four changes with the renderer on, without a trap or fault. Standing at the start of each level, both ways in turns of 60 frames, run 261 (2 to 6 rounds, ours faster in all):

| level | as now | ours |
|---|---|---|
| `suburbs-3` | 28.2 to 28.5 ms | 17.5 to 17.9 ms |
| `suburbs-1` | 21.5 to 21.7 | 14.9 to 15.7 |
| `Police` | 18.3 to 18.6 | 14.5 to 14.9 |
| `suburbs-3` again, with nearer fog | 21.8 to 22.3 | 16.4 to 16.9 |
| `EastMall` | 46.3 to 46.6 | 23.3 to 23.4 |

**Hills behind the fog.** Our renderer showed them as dark shapes before the sky, where the game leaves them out. The game drops a mesh or a part of the ground once its box lies wholly behind the plane where the fog ends, and never a wall of
the level. For a mesh that is the box of the whole mesh, turned with it and boxed again, so larger than what is drawn; for the ground it is the box of that part. `measure_box` in `world_test.c` now works out the same box, and a part of the ground
that we cut into smaller pieces keeps the box of the whole. A first try with the box of each piece also lost hills that the game shows (`Estates`, run 263). Compared on the PC with `P2_PAIR`, pixels off by more than 16: none in `forest`, `Compound` and
three places of `suburbs-3` (1.34 % at its start before), 0.04 % in `Estates` (a distant person), 0.02 % in `suburbs-1` (a fence). The final rule has not been on the Vita.

**Shaders (run 263).** In `suburbs-1` and `Police` 17 vertex shaders were missing (run 260), as the list was collected with the game's own drawing. With `ready_shaders.py collect --world` the renderer notes every look of a level as it will draw it, also where
nobody goes: 257 keys more in 92 levels. The Vita compiled the new ones in 40 minutes, and the package has 9,276 shaders now (17.9 MB, was 12.3). `fetch` keeps those of earlier lists, since which mixes of lights are the common ones changes with each
collection. In run 263 (`suburbs-3`, `suburbs-1`, `Estates`, `Police`, `EastMall`) nothing was missing; one pixel shader of `EastMall`, `f_9DFA7E90`, came from the card and is not in the package yet. That run had no trap or fault, and standing at the
start of each level took 17.2 to 17.5 ms (the game's way 28.1 to 28.6), 14.8 to 15.4 (21.7 to 21.8), 14.7 to 15.8 (19.1 to 20.0), 15.1 to 15.8 (19.5 to 19.8) and 15.7 to 17.4 (38.8 to 39.6).

### Fog at 60 m with our renderer (runs 265 to 269, 1 January 2027)

While our renderer draws, the fog ends at 60 m and stays there, under a roof too, and nothing dissolves (`world_draws` in `phases.c`, used by `fog_slides.c` and `gxm.c`). The game's own drawing keeps the sliding fog of 20 to 40 m and
the dissolving: it needs them. At 20 m the roof of the mall, which is made of meshes, dissolved and the sky shone through; at 40 m and more it is whole.

Our renderer, standing, 119 frames each, ms a frame (`do fogat`, `do gauge 120`; the distances were gone through once out and, for the two starts, back again):

| Place | 20 m | 40 m | 60 m | 80 m |
|---|---|---|---|---|
| start of `suburbs-3` (run 268) | 17.3 | 17.4 | 18.2, 18.3 | 19.0 |
| street of `suburbs-3` (run 268) | 21.2 | 22.8 | 21.7 | 21.3 |
| start of `EastMall` (run 267) | 18.2, 16.7 | 20.3, 17.8 | 25.9, 25.1 | 31.9 |

The chip worked 10 to 18 ms. The same places of `suburbs-3` with the game's own drawing: 24 to 37 ms at the start and 28 to 44 in the street, from 20 to 60 m (run 267).

A pistol fight in the street, 199 frames a round, 60 and 20 m in turns (run 269): 32.0, 39.2 and 27.9 ms at 60 m, 28.6, 30.2 and 25.2 at 20 m. Over 33.4 ms were 51, 167 and 15 frames at 60 m, 26, 40 and 9 at 20 m.
So a fight is about 5 ms slower at 60 m, and not always at 30 frames a second.

**Memory.** The record of the level (6.3 MB) was asked for when the level was drawn for the first time. At a cold start of `suburbs-3` there was no room left for it, and our renderer stayed off without more than a line in the log (runs 265
and 267). It is now taken when the program starts. So the pictures of run 265 at the start of `suburbs-3` compare the game with itself and say nothing; those of its other levels, and of the street of `suburbs-3` after a change of level, are good.

Compared pictures of run 265 (ours against the game's, pixels off by more than 16, fog at 20 m): `suburbs-1` 0.41 %, `Estates` 0.51, `Police` 0.08, `EastMall` 0.16, mostly clouds and the beating heart.
Not measured: other levels at 60 m, crowds. Open: whether the zones that got a fog (`fog_slides.c`) still need it.

**Compared pictures at 60 m** (PC, the same frame drawn both ways, pixels off by more than 16, 1 January 2027):

| View | Before | After the corrections below |
|---|---|---|
| `EastMall`, `Police`, `forest`, `suburbs-3` at the start | 0.00 % | not repeated |
| `suburbs-1` | 0.00 % | 0.00 % |
| street of `suburbs-3` | 0.05 % | 0.00 % |
| `Estates` | 0.13 % | 0.04 % |
| room with a window in `suburbs-3` | 2.38 %, all on the screen of a television that shows noise | not repeated |

Three faults in the light on people and movable things were found and corrected (`world_test.c`):

- The game asks for each lamp near a person whether a wall stands between (`984771C3`). Ours did not, so people were too bright. The answers are kept while neither has moved.
- The game gives half of the surrounding light, since the materials count it twice. Ours forgot that for movable things, heads among them.
- Ours took four lamps at most, the shaders take eight. And suns are equally strong, so the order in which they are found decides which are left out; it was the wrong way round.

Left in `Estates`: 199 pixels of a ridge in the colour of the fog, 46 to 70 m away, which the game leaves out and ours draws. Why is not known.

**Marks of bullets** are projectors, and were missing with our renderer. Now it draws what projectors throw on walls, on objects with a fixed mesh and on the ground: marks of bullets, and the lights and shadows that a level has
from its start. Three functions of the game hand a note to each part that a projector falls on (`98417890` walls, `9847F3B0` actors, `984D7340` ground). They tell which parts have some, and the game's own
functions draw them over our world, before the smoke. While our renderer learns the level or an object, the game leaves its projectors out (`0x10000000` in `ShowFlags`). Before, those of the start were learnt as fixed parts.

Compared on the PC, ours with the game's picture of the same moment; "off" is the largest difference of a pixel's channel, of 255:

| Place | What is in the picture | Off |
| --- | --- | --- |
| `suburbs-3`, near the red car | what the level has from its start; without it 1197 pixels are off by more than 4 | 1 |
| `EastMall`, wall | holes of two shots | 0 |
| `suburbs-3`, brick wall | holes of two shots | 2 |
| `Estates`, ground | a hit, with marks on the ground and on an object | 1 |

Three other pictures, taken just after a shot, had one pixel each that was off (by 12, 35 and 48); the cause was not looked for. The marks last some seconds by the clock, and a picture takes longer on the PC. So they ran out between the game's
picture and ours, and seemed to be missing; `P2_KEEP_MARKS=1` keeps them for this test, in the PC build only. Without it the notes on two walls were taken off when their time was over. The change from `suburbs-3` to `EastMall`
went well, and no marks of the old level were left; there were no shots after it.

Not shown by a picture yet: splashes of blood on a wall (one run had a splash in the game's picture only, most likely because it ran out before ours was drawn), and a mark that can be recognized on an object. Projectors on people are counted, not drawn.

**On the Vita** (three runs on 1 January 2027, no crash, two changes of level in one of them) the holes show too. Drawing the marks takes 0.24 to 1.1 ms a frame of the game's thread, by the log line `WORLD marks`. Both renderers in turns, 60 frames
each, while shooting; the way of the game has its nearer fog, so the two do not show the same:

| Place | Ours | The game's |
| --- | --- | --- |
| `suburbs-3`, brick wall, no shots | 26.1 to 26.5 ms | 45.5 to 47.7 ms |
| `suburbs-3`, brick wall, shooting, people shoot back | 30.3 to 38.9 ms | 55.4 to 65.1 ms |
| `Police` | 25.7 to 26.6 ms | 24.6 to 27.6 ms |
| `EastMall`, one reading | 30.6 ms | 56.5 ms |

**Smoke, fire and marks showed through walls on the Vita.** Five fires burn behind the brick wall with the telephones in `suburbs-3`, 21 to 26 m from the eye, and ours showed them on the telephones. The game empties the depth when it begins a
picture (`Clear` with depth and stencil), and by then our world is in it. Now this one is left out (`dev_Clear` in `d3d8.c`). The weapon empties the depth alone, and still does. In the pictures after the change the fires are gone, and the weapon is whole.
The PC test draws our world after the game's scene, so it cannot show such a fault. With the player standing still, 1 to 48 of 130560 pixels differed in one frame only, in 24 frames in a row: no flicker.

**A build for playing.** `P2_PHASES=1 P2_WORLD=2` makes a build in which our renderer is on from the start. The first one crashed in the main menu: the game sets the screen up again there (`SetRes`) and throws away the buffers that our pieces are made of,
while our thread was drawing them. Now ours lets go of its pieces before each function that throws away what the renderer keeps (`world_test_parts_go`, called in `second_core.c`), and learns the level anew. Tried on the Vita: the menu, and a saved game
loaded from the menu and from a level. Of three loads one ended the game with an error, `ReadFile failed` while it read a font. That was not seen in any log before, and its cause is not known.

Not measured: a fight with many people (officers could not be added, the names of their classes were wrong), and what the corrected light costs by itself.
The setting `bUseProjectors=False` is written to the section `Engine.Projectors`, but the class is called `Projector`, so it most likely has no effect.

Not measured on the console: what the corrected light costs. The log line `WORLD lamps on people` counts the questions about walls.

### Pictures compared in many places (2 January 2027)

`do compare N` (`survey.c`) goes to N places of a level, looks in four directions, pauses the game and has the same view drawn by both renderers. A view counts as different when more than 60 of its 130560 pixels are.
It finds only what the two show differently: a hole that the graphics chip makes in both is not found.

| Level, views | Before | Later |
| --- | --- | --- |
| `suburbs-3`, 880 | 79 differ | 24 differ |
| `EastMall`, 440 | 58 differ | 45 differ |
| `Police`, 440 | 12 differ | 1 differs |
| `suburbs-1`, 440 | 15 differ | 7 differ |
| `suburbs-3`, 440 | not comparable with the row above: other places | 13 differ |
| `Estates`, 440 | 57 differ | 34 differ |
| `suburbs-2`, 440 | 7 differ | |
| `parcelcenter`, 440 | 24 differ | 20, then 23 differ; the largest are noise on television sets |
| `Church`, 440 | 40 differ | 24 differ |
| `Junkyard`, 257: the player is crushed at place 64 | 218 differ | 26 differ |
| `Napalm`, 440 | 15 differ, before the moving textures were fixed | 13 differ, at most 286 pixels |
| `Brewery`, 137: the player dies in a fight | 11 differ, before smoke and the number of people were fixed | 24 of 437; from place 59 on the game's map page covered most of the picture, so those places were hardly checked |
| `Compound`, 176: the player dies in a fight | 22 differ, before smoke was fixed | 8 of 440, before the ground and the hidden people below were fixed |
| `suburbs-3`, 440 | 13 differ | 9 differ, before windows before smoke were fixed |
| `suburbs-1`, 440 | | 6 differ |
| `Estates`, 440 | | 20 differ |
| `library1`, 320 | 14 differ | 12, then 3 differ |
| `slaughterhouse`, 320 | 14 differ, before the missing walls and the order of gratings | 5 differ, at most 261 pixels |
| `Industry`, 320 | 23 differ | |
| `Greenbelt1`, 320 | 21 differ, before the frames of glass doors | |
| `forest`, 320 | 0 differ | |
| `underhub`, 320 | 10 differ; the three largest are holes in the game's picture | |
| `Hospital`, 250: ways out end the check many times | 7 differ, before switched materials | |
| `LowerParadise`, 152: ways out end the check many times | 10 differ, before the floor | |
| `suburbs-3`, 440, again | 9 differ | 9 differ |
| `suburbs-3`, 800: all 200 places within 2800 units of the trailer | 3 differ, all of them noise on a television set | |
| `rwsblock`, 320 | 31 differ | 22 differ |
| `library2`, 320 | 17 differ | |
| `Gayfish`, 320 | 42 differ | 19 differ, at most 1,139 pixels |
| `Greenbelt2`, 320 | 30 differ, before the holes in the ground | |
| `Highlands`, 320 | 18 differ | |
| `WestMall`, 320 | 24 differ; the largest is a cage of wire seen through others, not explained | |
| `suburbs-4`, 320 | 9 differ, before the flags | |
| `VincesHouse`, 320 | 15 differ; the largest is noise on a television set | |
| `parade`, 320 | 0 differ | |
| `Industry2`, 320 | 32 differ; the largest are buildings that only ours shows | |

What was wrong, and what was done:

- **Triangles beside the eye were missing**, in ceilings, floors and a roof. The chip drops those whose projected corners all lie past one side although one is behind the eye, and its setting for the smallest w cut wedges out.
  The setting is off, and `draw_cut` cuts such triangles and draws them again. In a heavy view of a roof this costs about 1.2 ms a frame of the renderer's core (7.3 against 6.1 ms, taking turns). What it does to the frame rate was not measured.
- **People and objects stayed invisible for a long time.** A model is learnt when the game draws it once. Tries were used up while walls were between; now only tries in plain sight count.
- **Lists were too short**: 256 people, 384 objects in a picture. A shop of `EastMall` has more objects, and boxes and panes were missing. There are 1024 of each now, and only objects that the camera sees are written down:
  this took up to 8.4 ms a frame in that shop, and at most 3.6 ms in the check after it. The log says `WORLD FULL` when a list is full.
- **Textures with six sides** were looked for in the wrong field, so that the lamps on barriers were invisible.
- **Mirrors**: while one is in view, the game draws the whole picture, at its own speed.
- **Objects in no room** of the level are never drawn by the game. Ours drew a black facade before the sky of `EastMall`.
- **A fixed object in the very place of a movable one** got its light: the foot of a rack with clothes. The light around now tells them apart.
- Windows to the sky that share a section with other walls are taken out triangle by triangle.

- **The ground ran through a cellar** of `suburbs-1` as brown planks. The game draws it only when its zone is seen; now ours goes through the ways between zones as well.
- **A grey plate in a window** of the police station: the surface with which the game marks a mirror.
- **Belts of officers were missing**: belt and badge hang on one bone and have the same matrix, so the belt got the shape of the badge. The number of vertices now tells whose piece it is.
- **Curtains lay behind the glass of their windows**: what lets something through is now drawn as in the game, the farthest first, by the middle of each object.
- **A long wall and a pole of `Estates` were missing.** They had not been drawn in the picture that shows the whole level, and were to be learnt once the place of the object came into view. That place may be far outside
  the picture while the wall is in it; now the ball around the object counts.
- **Explosions and fires did not light people and objects.** Checked on the PC with a lamp on the player: people and fixed objects then look exactly as in the game. Walls still get no light from them.
- **Pools of something thick were black** in `Church`: ours has the game draw them, but gave it no lamps. On the PC 174 pixels of the view differ now, 85962 before.
- **Slivers of wall beside some doors were missing.** They reach a little into the way between two zones, which is never drawn, and were taken out with it. A triangle whose corners are all corners of a wall that is drawn now stays.
- **Short effects could be found late.** New objects were looked for only behind the old end of the game's list. When the game had closed the gaps in it in the same frame, they were found up to 1.5 seconds later.
  Found by reading the code. Trails of bullets still differ in some views of `parcelcenter`, in both directions; that is not explained.
- **Simple stand-ins were drawn close up.** `Junkyard` has two objects in the place of each pile of tires: one of 828 triangles with a `CullDistance` of 3000, drawn only nearer than that, and one of 80 with -3000,
  drawn only farther away. Ours had noted the whole level as seen from one place, and with it whichever of the two belonged there. Now the game leaves out neither while the level is noted, and ours chooses in each
  picture. Three views that differed in 132,000 to 231,000 of 518,400 pixels on the PC now differ in none or one.
  A zone may also name tags of objects that are not drawn from inside it. Ours now does the same, but the levels looked at name none, so this is not tested.
- **Half of a bridge in `Church` was missing.** Ours had tried to learn it twelve times from places where the game did not draw it, and then waited for a long time. After those, each place 6 m from the last try is now
  worth another one.
- **A triangle was cut out of the clouds** in `Junkyard`. The glow of the sun writes its depth, and ours drew it before the clouds behind it, in the order that was right for the place from where the level was noted.
  The see-through walls of the sky are now sorted for the sky's own eye. 3,001 pixels of a view differed on the PC, now none.
- **Textures stood still that should move**, as the waterfall of `Napalm` and others in `EastMall`. Ours looked for the materials that move them before those of the level were loaded, followed only one layer of each look, and
  did not know materials around other ones. 9,485 pixels of a view of the waterfall differed on the PC, now none. In `Napalm` and `EastMall` the source of every moving texture is found.
- **Smoke and fire were drawn that the game leaves out.** The game goes from room to room and never draws what is in none; ours asked only whether it is in the picture. Now effects, movable things and people that are in no
  room are left out, and effects also when no zone that they reach into is seen. 57,338 pixels of the first scene of `Brewery` differed on the PC, now none.
- **Room for 48 people and heads in a picture** was too little for a fight in `Brewery`, so some were missing. There is room for 160 now.
- **People stayed invisible for up to a minute.** What someone looks like is learnt from the game's own drawing. The game leaves out who is behind a wall, and the next try came later and later; someone half behind the
  frame of a door counted as hidden. Now the game's function draws those too, and nothing of it is shown (`world_test_learn_unseen`). In `suburbs-1` on the Vita no try failed any more.
- **Smoke and fire behind windows and gratings** lay on top of the glass or were missing, as all smoke was drawn after them. What lets something through and lies before smoke is now drawn between the clouds, by distance,
  as in the game. A fire behind a window of `suburbs-3`: 1,009 pixels differed on the PC, now one. See-through walls, as the water of a fountain in `suburbs-1`, are not part of this yet (82 pixels).
- **A hill stuck out of a floor in `Compound`.** The ground is now left out part by part when it cannot be seen through the ways into its zone, and a way beside the eye no longer counts as the whole picture. 16,046 pixels
  differed on the PC, now none.
- **The check goes on when the player dies** (`do compare PLACES FROM`), behind the place where it happened.
- **Walls were missing in every picture.** While the engine shows the whole level, in which ours gathers it, it leaves out some walls: 20 of 3,924 in `slaughterhouse`, 10 of 5,349 in `suburbs-3`. Beside a roller door
  one saw the bright blue wall that holds the sky. They are now taken from the level's own list of walls (`add_walls`), and with `P2_WALLS=1` the PC build lists what is still missing. 13,056 pixels of that view differed on the
  PC, now none. This is another cause that would fit the invisible wall beside the trailer.
- **Walls kept their old material when the level's script switched it.** In `Hospital` the walls get bloody with the Dude's head injury; ours stayed clean (up to 12,265 of 130,560 pixels on the Vita). The level is now gathered
  anew after such a switch (`world_test_switches`). On the PC, with all 27 switches of the level moved on during play (`P2_SWITCH=FRAME`), no pixel differs. How long the game stands still for it on the Vita was not measured.
- **See-through triangles beside the eye were drawn twice**, once by the chip and once by `draw_cut`. Found by reading the code; they are left to the chip now. It was first taken for the cause of the next
  point, but the view was the same afterwards.
- **An orange light hung in the doorways of `library1`** (up to 53,725 of 130,560 pixels on the Vita; the PC does not show it). A roof window throws its light with a projector, and ours drew that light also on the invisible
  surfaces that mark the ways between two zones. Three such surfaces get it. They are left out now, and the light is gone on the Vita too.
- **A floor in `LowerParadise` was missing** (11,096 pixels on the Vita, 53,149 on the PC; 85 on the PC now). A part of the walls is left out when nearly all its triangles lie in walls that are never drawn, and an invisible
  wall lay in the very plane of the floor. Now a triangle that belongs to a wall that is drawn speaks against that. Nine other levels had lost one part each in this way: `CowPasture`, `ElephantPreserve`, `Industry`,
  `Industry2`, `MilitaryBase2`, `parade`, `parcelcenter`, `suburbs-3` (above the counter of the arcade) and `WestMall`.
- **See-through walls were drawn in no order of distance.** Gratings write their depth, so a near one hid the one behind it. They come farthest first now: gratings on a ceiling of `slaughterhouse` 2,236 pixels before, now none.
- **The frame of a glass door lay under the glass beside it.** The game draws an object whole when its turn on the list of see-through things comes, and some solid objects are on that list as well. Ours does the same now, with
  the game's own mark. A door of `Greenbelt1`: 5,461 pixels on the PC, now none.
- **Holes in the ground of `Greenbelt2`.** A window to the sky lies in the very plane of a flat part of the ground, and 172 triangles of the ground were left out as parts of it. Only walls are asked now. 30,064 of 518,400 pixels
  of a view differed on the PC, now none.
- **Half of the glass doors in `Gayfish` were too clear.** The game sorts the triangles of a see-through mesh anew for each picture, by the farthest corner of each from the eye, farthest first. Ours kept the order of the picture in
  which it had learnt the mesh. Both sides of such a pane write their depth, so seen from behind the near side hid the far one. Ours sorts them too now (`farthest_triangles_first`), for up to 256 triangles. Two doors: 79,487 and
  50,176 pixels on the PC, now none. What the sorting costs on the Vita was not measured.
- **Flags were missing** in `suburbs-4`. Their mesh has no bones but all its corners for each moment, and ours left out everything that is not posed by bones. The game's own code draws them now, in front of the smoke. 1,558 and
  1,287 pixels on the PC, now none.
- **Objects had too few lamps.** The limit that an actor has counts only for meshes with bones; boxes in `WestMall` with a limit of 4 had 8 lamps in the game.
- **The pole of a curtain lay over the cloth** in `rwsblock`. Within one object the game draws the solid parts first. 1,550 pixels on the PC, now none.
- **The check left the level** through ways out that are wide, and compared another one. It keeps farther away from them, and ends when the level changes.
- **Grass was missing** in `Bridge`. A ground can strew small things over itself, and the game's own code draws them now. 75,358 of 518,400 pixels on the PC, now none. With the next fixes, 3 of 123 views of `Bridge` differ on the Vita, two of them holes in the game's own picture; the check ran out of time there.
- **`CowPasture` had no fog.** The level begins in a place without fog, so every look was noted without it. 52,212 pixels on the PC, now 3. On the Vita 260 of 320 views differed before, and 9 of 240 now.
- **A pond of `ElephantPreserve` lay under the layers of its ground.** See-through layers of the ground now come before water. 3,605 pixels on the PC, now none.
- **A strip of wall was missing where the fog ends** in `Bridge`. Walls behind the fog's end are only left out when no sky is drawn. 2,545 pixels on the PC, now none.
- **Flames on a burning cow were missing** in `Bridge`, as they hang on its bones. 6,177 pixels on the PC, now none.
- **Buildings stood in the sky over the walls of `MilitaryBase2`.** The game draws only what reaches into a zone that is seen, and lies in the part of the picture through which it is seen. Ours knew that only for smoke and the
  ground. It holds for walls, objects and people now (`in_hidden_rooms`, `in_seen_zone`), and pieces of walls are cut by zone as well as by place. A view of `MilitaryBase2` 3,282 pixels on the PC, and one from a roof of `DogPound`
  58,845, now none. `do rooms 0` turns it off for walls and fixed objects. What it costs or saves on the Vita was not measured.
- **The sky of `DogPound` was black near the horizon.** All that lies near the eye of the sky was taken for the sky, up to 1,024 pieces, and here the level lies right beside that room: its walls took the place of the clouds. Now only
  what reaches into the zone of the sky counts. 122,245 pixels on the PC, now none. On the Vita, where 92 of 240 views differed before, it was not checked again yet.
- **The measuring build crashed when a level changed**: a report read the names of objects that were gone. It is the build with phases, which is also the one that is played with at the moment.

Differences that stay, and why: the red haze when the player is hurt, which fades between the two pictures; noise on television sets; far trees, hills and roofs that only ours shows; holes that only the game's picture has; and paint on walls behind glass and wire fences, as ours
draws it after everything else. Light thrown on a wire fence also brightens what was drawn before the fence and is seen through its holes; in ours that is everything, in the game only some of it (a gate in `WestMall`, about 4,000 pixels on the PC).

The facade and the rack are right on the console too (0 pixels differ). An invisible wall that was seen in a house beside the trailer fits the first cause, but the spot itself was not found.
Not explained: a face that is darker in ours in one view, and glasses that only ours shows on one man.
