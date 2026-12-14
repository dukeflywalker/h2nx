#!/usr/bin/env bash
# The Windows setup's one command: from a Halo 2 disc image to h2nx on the
# Switch. Runs inside the setup's WSL distribution, as root.
#
#   bash scripts/setup-run.sh --disc FILE --to FOLDER|ADDRESS
#   bash scripts/setup-run.sh --disc FILE --sd LETTER
#
#   --to   the SD card's folder, or the Switch's FTP address (192.168.0.123:5000)
#   --sd   a Windows drive letter: the SD card in this PC's card reader
#
# Prints the lines the setup's window reads; everything else is log text:
#   @@plan STEP ...     the steps with real work this time (the rest is done
#                       already, or takes seconds)
#   @@step tools|update|disc|lift|effects|switch|shaders|copy
#   @@percent N         how far the step is
#   @@detail TEXT       what the step is doing, in a few words
#   @@note TEXT         something to tell the player at the end
#   @@error CODE TEXT   CODE is space, disc, network, build or copy
#   @@done
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${H2NX_OUT:-$ROOT/out/switch/h2nx}"
FAKE="${H2NX_FAKE_BUILD:-}"      # tests: stand-ins for tools, update and build
DISC="" TO="" SD=""

step() { echo "@@step $1"; }
fail() { echo "@@error $1 $2"; exit 1; }

while [ $# -gt 0 ]; do
    case "$1" in
    --disc) DISC="${2:-}"; shift 2 ;;
    --to)   TO="${2:-}"; shift 2 ;;
    --sd)   SD="${2:-}"; shift 2 ;;
    *) fail build "setup-run.sh doesn't know the option $1" ;;
    esac
done

# ---- what was chosen ------------------------------------------------------
[ -n "$DISC" ] && [ -f "$DISC" ] ||
    fail disc "Your disc image wasn't found: $DISC. Pick the .iso or .xiso file again."
if [ -n "$SD" ]; then
    L="$(printf '%s' "$SD" | tr -cd 'A-Za-z' | cut -c1 | tr '[:lower:]' '[:upper:]')"
    [ -n "$L" ] || fail copy "\"$SD\" isn't a drive letter."
    MNT=/mnt/h2nx-sd
    mkdir -p "$MNT"
    if ! mountpoint -q "$MNT"; then
        mount -t drvfs "$L:" "$MNT" ||
            fail copy "Couldn't open the SD card in drive $L:. Is it in the card reader?"
        trap 'umount "$MNT" 2>/dev/null' EXIT
    fi
    TO="$MNT"
fi
[ -n "$TO" ] || fail copy "Say where your Switch is: an SD card or a Wi-Fi address."
if ! on_switch="$(python3 "$ROOT/scripts/to-switch.py" --check "$TO")"; then
    if [ -d "$TO" ]; then
        fail copy "Can't write to the SD card ($TO). Is it locked (the little switch on its side)?"
    fi
    fail copy "Can't reach your Switch at $TO. Open Sphaira's or ftpd's FTP screen on the Switch, check the address, and try again."
fi

# ---- room for it ----------------------------------------------------------
free_gb() { df -Pk "$1" 2>/dev/null | awk 'NR == 2 { print int($4 / 1048576) }'; }
pc_free="${H2NX_FAKE_FREE_GB:-$(free_gb "$ROOT")}"
need=20
[ -f "$OUT/h2nx.nro" ] && need=3            # built before: the game is copied already
[ "${pc_free:-0}" -ge "$need" ] ||
    fail space "The build needs about $need GB free on this PC; there are $pc_free GB. Free some space and try again."
if [ -d "$TO" ]; then
    sd_free="${H2NX_FAKE_SD_FREE_GB:-$(free_gb "$TO")}"
    sd_need=5
    [ -d "$TO/switch/h2nx/game" ] && sd_need=1
    [ "${sd_free:-0}" -ge "$sd_need" ] ||
        fail space "The SD card needs $sd_need GB free for the game; it has $sd_free GB."
fi

# ---- what there is to do --------------------------------------------------
plan=""
if [ -n "$FAKE" ]; then
    plan="tools update disc lift effects switch"
else
    [ -x /opt/devkitpro/portlibs/switch/bin/aarch64-none-elf-cmake ] || plan="tools"
    [ -n "$(ls -A "$ROOT/build/update" 2>/dev/null)" ] || plan="$plan update"
    plan="$plan $(bash "$ROOT/build.sh" --plan 2>/dev/null || echo "disc lift effects switch")"
fi
[ "$on_switch" = installed ] || plan="$plan copy"
echo "@@plan $(echo $plan)"

# ---- tools and update 1.5 -------------------------------------------------
step tools
if [ -z "$FAKE" ]; then
    H2NX_PROGRESS=1 bash "$ROOT/scripts/setup-tools.sh" ||
        fail network "Couldn't get the build tools. Check your internet connection and try again."
fi

step update
echo "@@detail Getting update 1.5 from halo2-recomp"
if [ -z "$FAKE" ]; then
    ZIP="$(python3 "$ROOT/scripts/get-update.py" "$ROOT/build/update")"
    case $? in
    0) ;;
    3) fail network "The download of update 1.5 was damaged. Try again." ;;
    4) fail network "Couldn't download update 1.5 from github.com/dalves408/halo2-recomp. Check your internet connection and try again." ;;
    *) fail build "Couldn't get update 1.5 (the log has the details)." ;;
    esac
fi

# ---- the build ------------------------------------------------------------
fake_build() {
    for s in disc lift effects switch; do
        echo "@@step $s"
        [ "$FAKE" = "fail-$s" ] && { echo "Stopped: pretend failure"; return 1; }
    done
    mkdir -p "$OUT/game"
    head -c 1048576 /dev/zero > "$OUT/h2nx.nro"
    echo "pretend" > "$OUT/game/default.xbe"
    echo "@@step shaders"
    rm -f "$OUT/vk_pipeline.cache" "$OUT/vk_pipeline.cache.id"
    if [ "${H2NX_FAKE_SHADERS:-}" != fail ]; then
        echo pretend > "$OUT/vk_pipeline.cache"
        echo 0 > "$OUT/vk_pipeline.cache.id"
    fi
}

last=""
code=1
while IFS= read -r line; do
    case "$line" in
    "@@exit "*) code="${line#@@exit }"; continue ;;
    "@@step "*) last="${line#@@step }" ;;
    esac
    printf '%s\n' "$line"
done < <(
    if [ -n "$FAKE" ]; then fake_build; else
        H2NX_PROGRESS=1 bash "$ROOT/build.sh" --no-container --disc "$DISC" --update "$ZIP"
    fi 2>&1
    echo "@@exit $?"
)
if [ "$code" != 0 ]; then
    case "$last" in
    disc) fail disc "Your disc image isn't Halo 2 for USA/Europe, or it's damaged. (The log has the details.)" ;;
    "")   fail build "The build tools didn't start (the log has the details)." ;;
    *)    fail build "The build stopped at the \"$last\" step. The log has the details; run the setup again to retry." ;;
    esac
fi

# The build's last step prepares the Switch's graphics (make-shader-cache.sh).
# Not needed to play: without it the Switch prepares them on its first start.
[ -f "$OUT/vk_pipeline.cache" ] ||
    echo "@@note The graphics couldn't be prepared on this PC, so the first start on the Switch will take 15 to 25 minutes (only once). Leave the Switch plugged in while it prepares them."

# ---- onto the Switch ------------------------------------------------------
step copy
python3 "$ROOT/scripts/to-switch.py" "$OUT" "$TO" ||
    fail copy "The copy to your Switch stopped. The game is built and kept on this PC, so nothing is lost. Check the SD card, or that the FTP screen is still open on your Switch, and press Install again: it carries on where it stopped."
echo "@@done"
