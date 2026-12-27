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
| Touch, the two pistols in the upper left | LB, RB | Previous, next weapon |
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
  looks through a rifle's scope (`RifleWeapon.bZoomed`). Then they are magnifying glasses, minus on the left, plus on the right. The game's own
  bindings have the scope the other way round; `corners.c` swaps the two there. The two hints with these buttons (dying, scope) are about
  zooming, so they have the magnifying glasses too.
- The pictures in `ButtonIcons.utx` are DXT3.
- The Vita has no vibration motor.

On the PC the step `pad BUTTONS LEFT_X LEFT_Y RIGHT_X RIGHT_Y TRIGGERS` of `tools/boot.py --steps` holds a controller (`vita/tests/scenario.c`);
`tap X Y`, `finger X Y`, `finger` and `swipe FROM TO MS` touch the panels.

## Menus

Menus switch to `ShellRootWindow.MinRes` from any narrower picture. `blocks.c` changes that text from `1024x768` to `1060x600` while `Shell.u`
is read, which has the shape of the Vita's screen. The advertisement and the web buttons of the main menu are left out the same way.

START opens the menu during play but does not close it; circle does (tried on the PC, twice in one run).

The game saves the size of its picture when it ends, in the menu that of the menu, and starts with it. `vita_main.c` puts 960x544 back
at each start (`screen_size`).
