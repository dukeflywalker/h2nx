#!/usr/bin/env bash
# The tools h2nx's build needs, on Debian trixie, as root: what
# scripts/Containerfile puts in the build container, without a container.
# The Windows setup runs this inside its own WSL distribution.
#
#   bash scripts/setup-tools.sh
#
# Installs scripts/packages-debian.txt, then devkitPro's Switch tools from
# devkitPro's official image (tools/oci_extract.py) into /opt/devkitpro. Run
# again, it does nothing that is already done; devkitPro is fetched again
# only when devkitPro publish a new image. No game files are involved.
# H2NX_PROGRESS=1: "@@percent N" and "@@detail TEXT" lines as it goes, for the
# Windows setup's window (5 to 60: the packages, 60 to 100: devkitPro).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="docker.io/devkitpro/devkita64:latest"
DKP=/opt/devkitpro
STAGE=/var/tmp/h2nx-devkitpro

PROGRESS="${H2NX_PROGRESS:-}"
percent() { if [ "$PROGRESS" = 1 ]; then echo "@@percent $1"; fi; }
detail() { if [ "$PROGRESS" = 1 ]; then echo "@@detail $*"; fi; }
[ "$(id -u)" = 0 ] || { echo "setup-tools.sh needs root" >&2; exit 1; }
export DEBIAN_FRONTEND=noninteractive

mapfile -t pkgs < <(sed 's/#.*//; /^[[:space:]]*$/d' "$ROOT/scripts/packages-debian.txt")
have=$(dpkg-query -W -f='${Status}\n' "${pkgs[@]}" 2>/dev/null | grep -c "install ok installed" || true)
if [ "$have" -ne "${#pkgs[@]}" ]; then
    echo "Installing the build tools (Debian packages)"
    detail "Looking up the build tools"
    dpkg --configure -a > /dev/null 2>&1 || true    # an install that was stopped halfway
    apt-get update -q
    if [ "$PROGRESS" = 1 ]; then
        # apt-get's own progress, on a pipe of its own (APT::Status-Fd)
        apt-get install -y -q --no-install-recommends -o APT::Status-Fd=3 "${pkgs[@]}" \
            3> >(python3 "$ROOT/scripts/progress.py" apt 5 60 || cat > /dev/null)
    else
        apt-get install -y -q --no-install-recommends "${pkgs[@]}"
    fi
else
    echo "The Debian packages are already installed"
fi

want="$(python3 "$ROOT/tools/oci_extract.py" --digest "$IMAGE" 2>/dev/null || true)"
now="$(cat "$DKP/.h2nx-digest" 2>/dev/null || true)"
if [ -x "$DKP/portlibs/switch/bin/aarch64-none-elf-cmake" ] && { [ -z "$want" ] || [ "$want" = "$now" ]; }; then
    if [ -z "$want" ]; then
        echo "Could not check for a newer devkitPro (offline?); using the one installed"
    else
        echo "devkitPro is up to date"
    fi
else
    [ -n "$want" ] || { echo "Could not reach devkitPro's image at $IMAGE (are you online?)" >&2; exit 4; }
    echo "Getting devkitPro's Switch tools (about 1.2 GB unpacked)"
    percent 60
    detail "Downloading the Switch compiler"
    rm -rf "$STAGE"
    mkdir -p "$STAGE"
    opts=()
    if [ "$PROGRESS" = 1 ]; then opts=(--progress 60 99); fi
    # its progress lines come on standard error; standard output is the digest
    got="$(python3 "$ROOT/tools/oci_extract.py" "${opts[@]}" "$IMAGE" "$DKP" "$STAGE" 2>&3)"
    [ -x "$STAGE$DKP/portlibs/switch/bin/aarch64-none-elf-cmake" ] ||
        { echo "devkitPro's image did not have the Switch tools" >&2; exit 1; }
    rm -rf "$DKP"
    mv "$STAGE$DKP" "$DKP"
    rm -rf "$STAGE"
    printf '%s\n' "$got" > "$DKP/.h2nx-digest"
fi 3>&1
percent 100
echo "Build tools ready"
