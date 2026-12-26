#!/usr/bin/env bash
# Build h2nx for your Switch from your own Halo 2 disc. Linux, or Windows
# with WSL2. docs/BUILDING.md says what to install first: Podman or Docker
# is enough, the build then runs in devkitPro's own container. On a Mac,
# start "h2nx for Mac.command" instead: it installs what is needed and runs this.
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
#   --on-switch      make only h2nx.nro: the Switch plays from the disc image
#                    you put on its card, or unpacks it there
#   --with-disc      with --on-switch: the disc image too, packed smaller and in
#                    parts that a FAT32 card takes
#   --plan           only say which long steps a build would do now
#
# What you get is out/switch/h2nx: copy it to your SD card. It holds code
# and files from your copy of the game: keep it to yourself.
# Run it again after a change: what is done already is not done twice.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$ROOT/scripts/compat.sh"
H2="$ROOT/halo2-native-tu15"
DISC="" UPDATE="" EFFECTS=1 JOBS="" NO_EFFECTS_NOTE="" CONTAINER=auto PLAN=0 ON_SWITCH=0 WITH_DISC=0
ARGS=("$@")
NVK_URL="https://github.com/DevCrashDay/OpenTrickyNX/releases/download/nvk-sdk/mesa-switch-nvk-sdk.zip"

say() { printf '\n\033[1m== %s\033[0m\n' "$*"; }
die() { printf '\n\033[31mStopped: %s\033[0m\n' "$*" >&2; exit 1; }
# H2NX_PROGRESS=1, for the Windows setup's window: a line "@@step NAME" before
# each long step, and inside the steps "@@percent N" and "@@detail TEXT"
# (scripts/progress.py reads them out of the tools' output)
step() { if [ "${H2NX_PROGRESS:-}" = 1 ]; then echo "@@step $1"; fi; }
detail() { if [ "${H2NX_PROGRESS:-}" = 1 ]; then echo "@@detail $*"; fi; }
# with_progress MODE LO HI TEXT COMMAND...: the command, its output read by
# scripts/progress.py when the window is listening; untouched (still on the
# terminal, with ninja's one-line progress) when it isn't
with_progress() {
    local mode="$1" lo="$2" hi="$3" text="$4"
    shift 4
    if [ "${H2NX_PROGRESS:-}" = 1 ]; then
        "$@" 2>&1 | python3 "$ROOT/scripts/progress.py" "$mode" "$lo" "$hi" "$text"
    else
        "$@"
    fi
}
# The copy from the disc says nothing as it goes: its progress is the size of
# the folder it fills ($1, $2 MB when done). Stops with this script.
WATCH=""
trap 'if [ -n "$WATCH" ]; then kill "$WATCH" 2>/dev/null || true; fi' EXIT
watch_size() {
    local mb pct last=-1 i=0
    while sleep 2 && kill -0 $$ 2>/dev/null && [ $i -lt 1800 ]; do
        i=$((i + 1))
        mb=$(du -sm "$1" 2>/dev/null | cut -f1 || true)    # not there yet: nothing copied
        pct=$(( ${mb:-0} * 100 / $2 ))
        if [ "$pct" -gt 99 ]; then pct=99; fi
        if [ "$pct" != "$last" ]; then
            last=$pct
            echo "@@percent $pct"
            awk -v a="${mb:-0}" -v b="$2" 'BEGIN { printf "@@detail Copied %.1f of %.1f GB\n", a / 1024, b / 1024 }'
        fi
    done
}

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
    --plan)       PLAN=1; shift ;;
    --on-switch)  ON_SWITCH=1; shift ;;
    --with-disc)  WITH_DISC=1; shift ;;
    -h|--help)    sed -n '2,27p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "I don't know the option $1 (try --help)" ;;
    esac
done

# ---- --plan ----------------------------------------------------------------
# The long steps a build would do now, on one line, by the same tests as the
# steps themselves below (the setup's window shows the rest as done already).
LIFT_ID="$(cat "$ROOT/scripts/lift.sh" "$H2/analysis/apply-gen-patches.py" 2>/dev/null | sha256sum | cut -c1-16)"
if [ "$PLAN" = 1 ]; then
    plan=""
    [ -f "$H2/game/tu15-install.json" ] || plan="$plan disc"
    lift=0
    [ "$(cat "$ROOT/build/lifted" 2>/dev/null)" = "$LIFT_ID" ] || lift=1
    [ "$lift" = 0 ] || plan="$plan lift"
    [ "$EFFECTS" = 0 ] || [ -f "$H2/src/recomp/dsp/dsp_programs.c" ] || plan="$plan effects"
    # the Switch build: all of it after a new translation or a new version of h2nx
    now="$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo none)"
    if [ "$lift" = 1 ] || [ ! -f "$ROOT/build-switch/h2nx.nro" ] || [ "$(cat "$ROOT/build/built-commit" 2>/dev/null)" != "$now" ]; then
        plan="$plan switch"
    fi
    echo "${plan# }"
    exit 0
fi

# ---- in a container -------------------------------------------------------
# devkitPro's image has the Switch tools; scripts/Containerfile adds the few
# other things. This folder is mounted at its own path, the disc and the
# update where they are (read only), and the build runs as you.
have_dkp=0
for d in "${DEVKITPRO:-}" /opt/devkitpro "$ROOT/build/devkitpro"; do
    if [ -n "$d" ] && [ -x "$d/portlibs/switch/bin/aarch64-none-elf-cmake" ]; then have_dkp=1; fi
done
# A Mac builds with its own tools unless asked: a container there is a whole
# virtual machine, and a Mac that is one itself cannot start it.
if [ "$CONTAINER" = auto ] && [ "$H2NX_OS" = Darwin ]; then CONTAINER=no; fi
if [ -z "${H2NX_IN_CONTAINER:-}" ] && { [ "$CONTAINER" = yes ] || { [ "$CONTAINER" = auto ] && [ "$have_dkp" = 0 ]; }; }; then
    ENGINE=""
    for e in podman docker; do
        if command -v "$e" >/dev/null; then ENGINE="$e"; break; fi
    done
    if [ -n "$ENGINE" ]; then
        say "Getting the build tools ready (a container, with $ENGINE; the first time downloads about 1 GB)"
        # On an Apple silicon Mac too the PC's kind of container: the graphics
        # step's driver (scripts/get-nvk-pc.sh) is made for it.
        platform=()
        if [ "$H2NX_OS" = Darwin ]; then platform=(--platform linux/amd64); fi
        "$ENGINE" build -q ${platform[@]+"${platform[@]}"} -t h2nx-build -f "$ROOT/scripts/Containerfile" "$ROOT/scripts" >/dev/null ||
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
        exec "$ENGINE" run --rm ${platform[@]+"${platform[@]}"} ${tty[@]+"${tty[@]}"} "${user[@]}" --security-opt label=disable "${mounts[@]}" -w "$ROOT" \
            -e H2NX_IN_CONTAINER=1 -e HOME=/tmp h2nx-build bash "$ROOT/build.sh" ${args[@]+"${args[@]}"}
    fi
    [ "$CONTAINER" = yes ] && die "--container needs Podman or Docker"
fi

# ---- what is needed -------------------------------------------------------
say "Checking your tools"
# What an earlier build made on another system (in a container on the same
# Mac, say) is of no use to this one's compilers.
if [ -f "$ROOT/build/built-on" ] && [ "$(cat "$ROOT/build/built-on")" != "$(uname -sm)" ]; then
    echo "The last build was made on $(cat "$ROOT/build/built-on"): compiling again for $(uname -sm)"
    rm -rf "$ROOT/.venv" "$ROOT/build/host" "$ROOT/build/host-vk" "$ROOT/build-switch"
fi
mkdir -p "$ROOT/build"
uname -sm > "$ROOT/build/built-on"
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
if [ -z "$JOBS" ]; then
    # One compiler takes up to 0.75 GB on the biggest translated file (176 MB
    # on average, measured over the whole Switch build): a job for each GB
    # of free memory, less one GB for everything else. WSL gives Linux half
    # of the PC's memory, so this is what decides it on most PCs.
    gb=$(($(free_memory_gb) - 1))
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
    if [ "${H2NX_PROGRESS:-}" = 1 ]; then
        watch_size "$H2/game" 4500 &
        WATCH=$!
    fi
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
    if [ -n "$WATCH" ]; then
        kill "$WATCH" 2>/dev/null || true
        wait "$WATCH" 2>/dev/null || true
        WATCH=""
    fi
fi

# ---- the game's code, to C ------------------------------------------------
# again when the translation or its fixes changed (an update with git pull)
LIFT_ID="$(cat "$ROOT/scripts/lift.sh" "$H2/analysis/apply-gen-patches.py" | sha256sum | cut -c1-16)"
if [ "$(cat "$ROOT/build/lifted" 2>/dev/null)" != "$LIFT_ID" ]; then
    step lift
    say "Translating the game's code"
    mkdir -p "$ROOT/build"
    PY="$PY" with_progress lift 0 100 "$(nproc 2>/dev/null || echo 8)" bash "$ROOT/scripts/lift.sh" game
    echo "$LIFT_ID" > "$ROOT/build/lifted"
fi

# ---- the sound effects ----------------------------------------------------
if [ "$EFFECTS" = 1 ] && [ ! -f "$H2/src/recomp/dsp/dsp_programs.c" ]; then
    step effects
    say "Getting the game's sound effects (it is built for this computer, then started without a window for a moment)"
    detail "Building the game for this PC, to read its sound effects"
    if ! bash "$ROOT/scripts/sound-effects.sh" "$JOBS" &&
        { [ "$H2NX_OS" != Darwin ] || ! H2NX_EFFECTS_PAGEMAP=1 bash "$ROOT/scripts/sound-effects.sh" "$JOBS"; }; then
        [ "$H2NX_OS" = Darwin ] || die "that did not work. Try again, or build without them: --no-effects"
        # new on the Mac: not worth stopping for, and the next build tries again
        NO_EFFECTS_NOTE="The sound effects (reverb, radio voices) couldn't be read on this Mac: the game
plays without them. The reason is in build/host/ (build.log, run.*/log.txt)."
        printf '\n%s\n' "$NO_EFFECTS_NOTE" >&2
    fi
fi

# ---- the Switch -----------------------------------------------------------
step switch
say "Building for the Switch ($JOBS files at a time)"
detail "Getting ready to compile"
SWITCH_JOBS="$JOBS" with_progress ninja 0 100 "Compiled {} of {} files" bash "$ROOT/scripts/build-switch.sh"
git -C "$ROOT" rev-parse HEAD > "$ROOT/build/built-commit" 2>/dev/null || rm -f "$ROOT/build/built-commit"

say "Putting it together"
OUT="$ROOT/out/switch/h2nx"
mkdir -p "$OUT"
cp "$ROOT/build-switch/h2nx.nro" "$OUT/"
if [ "$ON_SWITCH" = 1 ]; then
    # h2nx.nro alone: it holds the 1.5 executables, and reads the rest from
    # the disc image (nx/src/h2nx_disc.c)
    rm -rf "$OUT/game"
    if [ "$WITH_DISC" = 1 ] && [ -f "$DISC" ]; then
        step image
        echo "Making the disc image ready for the SD card (about 4.5 GB)"
        python3 "$ROOT/scripts/make-sd-image.py" --if-changed "$DISC" "$OUT" ||
            die "the disc image for the SD card couldn't be made (is this disk full?)"
    else
        rm -f "$OUT"/halo2.xiso.*
    fi
else
    rm -f "$OUT"/halo2.xiso.*
    if [ "$H2NX_OS" = Darwin ]; then
        # -c: on the Mac's own disk a copy takes no room
        rm -rf "$OUT/game"
        cp -Rpc "$H2/game" "$OUT/" 2>/dev/null || { rm -rf "$OUT/game"; cp -Rp "$H2/game" "$OUT/"; }
    else
        cp -a --reflink=auto --update "$H2/game" "$OUT/"
    fi
fi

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
[ -z "$NO_EFFECTS_NOTE" ] || printf '\n%s\n' "$NO_EFFECTS_NOTE"
cat <<END

Done. Copy this folder to your SD card, so that it ends up as /switch/h2nx:

    $OUT

$([ "$ON_SWITCH" = 0 ] || [ "$WITH_DISC" = 1 ] || printf 'Put your disc image (.iso) beside h2nx.nro there.\n')
Then hold R while starting any game to open the Homebrew Menu, and start h2nx.
$first
It holds code and files from your own copy of Halo 2: please don't share it.
END
