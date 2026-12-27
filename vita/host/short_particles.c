/* A repair of the game: particles that live shorter than a frame, such as the flash at the barrel of a gun (50 ms), were never drawn.
 * The engine gives a new particle the age it would have if it was made at the right moment within the frame, and marks it, so that the same update
 * does not add the frame's length to its age again. A particle that would be older than its lifetime starts over with the rest of that age, but
 * without the mark: the whole frame is added, and it is gone before it is drawn. The game does so on a PC as well, with frames
 * longer than 60 ms in the case of the flash. Here the mark is put back, so such a particle is seen in one frame.
 * The rest of the age is as good as random, and the flash fades, so in its only frame it could be hardly visible: it is shown in the
 * first quarter of its life. */
#include "shim.h"

/* UParticleEmitter::SpawnParticle: index, age, flags, more flags, place; the emitter in ecx */
void __real_sub_9842AA10(void);
void __wrap_sub_9842AA10(void);
#define PARTICLES 0x314u                    /* UParticleEmitter */
#define PARTICLE_SIZE 0x88u
#define AGE 0x70u                           /* a particle */
#define PARTICLE_FLAGS 0x80u
enum { ALIVE = 1, NEW = 4 };

void __wrap_sub_9842AA10(void)
{
    const uint32_t emitter = g_ecx, index = ARG(0), flags = ARG(2);
    __real_sub_9842AA10();
    const uint32_t particles = MEM32(emitter + PARTICLES);
    if (!(flags & NEW) || !particles) return;
    const uint32_t at = particles + index * PARTICLE_SIZE + PARTICLE_FLAGS;
    if ((MEM32(at) & (ALIVE | NEW)) != ALIVE) return;
    MEM32(at) |= NEW;
    MEMF(at - PARTICLE_FLAGS + AGE) /= 4;
#ifdef LINE_CHECK_CHECK
    static uint32_t kept;
    if (++kept <= 40 || kept % 100 == 0) host_log("SHORT PARTICLES: %u kept, age %.3f of %.3f s\n", (unsigned)kept, (double)MEMF(at - 0x10), (double)MEMF(at - 0xC));
#endif
}
