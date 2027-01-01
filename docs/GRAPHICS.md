# Graphics

State on 2026-12-25: the game draws on the PC, in ARM form, through its own Direct3D 8 renderer. The
Vita's renderer is written and links into the app, but has never run on a Vita.

## Route

The game has two renderers. `D3DDrv.dll` (Direct3D 8) is its default; `OpenGLDrv.dll` needs a large part of desktop OpenGL.
The port uses `D3DDrv`:

    D3DDrv (lifted) -> vita/host/d3d8.c (Direct3D 8: resources and state) -> d3d8.h -> a renderer

The host reports a card with eight texture stages and no vertex or pixel shaders. `D3DDrv` then takes its path for such
cards and never uses the shader assembler it contains. What is lost: effects the game only draws with pixel shaders. Which
those are, and how they look without, was not compared with a PC.

The renderer behind `d3d8.h` keeps the resources (textures, buffers) and has three functions: clear, draw, present.

- **PC:** `vita/tests/soft3d.c`, in software, 10 to 45 s a frame under QEMU. It follows Direct3D's fixed-function rules and
  gives the reference pictures.
- **Vita:** `vita/host/gxm.c`, with shaders that `vita/host/shaders.c` writes for each kind of material. Both follow `soft3d.c`.

## Pictures

`python tools/boot.py --draw --name NAME --steps "20:shot street|3:end" suburbs-3.fuk` writes `build/NAME/street.png`. The
pictures show the game's own art: keep them private.

Looked at by eye, 960 x 544: menu scene, `suburbs-3` (first person and from behind), `suburbs-1` through a real exit,
`Hospital`, `Brewery` (its dark opening scene), `Credits`. Geometry, textures, cut-out leaves, light maps, sky, characters and
the health display look right. Not seen: the menu's text, people in the street, fire, blood, water, shadows, mirrors, movies.
There was no comparison with the game on Windows.

## What it takes (measured with these pictures)

| Place | Draws | Triangles | Kinds of material | Textures | Buffers |
| --- | --- | --- | --- | --- | --- |
| menu | 23 | 5,674 | 5 | 6 MB | 0.3 MB |
| `suburbs-3`, start | 438 | 51,444 | 16 | 64 MB | 9 MB |
| `suburbs-3`, from behind | 473 | 55,430 | 14 | 65 MB | 9 MB |
| `suburbs-1`, after the exit | 536 | 63,195 | 19 | 56 MB | 8 MB |
| `Hospital` | 78 | 11,313 | 9 | 55 MB | 7 MB |

- **Video memory:** at most 78 MB for textures, buffers and the screen, at full texture size. The Vita has 112 MB of it
  (measured, `analysis/portprobe_log.txt`). More textures load while one walks through a level, so the most in
  play will be higher.
- **Materials:** 23 kinds in all these pictures (stages, light, fog, alpha test; blending not counted). Each needs a shader, so
  there are few enough to build ahead. More will turn up in play.
- **Main memory:** the resources are not part of the numbers in `MEMORY.md`. On the Vita they belong in video memory.

## The Vita's renderer

- **Shaders** come ready-made with the app (`shaders.bin`, see "Ready-made shaders"). One that is missing there is compiled on the
  console by `libshacccg.suprx` (which its owner installs), and kept in `ux0:data/postal2/shaders` with its text (`.txt`; `.cg` when it failed).
- **Memory:** textures, targets and fixed buffers in video memory; a texture has no copy in main memory. Buffers the game
  keeps changing are copied, draw by draw, into a 14 MB ring.
- **Missing:** points and lines, drawing into a cube's face or a smaller level, reading back what was drawn. Each says so once in
  the log.
- `ux0:data/postal2/shots` gets the frames 60 and 600 as pictures.
- Speed is unknown.

`python tools/shader_check.py` compiles the shader texts as C++ and runs them next to `soft3d.c`, for every vertex and pixel
of the test scenes. It checks the arithmetic, not Sony's compiler, the chip's own settings (blending, depth, texture layout) or
half precision.

Result on 2026-12-25, no wrong vertex or pixel (limit 1.5 of 255 steps):

| Scene | Draws | Vertices | Pixels |
| --- | --- | --- | --- |
| menu | 23 | 6,393 | 1,731,192 |
| `suburbs-3` | 436 of 438 | 49,059 | 2,428,629 |
| `Hospital` | 78 | 12,102 | 1,269,206 |
| `Brewery` | 9 | 659 | 7,586,300 |

The check found one fault, now fixed: spotlights with a falloff of 0 lit things outside their cone. Two draws of `suburbs-3` had
no compiled shader in the second run and were not compared. The menu and `Hospital` ran once more after the fix; the other two did not.

## First run on the console

1. `python tools/vita_copy.py DRIVE` (VitaShell in USB mode, "USB device" set to sd2vita): 3.5 GB, without the expansions and movies.
2. Install `ux0:data/postal2.vpk` in VitaShell, start POSTAL 2. START and SELECT together end it.
3. Back in USB mode: `python tools/vita_log.py DRIVE/data/postal2/log.txt`, and look at `data/postal2/shots`.

Results of the runs on 2026-12-25: the intro and the main menu are drawn right by eye, the intro at about 54 frames a second, the menu
at about 24. The menu is 1024 x 768 whatever the screen is; `gxm.c` scales such pictures to the screen, with their own proportions.

## Shaders that were left out (found in run 33)

From run 30 at the latest, the Vita made no new shaders: `libshacccg.suprx` did not load, and what needed a new one was not drawn (47 texts of
vertex shaders lay in `shaders/` as `.cg`). The log named only the error of the second place it looks in (80010002, no such file). Suspected cause: the
20 MB for the compiler were taken before its module was loaded. Since run 34 the module comes first, and each place's error is logged. Run 34
confirms it: the compiler loads and made 20 missing shaders in the first minutes of `suburbs-3`, each once, 0.1 to 1.8 s during which the game stands still. The PC cannot show this fault, it has no such compiler.

## Ready-made shaders

All Vitas have the same graphics chip, so what one compiles runs on every other. `tools/ready_shaders.py`:

1. `collect` plays every level of the single game on the PC, walks, looks around and shoots, and notes the key of each shader (`P2_KEYS`: every
   frame, without drawing). With `--shift N` the weapons are others. Two passes over all 97 levels: 891 keys. With `--world` it is
   what our own renderer needs (`world_test.c`, `build/boot/boot_world`), from the start of each level.
2. `list` makes the texts. A vertex shader depends on the lights that shine on a thing, up to eight of three types. Their order changed the text but not
   the picture, so `shader_keys()` now sorts them; that leaves 165 mixes. Materials seen with at least five mixes get all of them, the others the 40
   most common. Each known shader is also made with and without fog, pixel shaders with and without the test for transparency.
3. `send` puts the list on the Vita and starts the game, which compiles instead of playing (`gpu_make_shaders`, before the game is loaded). The compiler
   leaks about 0.1 MB a shader and after some 440 large ones fails for good, so the app starts itself anew every 300. It can be interrupted: what
   is made is kept in `made.bin`.
4. `fetch` gets them and writes `build/ready/shaders.bin`, which `vita_build.py` puts into the package and `vita_remote.py update` into the installed app.

The PC never asks for the pixel shaders whose pixels dissolve where the fog ends (`SHADER_DISSOLVES`, `docs/SPEED.md`), so `list` adds one for each that has fog, and `shader_check.py` does not compare them.

A shader is found by the hash of its text. After a change of `shaders.c` run 2 to 4 again (only changed texts are compiled); after a change of the
keys in `shaders.h` also 1. If a run's log has a line `graphics: shaders/...`, the list lacked that one: if it was compiled, its text is on the
console; "was on the card" means an earlier run had compiled it (this line exists since run 38).

How complete is it? All 37 shaders that only the second pass met were in the list made from the first. Of 35 pixel shaders the Vita had needed while playing,
the levels showed 34; the last, a shiny thing without fog, is why fog goes both ways. Not collected: multiplayer maps, `Paradise Lost`, `ShareThePain`.

Checked after sorting the lights, with `shader_check.py`: 13.6 million pixels and 62,000 vertices in four scenes, none wrong.

Made on the Vita: 6191 of 6193 (the compiler refuses two), 12 MB. Run 37 is the first with them: `suburbs-3` and its pause menu used 130 vertex and
32 pixel shaders and compiled none. Not ruled out: that some came from the card's old folder, which holds 68 vertex shaders the app does not have, all
from before the lights were sorted. Run 38 would say so in its log.
