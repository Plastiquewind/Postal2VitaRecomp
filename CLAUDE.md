# POSTAL 2 for the PS Vita: notes for agents

The game's x86 code is translated to C (`generated/`), rewritten by `tools/tune.py` (`build/tuned/`), and linked with the host in `vita/host/`. The Android ports
in `C:/AndroidPorts` are the example for how repositories are laid out; there is no shared devkit for the Vita yet.

## Rules

- **Nothing from the game goes into Git**: no game files, translated code, disassembly lists, saves, pictures of the game, or builds. `game_pc/`, `analysis/`, `generated/` and `build/` stay ignored.
- **The repositories in `C:/AndroidPorts` are only read from here**, unless the user asks for a change there.
- **Names are the user's call**: ask before naming or creating a repository, tag or release. Commit locally; push only when asked.
- Code, comments and docs are plain sentences. Numbers in the docs are measured; say how, and what was not measured.

## Build and test

```powershell
python tools/vita_build.py --jobs 8                       # build/vita; P2_PHASES=1 for the measuring build
python tools/boot.py --name NAME --steps "..." LEVEL.fuk  # the PC test; steps: vita/tests/scenario.c
python tools/scene_check.py                               # builds build/boot/boot_check, which compares hand-written parts with the original
```

- A hand-written replacement of a game function is checked against the original in several levels before it goes to the console. The linker puts it in front (`WRAPPED` in `tools/boot.py`).
- `--sound` with `tools/boot.py` writes what is heard to `build/NAME/sound.wav`; `docs/SOUND.md` has the other tests of sound.
- Python scripts that build must be files, not standard input: they start further processes.

## Console

`docs/REMOTE.md`: the Vita is reached over Wi-Fi, one client at a time. Its address is in a file outside Git (`tools/vita_remote.py`).

- A start of a level writes over the autosave: copy it first (`keep_autosave` in `tools/vita_measure.py`).
- Differences of a few milliseconds are judged only with the old and new way taking turns in one scene (`tools/vita_trial.py`).
- Tests with fighting: the command `fight 1` keeps the player from being hurt. The game's own cheats are noted in the saved game.
