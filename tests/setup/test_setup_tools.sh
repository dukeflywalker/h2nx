#!/usr/bin/env bash
# scripts/setup-tools.sh in a fresh Debian trixie, standing in for the Windows
# setup's WSL distribution (with python3 there first, as the setup's
# bootstrap.sh leaves it): run twice; the first run must say how far it is as
# it goes, the second must not download devkitPro again, and every tool the
# build uses must work.
#   bash tests/setup/test_setup_tools.sh      (needs podman; downloads ~1.5 GB)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
podman run --rm -v "$ROOT:/r:ro" docker.io/library/debian:trixie-slim bash -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -q > /dev/null && apt-get install -y -q --no-install-recommends python3 ca-certificates > /dev/null 2>&1
S=$(date +%s)
H2NX_PROGRESS=1 bash /r/scripts/setup-tools.sh > /tmp/one.log 2>&1 || { echo "FAIL: first run"; tail -20 /tmp/one.log; exit 1; }
T1=$(( $(date +%s) - S ))
# its progress: never backwards, from the packages (5 to 60) through devkitPro to 100
grep "^@@percent " /tmp/one.log | cut -d" " -f2 > /tmp/pct
sort -n -c /tmp/pct || { echo "FAIL: the percent went backwards"; cat /tmp/pct | tr "\n" " "; exit 1; }
[ "$(tail -1 /tmp/pct)" = 100 ] || { echo "FAIL: the last percent is $(tail -1 /tmp/pct)"; exit 1; }
[ "$(sort -n -u /tmp/pct | wc -l)" -ge 40 ] || { echo "FAIL: only $(sort -n -u /tmp/pct | wc -l) different percents"; exit 1; }
for want in "Downloading the build tools" "Installing the build tools" "Downloading the Switch compiler: "; do
    grep -q "^@@detail $want" /tmp/one.log || { echo "FAIL: no \"$want\" line"; grep "^@@" /tmp/one.log | head -20; exit 1; }
done
grep -v "^@@percent [0-9]*$" /tmp/one.log | grep "^@@" | grep -v "^@@detail " && { echo "FAIL: other @@ lines"; exit 1; }
S=$(date +%s); bash /r/scripts/setup-tools.sh > /tmp/two.log 2>&1; T=$(( $(date +%s) - S ))
grep -q "devkitPro is up to date" /tmp/two.log || { echo "FAIL: second run fetched devkitPro again"; cat /tmp/two.log; exit 1; }
grep -q "^@@" /tmp/two.log && { echo "FAIL: progress lines without H2NX_PROGRESS"; exit 1; }
[ "$T" -lt 30 ] || { echo "FAIL: second run took $T s"; exit 1; }
glslc --version | head -1 | grep -Eq "^shaderc v?2025" || { echo "FAIL: glslc is $(glslc --version | head -1)"; exit 1; }
spirv-opt --version > /dev/null
/opt/devkitpro/portlibs/switch/bin/aarch64-none-elf-cmake --version > /dev/null
/opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcc --version | head -1
python3 -m venv /tmp/v
echo "      first run $T1 s: $(grep -c "^@@percent" /tmp/one.log) percent lines, $(grep "^@@detail Downloading the Switch compiler: " /tmp/one.log | tail -1 | cut -c10-)"
grep "^@@" /tmp/one.log | awk "NR % 25 == 1" | head -12 | sed "s/^/      /"
echo "PASS: tools ready with progress; second run took $T s"'
