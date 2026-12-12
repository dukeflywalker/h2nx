# h2nx

**An unofficial fan port of Halo 2 (original Xbox) to the Nintendo Switch.** It isn't an emulator: the game's own code is translated to run directly on the Switch.

> [!IMPORTANT]
> **Expect a lot of stutter the first time you play each level.** The first time your Switch meets each of the game's graphics effects, it has to prepare it, and the game hitches while it does. It saves them as you play, so the next time through, that level runs at full speed without those hitches. Push through the first playthrough: it gets smooth.

![The Scarab in Outskirts](docs/images/scarab.jpg)

**There are no Halo 2 files here.** You build the port yourself, from your own copy of the game.

## What works

- **The campaign.** Armory, Cairo Station, Outskirts, Metropolis and part of The Arbiter have been played on a real Switch.
- **30 fps**, like the original, almost all the time in those levels.
- **60 fps docked in the campaign.** *(Experimental.)* The game still runs its world at 30 updates a second, and the port draws a smoothed frame in between. It holds close to 60 in most scenes and dips in busy fights, and the resolution drops further to keep up. Handheld, menus and multiplayer stay at 30. [How to turn it off](docs/PLAYING.md#settings).
- **Real 16:9 widescreen**, without a stretched HUD.
- **Up to 1080p docked.** It drops to 900p or 720p when a scene is too busy, and lower at 60 fps. *(New, and still being tested.)*
- **Split-screen multiplayer** with a second controller.
- **The original sound effects**, like reverb and radio voices.
- **Saves and checkpoints.**

## What doesn't yet

- **No online play or System Link.** That's next.
- **Levels after The Arbiter** haven't been tested on a Switch.
- **Stutter the first time through each level,** while your Switch prepares the graphics (see the note at the top).
- Some sounds are slightly off.
- It has only been tested on one Switch.

## What you need

- A Switch with custom firmware
- Your own Halo 2 disc, the USA/Europe version, as a disc image
- A PC with Linux, or Windows with WSL2, to build it on
- About 5 GB on your SD card

## Get started

1. **[Build it](docs/BUILDING.md).** One command does most of the work.
2. **[Play it](docs/PLAYING.md).** Controls, settings and fixes for common problems.

Please don't ask for a ready-made `.nro`, and please don't share yours. A built one contains code from the game.

## Stay safe

Custom firmware is at your own risk. Keep a backup of your Switch's storage, and know that taking a modded Switch online can get it banned by Nintendo. This project comes with no warranty.

## Help out

Found a bug? [Open an issue](../../issues/new/choose). [How to help](CONTRIBUTING.md) has the ground rules.

## Credits

h2nx stands on other people's work, most of all [halo2-recomp](https://github.com/dalves408/halo2-recomp) by dalves408 and [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nznet. [Everyone is listed here](THIRD_PARTY.md).

A lot of the work was done with AI (Claude).

## License and legal

h2nx's code is under the [GNU GPL v3](LICENSE).

Halo 2 © Microsoft Corporation. h2nx is not endorsed by or affiliated with Microsoft, Bungie or Nintendo. The screenshots were created under Microsoft's ["Game Content Usage Rules"](https://www.xbox.com/en-US/developers/rules) using assets from Halo 2, and aren't covered by the GPL. They're from a PC test build that uses the same renderer.
