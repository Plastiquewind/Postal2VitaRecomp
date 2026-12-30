#ifndef P2_WORLD_TEST_H
#define P2_WORLD_TEST_H
#include "d3d8.h"
#ifdef WORLD_TEST
typedef struct { float view[16], projection[16]; uint32_t fog[5], fog_on; } world_camera;      /* fog: Direct3D's states 34 to 38 */
extern world_camera world_seen;             /* the last camera of the game's own drawing */
extern uint32_t d3d8_frames;
void world_test_draw(const d3d_state *s, const d3d_draw *d);
void world_test_present(void);
void world_test_draw_all(const world_camera *c);
void world_test_go(const world_camera *c);
void world_test_wait(void);
#else
#define world_test_draw(s, d) ((void)0)
#define world_test_present() ((void)0)
#endif
#endif
