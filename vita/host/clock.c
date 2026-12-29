/* The processor's clock, for the log. 444 MHz is the highest that an app may ask for (500 is refused, 802B0000). The plugin PSVshell can set 500 from
 * outside, by a profile for this game (tools/vita_clock.py), and the system then still names another number. So the clock is measured: a loop that uses no memory
 * takes 8.65 cycles a round. */
#include "shim.h"
#include <psp2/power.h>

#define ROUNDS 20000u
void clock_line(void);
void clock_line(void)
{
    uint32_t least = ~0u;
    for (int k = 0; k < 3; ++k) {
        uint32_t left = ROUNDS;
        const uint64_t began = host_ticks_us();
        __asm__ volatile("1: subs %0, %0, #1\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n add r3, r3, r3\n bne 1b" : "+r"(left) :: "r3", "cc");
        const uint32_t us = (uint32_t)(host_ticks_us() - began);
        if (us < least) least = us;
    }
    const int warm = scePowerGetBatteryTemp();
    host_log("  clock: about %u MHz; battery %d %%, %d.%02d degrees, %s\n", (unsigned)(ROUNDS * 865u / 100u / least), scePowerGetBatteryLifePercent(), warm / 100, warm % 100,
             scePowerIsPowerOnline() ? "plugged in" : "not plugged in");
}
