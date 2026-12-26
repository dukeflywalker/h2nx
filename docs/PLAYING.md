# Playing h2nx

## Start the game

1. **Hold R while opening any game** on your Switch, and keep holding until the Homebrew Menu opens. Don't open it from the Album: that doesn't give the game enough memory.
2. Start **h2nx**.

**Built with `--on-switch`, or on a Mac?** Put your disc image in `switch/h2nx`, beside `h2nx.nro`. The first start asks how to play it: straight from the image, or installed to the card (about 4.5 GB, once; the image can then be deleted). It also asks for the processor's speed: faster can smooth big fights, with more heat and less battery. To change that later, edit `cpu_mhz` in `switch/h2nx/h2nx start.txt` (0, 1224 or 1785).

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

The face buttons go by position, as on an Xbox controller: the bottom button is A. To use the Switch's labels instead, so its A button is A, choose **Buttons: Switch positions** in h2nx Settings.

For split screen, connect a second controller. Two players play side by side.

## Settings

You don't need to change anything. If you want to, open **Settings** from the main menu and choose **h2nx Settings**, the item that shows a hologram handheld. In a campaign, press Start and choose **h2nx Settings**, just above Save and Quit. In a multiplayer game it's the last item of **Controller Settings** in the pause menu.

| Setting | Choices |
| --- | --- |
| Handheld frame rate | 30, as on the Xbox, or an experimental 60 in a one-player campaign. At 60 the graphics chip runs a bit faster (384 MHz instead of 307, a handheld speed Nintendo's own games use), so the battery runs down sooner. A clock tool that keeps putting its own speed back wins: after three tries h2nx leaves the speed to it, so give h2nx's handheld profile 384 MHz there or leave h2nx out of it |
| Handheld resolution | Sharp, using the screen's full width, or Original: the Xbox's narrower 4:3 width stretched to fill the screen, softer but faster |
| Docked frame rate | An experimental 60 in a one-player campaign, or 30 as on the Xbox |
| Docked resolution | Auto, as high as your TV allows while keeping the frame rate, or always 1080, 900 or 720 |
| Text language | Your Switch's language, or English, Japanese, German, French, Spanish, Italian, Korean or Chinese |
| Buttons | Xbox positions or Switch positions |
| CRT effect | Off, or On to make the picture look like an old tube TV |
| CRT style | Which tube TV look, from the list below. You can change it while CRT effect is On. Turning the effect off and on again keeps your choice |

### CRT styles

These are well-known filters from the RetroArch community, used as their authors made them. Each one takes part of the graphics chip's time every frame; the table gives how much, as timed on a Switch at its normal speeds. Newpixie is chosen first.

| Style | The look | Its time a frame | Frame rate |
| --- | --- | --- | --- |
| Geom | A curved monitor: thin, sharp scanlines, rounded glass and darker corners | about 11 ms | 30 handheld; docked at 60 it can dip |
| Newpixie | An over-the-top old TV: big glow, colour bleed, ghosting, a strong curve and dark corners | about 8 ms | 30 handheld, 60 docked |
| Nobody | A simple, clean tube look with soft scanlines | about 5 ms | 30 handheld; docked at 60 it can dip |
| zfast | A basic CRT with scanlines, a mask and a slight curve | about 2 ms | 30 handheld, 60 docked |
| Royale | The most detailed tube simulation: a strong mask, bloom and curved glass | about 21 ms | 30 docked; handheld it can dip below 30 in busy places |

With a style on, the game is drawn at the style's own resolution, and the automatic resolution steps pause.

Move up and down to pick a setting, and left or right to change it. The text under the list explains the one you're on. Your choices are saved straight away in `switch/h2nx/h2nx settings.txt` on your SD card. They take effect right away, except Text language, which is used the next time the game starts. A change of resolution makes the picture pause for a moment while it's rebuilt.

### Settings in a text file

Two more settings aren't on the page yet. To use them:

1. On your SD card, open the `switch/h2nx` folder.
2. Make a text file there called **`h2nx env.txt`**. (On Windows, check it isn't saved as `h2nx env.txt.txt`.)
3. Put one setting per line, from the table below. Save it, and start the game.

| Setting | What it does |
| --- | --- |
| `H2NX_HANDHELD_RES=480` | Always 480p in handheld, like the original. Saves a little battery |
| `RECOMP_VIDEO_WIDESCREEN=0` | 4:3 picture, like an old TV |

The page's settings can go in this file too, with the names you'll find in `h2nx settings.txt`. A line in `h2nx env.txt` wins: the page then shows "(env.txt)" beside that setting and can't change it. To undo a setting, delete its line.

## Your saves

They're in `switch/h2nx/SaveData` on your SD card. Copy that folder somewhere safe now and then.

## If something goes wrong

- **It says it can't start.** The screen says what is missing: opened from the Album (start it by holding R on a game), no game files, a disc image that wasn't copied whole, or a full SD card.
- **It's slow or choppy docked.** Docked campaign runs at an experimental 60 fps. In h2nx Settings, set Docked frame rate to 30. If it's still slow, try Docked resolution 720.
- **The "Preparing graphics" screen shows every time.** It should only show once. Please [report it](../../../issues/new/choose) with your `h2nx.log`.
- **Anything else.** [Open an issue](../../../issues/new/choose) and attach `h2nx.log` from `switch/h2nx` on your SD card. If you've started the game again since the problem, attach `h2nx.prev.log` instead.
