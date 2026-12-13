#!/usr/bin/env bash
# scripts/setup-tools.sh in a fresh Debian trixie, standing in for the Windows
# setup's WSL distribution: run twice; the second run must not download
# devkitPro again, and every tool the build uses must work.
#   bash tests/setup/test_setup_tools.sh      (needs podman; downloads ~1.5 GB)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
podman run --rm -v "$ROOT:/r:ro" docker.io/library/debian:trixie-slim bash -c '
set -e
bash /r/scripts/setup-tools.sh > /tmp/one.log 2>&1 || { echo "FAIL: first run"; tail -20 /tmp/one.log; exit 1; }
S=$(date +%s); bash /r/scripts/setup-tools.sh > /tmp/two.log 2>&1; T=$(( $(date +%s) - S ))
grep -q "devkitPro is up to date" /tmp/two.log || { echo "FAIL: second run fetched devkitPro again"; cat /tmp/two.log; exit 1; }
[ "$T" -lt 30 ] || { echo "FAIL: second run took $T s"; exit 1; }
glslc --version | head -1 | grep -Eq "^shaderc v?2025" || { echo "FAIL: glslc is $(glslc --version | head -1)"; exit 1; }
spirv-opt --version > /dev/null
/opt/devkitpro/portlibs/switch/bin/aarch64-none-elf-cmake --version > /dev/null
/opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcc --version | head -1
python3 -m venv /tmp/v
echo "PASS: tools ready; second run took $T s"'
