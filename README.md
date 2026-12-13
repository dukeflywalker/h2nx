# h2nx

**Halo 2 (original Xbox) running natively on a Nintendo Switch.** It's an unofficial fan port, not an emulator: the game's own code is translated so the Switch can run it directly.

![The Scarab in Outskirts](docs/images/scarab.jpg)

**No Halo 2 files are included.** You make the port yourself on your computer, from your own copy of the game. It takes one command.

## What works

- **The campaign.** Armory, Cairo Station, Outskirts, Metropolis and part of The Arbiter have been played on a real Switch.
- **30 fps**, like the original, almost all the time in those levels.
- **60 fps docked in the campaign.** *(Experimental.)* The game still updates its world 30 times a second, and the port draws a smoothed frame in between. It holds close to 60 in most scenes and dips in busy fights.
- **A sharp picture.** Up to 1080p docked and 720p handheld. It lowers the resolution for a moment when a scene gets too busy.
- **Real 16:9 widescreen**, without a stretched HUD.
- **No shader stutter.** The very first time you start it, your Switch prepares all of the game's graphics, which can take 15 to 25 minutes. It happens once. After that, it starts straight away and levels play smoothly from the start.
- **Split-screen multiplayer** with a second controller.
- **The original sound effects**, like reverb and radio voices.
- **Saves and checkpoints.**

## What doesn't work yet

- **Online play and System Link.** That's next.
- **Levels after The Arbiter** haven't been tested on a Switch yet.
- Some sounds are slightly off.
- It has only been tested on one Switch.

## What you need

- **A Switch with custom firmware** that can open the Homebrew Menu.
- **Your own Halo 2 disc**, the USA/Europe version, copied to your computer as a disc image (a `.iso` file).
- **A computer** with Linux, or Windows 10 or 11.
- **About 20 GB free** on the computer and **5 GB free** on your Switch's SD card.

## How to get it

1. **[Make it on your computer](docs/BUILDING.md).** You install two programs, download one file, and run one command.
2. **[Copy it to your Switch and play](docs/PLAYING.md).** Controls, settings and fixes for common problems are there too.

Please don't ask for a ready-made `.nro`, and please don't share yours. A finished one contains code from the game.

## Stay safe

Custom firmware is at your own risk. Keep a backup of your Switch's storage. Taking a modded Switch online can get it banned by Nintendo. This project comes with no warranty.

## Help out

Found a bug? [Open an issue](../../issues/new/choose). [How to help](CONTRIBUTING.md) has the ground rules.

## Credits

h2nx stands on other people's work, most of all [halo2-recomp](https://github.com/dalves408/halo2-recomp) by dalves408 and [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nznet. [Everyone is listed here](THIRD_PARTY.md).

A lot of the work was done with AI (Claude).

## License and legal

h2nx's code is under the [GNU GPL v3](LICENSE).

Halo 2 © Microsoft Corporation. h2nx is not endorsed by or affiliated with Microsoft, Bungie or Nintendo. The screenshots were created under Microsoft's ["Game Content Usage Rules"](https://www.xbox.com/en-US/developers/rules) using assets from Halo 2, and aren't covered by the GPL. They're from a PC test build that uses the same renderer.
