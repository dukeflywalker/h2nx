#!/usr/bin/env bash
# The Switch's pipeline cache made on this PC, so the console's first start
# has nothing to compile (without it: 15 to 25 minutes, once).
#
#   bash scripts/make-shader-cache.sh OUT_FOLDER
#
# Builds nx/vk's vkr_make_cache for this PC (into build/host-vk), checks its
# shaders are byte for byte the Switch build's (build-switch/vk/vkr_gen), runs
# it on the PC copy of the Switch's graphics driver (NVK_PC, default
# build/nvk-pc, which it gets first with scripts/get-nvk-pc.sh;
# tools/shadercache/build-nvk-pc.sh makes it), and writes
# OUT_FOLDER/vk_pipeline.cache and vk_pipeline.cache.id: the files the console
# would have after its own first start. Prints @@percent lines as it goes.
#
# Exit: 0 written, 2 something it needs is missing, 3 the driver or the
# shaders differ from the Switch build's, 1 anything else.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:?usage: make-shader-cache.sh OUT_FOLDER}"
NVK_PC_GIVEN="${NVK_PC:-}"
NVK_PC="${NVK_PC:-$ROOT/build/nvk-pc}"
SW="${H2NX_SWITCH_BUILD:-$ROOT/build-switch}"
HB="${H2NX_HOST_BUILD:-$ROOT/build/host-vk}"

# Not given one: get it (scripts/get-nvk-pc.sh downloads only what's missing).
if [ -z "$NVK_PC_GIVEN" ]; then
    bash "$ROOT/scripts/get-nvk-pc.sh" "$NVK_PC" >&2 || exit 2
fi
[ -f "$NVK_PC/lib/libvulkan_nouveau.so" ] && [ -f "$NVK_PC/share/vulkan/icd.d/nvk-pc.json" ] ||
    { echo "make-shader-cache: no PC copy of the Switch's driver in $NVK_PC" >&2; exit 2; }
[ -d "$SW/vk/vkr_gen" ] || { echo "make-shader-cache: no Switch build in $SW" >&2; exit 2; }
mkdir -p "$OUT"

# The console only takes a cache made by the same build of its driver (the
# commit is in the cache's header): the PC copy must be the build the .nro has.
SDK="${NVK_SDK:-$ROOT/build/nvk-sdk/portlibs/switch}"
commit="$(sed -n 's/^Commit: *//p' "$NVK_PC/SOURCE" 2>/dev/null | head -1)"
[ -n "$commit" ] || { echo "make-shader-cache: $NVK_PC/SOURCE names no commit" >&2; exit 2; }
grep -qaF "$commit" "$SDK/lib/libvulkan.a" 2>/dev/null ||
    { echo "make-shader-cache: the Switch build's driver ($SDK) isn't commit $commit, the PC copy's" >&2; exit 3; }

echo "make-shader-cache: building the tool" >&2
cmake -S "$ROOT/nx/vk" -B "$HB" -G Ninja -DCMAKE_BUILD_TYPE=Release >&2
ninja -C "$HB" vkr_make_cache >&2

# The cache is for the shaders it was made with: the same as the .nro's, or
# the console would throw it away (and with it, the time it saves).
n=0
for f in "$SW"/vk/vkr_gen/*.spv "$SW"/vk/vkr_gen/*_gen.h; do
    [ -e "$f" ] || continue
    cmp -s "$f" "$HB/vkr_gen/$(basename "$f")" ||
        { echo "make-shader-cache: $(basename "$f") differs from the Switch build's" >&2; exit 3; }
    n=$((n + 1))
done
[ "$n" -gt 0 ] || { echo "make-shader-cache: no shaders in $SW/vk/vkr_gen" >&2; exit 2; }
echo "make-shader-cache: $n shader files are the Switch build's" >&2

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
threads="$(nproc 2>/dev/null || echo 4)"
VK_DRIVER_FILES="$NVK_PC/share/vulkan/icd.d/nvk-pc.json" \
VK_ICD_FILENAMES="$NVK_PC/share/vulkan/icd.d/nvk-pc.json" \
LD_PRELOAD="$NVK_PC/lib/libnouveau_noop_drm_shim.so" \
NOUVEAU_CHIPSET=12b NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 NVK_HORIZON_GM20B=1 \
MESA_SHADER_CACHE_DISABLE=true \
H2NX_VK_PIPECACHE="$T/vk_pipeline.cache" H2NX_WARM_THREADS="$threads" \
    "$HB/vkr_make_cache" 2> "$T/log" || {
        echo "make-shader-cache: vkr_make_cache failed:" >&2; tail -20 "$T/log" >&2; exit 1; }
grep -E "device:|warm-up:|whole" "$T/log" >&2 || true
[ -s "$T/vk_pipeline.cache" ] && [ -s "$T/vk_pipeline.cache.id" ] ||
    { echo "make-shader-cache: no cache written" >&2; exit 1; }
mv "$T/vk_pipeline.cache.id" "$OUT/vk_pipeline.cache.id.part"
mv "$T/vk_pipeline.cache" "$OUT/vk_pipeline.cache.part"
mv "$OUT/vk_pipeline.cache.part" "$OUT/vk_pipeline.cache"
mv "$OUT/vk_pipeline.cache.id.part" "$OUT/vk_pipeline.cache.id"
echo "make-shader-cache: $(du -h "$OUT/vk_pipeline.cache" | cut -f1) written to $OUT" >&2
