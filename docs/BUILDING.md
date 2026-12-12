# Building h2nx

You need a PC with Linux, or Windows with [WSL2](https://learn.microsoft.com/windows/wsl/install), plus about 20 GB of free space. 16 GB of memory or more is best. It has only been tested on one Linux PC so far, so please report anything that goes wrong.

## 1. Install the tools

**Ubuntu, Debian or WSL2:**

```bash
sudo apt install git python3 python3-venv cmake ninja-build gcc g++ xz-utils pkg-config glslang-tools libsdl2-dev libssl-dev
```

**Arch:**

```bash
sudo pacman -S git python cmake ninja gcc xz shaderc sdl2-compat openssl
```

Then install devkitPro, which makes Switch programs. Follow [devkitPro's guide](https://devkitpro.org/wiki/Getting_Started), then run:

```bash
sudo dkp-pacman -S switch-dev switch-sdl2
```

## 2. Get h2nx

```bash
git clone https://github.com/milkydino/h2nx.git
cd h2nx
```

## 3. Get your disc ready

Make an image of **your own Halo 2 disc** (`.iso` or `.xiso`). It must be the USA/Europe version. The build checks it and tells you if it's a different one.

## 4. Get title update 1.5

h2nx uses the game's last update, and it isn't included here. Use either of these:

- **The release ZIP from [halo2-recomp](https://github.com/dalves408/halo2-recomp/releases)**, the PC project. Download `Halo2-Recomp-v…-Windows-x64.zip` and leave it zipped.
- **Your own Xbox**, if it has the update. Put its `default.xbe` and `downloader.xbe` in a folder.

## 5. Build

```bash
./build.sh --disc "Halo 2.iso" --update Halo2-Recomp-v1.2.0-Windows-x64.zip
```

The first build takes a while, anywhere from 10 minutes to over an hour depending on your PC. If it stops partway, run the same command again and it carries on.

## 6. Copy it to your Switch

Copy the `out/switch/h2nx` folder to your SD card, inside the card's `switch` folder. Next: [playing](PLAYING.md).

## Options

| Option | What it does |
| --- | --- |
| `--devkitpro DIR` | Where devkitPro is, if it's not in `/opt/devkitpro` |
| `--nvk-sdk DIR` | Where the Vulkan driver files are. Without it, the build downloads them |
| `--jobs N` | How many files to build at once. Use a low number if your PC runs out of memory |
| `--no-effects` | Skip the sound effects. Faster to build, but there's no reverb or radio voices |

## If it goes wrong

- **"please install: …"** Something from step 1 is missing.
- **It gets killed or your PC freezes.** It ran out of memory. Add `--jobs 2`.
- **The sound effects step fails.** Add `--no-effects` to get going, and please [report it](../../../issues/new/choose).

## What the build does

1. Copies the game from your disc and adds the update. Every file is checked.
2. Translates the game's Xbox code to C.
3. Builds the game for your PC and starts it for a moment without a window, because it unpacks its own sound effects as it starts.
4. Builds everything for the Switch.

Everything made from the game stays on your PC, and git ignores it.
