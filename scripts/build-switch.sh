#!/usr/bin/env bash
# Build h2nx.nro for the Nintendo Switch. (build.sh at the top runs this
# and everything before it.)
#
#   scripts/build-switch.sh            # build-switch/h2nx.nro (+ .sym)
#
# Needs devkitPro (devkitA64, libnx, the Switch portlibs with SDL2), found at
# $DEVKITPRO or /opt/devkitpro, and mesa-switch's NVK SDK, found at $NVK_SDK
# (its portlibs/switch folder) or build/nvk-sdk. The lifted game code must
# exist (scripts/lift.sh). The build holds code translated from your copy of
# the game: keep it to yourself.
#
#   SWITCH_JOBS=8   compile fewer files at once (a generated file takes up to
#                   about 0.75 GB of memory)
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/compat.sh"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/build-switch"

if [ ! -d "${DEVKITPRO:-/none}/devkitA64" ]; then
    for d in /opt/devkitpro "$ROOT/build/devkitpro"; do
        if [ -d "$d/devkitA64" ]; then DEVKITPRO="$d"; break; fi
    done
fi
if [ -z "${NVK_SDK:-}" ]; then
    for d in "$ROOT/build/nvk-sdk/portlibs/switch"; do
        if [ -f "$d/lib/libvulkan.a" ]; then NVK_SDK="$d"; break; fi
    done
fi
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
NVK_SDK="${NVK_SDK:-$ROOT/build/nvk-sdk/portlibs/switch}"

[ -x "$DEVKITPRO/portlibs/switch/bin/aarch64-none-elf-cmake" ] ||
    { echo "no devkitPro Switch toolchain at $DEVKITPRO (docs/BUILDING.md)"; exit 1; }
[ -f "$NVK_SDK/lib/libvulkan.a" ] || { echo "no NVK SDK at $NVK_SDK (docs/BUILDING.md)"; exit 1; }
ls "$ROOT"/halo2-native-tu15/src/recomp/gen/*.c >/dev/null 2>&1 ||
    { echo "no lifted game code: run scripts/lift.sh first"; exit 1; }

export PATH="$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH"
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    "$DEVKITPRO/portlibs/switch/bin/aarch64-none-elf-cmake" -S "$ROOT/nx" -B "$BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
        -DNVK_SDK="$NVK_SDK"
fi
# shaders built by another compiler are built again: an old glslc made a first
# start take minutes, and changing the compiler alone does not rebuild them
# (sed, not head: head may close the pipe while glslc still writes, and pipefail then ends the build)
SC="$({ glslc --version 2>/dev/null || glslangValidator --version 2>/dev/null; } | sed -n 1p)"
if [ "$(cat "$BUILD/shader-compiler.txt" 2>/dev/null)" != "$SC" ]; then
    rm -f "$BUILD"/vk/vkr_gen/*.spv "$BUILD"/vk/vkr_gen/*_spv.h
    printf '%s\n' "$SC" > "$BUILD/shader-compiler.txt"
fi
# every vertex program in the game's files, compiled in (build/vsh-progs)
for files in "$ROOT/game/files" "$ROOT/halo2-native-tu15/game"; do
    if [ -d "$files/maps" ]; then
        python3 "$ROOT/tools/vsh_from_maps.py" "$files" "$ROOT/build/vsh-progs"
        break
    fi
done
# which blocks of the lifted code run, for the compiler (tools/profile_gen.py;
# H2NX_NO_PROFILE=1: not)
GEN="$ROOT/halo2-native-tu15/src/recomp/gen"
BLOCKS="$ROOT/build/profile/blocks.txt"
if [ ! -f "$BLOCKS" ] && [ -f "$ROOT/nx/data/profile-blocks.txt.xz" ] && command -v xz >/dev/null; then
    mkdir -p "$ROOT/build/profile"
    xz -dc "$ROOT/nx/data/profile-blocks.txt.xz" > "$BLOCKS"
fi
if [ -f "$BLOCKS" ] && [ -z "${H2NX_NO_PROFILE:-}" ]; then
    python3 "$ROOT/tools/profile_gen.py" apply "$GEN" "$BLOCKS" "$ROOT/build/gen-switch"
    GEN="$ROOT/build/gen-switch"
fi
"$DEVKITPRO/portlibs/switch/bin/aarch64-none-elf-cmake" -S "$ROOT/nx" -B "$BUILD" -DH2NX_GEN_DIR="$GEN" >/dev/null
cmake --build "$BUILD" -j "${SWITCH_JOBS:-$(nproc)}" ${SWITCH_KEEP_GOING:+-- -k 0}
# The file must begin with libnx's start code and header, or the loader cannot
# run it (Sphaira: "ABI warning"; 2026-12-10, the linker's section order).
if [ "$(head -c 16 "$BUILD/h2nx.nro" | tail -c 8)" != HOMEBREW ]; then
    echo "h2nx.nro does not begin with libnx's header: it would not start" >&2
    mv "$BUILD/h2nx.nro" "$BUILD/h2nx-bad.nro"
    exit 1
fi
ls -la "$BUILD/h2nx.nro"
