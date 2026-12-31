/* What the app needs from the player's copy of the game (first_start.c). */
#ifndef P2_FIRST_START_H
#define P2_FIRST_START_H
/* `modules` gets the programs of the game as this build expects them, `data` the settings; both only when they are not there yet.
 * Returns NULL, or what the player has to know and do. */
const char *first_start(const char *game, const char *modules, const char *data);
#endif
