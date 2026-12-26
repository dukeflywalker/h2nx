# shellcheck shell=bash
# scripts/compat.sh -- what the build's scripts use that macOS lacks or spells
# differently. Sourced by them; on Linux it changes nothing. The scripts also
# run in macOS's own bash, 3.2: there "${a[@]}" of an empty array is an error
# under set -u, so an array that may be empty is written ${a[@]+"${a[@]}"}.
H2NX_OS="$(uname -s)"
if [ "$H2NX_OS" = Darwin ]; then
    # Homebrew's tools (Apple silicon, then Intel) before the system's older ones
    for d in /usr/local/bin /opt/homebrew/bin; do
        case ":$PATH:" in *":$d:"*) ;; *) if [ -d "$d" ]; then PATH="$d:$PATH"; fi ;; esac
    done
    export PATH
    command -v nproc >/dev/null || nproc() { sysctl -n hw.ncpu; }
    command -v sha256sum >/dev/null || sha256sum() { shasum -a 256 "$@"; }
    command -v realpath >/dev/null || realpath() { python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "$1"; }
    # the translation's worker processes (tools/recomp: fork) must not be stopped by Objective-C's check
    export OBJC_DISABLE_INITIALIZE_FORK_SAFETY=YES
fi

# Whole GB of memory the build can take.
free_memory_gb() {
    if [ "$H2NX_OS" = Darwin ]; then
        # what is unused or can be taken back at once, but never less than half
        # of the Mac's memory: macOS frees the rest as it is asked for
        { sysctl -n hw.memsize; vm_stat; } | awk '
            NR == 1 { half = $1 / 2147483648 }
            /page size of/ { for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+$/) size = $i }
            /^Pages (free|inactive|speculative|purgeable):/ { gsub(/\./, "", $NF); pages += $NF }
            END { gb = pages * size / 1073741824; if (gb < half) gb = half; print int(gb) }'
    else
        awk '/MemAvailable/ { print int($2 / 1048576) }' /proc/meminfo
    fi
}
