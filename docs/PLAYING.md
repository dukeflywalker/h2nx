# Playing h2nx

## Start the game

1. **Hold R while opening any game** on your Switch until the Homebrew Menu opens. Don't open it from the Album, which doesn't give the game enough memory.
2. Start **h2nx**.

**Expect a lot of stutter the first time you play each level.** Your Switch has to prepare each of the game's graphics effects the first time it meets it, and the game hitches while it does. It saves them as you play, so the next time through, that level runs at full speed without those hitches. Quitting from the HOME menu is fine: at most the last half minute of that work is lost.

## Controls

| Xbox | Switch |
| --- | --- |
| Left and right trigger | ZL and ZR |
| Black | L |
| White | R |
| Start | + |
| Back | − |

For split screen, connect a second controller.

## Settings

To change these, make a text file called `h2nx env.txt` in `/switch/h2nx` on your SD card. Put one setting on each line.

| Setting | What it does |
| --- | --- |
| `RECOMP_VIDEO_WIDESCREEN=0` | 4:3 picture, like an old TV |
| `H2NX_DOCK_60=0` | Docked campaign at 30 fps, as on the Xbox, instead of the experimental 60. The picture stays at a higher resolution |
| `H2NX_DOCK_RES=720` | Always 720p docked. Any number from 480 to 1080 works |
| `H2NX_TUBE=1` | Turns on the experimental [tube TV look](TUBE-TV.md). Press both sticks in to switch it off and on |

## Your saves

They're in `/switch/h2nx/SaveData` on your SD card. Back up that folder to keep them safe.

## If something goes wrong

- **It closes right away.** Start it by holding R on a game, not from the Album. Then check that `/switch/h2nx/game` has the game's files.
- **It's slow docked, or movement looks odd.** Docked campaign runs at an experimental 60 fps. Put `H2NX_DOCK_60=0` in the settings file to go back to 30. If it's still slow, try `H2NX_DOCK_RES=720`.
- **Anything else.** [Open an issue](../../../issues/new/choose) and attach `h2nx.log` from `/switch/h2nx`. If you've started the game again since the problem, attach `h2nx.prev.log` instead.
