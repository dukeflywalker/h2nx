# Playing h2nx

## Start the game

1. **Hold R while opening any game** on your Switch, and keep holding until the Homebrew Menu opens. Don't open it from the Album: that doesn't give the game enough memory.
2. Start **h2nx**.

**The first start takes seconds**, because the game's graphics were prepared on your computer while it was made.

If the setup or the build said it couldn't prepare them, you'll see a "Preparing graphics" screen the very first time instead, while your Switch gets them ready. This can take 15 to 25 minutes. Plug the Switch in, leave it running, and don't close the game. It happens once. After that, the game starts straight away and plays without shader stutter.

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

You don't need to change anything. If you want to:

1. On your SD card, open the `switch/h2nx` folder.
2. Make a text file there called **`h2nx env.txt`**. (On Windows, check it isn't saved as `h2nx env.txt.txt`.)
3. Put one setting per line, from the table below. Save it, and start the game.

| Setting | What it does |
| --- | --- |
| `H2NX_DOCK_60=0` | Docked campaign at 30 fps, as on the Xbox, instead of the experimental 60 |
| `H2NX_DOCK_RES=720` | Always 720p when docked. Any number from 480 to 1080 works |
| `H2NX_HANDHELD_RES=480` | Always 480p in handheld, like the original. Saves a little battery |
| `RECOMP_VIDEO_WIDESCREEN=0` | 4:3 picture, like an old TV |
| `H2NX_TUBE=1` | The experimental [tube TV look](TUBE-TV.md). Press both sticks in to switch it off and on |
| `RECOMP_XC_LANGUAGE=3` | The game's language. It follows your Switch's language; this picks another: 1 English, 2 Japanese, 3 German, 4 French, 5 Spanish, 6 Italian, 7 Korean, 8 Chinese |

To undo a setting, delete its line.

## Your saves

They're in `switch/h2nx/SaveData` on your SD card. Copy that folder somewhere safe now and then.

## If something goes wrong

- **It closes right away.** Start it by holding R on a game, not from the Album. Then check that `switch/h2nx/game` on your SD card has the game's files in it.
- **It's slow or choppy docked.** Docked campaign runs at an experimental 60 fps. Add `H2NX_DOCK_60=0` to the settings file to go back to 30. If it's still slow, try `H2NX_DOCK_RES=720`.
- **The "Preparing graphics" screen shows every time.** It should only show once. Please [report it](../../../issues/new/choose) with your `h2nx.log`.
- **Anything else.** [Open an issue](../../../issues/new/choose) and attach `h2nx.log` from `switch/h2nx` on your SD card. If you've started the game again since the problem, attach `h2nx.prev.log` instead.
