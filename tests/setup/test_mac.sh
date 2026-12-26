#!/usr/bin/env bash
# "h2nx for Mac.command" and build.sh as a Mac runs them, on any computer:
# macOS's own commands are stand-ins, GNU's that a Mac lacks are hidden, and
# the long steps (translation, compilers, downloads) are pretended. No game
# files. (fake removes the link first: writing through it would replace the
# computer's own command.) MAC_BASH=/path/to/bash-3.2 runs them in that bash, as a Mac does.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SH="${MAC_BASH:-$(command -v bash)}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
fails=0
ok() { if eval "$2"; then echo "ok    $1"; else echo "FAIL  $1"; fails=1; fi; }

# ---- a Mac's commands ------------------------------------------------------
B="$T/bin"
mkdir -p "$B" "$T/brew/opt" "$T/tmp"
for f in /bin/* /usr/bin/*; do
    case "${f##*/}" in nproc|sha256sum|realpath|bash|sh|uname|df|brew|open|xz|glslc|ninja|cmake|gcc) ;;
    *) ln -sf "$f" "$B/${f##*/}" ;; esac
done
ln -sf "$(python3 -c 'import sys; print(sys.executable)')" "$B/python3"
ln -sf "$SH" "$B/bash"; ln -sf "$SH" "$B/sh"
fake() { rm -f "$B/$1"; { echo "#!$SH"; cat; } > "$B/$1"; chmod +x "$B/$1"; }
fake uname <<'X'
case "${1:-}" in -m) echo arm64 ;; -sm) echo "Darwin arm64" ;; *) echo Darwin ;; esac
X
fake sysctl <<'X'
case "$2" in hw.ncpu) echo 6 ;; hw.memsize) echo 8589934592 ;; esac
X
fake vm_stat <<'X'
echo "Mach Virtual Memory Statistics: (page size of 16384 bytes)"
echo "Pages free:                                9000."
echo "Pages active:                            200000."
echo "Pages inactive:                          190000."
X
fake sw_vers <<<'echo 15.7'
fake xcode-select <<<'exit 0'
fake caffeinate <<<'exit 0'
fake sync <<<'exit 0'
fake open <<<"echo \"\$@\" >> '$T/opened'"
fake chflags <<<"echo \"\$@\" >> '$T/chflags'"
fake osascript <<<"echo '$T/My games/Halo 2 (USA).iso'"
fake shasum <<<'shift 2; exec python3 -c "import hashlib,sys; d=(open(sys.argv[1],\"rb\") if len(sys.argv)>1 else sys.stdin.buffer).read(); print(hashlib.sha256(d).hexdigest()+\"  -\")" "$@"'
fake df <<<'echo head; echo "disk 1 1 99999999 1% /"'
fake brew <<X
case "\$1" in --prefix) echo "$T/brew" ;; install) shift; echo "\$@" >> "$T/installed"; for f in "\$@"; do mkdir -p "$T/brew/opt/\$f"; done ;; esac
X
for t in cmake ninja gcc xz glslc; do fake $t <<<'exit 0'; done
# cp -c is the Mac's
fake cp <<'X'
if [ "$1" = -Rpc ]; then shift; set -- -Rp "$@"; fi
exec /bin/cp "$@"
X

# ---- a copy of the repository, its long steps pretended --------------------
R="$T/h2nx folder"
mkdir -p "$R"
(cd "$ROOT" && cp -R build.sh scripts installer "h2nx for Mac.command" "$R/")
mkdir -p "$R/halo2-native-tu15/analysis" "$R/halo2-native-tu15/installer" "$R/halo2-native-tu15/game/maps"
cp "$ROOT/halo2-native-tu15/installer/tu15_install.py" "$R/halo2-native-tu15/installer/"
echo x > "$R/halo2-native-tu15/analysis/apply-gen-patches.py"
for f in tu15-install.json default.xbe downloader.xbe maps/mainmenu.map; do echo "$f" > "$R/halo2-native-tu15/game/$f"; done
cat > "$R/scripts/get-update.py" <<<'print("/tmp/update.zip")'
cat > "$R/scripts/lift.sh" <<<"echo lift \$1 >> '$T/steps'"
cat > "$R/scripts/sound-effects.sh" <<<"echo \"effects \${H2NX_EFFECTS_PAGEMAP:-0}\" >> '$T/steps'; exit 1"
cat > "$R/scripts/build-switch.sh" <<X
echo "switch \$SWITCH_JOBS" >> "$T/steps"; mkdir -p "$R/build-switch"; echo nro > "$R/build-switch/h2nx.nro"
X
mkdir -p "$R/build/nvk-sdk/portlibs/switch/lib" "$R/.venv/bin"
echo a > "$R/build/nvk-sdk/portlibs/switch/lib/libvulkan.a"
printf '#!%s\nexit 0\n' "$SH" > "$R/.venv/bin/python"; chmod +x "$R/.venv/bin/python"
D="$T/devkitpro"
mkdir -p "$D/portlibs/switch/bin" "$D/portlibs/switch/lib/cmake/SDL2" "$D/devkitA64/bin"
for f in portlibs/switch/bin/aarch64-none-elf-cmake devkitA64/bin/aarch64-none-elf-gcc; do
    printf '#!%s\nexit 0\n' "$SH" > "$D/$f"; chmod +x "$D/$f"
done
mkdir -p "$T/My games"
python3 - "$ROOT" "$T/My games/Halo 2 (USA).iso" <<'P'
import sys
sys.path.insert(0, sys.argv[1] + "/tests/setup")
import test_sd_image as t
t.make_disc(sys.argv[2], {"default.xbe": b"a" * 5000, "maps/mainmenu.map": b"b" * 100000}, 0xFD90000)
P
mac() { (cd / && env -i PATH="$B" HOME="$T" TMPDIR="$T/tmp" DEVKITPRO="$D" LANG=C.UTF-8 "$SH" "$R/h2nx for Mac.command" --terminal "$@" < /dev/null); }
O="$R/out/switch/h2nx"

# ---- the runs --------------------------------------------------------------
mac --check > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "--check names what is missing and installs nothing" 'grep -q "sdl2" "$T/log" && [ ! -e "$T/installed" ]'

mac --with-disc > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "the disc is asked for, and remembered" 'grep -q "Halo 2 (USA).iso" "$R/build/last-disc.txt"'
ok "Homebrew's programs are installed" 'grep -q "cmake ninja python shaderc spirv-tools sdl2 openssl@3 xz pkgconf" "$T/installed"'
ok "the steps ran, effects twice (the second as on the Switch)" \
    '[ "$(tr "\n" " " < "$T/steps")" = "lift game effects 0 effects 1 switch 3 " ]'
ok "no effects: said, and not the end of it" 'grep -q "reverb, radio voices" "$T/log" && grep -q "^Done" "$T/log"'
ok "the folder: the .nro and the disc image" \
    '[ "$(cd "$O" && find . -type f | sort | tr "\n" " ")" = "./h2nx.nro ./halo2.xiso.00 ./halo2.xiso.from " ]'
ok "Finder opens on it" 'grep -q "out/switch" "$T/opened"'

mac --with-disc > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "again: no question, no install, image kept, translation kept" \
    'grep -q "as last time" "$T/log" && [ "$(wc -l < "$T/installed")" -eq 1 ] && grep -q "ready already" "$T/log" && [ "$(grep -c lift "$T/steps")" = 1 ]'

mkdir -p "$T/SD/switch/other"; echo keep > "$T/SD/switch/other/x.nro"
mac --with-disc --to "$T/SD" > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "--to copies it all to the card" 'cmp -s "$O/halo2.xiso.00" "$T/SD/switch/h2nx/halo2.xiso.00" && [ -f "$T/SD/switch/h2nx/h2nx.nro" ]'
ok "what is for the computer stays there" '[ ! -e "$T/SD/switch/h2nx/halo2.xiso.from" ]'
ok "archive flags: only h2nx's folder" 'grep -q -- "-R arch $T/SD/switch/h2nx" "$T/chflags" && ! grep -qx -- "-R arch $T/SD/switch" "$T/chflags"'
ok "other homebrew untouched" '[ -f "$T/SD/switch/other/x.nro" ]'

# the console unpacked the game and the player deleted the image: an update sends the .nro, not 4.5 GB again
rm "$T/SD/switch/h2nx/halo2.xiso.00"; mkdir -p "$T/SD/switch/h2nx/game"; : > "$T/SD/switch/h2nx/game/.unpacked"; echo "an older one" > "$T/SD/switch/h2nx/h2nx.nro"
mkdir -p "$T/SD/switch/h2nx/SaveData"; echo save > "$T/SD/switch/h2nx/SaveData/s"
mac --with-disc --to "$T/SD" > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "an update: new .nro, no disc image, saves kept" \
    '[ "$(cat "$T/SD/switch/h2nx/h2nx.nro")" = nro ] && [ ! -e "$T/SD/switch/h2nx/halo2.xiso.00" ] && [ -f "$T/SD/switch/h2nx/SaveData/s" ]'

mac > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "without options: h2nx.nro and nothing else" '[ "$(ls -A "$O")" = h2nx.nro ]'

mac --split > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "--split: the image in parts beside the .nro, nothing built" \
    '[ -f "$O/halo2.xiso.00" ] && [ -f "$O/h2nx.nro" ] && grep -q "halo2.xiso.00" "$T/log" && ! grep -q "Compil\|Building" "$T/log"'
rm "$O"/halo2.xiso.*

# the graphical program, as its page drives it
python3 -I - "$R" "$B" "$T" "$D" "$SH" > "$T/log" 2>&1 <<'P' || { cat "$T/log"; exit 1; }
import json, os, re, subprocess, sys, time, urllib.request
r, b, t, d, sh = sys.argv[1:]
os.makedirs(t + "/vol/SD/Nintendo")
env = dict(PATH=b, HOME=t, TMPDIR=t + "/tmp", DEVKITPRO=d, LANG="C.UTF-8", H2NX_VOLUMES=t + "/vol")
app = subprocess.Popen([sh, r + "/h2nx for Mac.command", "--no-open"], stdout=subprocess.PIPE, text=True, env=env)
url = next(m[0] for line in app.stdout for m in [re.search(r"http://\S+", line)] if m)
base, key = url.split("/?k=")


def call(path, body=None):
    q = urllib.request.Request(base + path, data=None if body is None else json.dumps(body).encode(),
                               headers={"X-Key": key})
    return json.load(urllib.request.urlopen(q))


def until(*phases):
    for _ in range(300):
        s = call("/state")
        if s["phase"] in phases:
            return s
        time.sleep(0.1)
    sys.exit("still %s: %s" % (s["phase"], s["log"][-9:]))


assert call("/pick", {})["disc"]["name"] == "Halo 2 (USA).iso"
assert call("/state")["phase"] == "done"          # made before: its copy first
call("/split", {})
s = until("cut", "failed")
assert s["phase"] == "cut" and s["parts"] == 1 and s["nro"], s
call("/build", {"image": True, "effects": True})
s = until("done", "failed")
assert s["phase"] == "done" and [x["state"] for x in s["steps"]] == ["done"] * 7, s
assert [f["name"] for f in s["out"]] == ["h2nx.nro", "halo2.xiso.00"] and "reverb" in s["notes"][0], s
card = t + "/vol/SD"
assert call("/state")["cards"] == [card]
call("/copy", {"to": card})
s = until("copied", "failed")
assert s["phase"] == "copied" and os.path.isfile(card + "/switch/h2nx/h2nx.nro"), s
assert s["leftovers"] == []
open(card + "/switch/h2nx/Halo 2.iso", "w").close()
assert call("/state")["leftovers"] == ["Halo 2.iso"]
assert call("/copy", {"to": "/etc"})["problem"]
call("/quit", {})
app.wait(10)
P
ok "the graphical program: choose, build, copy, quit" true

mac --full > "$T/log" 2>&1 || { cat "$T/log"; exit 1; }
ok "--full: the game's files, no image" '[ -f "$O/game/maps/mainmenu.map" ] && [ ! -e "$O/halo2.xiso.00" ]'

echo nope > "$T/bad.iso"
if mac --disc "$T/bad.iso" > "$T/log" 2>&1; then code=0; else code=1; fi
ok "a file that is no disc is refused at once" '[ $code = 1 ] && grep -q "isn.t an Xbox disc image" "$T/log"'

[ $fails = 0 ] && echo PASS || { echo FAILED; exit 1; }
