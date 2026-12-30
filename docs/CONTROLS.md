# Controls

The Steam version of Postal 2 knows Xbox controllers (XInput): it has bindings for them in `User.ini` (`Joy1` to `Joy16`, `JoyX`,
`JoyY`, `JoyU`, `JoyV`), moves through its menus with them, and turns them on by itself when it finds one at the start. So the host only answers
`XInputGetState` (`vita/host/input.c`) with the Vita's controls (`vita/host/pad_vita.c`).

| Vita | Xbox | In the game, as `User.ini` has it |
| --- | --- | --- |
| Left stick | Left stick | Walk; moves the pointer in menus |
| Right stick | Right stick | Look |
| R, L | Triggers | Fire, second attack |
| Cross | A | Jump; choose in menus; skip scenes |
| Circle | B | Zipper; back in menus |
| Square | X | Use the chosen item |
| Triangle | Y | Hands / last weapon |
| Left, right | Left, right | Previous, next item |
| Up, down | Up, down | Drop item, drop weapon; move in menus |
| START, SELECT | Start, Back | Menu, map |
| Touch, the two pistols above the man in the lower left | LB, RB | Previous (lower), next weapon (upper) |
| Quick swipe over the back panel, left or right | LB, RB | Previous, next weapon |
| Touch, the man in the lower left | Left stick button | Crouch until the next touch |
| Touch, the boot in the lower right | Right stick button | Kick |

START and SELECT together end the game.

`JoystickType=3` in `User.ini` gives the pictures of a PlayStation 3's buttons in the game's hints. While `ButtonIcons.utx` is read, `blocks.c`
turns L2 and R2 into the keys L and R of the same file, and L1, R1 and the two stick buttons into the pictures of the touch buttons.

## Touch buttons

`vita/host/corners.c`; pictures drawn by `tools/corner_art.py`, nothing in them is the game's.

- Drawn over the finished frame, half transparent, solid and larger while pressed. Only while the player walks about: not in menus, on the map
  or in a pause (`P2Player.CurrentScreen`, `LevelInfo.Pauser`; their places in the objects are looked up by name).
- A touch counts within 80 pixels (9 mm) of a picture's middle, for the nearest one, and holds that button until the finger is lifted.
- Crouch stays until it is touched again, because the thumb that would hold it has to walk. A jump, death or a new level ends it too.
- A swipe is 170 pixels (2 cm) mostly sideways within 0.3 s, and is one weapon until the finger is lifted. Resting and slow fingers do nothing.
- The panels are looked at 60 times a second by the system and gone through from its record, so short taps between two frames count.
- When the radar is there (`RadarState`), kick moves to the left of it.
- The game uses the weapon buttons to zoom while the player dies (`Dead`, `PlayerSuicid...`), steers with the radar (`PlayerRadarTargetting`) or
  looks through a rifle's scope (`RifleWeapon.bZoomed`). Then they are magnifying glasses, minus below, plus above. The game's own
  bindings have the scope the other way round; `corners.c` swaps the two there. The two hints with these buttons (dying, scope) are about
  zooming, so they have the magnifying glasses too.
- The pictures in `ButtonIcons.utx` are DXT3.
- The Vita has no vibration motor.

On the PC the step `pad BUTTONS LEFT_X LEFT_Y RIGHT_X RIGHT_Y TRIGGERS` of `tools/boot.py --steps` holds a controller (`vita/tests/scenario.c`);
`tap X Y`, `finger X Y`, `finger` and `swipe FROM TO MS` touch the panels.

## Menus

Menus switch to `ShellRootWindow.MinRes` from any narrower picture. `blocks.c` changes that text from `1024x768` to `1060x600` while `Shell.u`
is read, which has the shape of the Vita's screen. The advertisement and the web buttons of the main menu are left out the same way.

Entries that only mean something on a PC are left out too (30 December 2026), by jumps in the script code; the list is at `changes` in `blocks.c`:

| Menu | Left out |
| --- | --- |
| Main menu | Paradise Lost, Eternal Damnation (programs of their own) |
| Options | Clearing the Steam Workshop |
| Controls | Keys for walking, number keys for weapons, keys for the console and the like, mouse and kind of controller, How to Play (a picture of an Xbox controller, keys and mouse) |
| Video | Window mode, triple buffering, OpenGL; brightness, contrast and gamma, which the renderer does not carry out |
| Sound | Kind of sound card (EAX and the like) |
| Performance | Anisotropic filtering, which the renderer does not have |

Actions, weapons and items stay under Controls, because the controller's buttons are assigned there. Speed, dead zones and turning round of the
sticks are in the two controller menus. Looked at on the PC, each of these menus; not on the Vita yet.

`texts.c` lets the pause menu say "Quit to LiveArea" instead of "Quit to Desktop", and the statistics after the game's end
"press START" instead of "press Esc" for the cheats, in English and Russian. Each start puts changed copies of `System/shell.int` and
`System/postal2game.int` into the data folder, if they are not there yet; the game's own files stay as they are. In the game's other languages the
menu entry, which none of them translates, takes the main menu's word for "Exit", and "Esc" becomes START; that was tried only with made-up files,
not in the game.

START opens the menu during play but does not close it; circle does (tried on the PC, twice in one run).

The video menu offers 960x544, 840x476 and 720x408 (`picture_size.c`), all in the shape of the screen; the smaller ones are scaled up to it. The
game's script leaves out everything under 1024x600, so the list was empty before `blocks.c` changed that limit to 640x400. "Restore
Defaults" there set 1280x720, now 960x544. Menus themselves stay at 1060x600. A new size shows when the menu is left. Answering "No" to the
question after "Apply" does not take a size back: the game does that only for sizes that are not below the menu's.
Tried on the Vita on 28 December: the list, 840x476 through the menu, and that the next start has it. After any change of size the game reads its
textures again; the first picture after leaving the menu had none yet, one taken seconds later was right.

The smaller sizes are not faster in what was measured (`suburbs-3`, standing, measuring build, sizes in turns, 10 s each from the log, the first ones
after the start and after a move left out): 59 to 61 ms a frame at 960x544, 61 at 840x476 and 60 to 65 at 720x408 in one view; 51 to 52 at all three in another. Fights, fire
and rain were not measured.

The game saves the size of its picture when it ends, in the menu that of the menu, and starts with it. `picture_size.c` keeps the last
size chosen for play in `save/picture.txt` and puts it back at each start.
