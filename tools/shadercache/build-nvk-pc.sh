#!/usr/bin/env bash
# Builds the PC copy of the Switch's graphics driver that
# scripts/make-shader-cache.sh runs: mesa-switch's NVK for x86_64 Linux with
# the nouveau noop drm-shim (no GPU needed), patched to pose as the Switch's
# GM20B (mesa-switch-pc.patch, beside this script). Packs it for the release:
#
#   build/nvk-pc/h2nx-nvk-pc-<mesa commit>-<patch>-x86_64.tar.gz  (+ .sha256)
#
# holding lib/ (the driver and the shim), share/vulkan/icd.d/nvk-pc.json,
# LICENSE (Mesa's, MIT) and SOURCE (where it was built from). No game content.
#
# Build it in the setup's own distribution, so the libraries it needs are the
# ones the setup installs (scripts/packages-debian.txt):
#
#   podman run --rm -v "$PWD:/src:Z" docker.io/library/debian:trixie-slim \
#       bash /src/tools/shadercache/build-nvk-pc.sh
#
# As root on Debian it installs its build packages first. MESA_SRC: an existing
# mesa-switch checkout to build from (else fetched into WORK); OUT: where the
# package goes.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MESA_REPO="https://github.com/danfromtico/mesa-switch.git"
MESA_COMMIT="0ff52079ca9e9e837ed27eb95a8d239f439a1864"
PATCH="$HERE/mesa-switch-pc.patch"
OUT="${OUT:-$ROOT/build/nvk-pc}"
WORK="${WORK:-/var/tmp/h2nx-nvk-pc}"
MESA_SRC="${MESA_SRC:-$WORK/mesa-switch}"
BUILD="${BUILD:-$MESA_SRC/build-h2nx-pc}"

# Debian trixie: what the build needs (LLVM, clang and libclc for NVK's
# built-in OpenCL kernels, Rust for its compiler).
if [ "$(id -u)" = 0 ] && command -v apt-get >/dev/null; then
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -q
    apt-get install -y -q --no-install-recommends \
        ca-certificates git meson ninja-build pkg-config python3-mako python3-yaml \
        python3-packaging python3-ply bison flex glslang-tools rustc bindgen cbindgen \
        clang llvm-dev libclang-dev libclang-cpp-dev libclc-19-dev llvm-spirv-19 \
        libllvmspirvlib-19-dev spirv-tools libdrm-dev libexpat1-dev \
        libzstd-dev zlib1g-dev libelf-dev file
fi

if [ ! -e "$MESA_SRC/.git" ]; then          # a clone or a worktree (.git a file)
    mkdir -p "$MESA_SRC"
    git -C "$MESA_SRC" init -q
    git -C "$MESA_SRC" remote add origin "$MESA_REPO"
fi
if [ "$(git -C "$MESA_SRC" rev-parse HEAD 2>/dev/null)" != "$MESA_COMMIT" ]; then
    git -C "$MESA_SRC" fetch -q --depth 1 origin "$MESA_COMMIT"
    git -C "$MESA_SRC" checkout -q --detach FETCH_HEAD
fi
if git -C "$MESA_SRC" apply --reverse --check "$PATCH" 2>/dev/null; then
    echo "mesa-switch-pc.patch: already applied"
else
    git -C "$MESA_SRC" apply "$PATCH"
fi

# The Switch's build names its driver by the commit (build-unified.sh
# -Dnvk-build-id), and the cache it makes carries that: so must this one.
if [ ! -f "$BUILD/build.ninja" ]; then
    meson setup "$BUILD" "$MESA_SRC" --buildtype=release -Db_ndebug=true \
        -Dvulkan-drivers=nouveau -Dgallium-drivers= -Dplatforms= -Dglx=disabled \
        -Degl=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvideo-codecs= \
        -Dshader-cache=enabled -Dxmlconfig=enabled -Dexpat=enabled -Dzstd=enabled \
        -Ddisplay-info=disabled -Dtools=drm-shim -Dllvm=enabled -Dmesa-clc=enabled \
        -Dprecomp-compiler=enabled -Dbuild-tests=false -Dnvk-build-id="$MESA_COMMIT"
fi
ninja -C "$BUILD" src/nouveau/vulkan/libvulkan_nouveau.so \
    src/nouveau/drm-shim/libnouveau_noop_drm_shim.so src/nouveau/vulkan/nouveau_icd.x86_64.json

patch_id="$(sha256sum "$PATCH" | cut -c1-8)"
name="h2nx-nvk-pc-${MESA_COMMIT:0:10}-$patch_id-x86_64"
stage="$WORK/$name"
rm -rf "$stage"
mkdir -p "$stage/lib" "$stage/share/vulkan/icd.d"
cp "$BUILD/src/nouveau/vulkan/libvulkan_nouveau.so" "$BUILD/src/nouveau/drm-shim/libnouveau_noop_drm_shim.so" "$stage/lib/"
strip --strip-unneeded "$stage"/lib/*.so
api="$(sed -n 's/.*"api_version": *"\([^"]*\)".*/\1/p' "$BUILD/src/nouveau/vulkan/nouveau_icd.x86_64.json")"
cat > "$stage/share/vulkan/icd.d/nvk-pc.json" <<EOF
{
    "file_format_version": "1.0.1",
    "ICD": {
        "library_path": "../../../lib/libvulkan_nouveau.so",
        "api_version": "$api"
    }
}
EOF
cp "$MESA_SRC/docs/license.rst" "$stage/LICENSE"
cat > "$stage/SOURCE" <<EOF
The Switch's graphics driver (NVK, from Mesa), built for x86_64 Linux for
h2nx's setup, which makes the Switch's shader cache on the PC with it
(scripts/make-shader-cache.sh). No game content. Mesa is MIT licensed: LICENSE.

Source:  $MESA_REPO
Commit:  $MESA_COMMIT
Patch:   tools/shadercache/mesa-switch-pc.patch in h2nx (sha256 $(sha256sum "$PATCH" | cut -d' ' -f1))
Script:  tools/shadercache/build-nvk-pc.sh in h2nx
EOF
mkdir -p "$OUT"
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$WORK" -cf - "$name" \
    | gzip -9n > "$OUT/$name.tar.gz"
(cd "$OUT" && sha256sum "$name.tar.gz" > "$name.tar.gz.sha256")
echo "$OUT/$name.tar.gz"
cat "$OUT/$name.tar.gz.sha256"
