#!/usr/bin/env bash
# Build h2nx for your Switch from your own Halo 2 disc. Linux, or Windows
# with WSL2. docs/BUILDING.md says what to install first: Podman or Docker
# is enough, the build then runs in devkitPro's own container.
#
#   ./build.sh --disc "Halo 2.iso" --update Halo2-Recomp-v1.2.0-Windows-x64.zip
#
#   --disc FILE      your disc image (.iso or .xiso), or a folder of its files
#   --update FILE    title update 1.5: halo2-recomp's release ZIP, or a folder
#                    with the 1.5 default.xbe and downloader.xbe of your Xbox
#   --devkitpro DIR  devkitPro, if it is not in /opt/devkitpro
#   --nvk-sdk DIR    the NVK SDK's portlibs/switch folder, if not in build/nvk-sdk
#   --jobs N         files compiled at once (default: by your memory)
#   --no-effects     leave out the game's sound effects programs (quicker, but
#                    no reverb or radio voices)
#   --container      build in the container even if devkitPro is installed
#   --no-container   never use the container
#
# What you get is out/switch/h2nx: copy it to your SD card. It holds code
# and files from your copy of the game: keep it to yourself.
# Run it again after a change: what is done already is not done twice.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
H2="$ROOT/halo2-native-tu15"
DISC="" UPDATE="" EFFECTS=1 JOBS="" CONTAINER=auto
ARGS=("$@")
NVK_URL="https://github.com/DevCrashDay/OpenTrickyNX/releases/download/nvk-sdk/mesa-switch-nvk-sdk.zip"

say() { printf '\n\033[1m== %s\033[0m\n' "$*"; }
die() { printf '\n\033[31mStopped: %s\033[0m\n' "$*" >&2; exit 1; }
# H2NX_PROGRESS=1: a line "@@step NAME" before each long step, for the Windows setup
step() { if [ "${H2NX_PROGRESS:-}" = 1 ]; then echo "@@step $1"; fi; }

while [ $# -gt 0 ]; do
    case "$1" in
    --disc)       DISC="${2:?}"; shift 2 ;;
    --update)     UPDATE="${2:?}"; shift 2 ;;
    --devkitpro)  DEVKITPRO="$(cd "${2:?}" && pwd)"; shift 2 ;;
    --nvk-sdk)    NVK_SDK="$(cd "${2:?}" && pwd)"; shift 2 ;;
    --jobs)       JOBS="${2:?}"; shift 2 ;;
    --no-effects) EFFECTS=0; shift ;;
    --container)  CONTAINER=yes; shift ;;
    --no-container) CONTAINER=no; shift ;;
    -h|--help)    sed -n '2,22p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "I don't know the option $1 (try --help)" ;;
    esac
done

# ---- in a container -------------------------------------------------------
# devkitPro's image has the Switch tools; scripts/Containerfile adds the few
# other things. This folder is mounted at its own path, the disc and the
# update where they are (read only), and the build runs as you.
have_dkp=0
for d in "${DEVKITPRO:-}" /opt/devkitpro "$ROOT/build/devkitpro"; do
    if [ -n "$d" ] && [ -x "$d/portlibs/switch/bin/aarch64-none-elf-cmake" ]; then have_dkp=1; fi
done
if [ -z "${H2NX_IN_CONTAINER:-}" ] && { [ "$CONTAINER" = yes ] || { [ "$CONTAINER" = auto ] && [ "$have_dkp" = 0 ]; }; }; then
    ENGINE=""
    for e in podman docker; do
        if command -v "$e" >/dev/null; then ENGINE="$e"; break; fi
    done
    if [ -n "$ENGINE" ]; then
        say "Getting the build tools ready (a container, with $ENGINE; the first time downloads about 1 GB)"
        "$ENGINE" build -q -t h2nx-build -f "$ROOT/scripts/Containerfile" "$ROOT/scripts" >/dev/null ||
            die "$ENGINE could not make the build container (is it running, and are you online?)"
        mounts=(-v "$ROOT:$ROOT")
        for f in "$DISC" "$UPDATE"; do
            if [ -n "$f" ]; then
                [ -e "$f" ] || die "there is no $f"
                f="$(realpath "$f")"
                case "$f" in "$ROOT"/*) ;; *) mounts+=(-v "$f:$f:ro") ;; esac
            fi
        done
        args=()
        i=0
        while [ $i -lt ${#ARGS[@]} ]; do    # the same options, with whole paths
            a="${ARGS[$i]}"
            case "$a" in
            --disc|--update) args+=("$a" "$(realpath "${ARGS[$((i + 1))]}")"); i=$((i + 2)) ;;
            --container|--no-container) i=$((i + 1)) ;;
            *) args+=("$a"); i=$((i + 1)) ;;
            esac
        done
        user=(--user "$(id -u):$(id -g)")
        if [ "$ENGINE" = podman ]; then user+=(--userns=keep-id); fi
        tty=()
        if [ -t 1 ]; then tty=(-t); fi
        exec "$ENGINE" run --rm "${tty[@]}" "${user[@]}" --security-opt label=disable "${mounts[@]}" -w "$ROOT" \
            -e H2NX_IN_CONTAINER=1 -e HOME=/tmp h2nx-build bash "$ROOT/build.sh" "${args[@]}"
    fi
    [ "$CONTAINER" = yes ] && die "--container needs Podman or Docker"
fi

# ---- what is needed -------------------------------------------------------
say "Checking your tools"
missing=""
for t in python3 cmake ninja gcc xz; do command -v "$t" >/dev/null || missing="$missing $t"; done
command -v glslc >/dev/null || command -v glslangValidator >/dev/null || missing="$missing glslc"
[ -z "$missing" ] || die "please install:$missing (docs/BUILDING.md has the command for your system)"
for d in "${DEVKITPRO:-}" /opt/devkitpro "$ROOT/build/devkitpro"; do
    if [ -n "$d" ] && [ -x "$d/portlibs/switch/bin/aarch64-none-elf-cmake" ]; then
        export DEVKITPRO="$d"
        break
    fi
done
[ -x "${DEVKITPRO:-/none}/portlibs/switch/bin/aarch64-none-elf-cmake" ] ||
    die "install Podman or Docker, or devkitPro's Switch tools (docs/BUILDING.md, step 1)"
export NVK_SDK="${NVK_SDK:-$ROOT/build/nvk-sdk/portlibs/switch}"
if [ ! -f "$NVK_SDK/lib/libvulkan.a" ] && [ "$NVK_SDK" = "$ROOT/build/nvk-sdk/portlibs/switch" ]; then
    echo "Getting the Switch's Vulkan driver (Mesa NVK, from OpenTrickyNX):"
    echo "  ${H2NX_NVK_URL:-$NVK_URL}"
    mkdir -p "$ROOT/build/nvk-sdk"
    python3 "$ROOT/scripts/get-nvk.py" "${H2NX_NVK_URL:-$NVK_URL}" "$ROOT/build/nvk-sdk"
fi
[ -f "$NVK_SDK/lib/libvulkan.a" ] || die "no Vulkan driver files in $NVK_SDK (docs/BUILDING.md, step 2)"
if [ -z "$JOBS" ]; then         # the big files take some 3 GB each
    gb=$(awk '/MemAvailable/ { print int($2 / 1048576 / 3) }' /proc/meminfo)
    JOBS=$(nproc)
    if [ "$gb" -lt "$JOBS" ]; then JOBS=$gb; fi
    if [ "$JOBS" -lt 1 ]; then JOBS=1; fi
fi
PY="$ROOT/.venv/bin/python"
if ! "$PY" -c "import capstone" 2>/dev/null; then
    { python3 -m venv "$ROOT/.venv" && "$ROOT/.venv/bin/pip" -q install capstone==5.0.7; } ||
        die "could not set up Python's capstone (on Ubuntu: sudo apt install python3-venv)"
fi

# ---- your disc ------------------------------------------------------------
if [ ! -f "$H2/game/tu15-install.json" ]; then
    step disc
    say "Copying the game from your disc (about 4.5 GB)"
    [ -n "$DISC" ] || die "say where your disc is: --disc \"Halo 2.iso\""
    [ -e "$DISC" ] || die "there is no $DISC"
    if [ -n "$UPDATE" ]; then
        [ -e "$UPDATE" ] || die "there is no $UPDATE"
        "$PY" "$ROOT/scripts/title-update.py" "$DISC" "$UPDATE" "$H2/installer" "$H2/game" ||
            die "the title update did not work (docs/BUILDING.md, step 4)"
    elif ! ls "$H2"/installer/patches/default.xbe.tu15.* >/dev/null 2>&1; then
        die "say where title update 1.5 is: --update (docs/BUILDING.md, step 4)"
    fi
    if [ ! -f "$H2/game/tu15-install.json" ]; then
        "$PY" "$H2/installer/tu15_install.py" --disc "$DISC" --dest "$H2/game"
    fi
fi

# ---- the game's code, to C ------------------------------------------------
# again when the translation or its fixes changed (an update with git pull)
LIFT_ID="$(cat "$ROOT/scripts/lift.sh" "$H2/analysis/apply-gen-patches.py" | sha256sum | cut -c1-16)"
if [ "$(cat "$ROOT/build/lifted" 2>/dev/null)" != "$LIFT_ID" ]; then
    step lift
    say "Translating the game's code"
    mkdir -p "$ROOT/build"
    PY="$PY" bash "$ROOT/scripts/lift.sh" game
    echo "$LIFT_ID" > "$ROOT/build/lifted"
fi

# ---- the sound effects ----------------------------------------------------
if [ "$EFFECTS" = 1 ] && [ ! -f "$H2/src/recomp/dsp/dsp_programs.c" ]; then
    step effects
    say "Getting the game's sound effects (it is built for this computer, then started without a window for a moment)"
    bash "$ROOT/scripts/sound-effects.sh" "$JOBS" ||
        die "that did not work. Try again, or build without them: --no-effects"
fi

# ---- the Switch -----------------------------------------------------------
step switch
say "Building for the Switch ($JOBS files at a time)"
SWITCH_JOBS="$JOBS" bash "$ROOT/scripts/build-switch.sh"

say "Putting it together"
OUT="$ROOT/out/switch/h2nx"
mkdir -p "$OUT"
cp "$ROOT/build-switch/h2nx.nro" "$OUT/"
cp -a --reflink=auto --update "$H2/game" "$OUT/"

# ---- the Switch's graphics, prepared here ---------------------------------
# Not needed to play: without it the Switch prepares them on its first start.
step shaders
say "Preparing the Switch's graphics on this computer"
rm -f "$OUT/vk_pipeline.cache" "$OUT/vk_pipeline.cache.id"
if bash "$ROOT/scripts/make-shader-cache.sh" "$OUT"; then
    first="It starts in seconds the first time too: its graphics are prepared."
else
    rm -f "$OUT/vk_pipeline.cache" "$OUT/vk_pipeline.cache.id"
    first="The graphics couldn't be prepared on this computer (see above), so the
first start on the Switch takes 15 to 25 minutes, once. Leave it plugged in."
fi
cat <<END

Done. Copy this folder to your SD card, so that it ends up as /switch/h2nx:

    $OUT

Then hold R while starting any game to open the Homebrew Menu, and start h2nx.
$first
It holds code and files from your own copy of Halo 2: please don't share it.
END
