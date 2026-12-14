#!/usr/bin/env bash
# Tests for scripts/make-shader-cache.sh.
#
#   bash tests/setup/test_make_shader_cache.sh
#
# The refusals run anywhere. The real run needs a Switch build (build-switch,
# or H2NX_SWITCH_BUILD), its driver (NVK_SDK) and the PC copy of it (NVK_PC,
# a folder from tools/shadercache/build-nvk-pc.sh's package); without them it
# says so and skips.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
S="$ROOT/scripts/make-shader-cache.sh"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fails=0
check() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: exit $3, wanted $2" >&2; fails=$((fails + 1)); fi; }

# No PC copy of the driver.
NVK_PC="$T/none" bash "$S" "$T/out1" >/dev/null 2>&1
check "no PC driver: exit 2, nothing written" 2 $?
[ -e "$T/out1/vk_pipeline.cache" ] && { echo "FAIL  no PC driver: a cache was written" >&2; fails=$((fails + 1)); }

# A PC copy for another driver build than the Switch build's.
mkdir -p "$T/pc/lib" "$T/pc/share/vulkan/icd.d" "$T/sdk/lib" "$T/sw/vk/vkr_gen"
touch "$T/pc/lib/libvulkan_nouveau.so" "$T/pc/share/vulkan/icd.d/nvk-pc.json" "$T/sw/vk/vkr_gen/pipe_list_gen.h"
printf 'Commit:  1111111111111111111111111111111111111111\n' > "$T/pc/SOURCE"
printf 'built from 2222222222222222222222222222222222222222\n' > "$T/sdk/lib/libvulkan.a"
NVK_PC="$T/pc" NVK_SDK="$T/sdk" H2NX_SWITCH_BUILD="$T/sw" bash "$S" "$T/out2" >/dev/null 2>&1
check "other driver build: exit 3" 3 $?

# No Switch build to take the shaders from.
NVK_PC="$T/pc" NVK_SDK="$T/sdk" H2NX_SWITCH_BUILD="$T/none" bash "$S" "$T/out4" >/dev/null 2>&1
check "no Switch build: exit 2" 2 $?

# The real thing.
SW="${H2NX_SWITCH_BUILD:-$ROOT/build-switch}"
SDK="${NVK_SDK:-$ROOT/build/nvk-sdk/portlibs/switch}"
if [ -n "${NVK_PC:-}" ] && [ -f "$NVK_PC/lib/libvulkan_nouveau.so" ] && [ -d "$SW/vk/vkr_gen" ] && [ -f "$SDK/lib/libvulkan.a" ]; then
    NVK_SDK="$SDK" H2NX_SWITCH_BUILD="$SW" bash "$S" "$T/out3" > "$T/stdout" 2> "$T/stderr"
    code=$?
    check "real run: exit 0" 0 $code
    if [ $code = 0 ]; then
        grep -q "^@@percent 100$" "$T/stdout" || { echo "FAIL  real run: no @@percent 100" >&2; fails=$((fails + 1)); }
        grep -q ", 0 failed," "$T/stderr" || { echo "FAIL  real run: some pipelines failed" >&2; fails=$((fails + 1)); }
        # VkPipelineCacheHeaderVersionOne: 32 bytes, version 1, NVIDIA, Tegra X1
        head=$(od -An -tx4 -N16 "$T/out3/vk_pipeline.cache" | tr -s ' ')
        [ "$head" = " 00000020 00000001 000010de 00000fe0" ] ||
            { echo "FAIL  real run: header$head is not the Tegra X1's" >&2; fails=$((fails + 1)); }
        [ -s "$T/out3/vk_pipeline.cache.id" ] || { echo "FAIL  real run: no .id" >&2; fails=$((fails + 1)); }
        ls "$T/out3" | grep -q '\.part$' && { echo "FAIL  real run: .part files left" >&2; fails=$((fails + 1)); }
        echo "      $(grep -o 'warm-up: .*' "$T/stderr")"
    fi
else
    echo "skip  real run (needs NVK_PC, a Switch build in $SW and its driver in $SDK)"
fi

[ $fails = 0 ] && echo "PASS" || { echo "$fails failed" >&2; exit 1; }
