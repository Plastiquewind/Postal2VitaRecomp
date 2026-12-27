/* Included before the translated code on the Vita. The shared model counts every loop's iterations, so that a thread which
 * loops for long gives way to others. Here the threads give way when the game asks for its messages (window.c), sleeps or
 * waits, and loops cost nothing more. */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#undef RECOMP_BACKEDGE
#define RECOMP_BACKEDGE() ((void)0)
