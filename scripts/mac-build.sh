#!/bin/bash
# h2nx on a Mac, in Terminal: from your Halo 2 disc image to h2nx.nro.
# The page (installer/mac/app.py) runs this program.
#
#   bash "h2nx for Mac.command" --terminal [options]
#
#   --disc FILE      the disc image (.iso or .xiso); without it, a window asks
#   --to TARGET      copy to the Switch too: /Volumes/NAME (SD card) or
#                    192.168.0.12:5000 (Wi-Fi, the FTP screen of Sphaira or ftpd)
#   --with-disc      prepare the disc image too: smaller, and split for a
#                    FAT32 card
#   --full           the whole game folder, as on Linux
#   --no-effects     without reverb or radio voices (quicker)
#   --jobs N         files compiled at once, if the Mac runs out of memory
#   --check          say what is installed and what is missing, and do nothing
#   --copy           only copy what is built already to --to
#   --split          only split the disc image for a FAT32 card
#
# No Docker and no virtual machine: the tools are Homebrew's and devkitPro's,
# installed once. Run it again after a stop or an update: what is done already
# is not done twice. (macOS 13 or newer)
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1
ROOT="$PWD"
. "$ROOT/scripts/compat.sh"

DISC="" TO="" CHECK=0 COPY=0 SPLIT=0 BUILD=(--no-container) MODE=(--on-switch)
FORMULAS="cmake ninja python shaderc spirv-tools sdl2 openssl@3 xz pkgconf"
DKP="${DEVKITPRO:-/opt/devkitpro}"
DKP_PKG="https://github.com/devkitPro/pacman/releases/latest/download/devkitpro-pacman-installer.pkg"
LAST="$ROOT/build/last-disc.txt"
OUT="$ROOT/out/switch/h2nx"

title()   { printf '\n\033[1;36m== %s\033[0m\n' "$*"; }
good()    { printf '  \033[32m✓\033[0m %s\n' "$*"; }
missing() { printf '  \033[33m•\033[0m %s\n' "$*"; }
GUI="${H2NX_GUI:-}"        # the page: @@ lines as well, and windows for the questions
step()    { [ -z "$GUI" ] || echo "@@step $1"; }
detail()  { [ -z "$GUI" ] || echo "@@detail $*"; }
stop()    {
    printf '\n\033[31mStopped: %s\033[0m\n' "$*" >&2
    [ -z "$GUI" ] || printf '@@error %s\n' "$(printf '%s' "$*" | tr '\n' ' ')"
    exit 1
}
# sudo, with the page's password window when there is one
root()    { if [ -n "${SUDO_ASKPASS:-}" ]; then sudo -A "$@"; else sudo "$@"; fi; }
yes()     {   # a question, yes by default
    local r
    if [ -n "$GUI" ]; then
        osascript -e 'on run argv' -e 'display dialog (item 1 of argv) with title "h2nx" buttons {"No", "Yes"} default button "Yes" cancel button "No"' \
            -e 'end run' "$1" >/dev/null 2>&1
        return
    fi
    [ -t 0 ] || return 1
    printf '%s [Y/n] ' "$1"
    read -r r || return 1
    case "$r" in [nN]*) return 1 ;; *) return 0 ;; esac
}

while [ $# -gt 0 ]; do
    case "$1" in
    --disc)        [ $# -ge 2 ] || stop "--disc needs a file"; DISC="$2"; shift 2 ;;
    --to)          [ $# -ge 2 ] || stop "--to needs an SD card or an address"; TO="$2"; shift 2 ;;
    --jobs)        [ $# -ge 2 ] || stop "--jobs needs a number"; BUILD+=(--jobs "$2"); shift 2 ;;
    --full)        MODE=(); shift ;;
    --with-disc)   MODE+=(--with-disc); shift ;;
    --copy)        COPY=1; shift ;;
    --split)       SPLIT=1; shift ;;
    --no-effects)  BUILD+=(--no-effects); shift ;;
    --check)       CHECK=1; shift ;;
    -h|--help)     sed -n '2,21p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *)             stop "unknown option: $1 (see --help)" ;;
    esac
done
[ "$H2NX_OS" = Darwin ] || stop "this program is for macOS; elsewhere, use build.sh"

clean_card() {      # $1: the card. Only the h2nx folder is touched.
    # macOS puts an "archive" flag on folders, with which the Switch takes
    # them for split files, and leaves ._name files.
    chflags -R arch "$1/switch/h2nx" 2>/dev/null || chflags arch "$1/switch/h2nx" "$1/switch/h2nx/game" 2>/dev/null
    find "$1/switch/h2nx" \( -name '._*' -o -name .DS_Store \) -delete 2>/dev/null
    chflags arch "$1/switch" 2>/dev/null
    sync
}
copy_to() {
    python3 "$ROOT/scripts/to-switch.py" --check "$1" >/dev/null || return 1
    python3 "$ROOT/scripts/to-switch.py" "$OUT" "$1" | while IFS= read -r line; do
        [ -z "$GUI" ] || { echo "$line"; continue; }
        case "$line" in "@@detail "*) printf '\r  %s        ' "${line#@@detail }" ;; esac
    done
    [ "${PIPESTATUS[0]}" = 0 ] || return 1
    echo
    if [ -d "$1" ]; then clean_card "$1"; fi
}

if [ $COPY = 1 ]; then
    { [ -f "$OUT/h2nx.nro" ] || [ -f "$OUT/halo2.xiso.00" ]; } && [ -n "$TO" ] || stop "nothing to copy, or no --to"
    step copy
    copy_to "$TO" || stop "the copy stopped. Check the card, or the Switch's FTP screen, and try again: only what is missing is copied."
    exit 0
fi

# ---- split the image, and build nothing ------------------------------------
if [ $SPLIT = 1 ]; then
    if [ -z "$DISC" ] && [ -f "$LAST" ]; then DISC="$(cat "$LAST")"; fi
    [ -f "$DISC" ] || stop "say where the image is: --disc \"Halo 2.iso\""
    step image
    need=$(($(wc -c < "$DISC") / 1073741824 + 1))
    if [ ! -f "$OUT/halo2.xiso.00" ] && [ "$(df -Pk "$ROOT" | awk 'NR == 2 { print int($4 / 1048576) }')" -lt "$need" ]; then
        stop "the parts need about $need GB free on this disk"
    fi
    mkdir -p "$OUT"
    H2NX_PROGRESS="${GUI:+1}" python3 "$ROOT/scripts/make-sd-image.py" --if-changed "$DISC" "$OUT" ||
        stop "the image couldn't be split (see above)"
    good "copy to switch/h2nx, all the halo2.xiso files together:"
    for f in "$OUT"/halo2.xiso.[0-9][0-9]; do echo "      ${f##*/}"; done
    exit 0
fi

# ---- what is needed --------------------------------------------------------
has_formula() { [ -d "$(brew --prefix 2>/dev/null)/opt/$1" ]; }
missing_formulas() {
    local f
    for f in $FORMULAS; do has_formula "$f" || printf '%s ' "$f"; done
}
has_dkp() { [ -x "$DKP/portlibs/switch/bin/aarch64-none-elf-cmake" ] && [ -d "$DKP/portlibs/switch/lib/cmake/SDL2" ]; }
dkp_runs() { "$DKP/devkitA64/bin/aarch64-none-elf-gcc" --version >/dev/null 2>&1; }
free_gb() { df -Pk "$1" 2>/dev/null | awk 'NR == 2 { print int($4 / 1048576) }'; }

title "Checking the Mac"
good "macOS $(sw_vers -productVersion) ($(uname -m)), $(sysctl -n hw.ncpu) cores, $(($(sysctl -n hw.memsize) / 1073741824)) GB of memory"
clt=0; xcode-select -p >/dev/null 2>&1 && clt=1
brew=0; command -v brew >/dev/null && brew=1
if [ $clt = 1 ]; then good "Apple's developer tools"; else missing "Apple's developer tools: to install"; fi
if [ $brew = 1 ]; then good "Homebrew"; else missing "Homebrew: to install"; fi
need=""
if [ $brew = 1 ]; then need="$(missing_formulas)"; else need="$FORMULAS"; fi
if [ -z "$need" ]; then good "Homebrew's programs"; else missing "from Homebrew: $need"; fi
if has_dkp; then good "devkitPro (Switch compiler)"; else missing "devkitPro (Switch compiler): to install"; fi
space=20
[ -f "$ROOT/build-switch/h2nx.nro" ] && space=6
free="$(free_gb "$ROOT")"
if [ "${free:-0}" -ge $space ]; then good "$free GB free on the disk"; else missing "$free GB free: $space needed"; fi
[ $CHECK = 0 ] || exit 0
[ "${free:-0}" -ge $space ] || stop "about $space GB must be free on this disk; there are ${free:-0}"

# ---- the disc image: asked for first, the rest goes on without you ---------
if [ -z "$DISC" ] && [ -f "$LAST" ]; then
    DISC="$(cat "$LAST")"
    if [ -f "$DISC" ]; then good "disc image, as last time: $DISC"; else DISC=""; fi
fi
if [ -z "$DISC" ]; then
    title "Your Halo 2 disc image"
    echo "  Choose it in the window that opens (.iso or .xiso, USA/Europe version)."
    DISC="$(osascript -e 'activate' -e 'POSIX path of (choose file with prompt "Your Halo 2 disc image (Xbox, USA/Europe)")' 2>/dev/null)" ||
        stop "no image chosen"
fi
[ -e "$DISC" ] || stop "this file doesn't exist: $DISC"
# No hour of installing for a wrong image: the disc's signature, at the start
# of its game partition.
if [ -f "$DISC" ] && command -v python3 >/dev/null && [ $clt = 1 ]; then
    python3 -I - "$DISC" <<'PY' || stop "this isn't an Xbox disc image: $DISC"
import sys
with open(sys.argv[1], "rb") as f:
    for base in (0, 0xFD90000, 0x18300000, 0x2080000):
        f.seek(base + 32 * 2048)
        if f.read(20) == b"MICROSOFT*XBOX*MEDIA":
            sys.exit(0)
sys.exit(1)
PY
    good "it is an Xbox disc image"
fi
mkdir -p "$ROOT/build"
printf '%s\n' "$DISC" > "$LAST"

step tools
# ---- install what is missing -----------------------------------------------
caffeinate -i -w $$ &      # the Mac stays awake while it works

if [ $clt = 0 ]; then
    title "Apple's developer tools"
    echo "  macOS is about to offer them in a window: click Install."
    xcode-select --install 2>/dev/null
    printf '  Waiting for them to be installed'
    until xcode-select -p >/dev/null 2>&1; do printf '.'; sleep 10; done
    echo
fi

if [ $brew = 0 ]; then
    title "Homebrew"
    echo "  Homebrew (https://brew.sh) installs the free programs the build needs."
    yes "  Install it now, with its official program?" ||
        stop "install Homebrew from https://brew.sh, then run this again"
    installer="$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)" ||
        stop "Homebrew couldn't be downloaded: check the Internet connection"
    detail "Homebrew (macOS asks for your password)"
    if [ -n "$GUI" ]; then export NONINTERACTIVE=1; fi
    /bin/bash -c "$installer" || stop "Homebrew's installation didn't finish"
    . "$ROOT/scripts/compat.sh"         # its folder, in PATH
    command -v brew >/dev/null || stop "Homebrew is installed but can't be found: run this again"
fi

rosetta() {
    if [ -z "$GUI" ]; then softwareupdate --install-rosetta; return; fi
    yes "The compiler needs Rosetta, Apple's Intel translation. Install it, and accept its license (apple.com/legal/sla)?" &&
        softwareupdate --install-rosetta --agree-to-license
}

need="$(missing_formulas)"
if [ -n "$need" ]; then
    title "Homebrew's programs: $need"
    detail "Homebrew's programs: $need"
    # shellcheck disable=SC2086
    brew install $need || stop "Homebrew couldn't install everything (see above)"
fi

if ! has_dkp; then
    title "devkitPro, the compiler for the Switch"
    detail "devkitPro, the compiler for the Switch (macOS asks for your password)"
    echo "  It goes in /opt/devkitpro (about 1.5 GB). macOS asks for your password:"
    echo "  you give it to macOS itself, and it doesn't show while you type."
    pacman=""
    find_pacman() {
        local p
        for p in "$DKP/pacman/bin/dkp-pacman" /usr/local/bin/dkp-pacman; do
            if [ -x "$p" ]; then pacman="$p"; return 0; fi
        done
        return 1
    }
    if ! find_pacman; then
        tmp="$(mktemp -d)"
        curl -fL --progress-bar -o "$tmp/devkitpro.pkg" "$DKP_PKG" ||
            stop "devkitPro couldn't be downloaded: check the Internet connection"
        root installer -pkg "$tmp/devkitpro.pkg" -target / || stop "devkitPro's installation didn't finish"
        rm -rf "$tmp"
        find_pacman || stop "devkitPro is installed but dkp-pacman can't be found"
    fi
    if ! "$pacman" --version >/dev/null 2>&1 && [ "$(uname -m)" = arm64 ] && ! /usr/bin/pgrep -q oahd; then
        echo "  devkitPro needs Rosetta, Apple's Intel translation."
        rosetta || stop "Rosetta wasn't installed"
    fi
    root "$pacman" -Sy --needed --noconfirm switch-dev switch-sdl2 switch-zlib ||
        stop "devkitPro couldn't install the Switch tools (see above; running this again is often enough)"
    has_dkp || stop "devkitPro's Switch tools are incomplete in $DKP"
fi
if ! dkp_runs && [ "$(uname -m)" = arm64 ]; then
    echo "  devkitPro's compiler needs Rosetta, Apple's Intel translation."
    rosetta || stop "Rosetta wasn't installed"
fi
dkp_runs || stop "devkitPro's compiler doesn't start: $DKP/devkitA64/bin/aarch64-none-elf-gcc --version"
export DEVKITPRO="$DKP"

# ---- the 1.5 update, then the build ----------------------------------------
step update
title "Halo 2's 1.5 update"
ZIP="$(python3 "$ROOT/scripts/get-update.py" "$ROOT/build/update")" ||
    stop "the 1.5 update couldn't be downloaded (github.com/dalves408/halo2-recomp)"
good "$(basename "$ZIP")"

H2NX_PROGRESS="${GUI:+1}" bash "$ROOT/build.sh" "${BUILD[@]}" ${MODE[@]+"${MODE[@]}"} --disc "$DISC" --update "$ZIP" ||
    stop "the build stopped. The message is above; run this again to carry on from there.
Out of memory? Run it again with --jobs 2."

# ---- to the SD card --------------------------------------------------------
if [ -n "$GUI" ]; then exit 0; fi      # the copy: another time, when asked (--copy)
title "Ready"
du -sh "$OUT" | awk '{ print "  " $1 }'
echo "  $OUT"
if [ -z "$TO" ] && [ -t 0 ]; then
    for v in /Volumes/*; do     # a Switch's card has a Nintendo or atmosphere folder
        if [ -w "$v" ] && { [ -d "$v/Nintendo" ] || [ -d "$v/atmosphere" ]; } &&
            yes "  SD card found: $v. Copy h2nx to it now?"; then
            TO="$v"
            break
        fi
    done
fi
if [ -n "$TO" ]; then
    title "Copying to $TO"
    copy_to "$TO" || stop "the copy stopped. Check the card or the Switch's FTP screen, then run this again:
only the missing files are copied."
    good "copied. Eject the card before you take it out."
else
    open "$ROOT/out/switch"
    cat <<'END'

  Copy h2nx.nro to the SD card's switch/h2nx folder (make it if it isn't
  there), and your .iso image beside it. Don't replace the whole switch folder:
  Finder would delete your other homebrew.
  If the Switch doesn't see h2nx after a copy with Finder: in Hekate,
  Tools > Arch bit • RCM • Touch > Fix Archive Bit.
END
fi
cat <<'END'

  On the Switch: hold R while you start a game to open the Homebrew Menu, then
  start h2nx. The first time, it prepares the graphics: keep the Switch
  plugged in.
  h2nx.nro holds code from your copy of the game: keep it to yourself.
END
