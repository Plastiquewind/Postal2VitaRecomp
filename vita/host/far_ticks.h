/* Updates of far objects (far_ticks.c). */
#ifndef P2_FAR_TICKS_H
#define P2_FAR_TICKS_H
void far_ticks_install(void);
extern int far_ticks_fog;                           /* 0: people behind the fog are updated like others that far away */
void stale_links_install(void);                     /* stale_links.c */
uint32_t far_ticks_player(uint32_t *of_level);     /* the player's controller and level in this frame, or 0 */
void far_ticks_forget(void);                        /* the level goes; pictures are still shown before the next one runs */
void far_ticks_list_changed(void);          /* objects have other places in the level's list */
uint32_t far_ticks_level(void);             /* the one that the player is in */
#endif
