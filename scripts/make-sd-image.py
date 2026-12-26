#!/usr/bin/env python3
"""make-sd-image.py DISC OUT_FOLDER: your disc image, made ready for the SD card.

Writes OUT_FOLDER/halo2.xiso.00, .01, ...: the same files as DISC, packed
one after the other without the disc's padding and video partition, in parts
small enough for a FAT32 card (no file of 4 GB or more). h2nx.nro unpacks it
on its first start (nx/src/h2nx_install.c). Nothing is changed in the files.

    --part-size N   bytes a part (default 4 GB less 64 KB)
    --if-changed    do nothing if OUT_FOLDER already has DISC's

Run again after a stop, it starts over: the parts get their names only when
all of them are complete. Standard library only.
"""
import argparse
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "halo2-native-tu15" / "installer"))
from tu15_install import SECTOR, XDVDFS_MAGIC, XisoDisc  # noqa: E402

NAME = "halo2.xiso"
PART = (4 << 30) - (64 << 10)
STAMP = "halo2.xiso.from"       # which disc image the parts are; stays on the computer (to-switch.py)


def sectors(n):
    return (n + SECTOR - 1) // SECTOR


class Layout:
    """Where everything goes: the folders' tables first, then the files in the disc's order."""

    def __init__(self, disc):
        self.disc = disc
        self.next = 33                  # sector 32 is the volume descriptor
        self.tables = []                # (new sector, bytes)
        self.files = []                 # (new sector, old sector, size)
        patches = []                    # (table, offset in it, old sector, size): files, placed below
        self.root = self._folder(disc.root_sector, disc.root_size, patches, 0)
        placed = {}
        for table, at, old, size in sorted(patches, key=lambda p: p[2]):
            if (old, size) not in placed:
                placed[old, size] = self.next
                self.files.append((self.next, old, size))
                self.next += sectors(size)
            struct.pack_into("<I", table, at, placed[old, size])
        self.size = self.next * SECTOR

    def _read(self, sector, size):
        self.disc.f.seek(self.disc.base + sector * SECTOR)
        data = self.disc.f.read(size)
        if len(data) != size:
            raise ValueError("the disc image is incomplete")
        return data

    def _folder(self, sector, size, patches, depth):
        if depth > 16:
            raise ValueError("the disc image is damaged (folders in a circle)")
        if size == 0:
            return 0
        table = bytearray(self._read(sector, size))
        here = self.next
        self.next += sectors(size)
        self.tables.append((here, table))
        seen, stack = set(), [0]
        while stack:
            off = stack.pop()
            if off in seen or off + 14 > size:
                continue
            seen.add(off)
            left, right, start, length, attr, _ = struct.unpack_from("<HHIIBB", table, off)
            if left == 0xFFFF and right == 0xFFFF and start == 0xFFFFFFFF:
                continue
            if attr & 0x10:
                struct.pack_into("<I", table, off + 4, self._folder(start, length, patches, depth + 1))
            elif length:
                patches.append((table, off + 4, start, length))
            for link in (left, right):
                if link and link != 0xFFFF:
                    stack.append(link * 4)
        return here


class Parts:
    """One long file, written as NAME.00.part, NAME.01.part, ..."""

    def __init__(self, folder, size):
        self.folder, self.part_size = folder, size
        self.made, self.f, self.at = [], None, 0

    def write(self, data):
        view = memoryview(data)
        while view:
            if self.f is None or self.f.tell() == self.part_size:
                self._next()
            n = min(len(view), self.part_size - self.f.tell())
            self.f.write(view[:n])
            view = view[n:]
            self.at += n

    def _next(self):
        if self.f:
            self.f.close()
        path = self.folder / ("%s.%02d" % (NAME, len(self.made)))
        self.made.append(path)
        self.f = open(str(path) + ".part", "wb")

    def pad_to(self, sector):
        gap = sector * SECTOR - self.at
        if gap < 0:
            raise ValueError("the layout overlaps")
        self.write(bytes(gap))

    def finish(self):
        self.f.close()
        remove_parts(self.folder)
        for p in self.made:
            os.replace(str(p) + ".part", p)


def remove_parts(folder):
    for p in folder.glob(NAME + ".[0-9][0-9]"):
        p.unlink()


def make(disc_path, out, part_size=PART, say=lambda pct, done, total: None):
    disc = XisoDisc(disc_path)
    try:
        layout = Layout(disc)
        volume = bytearray(layout._read(32, SECTOR))
        assert volume[:20] == XDVDFS_MAGIC
        struct.pack_into("<I", volume, 20, layout.root)
        out.mkdir(parents=True, exist_ok=True)
        w = Parts(out, part_size)
        w.pad_to(32)
        w.write(volume)
        for sector, table in layout.tables:
            w.pad_to(sector)
            w.write(table)
        last = -1
        for sector, old, size in layout.files:
            w.pad_to(sector)
            disc.f.seek(disc.base + old * SECTOR)
            left = size
            while left:
                data = disc.f.read(min(left, 8 << 20))
                if not data:
                    raise ValueError("the disc image is incomplete")
                w.write(data)
                left -= len(data)
                pct = w.at * 100 // layout.size
                if pct != last:
                    last = pct
                    say(pct, w.at, layout.size)
        w.pad_to(layout.next)
        w.finish()
        return [p.name for p in w.made], layout.size
    finally:
        disc.f.close()
        for p in out.glob(NAME + ".[0-9][0-9].part"):
            p.unlink()


def stamp_of(disc_path):
    st = os.stat(disc_path)
    return "%d %d" % (st.st_size, st.st_mtime_ns)


def up_to_date(disc_path, out):
    """The parts that are there were made whole, from this very file."""
    try:
        lines = (out / STAMP).read_text().splitlines()
        return lines[0] == stamp_of(disc_path) and len(lines) > 1 and all(
            (out / name).stat().st_size == int(size) for name, size in (l.split(" ") for l in lines[1:]))
    except (OSError, ValueError, IndexError):
        return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("disc")
    ap.add_argument("out", type=Path)
    ap.add_argument("--part-size", type=int, default=PART)
    ap.add_argument("--if-changed", action="store_true")
    a = ap.parse_args()
    if a.if_changed and up_to_date(a.disc, a.out):
        print("The disc image for the SD card is ready already")
        return
    tty, window = sys.stdout.isatty(), os.environ.get("H2NX_PROGRESS") == "1"

    def say(pct, done, total):
        if window:
            print("@@percent %d\n@@detail Copied %.1f of %.1f GB" % (pct, done / 1e9, total / 1e9), flush=True)
        elif tty:
            print("\r  %3d%%  %.1f of %.1f GB" % (pct, done / 1e9, total / 1e9), end="", flush=True)

    try:
        names, size = make(a.disc, a.out, a.part_size, say)
    except (OSError, ValueError, struct.error) as e:
        sys.exit("ERROR: %s" % e)
    if tty and not window:
        print()
    (a.out / STAMP).write_text("\n".join([stamp_of(a.disc)] + [
        "%s %d" % (n, (a.out / n).stat().st_size) for n in names]) + "\n")
    print("%s: %.1f GB" % (", ".join(names), size / 1e9))


if __name__ == "__main__":
    main()
