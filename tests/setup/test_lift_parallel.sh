#!/usr/bin/env bash
# The lift's translation on several cores (tools.recomp --jobs) writes exactly
# what one core writes, and faster: at least 1.4x with 8 (the translation is
# about half the run; loading and the whole-program passes before it stay on
# one core).
#
# Needs the 1.5 executable and its finished analysis (scripts/lift.sh game, run
# once): halo2-native-tu15/analysis/{default.xbe,disasm,identified,abi}, in this
# tree or H2NX_LIFT_TREE. Skips without them. Takes a few minutes.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TREE="${H2NX_LIFT_TREE:-$ROOT}"
A="$TREE/halo2-native-tu15/analysis"
PY="${PY:-$ROOT/.venv/bin/python}"
JOBS="${JOBS:-8}"

for need in default.xbe disasm identified abi; do
    [ -e "$A/$need" ] || { echo "SKIP: no $A/$need (run scripts/lift.sh game first)"; exit 0; }
done

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT

# $1 = jobs, $2 = output folder; prints the seconds it took
lift() {
    local s e
    s=$(date +%s.%N)
    (cd "$ROOT/xboxrecomp-toolkit" && "$PY" -m tools.recomp "$A/default.xbe" --all --split 150 \
        --game-name "Halo 2" --gen-dir "$2/gen" --disasm-dir "$A/disasm" \
        --func-id-dir "$A/identified" --abi-dir "$A/abi" -o "$2/lift" --jobs "$1") > "$2.log" 2>&1 \
        || { echo "FAIL: --jobs $1 failed (log below)" >&2; tail -20 "$2.log" >&2; exit 1; }
    e=$(date +%s.%N)
    python3 -c "print(f'{$e - $s:.1f}')"
}

t1=$(lift 1 "$T/one")
tn=$(lift "$JOBS" "$T/many")
echo "--jobs 1: $t1 s, --jobs $JOBS: $tn s"

diff -r "$T/one/gen" "$T/many/gen" > "$T/diff.txt" || {
    echo "FAIL: --jobs $JOBS wrote different files:"; head -40 "$T/diff.txt"; exit 1; }
n=$(ls "$T/one/gen" | wc -l)
[ "$n" -gt 100 ] || { echo "FAIL: only $n files written"; exit 1; }
# The run's summary, less its timing and the two runs' own folder names
strip() { python3 -c "
import json, sys
d = json.loads(open(sys.argv[1]).read().replace(sys.argv[2], 'OUT'))
for k in list(d):
    if 'time' in k.lower() or 'elapsed' in k.lower(): d.pop(k)
print(json.dumps(d, sort_keys=True, indent=1))" "$1" "$2"; }
for f in "$T/one/lift"/*.json; do
    cmp -s <(strip "$f" "$T/one") <(strip "$T/many/lift/$(basename "$f")" "$T/many") || {
        echo "FAIL: $(basename "$f") differs"; exit 1; }
done
python3 -c "import sys; sys.exit(0 if $t1 >= 1.4 * $tn else 1)" || {
    echo "FAIL: --jobs $JOBS is not 1.4x as fast ($t1 s against $tn s)"; exit 1; }
echo "PASS: $n files identical, $t1 s -> $tn s"
