# Vita Port Probe

A small app that checks the toolchain and measures what the port needs to know: usable RAM, CPU speed on one and three
cores, and vitaGL drawing. It contains nothing from the game.

Build (PowerShell; CMake and Ninja on `PATH`):

```powershell
$env:VITASDK = 'C:\vitasdk'
$env:PATH = "C:\vitasdk\bin;$env:PATH"
cmake -S probe -B build/probe -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/probe
```

On the Vita (HENkaku or Enso, "Enable Unsafe Homebrew" on, your own `libshacccg.suprx` in `ur0:data/`):

1. Copy `build/probe/portprobe.vpk` over with VitaShell and install it.
2. Start "Vita Port Probe". The screen stays black for some seconds during the measurements, then a triangle spins.
3. Let it run for a minute, then press START. It then tests memory at a fixed address, which needs the kubridge
   plugin (`*KERNEL` section of `ur0:tai/config.txt`); without it the app may close with an error. That is expected.
4. Copy back `ux0:data/portprobe/log.txt`. The memory and CPU results are written even if the triangle never appears.
