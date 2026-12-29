/* A repair of the game: things that were deleted but stayed in the lists by which the engine finds who is near (FCollisionHash).
 * Deleted actors are freed together, 128 or more at a time. One that is still in a list then points at freed memory, and the next search that
 * passes there calls whatever lies in it: "TRAP 82102AE0" after 23 minutes of play in run 41 (build/console/crash_run41_20261227.txt).
 * Leaving the lists, an actor looks into the cells that its present size and place give, not those that it entered.
 * Here the lists are searched for deleted actors before they are freed, and what is found is taken out and named in the log. */
#include "shim.h"
#include "objects.h"
#include "far_ticks.h"
#include "dead_actors.h"
#include "near_actors.h"

#define CLEANUP 0x982216D1u                 /* ULevel::CleanupDestroyed(now): without the word only if there are 128 */
void sub_983FD680(void);                    /* where it jumps to */
#define EDITOR_OR_BUSY 0x9886B2F4u          /* import: while it is set, nothing is freed */
#define DELETED_LIST 0xF8u                  /* ULevel: the first, and in each actor the next */
#define NEXT_DELETED 0xC8u
#define SEARCH 0xF4u
#define SEARCH_KIND 0x985765DCu             /* FCollisionHash's table of functions */
#define LISTS 16384u
#define UNUSED 0x10004u                     /* FCollisionHash: links that are free */
#define LINKS 0x9869AF88u                   /* how many are in use */

static void take_out(uint32_t search)
{
    static uint32_t told;
    for (uint32_t i = 0; i < LISTS; ++i) {
        uint32_t before = search + 4 + 4 * i;
        for (uint32_t link; (link = MEM32(before)) != 0;) {     /* a link: actor, next, cell */
            const uint32_t actor = MEM32(link);
            if (!dead_actors_has(actor)) { before = link + 4; continue; }
            if (told++ < 40) {
                char name[64];
                object_name(name, CLASS(actor));
                host_log("STALE %s %08X was still in a list, taken out\n", name, (unsigned)actor);
            }
            MEM32(before) = MEM32(link + 4);
            MEM32(link + 4) = MEM32(search + UNUSED);
            MEM32(search + UNUSED) = link;
            --MEM32(LINKS);
        }
    }
}

/* The table in near_actors.c sees every actor enter and leave, and takes out what one leaves behind. Going through all lists takes 48 ms on the Vita, so it is
 * done only if the table is not whole or still holds one of the dead. */
static int all_left(uint32_t search, uint32_t level)
{
#ifndef P2_SCENE_CHECK_BUILD                 /* there the search goes on, and would name what the table missed */
    if (!near_actors_knows(search)) return 0;
    for (uint32_t a = MEM32(level + DELETED_LIST); a; a = MEM32(a + NEXT_DELETED)) if (near_actors_has(search, a)) return 0;
    return 1;
#else
    (void)search; (void)level;
    return 0;
#endif
}
uint32_t dead_actors_freed;                 /* how often */
static void cleanup(void)
{
    const uint32_t level = g_ecx, now = MEM32(g_esp + 4), search = MEM32(level + SEARCH);
    uint32_t count = 0;
    for (uint32_t a = MEM32(level + DELETED_LIST); a && count < 128; a = MEM32(a + NEXT_DELETED)) ++count;
    if (count && (now || count >= 128) && !MEM32(MEM32(EDITOR_OR_BUSY)) && search && MEM32(search) == SEARCH_KIND && !all_left(search, level) && dead_actors_collect(level)) take_out(search);
    sub_983FD680();
    ++dead_actors_freed;
}

void stale_links_install(void)
{
    host_replace(CLEANUP, cleanup);
}
