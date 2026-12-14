#!/usr/bin/env bash
# h2nx Setup's first step inside its own WSL distribution (Debian, as root):
# git, curl and python3, then h2nx itself from GitHub (the newest release, or
# main if there is none yet), then scripts/setup-run.sh with the same options.
# Run again later, it moves to a newer release if there is one.
#
#   bash bootstrap.sh --disc FILE (--to FOLDER|ADDRESS | --sd LETTER)
#
# The Windows program carries this file and writes it into the distribution.
# Prints the same "@@" lines as setup-run.sh.
set -uo pipefail
REPO="${H2NX_REPO:-https://github.com/dukeflywalker/h2nx}"
DIR="${H2NX_DIR:-/root/h2nx}"
export DEBIAN_FRONTEND=noninteractive

fail() { echo "@@error $1 $2"; exit 1; }
again() {   # a command, tried up to four times: home connections drop now and then
    local i
    for i in 2 5 15 0; do
        "$@" && return 0
        [ "$i" = 0 ] && return 1
        sleep "$i"
    done
}

echo "@@step tools"
if ! command -v git > /dev/null || ! command -v curl > /dev/null || ! command -v python3 > /dev/null; then
    echo "@@detail Getting the first tools"
    dpkg --configure -a > /dev/null 2>&1 || true    # an install that was stopped halfway
    again apt-get update -q && again apt-get install -y -q --no-install-recommends git curl ca-certificates python3 ||
        fail network "Couldn't install the first tools. Check your internet connection and try again."
fi

echo "@@detail Getting the newest h2nx from GitHub"
tags="$(again git ls-remote --tags --refs "$REPO" 'v*')" ||
    fail network "Couldn't reach h2nx on GitHub ($REPO). Check your internet connection and try again."
tag="$(printf '%s\n' "$tags" | sed -n 's#.*refs/tags/##p' | sort -V | tail -1)"
if [ ! -d "$DIR/.git" ]; then
    rm -rf "$DIR"
    again git clone -q "$REPO" "$DIR" ||
        fail network "Couldn't download h2nx from GitHub. Check your internet connection and try again."
else
    again git -C "$DIR" fetch -q --tags --force origin ||
        fail network "Couldn't update h2nx from GitHub. Check your internet connection and try again."
fi
rm -f "$DIR/.git/index.lock"    # left by a checkout that was stopped halfway
want="${tag:-origin/HEAD}"
[ -n "$tag" ] || git -C "$DIR" remote set-head origin --auto > /dev/null 2>&1
git -C "$DIR" checkout -q --force "$want" || fail build "Couldn't switch h2nx to $want."
echo "h2nx $(git -C "$DIR" describe --tags --always)"

exec bash "$DIR/scripts/setup-run.sh" "$@"
