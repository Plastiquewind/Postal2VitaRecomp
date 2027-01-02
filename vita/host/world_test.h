#ifndef P2_WORLD_TEST_H
#define P2_WORLD_TEST_H
#include "d3d8.h"
#ifdef WORLD_TEST
typedef struct { uint32_t color; float start, end; } world_fog;                         /* end 0: none */
typedef struct { float view[16], projection[16], sky_view[16], sky_at[3]; world_fog fog, sky_fog; float ground[5]; int sky, no_ground, ranged; float viewer[3]; uint32_t eye_zone, tags, tag[32]; uint64_t zones; float zone_box[64][4]; } world_camera;
/* zones: one bit for each of the first 64 zones that is seen, 0: not known; zone_box: through which part of the picture, from left and below to right and above */
/* no_ground: its zone is not seen from here (1), or only through this part of the picture, from left and below to right and above, and from this depth on (2); viewer: from where the game measures how far objects are, if it does (ranged); tag: objects that this zone leaves out */
void world_test_scene(world_camera *c, uint32_t scene);    /* from a FLevelSceneNode: the camera, and what moves; for the game's thread */
extern uint32_t d3d8_frames;
void world_test_draw(const d3d_state *s, const d3d_draw *d);
void world_test_present(void);
void world_test_install(void);
int world_draws(void);                      /* phases.c: our renderer is chosen, and has the level */
void world_test_draw_all(const world_camera *c);
/* The game shows a picture when the next Draw begins. With a world from here in it the order is another: the world, drawn while the game updates; what the game
 * draws over it in the next Draw; and the picture is shown when that is over. */
void world_test_go(const world_camera *c);
int world_test_inside(void);                /* the picture that the game draws on has a world from here */
void world_test_draw_over(int without_scene);
void d3d8_show(void);                       /* d3d8.c */
void world_test_wait(void);
void world_test_marks_drawn(uint32_t scene, int yes);
void world_test_particles(uint32_t scene, uint32_t renderer, const world_camera *c);      /* the game draws them over the world */
const world_camera *world_test_camera(void);              /* of the world in the picture */
int world_test_learning(void);              /* the game has to draw this frame itself, once world_test_scene was called */
int world_test_mirror(void);                /* a mirror is in view: the game draws the whole picture, as there are no reflections here */
void world_test_learn_unseen(uint32_t scene, uint32_t renderer);      /* behind the game's drawing: what it was to draw and left out */
void world_test_learnt(void);               /* and has done so */
/* The game walks through its scene only so that objects become known: what it draws on the picture between these two calls is looked at, but not drawn. The world in the
 * picture was made with the camera of the update before; the game's own drawing would be ahead of it by one, and the next picture the same once more. */
void world_test_mute(int on);
int world_test_muted(const d3d_state *s);
void world_test_forget(void);               /* before a level goes */
void world_test_parts_go(void);             /* before the renderer throws away its buffers and textures, as when the screen is set up again: our pieces are made of them */
int world_test_ready(void);                 /* the level was drawn once as a whole, and its pieces are there */
#else
#define world_test_draw(s, d) ((void)0)
#define world_draws() 0
#define world_test_muted(s) 0
#define world_test_present() ((void)0)
#define world_test_forget() ((void)0)
#define world_test_parts_go() ((void)0)
#endif
#endif
