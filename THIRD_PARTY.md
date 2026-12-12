# Credits and licenses

h2nx as a whole is under the [GNU GPL v3](LICENSE). It's built from these:

| Project | What it's used for | License |
| --- | --- | --- |
| [halo2-recomp](https://github.com/dalves408/halo2-recomp) by dalves408 | The PC port this one is based on: the game's fixes, its title update installer, and more | GPL-3.0 |
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nznet | The recompiler, and the Xbox system it runs on | MIT |
| [SSX3NX](https://github.com/sBananz/SSX3NX) by sBananz | The Vulkan renderer and Switch parts | GPL-3.0 |
| [OpenTrickyNX](https://github.com/DevCrashDay/OpenTrickyNX) by DevCrashDay | The Switch work SSX3NX started from, and the Vulkan driver files the build downloads | GPL-3.0-only |
| [xemu](https://github.com/xemu-project/xemu) | The Xbox's sound and graphics chips | LGPL-2.1-or-later, and GPL-2.0-or-later for the sound programs' interpreter |
| [halo2-decompiled](https://github.com/kirklandsig/halo2-decompiled) | Understanding the game's code. None of it is included | GPL-3.0-or-later |

SSX3NX in turn credits [SSX3-recomp](https://github.com/koenhendriks/SSX3-recomp) by Koen Hendriks, [OpenTricky](https://github.com/GiZcesi/OpenTricky) by GiZcesi and [SSX Tricky PC](https://github.com/MatiasRiveraC/SSX-Tricky-PC) by MatiasRiveraC.

The toolkit's own list, file by file, is in [xboxrecomp-toolkit/NOTICE](xboxrecomp-toolkit/NOTICE), and where the renderer came from is in [nx/vk/PROVENANCE.md](nx/vk/PROVENANCE.md).

What you build also contains [libnx and devkitPro's libraries](https://devkitpro.org/), [Mesa](https://mesa3d.org/)'s NVK driver (MIT), [SDL](https://www.libsdl.org/) (zlib) and [zstd](https://github.com/facebook/zstd) (BSD).

Halo 2 is © Microsoft Corporation, and was made by Bungie. Thank you for a great game.
