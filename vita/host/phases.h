/* Times of the parts of a frame (phases.c). Does nothing in a usual build. */
#ifndef P2_PHASES_H
#define P2_PHASES_H
void phases_install(void);
int phases_go(const char *text);               /* the player goes to "X Y Z YAW TIMED"; -1: not now */
void phases_command(const char *command);
/* survey.c: what lighter settings gain */
extern int survey;
void survey_set(int which);
unsigned survey_people(void);
void survey_tour(int on);
void survey_frame(void);
/* gxm.c: how long the graphics chip worked, and how long the drawing side waited for it or for the screen; sums in us. size: of the picture, in eighths */
void gpu_watch(int on);
void gpu_watched(uint32_t *chip, uint32_t *waited, uint32_t *size);
void phases_give(const char *class);
void phases_fight(void);                        /* each frame: after the command "fight 1" the player cannot be hurt and has shots left */
void phases_place(const char *text);            /* the same between the next two frames, asked for by another thread */
extern int weapon_strip_own;                /* weapon_strip.c */
#endif
