#!/usr/bin/env bash
# Linux counterpart of the upstream PowerShell lift scripts
# (halo2-native-tu15/analysis/run-pipeline.ps1 + run-lift.ps1, and
# analysis-downloader/run-pipeline.ps1): analyse the 1.5 executables, lift them
# to C in src/recomp/gen and src/downloader/gen, and re-apply the hand edits.
#
#   scripts/lift.sh            both executables
#   scripts/lift.sh game       default.xbe only
#   scripts/lift.sh downloader downloader.xbe only
#
# Needs halo2-native-tu15/game/ from installer/tu15_install.py (the 1.5 files)
# and a Python with capstone (.venv, or PY=...). The generated C comes from the
# game's executable: it is ignored by Git and must never be committed.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/compat.sh"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
H2="$ROOT/halo2-native-tu15"
TK="$ROOT/xboxrecomp-toolkit"
PY="${PY:-$ROOT/.venv/bin/python}"
WHAT="${1:-all}"
# translation processes (tools.recomp --jobs); the files are the same whatever it is
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 1)}"

"$PY" -c "import capstone" || { echo "no capstone in $PY (python3 -m venv .venv && .venv/bin/pip install capstone)" >&2; exit 1; }

# One executable: analysis, then the lift. $1 = name, $2 = analysis dir, $3 = gen dir, $4 = game name.
lift_one() {
    local name="$1" A="$2" gen="$3" title="$4"
    local xbe="$H2/game/$name"
    [ -f "$xbe" ] || { echo "$xbe missing: run installer/tu15_install.py first" >&2; exit 1; }
    mkdir -p "$A" "$gen"
    cp "$xbe" "$A/$name"
    local base="${name%.xbe}"
    cd "$TK"
    # Functions the analysis cannot see (only a run shows they are called).
    local seeds=()
    [ -f "$A/seed-functions.json" ] && seeds=(--seed-functions "$A/seed-functions.json")
    echo "[$name] parse";    "$PY" -m tools.xbe_parser "$A/$name" --json "$A/${base}_analysis.json" > "$A/parse.log" 2>&1
    echo "[$name] disasm";   "$PY" -m tools.disasm "$A/$name" --analysis-json "$A/${base}_analysis.json" ${seeds[@]+"${seeds[@]}"} -o "$A/disasm" -v --force > "$A/disasm.log" 2>&1
    echo "[$name] identify"; "$PY" -m tools.func_id "$A/$name" --functions "$A/disasm/functions.json" \
        --strings "$A/disasm/strings.json" --xrefs "$A/disasm/xrefs.json" -o "$A/identified" -v > "$A/identify.log" 2>&1
    echo "[$name] abi";      "$PY" -m tools.abi_analysis "$A/$name" --disasm-dir "$A/disasm" \
        --func-id-dir "$A/identified" --output-dir "$A/abi" -v > "$A/abi.log" 2>&1
    echo "[$name] lift";     "$PY" -m tools.recomp "$A/$name" --all --split 150 --game-name "$title" \
        --gen-dir "$gen" --disasm-dir "$A/disasm" --func-id-dir "$A/identified" --abi-dir "$A/abi" \
        -o "$A/lift" --jobs "$JOBS" > "$A/lift.log" 2>&1
    echo "[$name] hand edits"; "$PY" "$A/apply-gen-patches.py"
    # Every 8/16/32-bit store as an explicit STn: the Switch's page map
    # checks each for device registers (tools/explicit_stores.py).
    echo "[$name] explicit stores"; "$PY" "$ROOT/tools/explicit_stores.py" "$gen"/*.c "$gen"/recomp_types.h
    # esp-based accesses as _STK: the page map skips its check for the stack
    # (tools/stack_access.py).
    echo "[$name] stack accesses"; "$PY" "$ROOT/tools/stack_access.py" "$gen"/*.c
    # XMM lanes through macros: the Switch keeps the registers in the CPU's
    # (tools/xmm_regs.py).
    echo "[$name] XMM lanes"; "$PY" "$ROOT/tools/xmm_regs.py" "$gen"/*.c
    # jump tables as switches, not chains of comparisons (tools/switch_tables.py)
    echo "[$name] jump tables"; "$PY" "$ROOT/tools/switch_tables.py" "$xbe" "$gen"/*.c
    # register + constant addresses, which the Switch's flat window makes
    # without an add each (tools/field_access.py)
    echo "[$name] field accesses"; "$PY" "$ROOT/tools/field_access.py" "$gen"/*.c
    echo "[$name] done: $(ls "$gen" | wc -l) files in ${gen#$ROOT/}"
}

case "$WHAT" in all|game)
    lift_one default.xbe "$H2/analysis" "$H2/src/recomp/gen" "Halo 2" ;; esac
case "$WHAT" in all|downloader)
    lift_one downloader.xbe "$H2/analysis-downloader" "$H2/src/downloader/gen" "Halo 2 Downloader" ;; esac
