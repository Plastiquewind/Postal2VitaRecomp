# Phase 3: the game starts on the PC in ARM form

Done on 2026-12-25. Nothing has run on a Vita yet.

`python tools/boot.py [--seconds N] [game argument]...` builds the whole game as a 32-bit ARM Linux program and runs it
in WSL under QEMU, with no window, sound or input. A map name, such as `suburbs-3.fuk`, starts that level. The installed
game is only read; what the game writes goes to `build/run`, and the log of a run to `build/run.txt`.

## Results

- **Menu.** The game starts, plays the logo scenes, reaches "shell menu - show menu" and goes on until the time limit.
  Its script messages are those of `System/Postal2.log`, a run on Windows from 2023, up to that point (compared by eye).
- **Level.** `suburbs-3.fuk` loads and runs, and the game writes its automatic save. Loading it back works too (tested later, see
  `MEMORY.md`).
- **Checks.** `loadtest.py`: 3,161 links between modules, none wrong. `difftest.py`: 9,556 functions, 109,540 equal
  runs, 10 functions differ, as many as in phase 2. All files of `vita/host` compile with VitaSDK; they were not linked
  or run there, except what the probe of phase 0 uses.

| Peak of the memory the game reserves | |
| --- | --- |
| menu | 222.6 MB |
| first suburbs level | 320.9 MB |
| without `-lazy`, during start-up | over 437 MB, then failure |

## Open problems

- **Memory.** The table above is from before the work described in `MEMORY.md`: by estimate one level fits now, and so does
  changing levels.
- **Speed is unknown.** Times under QEMU (45 s to the menu, 158 s to the level) say nothing about a Vita.
- **Not there yet:** picture (since then there is one on the PC, see `GRAPHICS.md`), sound (`-nosound`; there is now, see `SOUND.md`), input (DirectInput
  is there but reports nothing), video, network, Steam. Functions without an implementation stop the game with
  their name when called: mostly MSVCP120 streams, vorbisfile and Direct3D 8.
- `Editor.dll` and `UWeb.dll` are not lifted. The game logs a missing class `Editor.TransBuffer` and goes on.

## What is worth knowing

- `-lazy` is the game's own switch: sounds are loaded when first used. Without it all speech is loaded at the start.
- Linker stubs (`jmp function`) used to be lifted as second copies of the function, without its landing pad for
  exceptions. They are now other names of the same function (`jump_stubs` in `trial_lift.py`), which also removes about
  13,900 functions.
- `plain_copy` in `trial_lift.py` makes the engine's memcpy take its `rep movsd` path; the other jumps into the middle of
  instruction rows. As that is a word loop, it is a candidate for a native memcpy.
- `_setjmp3` needs a native landing pad in the function that calls it: `guest_setjmp` in `trial_lift.py`.
- Threads take turns, because the registers are global variables (`vita/host/threads.c`). The streaming thread runs;
  the splash window's does not, and `PostThreadMessage` to it must not reach the main thread.
- Reading goes through 32 blocks of 64 KB (`vita/host/files.c`), as the game reads in very small pieces.
- `tools/listing.py` prints the original instructions between two addresses, `tools/disasm.py` from one address on.
