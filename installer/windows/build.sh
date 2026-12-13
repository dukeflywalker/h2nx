#!/usr/bin/env bash
# Builds the Windows setup, build/setup/h2nx-setup.exe, on Linux.
#   installer/windows/build.sh          the exe
#   installer/windows/build.sh --test   the logic's tests (H2nxSetup.Tests)
# Needs the .NET SDK 8: DOTNET=path/to/dotnet, or build/dotnet/dotnet
# (installed there by Microsoft's dotnet-install.sh --install-dir build/dotnet).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
DOTNET="${DOTNET:-$ROOT/build/dotnet/dotnet}"
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1
if [ "${1:-}" = --test ]; then
    exec "$DOTNET" test "$HERE/H2nxSetup.Tests" --nologo -v q
fi
"$DOTNET" build "$HERE/H2nxSetup" -c Release --nologo -v q -o "$ROOT/build/setup/bin"
mkdir -p "$ROOT/build/setup"
cp "$ROOT/build/setup/bin/h2nx-setup.exe" "$ROOT/build/setup/h2nx-setup.exe"
echo "built $ROOT/build/setup/h2nx-setup.exe"
