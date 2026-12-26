# h2nx on a Mac

The Mac builds **one file, `h2nx.nro`**, from your own Halo 2 disc. The SD card then needs only that file and your `.iso`. No Docker and no virtual machine. Works on Apple silicon or Intel, with macOS 13 or newer, including a macOS that itself runs in a virtual machine.

## What you need

- **Your Halo 2 disc** (Xbox, USA/Europe), copied to a `.iso` or `.xiso` image.
- **A Switch with custom firmware** that can open the Homebrew Menu.
- **20 GB free** on the Mac, and room for the image on the SD card.

## 1. Build h2nx.nro

Open Terminal, type `bash ` (with the space), drag **h2nx for Mac.command** onto the window, and press Enter. A page opens in your browser: choose the image and click **Build**. The first time takes from 30 minutes to over an hour. The tools (Homebrew, devkitPro) install by themselves, and macOS asks for your password for them. If you stop it, it carries on from where it was.

Your Mac serves the page to itself alone. To do without it: `bash "h2nx for Mac.command" --terminal --help`.

## 2. Put both files on the Switch

They go in the SD card's `switch/h2nx` folder: `h2nx.nro` and your `.iso`, whatever its name. The page copies `h2nx.nro` for you, to the card or over Wi-Fi.

- **Is the card FAT32?** It refuses files over 4 GB. Click **Split the ISO**: the page makes parts of it (`halo2.xiso.00`, `.01`), which h2nx reads as one disc, and copies them with the rest. Then remove the old `.iso` from the card.
- **By hand in Finder**, never replace the whole `switch` folder: your other homebrew would be deleted. If the Switch then doesn't see h2nx: Hekate, *Tools*, *Arch bit • RCM • Touch*, *Fix Archive Bit*.

## 3. Play

Hold **R** while you start a game, then open **h2nx** in the Homebrew Menu. The first time, a menu offers:

- **Play from the disc image**: right away. h2nx reads the game in the `.iso`, and unpacks nothing.
- **Install to the card**: unpacks the game (about 4.5 GB), then offers to delete the image.
- **Processor speed**: 1020 MHz as usual, 1224 or 1785. Faster can smooth big fights, with more heat and less battery.

The first start then prepares the graphics, once: keep the Switch plugged in. Later starts go straight to the game. The menu doesn't come back: to change the processor's speed later, edit `cpu_mhz` in `switch/h2nx/h2nx start.txt` (0, 1224 or 1785).

## Why the Mac is needed once

haloce-nx is a decompilation: its code is public, and its `.nro` holds nothing from the game. h2nx is a recompilation: its `.nro` **is** the code on your disc, translated and then compiled. So it can't be handed out ready-made, and the Switch can't compile it by itself.

## If something goes wrong

- **The sound effects couldn't be read:** the game works, without reverb or radio voices. Attach `build/host/build.log` and `build/host/run.*/log.txt` to a report.
- **The build stops:** **Open the full log** shows `build/mac.log`. If memory runs out: `--terminal --jobs 2`.
- **A problem on the Switch:** the details are in `switch/h2nx/h2nx.log`. If the game misbehaves from the image, delete `h2nx start.txt` in the same folder, start h2nx again and choose **Install to the card**.
- **With Docker or Podman** (on a real Mac): `./build.sh --container --on-switch --disc … --update …` prepares the graphics too, to copy beside `h2nx.nro`.
