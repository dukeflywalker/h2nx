# Installing h2nx on Windows

**h2nx Setup** makes h2nx from your own Halo 2 disc and puts it on your Switch. You pick your disc image and your Switch, and press Install. It shows what it's doing and how long is left.

## What you need

- **Windows 10 or 11**, 64-bit.
- **Your own Halo 2 disc**, the USA/Europe version, copied to your PC as a disc image (a `.iso` file). Keep the file on the PC itself, not on a USB stick or a network drive.
- **A Switch with custom firmware** that can open the Homebrew Menu.
- **About 20 GB free** on the PC and **5 GB free** on the Switch's SD card.
- **An internet connection.** The first time, the setup downloads its build tools (about 1 GB) and Halo 2's last update (1.5).

## Install it

1. Download **h2nx-setup.exe** from the [releases page](../../../releases/latest) and open it.

   Windows may say *"Windows protected your PC"*, because the setup isn't signed by a company. Click **More info**, then **Run anyway**.

2. Next to **Your Halo 2 disc image**, click **Browse…** and pick your `.iso` file.

3. Choose how to reach your Switch:
   - **SD card:** put the Switch's SD card in your PC's card reader. The setup finds it.
   - **USB cable:** start the Switch in Hekate, pick **Tools**, **USB Tools**, **SD Card**, and plug the cable in. The card shows up on the PC like a card reader would.
   - **Wi-Fi:** on the Switch, open the FTP screen in Sphaira or ftpd, and type the address it shows, like `192.168.0.123:5000`. This is the slowest: the first copy takes about 10 minutes.

4. Press **Install**.

   The first time, the setup may offer to install *Windows Subsystem for Linux*, which it builds the game with. Say yes, and say yes again when Windows asks for permission. If Windows says it needs to restart, restart your PC and open h2nx Setup again. It carries on from there.

5. Wait. The setup ticks off each step and shows how long is left. The first install usually takes 20 to 40 minutes, and up to an hour on an older PC or a slow connection. The setup shows its own estimate for your PC before you start. You can leave it running: it tells you when it's done.

6. When it says **Done**, eject the card or cable in Windows and put the SD card back in your Switch (if you took it out). Hold **R** while starting any game to open the Homebrew Menu, then start **h2nx**.

Your Switch's graphics are prepared on your PC during the install, so the first start takes seconds.

## Getting a newer version

Open h2nx Setup again and press **Install**. It remembers your disc image and your Switch, gets the newest version, and rebuilds and copies only what changed. That takes a few minutes. Your saves are kept.

## If it goes wrong

- **Read the message.** It says what went wrong and what to do. **Show the log** opens the details.
- **It stopped partway, or you pressed Stop?** Press **Install** or **Try again**. The steps already done aren't repeated.
- **"Virtualization is turned off"?** Turn on virtualization (Intel VT-x, or AMD-V/SVM) in your PC's BIOS settings. Your PC's maker explains how.
- **The Wi-Fi copy stopped?** Check that the FTP screen is still open on the Switch, and that the Switch hasn't gone to sleep. Then press **Try again**.
- **The SD card isn't in the list?** Take it out and put it back in. Over USB, check that Hekate's screen says the SD card is shared.
- **The wrong disc?** It must be Halo 2 for USA/Europe. The setup checks every file and tells you if it isn't.

For anything else, [open an issue](../../../issues/new/choose) and attach the log.

## What it puts on your PC

- **Windows Subsystem for Linux**, if you didn't have it. It's part of Windows.
- **A small Linux just for h2nx**, named `h2nx`. The game is built inside it. Its files and the setup's log are in `%LOCALAPPDATA%\h2nx`.

Nothing from your disc leaves your PC, except to your own Switch. To remove it all, open PowerShell and type `wsl --unregister h2nx`, then delete the `%LOCALAPPDATA%\h2nx` folder.
