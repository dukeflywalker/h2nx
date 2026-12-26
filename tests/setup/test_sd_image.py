#!/usr/bin/env python3
"""The disc image for the SD card (scripts/make-sd-image.py) and the console's
side of it (nx/src/h2nx_disc.c, h2nx_install.c, h2nx_start.c, h2nx_xiso.c and
h2nx_xbe.c, compiled for this computer): a made-up disc goes in, and the files
read from it, or unpacked, must be the same.
No game files. Needs a C compiler."""
import importlib.util
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
spec = importlib.util.spec_from_file_location("make_sd_image", ROOT / "scripts" / "make-sd-image.py")
sd = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sd)
SECTOR = 2048
FOLDER, DISC, RESUME, NEW, NOTHING = "01234"
OK, WRONG, BAD, NO_SPACE, WRITE, STOPPED = "012345"


def make_disc(path, files, base=0, gap=3, cut=0):
    """An XDVDFS image with FILES ({"maps/a.map": bytes}): balanced trees, files spread out."""
    tree = {}
    for name, data in files.items():
        d = tree
        *folders, last = name.split("/")
        for f in folders:
            d = d.setdefault(f, {})
        d[last] = data
    blobs, nxt = {}, [33]

    def put(data):
        at = nxt[0]
        blobs[at] = data
        nxt[0] += (len(data) + SECTOR - 1) // SECTOR + gap
        return at

    def folder(d):
        if not d:
            return 0, 0
        names = sorted(d, key=str.upper)
        info = {}
        for n in names:
            v = d[n]
            info[n] = (*folder(v), 0x10) if isinstance(v, dict) else (put(v), len(v), 0x80)
        off, at = {}, 0
        for n in names:
            size = (14 + len(n) + 3) & ~3
            if at % SECTOR + size > SECTOR:
                at += SECTOR - at % SECTOR
            off[n] = at
            at += size
        # the root of the tree must be the entry at 0: names[0], everything else to its right
        links = {}

        def tree_of(lo, hi):
            if lo >= hi:
                return 0
            m = (lo + hi) // 2
            links[names[m]] = (tree_of(lo, m), tree_of(m + 1, hi))
            return off[names[m]] // 4
        links[names[0]] = (0, tree_of(1, len(names)))
        table = bytearray(b"\xff" * ((at + SECTOR - 1) // SECTOR * SECTOR))
        for n in names:
            start, size, attr = info[n]
            struct.pack_into("<HHIIBB", table, off[n], *links[n], start, size, attr, len(n))
            table[off[n] + 14:off[n] + 14 + len(n)] = n.encode("latin-1")
        return put(bytes(table)), len(table)

    root, root_size = folder(tree)
    volume = bytearray(SECTOR)
    volume[:20] = b"MICROSOFT*XBOX*MEDIA"
    struct.pack_into("<II", volume, 20, root, root_size)
    volume[0x7EC:0x7EC + 20] = b"MICROSOFT*XBOX*MEDIA"
    blobs[32] = bytes(volume)
    with open(path, "wb") as f:
        for at, data in blobs.items():
            f.seek(base + at * SECTOR)
            f.write(data)
        f.truncate(base + nxt[0] * SECTOR - cut)


def sample():
    r = random.Random(7)
    files = {"default.xbe": r.randbytes(9000), "downloader.xbe": r.randbytes(3000),
             "maps/mainmenu.map": r.randbytes(700001), "maps/shared.map": r.randbytes(5 << 20),
             "maps/empty.map": b"", "bink/intro.bik": r.randbytes(2048), "a/b/c/deep.bin": b"x"}
    for i in range(300):            # a folder whose table is several sectors
        files["media/file%03d.dat" % i] = r.randbytes(r.randrange(1, 4000))
    return files


def tree_of(folder):
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in Path(folder).rglob("*") if p.is_file()}


class SdImage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        cls.files = sample()
        cls.tool, cls.disc_tool = cls.tmp / "install_test", cls.tmp / "disc_test"
        for tool, src in ((cls.tool, ("h2nx_install", "h2nx_xiso")),
                          (cls.disc_tool, ("h2nx_disc", "h2nx_start", "h2nx_install", "h2nx_xiso", "h2nx_xbe"))):
            subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-Wno-format-truncation", "-g", "-O1",
                            *(["-fsanitize=address,undefined"] if sys.platform == "linux" else []), "-o", tool,
                            ROOT / ("nx/tests/%s.c" % tool.name), *(ROOT / ("nx/src/%s.c" % n) for n in src), "-lz"],
                           check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(dir=self.tmp))
        self.card = self.dir / "h2nx"
        (self.card / "game").mkdir(parents=True)
        (self.card / "game/default.xbe").write_bytes(b"the 1.5 one")

    def run_tool(self, *args, image=None):
        image = image or min(self.card.glob("*halo2.xiso.*"), default=None) or self.card / "x.iso"
        r = subprocess.run([self.tool, image, self.card / "game", *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.split(" ", 1)

    def disc(self, *args):
        r = subprocess.run([self.disc_tool, *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout

    def state(self, *places):
        return self.disc("state", self.card, *(places or [self.card])).split(None, 3)

    def expected(self):
        want = {k: v for k, v in self.files.items() if k not in ("default.xbe", "downloader.xbe")}
        want["default.xbe"] = b"the 1.5 one"
        want[".unpacked"] = b""
        return want

    def test_packed_and_unpacked(self):
        """Every layout of disc, in parts of every kind of size, comes out the same."""
        for base in (0, 0xFD90000):
            disc = self.dir / ("disc%x.iso" % base)
            make_disc(disc, self.files, base)
            for part in (1 << 40, 1 << 20, 777777):
                with self.subTest(base=base, part=part):
                    shutil.rmtree(self.card / "game")
                    (self.card / "game").mkdir()
                    (self.card / "game/default.xbe").write_bytes(b"the 1.5 one")
                    sd.make(disc, self.card, part)
                    self.assertTrue(all(p.stat().st_size <= part for p in self.card.glob("halo2.xiso.*")))
                    self.assertEqual(self.state()[0], NEW)
                    self.assertEqual(self.run_tool()[0], OK)
                    self.assertEqual(tree_of(self.card / "game"), self.expected())
                    self.assertEqual(self.state()[0], FOLDER)

    def test_packed_image_reads_the_same_on_the_computer(self):
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files, 0xFD90000)
        names, size = sd.make(disc, self.card)
        self.assertEqual(names, ["halo2.xiso.00"])
        packed = sd.XisoDisc(self.card / names[0])
        self.assertEqual({n: packed.read(n) for n, _ in packed.files()}, self.files)
        packed.f.close()
        self.assertLess(size, os.path.getsize(disc) - 0xFD90000)

    def test_original_image_as_it_is(self):
        """The player's own .iso beside the .nro, under its own name, with other games' around it."""
        name = "My Halo 2 (USA).iso"
        make_disc(self.card / name, self.files, 0xFD90000)
        for other in ("._My Halo 2 (USA).iso", "Another game.iso", "Halo.iso"):
            (self.card / other).write_bytes(b"x")
        self.assertEqual(self.state()[::3], [NEW, str(self.card / name) + "\n"])
        self.assertEqual(self.run_tool(image=self.card / name)[0], OK)
        self.assertEqual(tree_of(self.card / "game"), self.expected())

    def test_played_from_the_image(self):
        """Every file read through the drive, whole, in pieces and jumping about; the 1.5 executables in place of
        the disc's."""
        src = self.dir / "files"
        for name, data in self.files.items():
            (src / name).parent.mkdir(parents=True, exist_ok=True)
            (src / name).write_bytes(data)
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files, 0xFD90000)
        self.assertEqual(self.disc("read", disc, src), "%d files the same\n" % len(self.files))
        sd.make(disc, self.card, 777777)
        (src / "default.xbe").write_bytes(b"1.5" * 4000)
        (src / "downloader.xbe").write_bytes(b"1.5 too")
        subprocess.run([sys.executable, ROOT / "scripts/xbe_bake.py", src, self.dir / "xbe.pack"], check=True)
        self.assertEqual(self.disc("read", self.card / "halo2.xiso.00", src, self.dir / "xbe.pack"),
                         "%d files the same\n" % len(self.files))
        self.assertEqual(sorted(l.split()[:2] for l in self.disc("ls", disc, "").splitlines()),
                         [["d", "a"], ["d", "bink"], ["d", "maps"], ["d", "media"], ["f", "default.xbe"],
                          ["f", "downloader.xbe"]])

    def test_stopped_and_carried_on(self):
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files)
        sd.make(disc, self.card, 1 << 20)
        for n in (0, 1, 5, 40, 200):
            self.assertEqual(self.run_tool("stop", str(n))[0], STOPPED)
            self.assertFalse(list((self.card / "game").rglob("*.part")))
            self.assertEqual(self.state()[0], RESUME)
        self.assertEqual(self.run_tool()[0], OK)
        self.assertEqual(tree_of(self.card / "game"), self.expected())

    def test_parts_before_a_whole_image(self):
        """A FAT32 card cut the whole one short; the parts came after, and the first was left there."""
        for name in ("Halo 2 (USA, Europe).xiso.iso", "halo2.xiso.00", "halo2.xiso.01"):
            (self.card / name).write_bytes(b"x")
        self.assertEqual(self.state()[::3], [NEW, str(self.card / "halo2.xiso.00") + "\n"])

    def test_states(self):
        conf = self.card / "h2nx start.txt"
        self.assertEqual(self.state(), [NOTHING, "0", "0", "-\n"])
        self.assertIn("cpu_mhz=1785", conf.read_text())
        self.assertEqual(self.state()[2], "1785")               # kept
        far = self.dir / "root"
        far.mkdir()
        (far / "h2.iso").write_bytes(b"12345")
        self.assertEqual(self.state(self.card, self.dir / "none", far)[::3], [NEW, "%s\n" % (far / "h2.iso")])
        conf.write_text("mode=disc\nimage=%s\nimage_size=5\ncpu_mhz=99999\n" % (far / "h2.iso"))
        self.assertEqual(self.state()[:3], [DISC, "1", "0"])    # wherever it is; a speed that is none of ours: none
        (far / "h2.iso").write_bytes(b"another one")
        self.assertEqual(self.state()[0], NOTHING)              # not the image that was checked
        self.assertEqual(self.state(far)[0], NEW)
        (self.card / "game/maps").mkdir()
        (self.card / "game/maps/mainmenu.map").write_bytes(b"m")
        self.assertEqual(self.state(far)[0], FOLDER)            # made whole by the computer
        (self.card / "game/.unpacking").write_bytes(b"")
        conf.unlink()
        self.assertEqual(self.state()[0], NOTHING)              # half unpacked, the image gone

    def test_data_folder(self):
        for nro, want in (("sdmc:/switch/h2nx", "sdmc:/switch/h2nx"), ("sdmc:/switch", "sdmc:/switch/h2nx"),
                          ("sdmc:/switch/", "sdmc:/switch/h2nx"), ("sdmc:", "sdmc:/switch/h2nx"),
                          ("sdmc:/", "sdmc:/switch/h2nx"), ("sdmc:/switch/games/h2", "sdmc:/switch/games/h2")):
            self.assertEqual(self.disc("datadir", nro), want + "\n")

    def test_bad_images(self):
        (self.card / "x.iso").write_bytes(bytes(100000))
        self.assertEqual(self.run_tool()[0], BAD)
        make_disc(self.card / "x.iso", self.files, cut=2 << 20)
        got = self.run_tool()
        self.assertEqual(got[0], BAD)
        self.assertIn("incomplete", got[1])
        make_disc(self.card / "x.iso", self.files)
        self.assertEqual(self.run_tool("wrong")[0], WRONG)
        self.assertEqual(list(tree_of(self.card / "game")), ["default.xbe"])    # nothing written

    def test_missing_part(self):
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files)
        sd.make(disc, self.card, 1 << 20)
        max(self.card.glob("halo2.xiso.*")).unlink()
        got = self.run_tool()
        self.assertEqual(got[0], BAD)
        self.assertIn("incomplete", got[1])

    def test_names_that_leave_the_folder(self):
        for bad in ("..", "a\\b", "c:d"):
            make_disc(self.card / "x.iso", {**self.files, "maps/" + bad: b"no"})
            self.assertEqual(self.run_tool()[0], BAD, bad)

    def test_damaged_tables_never_crash(self):
        """Random damage: any answer will do, but no crash (address sanitizer) and nothing outside game/."""
        disc = self.card / "x.iso"
        make_disc(disc, {k: v for k, v in self.files.items() if len(v) < 100000})
        good = disc.read_bytes()
        root = struct.unpack_from("<I", good, 32 * SECTOR + 20)[0] * SECTOR
        r = random.Random(3)
        for _ in range(150):
            data = bytearray(good)
            for _ in range(r.randrange(1, 6)):
                data[root + r.randrange(200)] = r.randrange(256)
            disc.write_bytes(data)
            self.run_tool()
            subprocess.run([self.disc_tool, "ls", disc, ""], capture_output=True, check=False, env={**os.environ, "ASAN_OPTIONS": "exitcode=99"})
            self.assertEqual({p.name for p in self.dir.iterdir()}, {"h2nx"})
            shutil.rmtree(self.card / "game")
            (self.card / "game").mkdir()
            (self.card / "game/default.xbe").write_bytes(b"the 1.5 one")

    def test_delete(self):
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files)
        _, size = sd.make(disc, self.card, 1 << 20)
        self.assertEqual(self.run_tool("delete"), [str(size), "%d\n" % size])
        self.assertFalse(list(self.card.glob("halo2.xiso.[0-9]*")))

    def test_made_again_only_when_changed(self):
        disc = self.dir / "disc.iso"
        make_disc(disc, self.files)
        cmd = [sys.executable, ROOT / "scripts/make-sd-image.py", disc, self.card, "--if-changed"]
        self.assertIn("halo2.xiso.00", subprocess.check_output(cmd, text=True))
        self.assertIn("ready already", subprocess.check_output(cmd, text=True))
        os.truncate(self.card / "halo2.xiso.00", 5000)
        self.assertIn("halo2.xiso.00", subprocess.check_output(cmd, text=True))


if __name__ == "__main__":
    unittest.main()
