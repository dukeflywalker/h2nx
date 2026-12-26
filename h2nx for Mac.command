#!/bin/bash
# h2nx on a Mac: opens its page (installer/mac/app.py) in the browser.
# Double-click this file, or in Terminal: bash "h2nx for Mac.command"
#
#   --terminal [options]   without the page, all in Terminal
#                          (--terminal --help lists the options)
cd "$(dirname "${BASH_SOURCE[0]}")" || exit 1
if [ "${1:-}" = --terminal ]; then
    shift
    exec bash scripts/mac-build.sh "$@"
fi
[ "$(uname -s)" = Darwin ] || { echo "This program is for macOS; elsewhere, use build.sh."; exit 1; }
# Python comes with Apple's developer tools
if ! xcode-select -p >/dev/null 2>&1; then
    echo "h2nx needs Apple's developer tools (free)."
    echo "macOS is about to offer them in a window: click Install. The rest is automatic."
    xcode-select --install 2>/dev/null
    until xcode-select -p >/dev/null 2>&1; do printf '.'; sleep 10; done
    echo
fi
exec /usr/bin/env python3 -I installer/mac/app.py "$@"
