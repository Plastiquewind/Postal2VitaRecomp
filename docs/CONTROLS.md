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
| Touch, the three dots in the upper left | none | Opens a row: flip off, "Get down!", suicide |

START and SELECT together end the game.

`JoystickType=3` in `User.ini` gives the pictures of a PlayStation 3's buttons in the game's hints. While `ButtonIcons.utx` is read, `blocks.c`
turns L2 and R2 into the keys L and R of the same file, and L1, R1 and the two stick buttons into the pictures of the touch buttons.

## Touch buttons

`vita/host/corners.c`; pictures drawn by `tools/corner_art.py`, nothing in them is the game's.

- Drawn over the finished frame, half transparent, solid and larger while pressed. Only while the player walks about: not in menus, on the map
  or in a pause (`P2Player.CurrentScreen`, `LevelInfo.Pauser`; their places in the objects are looked up by name).
- A touch counts within 80 pixels (9 mm) of a picture's middle, for the nearest one, and holds that button until the finger is lifted.
- Crouch stays until it is touched again, because the thumb that would hold it has to walk. A jump, death or a new level ends it too.
- The three dots open a row with what a PC has only on its keyboard. They become a cross, which closes it; it also closes after a choice and by itself after 4 s.
  The game runs on meanwhile. The choices are lines for the game's console (`MiddleFinger`, `DudeShoutGetDown`, `Suicide`), given to it between two updates
  (`corners_act`), so they do not depend on what the keys are assigned to. Suicide shows the grenade first: R does it, L goes back.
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

Entries that only mean something on a PC or are not for this port are left out too, by jumps in the script code; the list is at `changes` in `blocks.c`:

| Menu | Left out |
| --- | --- |
| Main menu | Paradise Lost, Eternal Damnation (programs of their own) |
| New game | The Steam Workshop, or maps of one's own |
| Pause | Achievements |
| Options | Video, achievements, clearing the Steam Workshop |
| Game | Showing achievements |
| Controls | Keys for walking, number keys for weapons, keys for the console and the like, mouse and kind of controller |
| Sound | Kind of sound card (EAX and the like) |
| Performance | The assistant that measures a PC, unlimited view, anisotropic filtering, which the renderer does not have |

The game's picture of an Xbox controller, a keyboard and a mouse is shown before a new game, until one was finished, and as "How to Play" under Controls. One with a Vita
(`tools/how_to_play.py`, made from the game's English picture for the Steam Deck, so it is not in Git) takes its place while `p2Misc.utx` is read, and
fills the screen, where the game keeps such pictures four to three.

Actions, weapons and items stay under Controls, because the controller's buttons are assigned there. Speed, dead zones and turning round of the
sticks are in the two controller menus. Looked at on the PC, each of these menus, and on the Vita the main menu, new game, options, controls, game, performance and both
places of How to Play (31 December).

`texts.c` lets the pause menu say "Quit to LiveArea" instead of "Quit to Desktop", and the statistics after the game's end
"press START" instead of "press Esc" for the cheats, in English and Russian. Each start puts changed copies of `System/shell.int` and
`System/postal2game.int` into the data folder, if they are not there yet; the game's own files stay as they are. In the game's other languages the
menu entry, which none of them translates, takes the main menu's word for "Exit", and "Esc" becomes START; that was tried only with made-up files,
not in the game.

START opens the menu during play but does not close it; circle does (tried on the PC, twice in one run).

The picture is always 960x544; `picture_size.c` puts that into `Postal2.ini` at each start, because the game keeps the menu's size there. Until 31 December a menu
offered 840x476 and 720x408 too. They were not faster in what was measured (`suburbs-3`, standing, measuring build, sizes in turns, 10 s each from the log, the first
ones after the start and after a move left out): 59 to 61 ms a frame at 960x544, 61 at 840x476 and 60 to 65 at 720x408 in one view; 51 to 52 at all three in
another. Fights, fire and rain were not measured.

## Achievements

There is no Steam on the Vita, and the port shows no achievements. Nothing is counted for them any more, which also saves writing the settings after each kill. But two of
them open something: the end of Hestonworld the page "Unlocked" in the options, and the hardest difficulty the custom one. So an achievement is still noted in
`Postal2.ini`, without a word on the screen or from the Dude. The game's scripts read them from there at the start only in a build without Steam, so
`ALevelInfo::IsSteamBuild` answers no (`vita/host/achievements.c`). The changes to `P2AchievementManager` are in `blocks.c`.
