/* There is no Steam on the Vita, and the port shows no achievements (the rows for P2AchievementManager in blocks.c). One of them opens something in the
 * game, though: HestonworldEnding, the page "Holidays" in the options. The scripts take the achievements from the settings only in a build without
 * Steam; in one with it they wait for Steam's answer, which never comes, and everything earned is gone after a restart. So
 * ALevelInfo::IsSteamBuild says no here. In the menus it otherwise only chooses between two ways to a shop, which blocks.c leaves out. */
#include "shim.h"

void __real_sub_98486620(void);
void __wrap_sub_98486620(void);
void __wrap_sub_98486620(void)
{
    const uint32_t result = MEM32(g_esp + 8);       /* execIsSteamBuild(the script's frame, where the answer goes) */
    __real_sub_98486620();
    MEM32(result) = 0;
}
