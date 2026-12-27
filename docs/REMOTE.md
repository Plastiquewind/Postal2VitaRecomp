# Working with the Vita over Wi-Fi

The plugin [vitacompanion](https://github.com/devnoname120/vitacompanion) 1.13 runs on the Vita: FTP on port 1337, commands on 1338, no password.
`tools/vita_remote.py` uses it:

- `update` puts `build/vita/eboot.bin` into the installed game (13 s). End the game first: `cmd "quit PSTL00002; wait 4s"`.
- `cmd "launch PSTL00002"`, `cmd "press cross; wait 200ms; release cross"`, `cmd "press left-stick 128 0; wait 3s; release left-stick"`.
- `shot FILE.png`: the game's next picture. The app looks once a second for `shot.txt` in its folder.
- `log`, `get`, `put`, `ls`.
- A log that stops without `the game ends`, `FAULT` or `TRAP` may only mean that the game is suspended on the home screen: then all its threads stand still.
  `cmd "press ps; wait 200ms; release ps; wait 2s; launch PSTL00002"` brings it back; `launch` alone did not.

`tools/vita_measure.py` starts `suburbs-3` through `args.txt`. The game autosaves at the start of a level, so each measurement writes over the
autosave (`Save21.usa`). The tool copies the old one to `build/console/saves/TIME` first; the runs up to 39 did not. Saves made by hand have other numbers
and stay as they are.

With the screen off, `launch` answers "Launched." but nothing starts (seen once, 26 December). `cmd "screen on; wait 2s; press ps; wait 200ms; release ps; wait 3s; launch
PSTL00002"` helped; `vita_measure.py` now does this. The FTP server takes one client at a time: do not look at the log while another tool measures.

The profiler stops the game when sound is on: start with `-nosound` for it (`SOUND.md`).

A build with `P2_PHASES=1` also reads `ux0:data/postal2/go.txt`: a place, a weapon or a line for the console (`vita/host/phases.c`).

`update` puts each file beside the one in use and swaps them once it is whole (27 December: the Vita's Wi-Fi lost up to 40 % of the packets for an hour). Files that were sent before are left out.
