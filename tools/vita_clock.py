"""Lets the plugin PSVshell (github.com/Electry/PSVshell, v1.1, must be installed) run this game's processor at another clock than 444 MHz, the highest official one.
It writes PSVshell's profile for this game alone; its menu (SELECT and UP) shows and changes the same. It takes effect at the next start or return to the game.

usage: python tools/vita_clock.py 500|444       444 is off: the profile is removed
More heat and use of the battery at 500. What the game really runs at is in its log, "clock: about N MHz".
"""
import ftplib
import io
import struct
import sys

import vita_remote as r

PROFILE = f"ur0:data/PSVshell/profiles/{r.TITLE}"


def profile(mhz):
    """psvs_oc_profile_t: version, for processor, graphics, bus and crossbar whether the number counts, the numbers"""
    return struct.pack("<8s4B4i", b"PSVS0100", 1, 0, 0, 0, mhz, 222, 222, 166)


def write(ip, mhz):
    f = r.connect(ip)
    f.storbinary("STOR " + r.path(PROFILE), io.BytesIO(profile(mhz)))
    f.quit()


def remove(ip):
    f = r.connect(ip)
    try:
        f.delete(r.path(PROFILE))
    except ftplib.error_perm:               # there is none
        pass
    f.quit()


if __name__ == "__main__":
    if sys.argv[1:] not in (["500"], ["444"]):
        sys.exit(__doc__)
    address = r.ADDRESS.read_text().strip()
    write(address, 500) if sys.argv[1] == "500" else remove(address)
    print("from the next start on:", sys.argv[1], "MHz")
