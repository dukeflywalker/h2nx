#!/usr/bin/env bash
# Gets the PC copy of the Switch's graphics driver (built by
# tools/shadercache/build-nvk-pc.sh, published with h2nx's releases) and
# checks it against the SHA-256 in tools/shadercache/nvk-pc.lock.
# scripts/make-shader-cache.sh runs it to make the Switch's shader cache.
#
#   bash scripts/get-nvk-pc.sh [FOLDER]      (default build/nvk-pc)
#
# Run again, it downloads nothing if FOLDER already has this version.
# Exit: 0 ready, 2 no package published for this version yet, 3 the download
# was damaged, 4 couldn't download it, 1 anything else.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/compat.sh"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-$ROOT/build/nvk-pc}"
LOCK="$ROOT/tools/shadercache/nvk-pc.lock"

# The lock file's NAME, URL and SHA256 lines; tests set them directly.
lock() { sed -n "s/^$1=//p" "$LOCK" 2>/dev/null | head -1; }
NAME="${H2NX_NVK_PC_NAME:-$(lock NAME)}"
URL="${H2NX_NVK_PC_URL:-$(lock URL)}"
SHA="${H2NX_NVK_PC_SHA256:-$(lock SHA256)}"
[ -n "$NAME" ] && [ -n "$URL" ] && [ -n "$SHA" ] || { echo "get-nvk-pc: $LOCK is incomplete" >&2; exit 1; }

if [ -f "$DEST/lib/libvulkan_nouveau.so" ] && [ "$(cat "$DEST/.h2nx-name" 2>/dev/null)" = "$NAME" ]; then
    echo "The PC copy of the Switch's graphics driver is up to date"
    exit 0
fi
case "$SHA" in
    [0-9a-f]*) [ "${#SHA}" = 64 ] || { echo "get-nvk-pc: bad SHA256 in $LOCK" >&2; exit 1; } ;;
    *) echo "get-nvk-pc: no package published for $NAME yet" >&2; exit 2 ;;
esac

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
echo "Getting the PC copy of the Switch's graphics driver (about 5 MB)"
curl -fsSL --retry 3 --retry-delay 2 -o "$T/pkg.tar.gz" "$URL" ||
    { echo "get-nvk-pc: couldn't download $URL" >&2; exit 4; }
got="$(sha256sum "$T/pkg.tar.gz" | cut -d' ' -f1)"
[ "$got" = "$SHA" ] || { echo "get-nvk-pc: the download was damaged (SHA-256 $got)" >&2; exit 3; }
mkdir "$T/x"
tar -xzf "$T/pkg.tar.gz" -C "$T/x" --no-same-owner
[ -f "$T/x/$NAME/lib/libvulkan_nouveau.so" ] ||
    { echo "get-nvk-pc: the package has no $NAME/lib/libvulkan_nouveau.so" >&2; exit 1; }
printf '%s\n' "$NAME" > "$T/x/$NAME/.h2nx-name"
mkdir -p "$(dirname "$DEST")"
rm -rf "$DEST.old"
[ -e "$DEST" ] && mv "$DEST" "$DEST.old"
mv "$T/x/$NAME" "$DEST"
rm -rf "$DEST.old"
echo "The PC copy of the Switch's graphics driver is ready in $DEST"
