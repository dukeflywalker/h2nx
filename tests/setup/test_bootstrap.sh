#!/usr/bin/env bash
# installer/windows/bootstrap.sh in a fresh Debian trixie (standing in for
# the setup's WSL distribution), against a local stand-in for the h2nx repo:
# first run installs git/curl/python3, clones at the newest release tag and
# hands over to setup-run.sh; after a newer tag, a second run checks it out.
#   bash tests/setup/test_bootstrap.sh      (needs podman)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
bash "$ROOT/scripts/public-tree.sh" "$T/repo" > /dev/null
cp "$ROOT/scripts/setup-run.sh" "$ROOT/scripts/to-switch.py" "$T/repo/scripts/" 2>/dev/null || true
git -C "$T/repo" init -q -b main
git -C "$T/repo" -c user.name=t -c user.email=t@t add -A
git -C "$T/repo" -c user.name=t -c user.email=t@t commit -q -m one
git -C "$T/repo" tag v0.9
echo two > "$T/repo/marker"
git -C "$T/repo" -c user.name=t -c user.email=t@t add -A
git -C "$T/repo" -c user.name=t -c user.email=t@t commit -q -m two   # on main, after v0.9
mkdir -p "$T/sd"
printf 'disc' > "$T/disc.iso"
podman run --rm -v "$T:/t" -v "$ROOT/installer/windows/bootstrap.sh:/b.sh:ro" \
    -e H2NX_REPO=/t/repo -e H2NX_FAKE_BUILD=1 docker.io/library/debian:trixie-slim bash -c '
set -e
git config --global --add safe.directory "*" 2>/dev/null || true
bash /b.sh --disc /t/disc.iso --to /t/sd > /tmp/one.log 2>&1 || { echo "FAIL: first run"; tail -20 /tmp/one.log; exit 1; }
tail -1 /tmp/one.log | grep -qx "@@done" || { echo "FAIL: first run did not finish"; tail -5 /tmp/one.log; exit 1; }
[ "$(git -C /root/h2nx describe --tags --exact-match)" = v0.9 ] || { echo "FAIL: not at v0.9"; exit 1; }
[ ! -e /root/h2nx/marker ] || { echo "FAIL: main, not the release, was checked out"; exit 1; }
[ -f /t/sd/switch/h2nx/h2nx.nro ] || { echo "FAIL: nothing copied"; exit 1; }
git -C /t/repo tag v1.0
# as after Stop in the middle of a checkout: git leaves its lock behind
touch /root/h2nx/.git/index.lock
bash /b.sh --disc /t/disc.iso --to /t/sd > /tmp/two.log 2>&1 || { echo "FAIL: second run (after a stopped checkout)"; tail -20 /tmp/two.log; exit 1; }
[ "$(git -C /root/h2nx describe --tags --exact-match)" = v1.0 ] || { echo "FAIL: not updated to v1.0"; exit 1; }
grep -q "^Setting up" /tmp/two.log && { echo "FAIL: second run installed packages again"; exit 1; }
echo "PASS: v0.9 then v1.0, copied to the SD card"'
