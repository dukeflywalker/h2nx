#!/bin/bash
# sudo calls this (SUDO_ASKPASS) when the page installs Homebrew or devkitPro:
# the password goes from this window to sudo, and nowhere else.
exec osascript -e 'activate' -e 'text returned of (display dialog "h2nx is installing its build tools (Homebrew, devkitPro). Your Mac login password is passed to sudo, and is not kept." with title "h2nx" default answer "" with hidden answer buttons {"Cancel", "OK"} default button "OK" cancel button "Cancel" with icon caution)'
