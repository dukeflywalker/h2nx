#!/usr/bin/env bash
# The programs Halo 2 loads into the Xbox's sound chip (reverb, radio voices,
# the mix), as C: halo2-native-tu15/src/recomp/dsp/dsp_programs.c.
#
# They are scrambled in the game's executable and the game itself puts them
# right as it starts, so it is built for this computer and started, without a
# window or sound, until it has (RECOMP_APU_DSP_IMAGE, apu_gpep.c); then
# xboxrecomp-toolkit/tools/dsp translates them. They are the game's code:
# never in git.
#
#   scripts/sound-effects.sh [jobs]
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/compat.sh"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
H2="$ROOT/halo2-native-tu15"
B="$ROOT/build/host"
JOBS="${1:-$(nproc)}"
mkdir -p "$B"

# H2NX_EFFECTS_PAGEMAP=1: the game's memory as on the Switch (nx/CMakeLists.txt
# H2NX_PAGEMAP), the second try on a Mac
more=(-DH2NX_PAGEMAP="$([ "${H2NX_EFFECTS_PAGEMAP:-}" = 1 ] && echo ON || echo OFF)")
if [ "$H2NX_OS" = Darwin ] && command -v brew >/dev/null; then
    # Homebrew keeps these two out of CMake's usual places
    more+=(-DCMAKE_PREFIX_PATH="$(brew --prefix)" -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)")
fi
cmake -S "$ROOT/nx" -B "$B/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O1 -DNDEBUG" \
    -DH2NX_VULKAN=OFF -DXBOX_DSP_XLAT= "${more[@]}" > "$B/cmake.log" 2>&1 || { tail -15 "$B/cmake.log"; exit 1; }
cmake --build "$B/build" -j "$JOBS" > "$B/build.log" 2>&1 ||
    { grep -m5 "error" "$B/build.log" || tail -15 "$B/build.log"; exit 1; }

# a folder of its own for each run, left there (a few MB)
RUN="$(mktemp -d "$B/run.XXXXXX")"
IMG="$RUN/dsp"
mkdir -p "$IMG" "$RUN/data" "$RUN/save" "$RUN/tmp"
cd "$H2"
RECOMP_HEADLESS=1 SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy TMPDIR="$RUN/tmp" \
    H2NX_DATA_DIR="$RUN/data" RECOMP_SAVE_DIR="$RUN/save" RECOMP_APU_DSP=1 RECOMP_APU_DSP_IMAGE="$IMG" \
    "$B/build/h2nx" > "$RUN/log.txt" 2>&1 &
pid=$!
trap 'kill -KILL $pid 2>/dev/null || true' EXIT
for _ in $(seq 1 180); do       # until both are there, and some seconds for the last ones
    sleep 1
    kill -0 $pid 2>/dev/null || { echo "the game stopped early:"; tail -5 "$RUN/log.txt"; exit 1; }
    if ls "$IMG"/gp-*.bin >/dev/null 2>&1 && ls "$IMG"/ep-*.bin >/dev/null 2>&1; then
        sleep 15
        break
    fi
done
kill -KILL $pid 2>/dev/null || true
wait $pid 2>/dev/null || true
ls "$IMG"/gp-*.bin "$IMG"/ep-*.bin >/dev/null 2>&1 ||
    { echo "the game did not load its sound programs:"; tail -5 "$RUN/log.txt"; exit 1; }

T="$ROOT/xboxrecomp-toolkit/tools/dsp"
python3 "$T/dsp_translate.py" "$RUN/dsp_programs.c" "$IMG"/gp-*.bin "$IMG"/ep-*.bin
python3 "$T/dsp_kernels.py" "$RUN/dsp_programs.c"
mkdir -p "$H2/src/recomp/dsp"
cp "$RUN/dsp_programs.c" "$H2/src/recomp/dsp/dsp_programs.c"
echo "sound effects: $(ls "$IMG" | tr '\n' ' ')"
