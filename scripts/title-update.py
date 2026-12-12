#!/usr/bin/env python3
"""title-update.py DISC UPDATE INSTALLER GAME: Halo 2's title update 1.5, from what the player has.

UPDATE is either
  - halo2-recomp's release ZIP (github.com/dalves408/halo2-recomp): its
    patches/ folder goes to INSTALLER/patches, for tu15_install.py to use; or
  - a folder with the 1.5 default.xbe and downloader.xbe of the player's own
    Xbox: the disc's files are copied to GAME with those two in place.
Either way every executable is checked against the hashes in
INSTALLER/patches/tu15-manifest.json. Nothing of the update is in this repository.
"""
import hashlib
import json
import pathlib
import sys
import zipfile

disc, update, installer, game = (pathlib.Path(a) for a in sys.argv[1:5])
manifest = json.loads((installer / "patches" / "tu15-manifest.json").read_text())

if update.is_file():
    want = {f["name"] + ".tu15" + ext for f in manifest["files"] for ext in (".h2p", ".bsdiff")}
    got = set()
    with zipfile.ZipFile(update) as z:
        for entry in z.namelist():
            base = entry.rsplit("/", 1)[-1]
            if base in want:
                (installer / "patches" / base).write_bytes(z.read(entry))
                got.add(base.rsplit(".tu15", 1)[0])
    if len(got) < len(manifest["files"]):
        sys.exit("ERROR: no title update patches in %s: it should be halo2-recomp's release ZIP, 1.1.9 or later" % update)
    sys.exit(0)

sys.path.insert(0, str(installer))
import tu15_install                                          # noqa: E402

new = {}
for f in manifest["files"]:
    p = update / f["name"]
    if not p.is_file():
        sys.exit("ERROR: no %s in %s" % (f["name"], update))
    data = p.read_bytes()
    if hashlib.sha256(data).hexdigest() != f["target_sha256"]:
        sys.exit("ERROR: %s is not the 1.5 build" % p)
    new[f["name"]] = data
d = tu15_install.open_disc(str(disc))
for rel, size in d.files():
    if rel.lower() in new:
        continue
    out = game / rel
    if not (out.exists() and out.stat().st_size == size):
        out.parent.mkdir(parents=True, exist_ok=True)
        d.copy(rel, out)
        print("  " + rel)
game.mkdir(parents=True, exist_ok=True)
for name, data in new.items():
    (game / name).write_bytes(data)
(game / "tu15-install.json").write_text(json.dumps({"version": "1.5", "from": "the player's own update"}, indent=2))
