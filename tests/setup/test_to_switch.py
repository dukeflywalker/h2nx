"""Tests for scripts/to-switch.py: copying the built game to the Switch.

Every copy test runs twice: into a folder (an SD card in the PC) and into a
stand-in FTP server (Sphaira or ftpd on the Switch).
Run: python3 -m unittest discover -s tests/setup -v
"""
import contextlib
import ftplib
import importlib.util
import io
import os
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "to_switch", os.path.join(HERE, "..", "..", "scripts", "to-switch.py"))
ts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ts)


class FakeFTP:
    """The ftplib.FTP methods to-switch.py uses, over a dict of path -> bytes."""

    def __init__(self, files, fail_after=None, missing=None):
        self.files = files            # shared between connections, like a card
        self.dirs = {"/"}
        self.fail_after = fail_after  # raise after this many bytes of one STOR
        # what a file that isn't there gets: Sphaira answers 550, ftpd answers 450
        self.missing = missing or (lambda: ftplib.error_perm("550 no such file"))

    def connect(self, host, port, timeout=None):
        self.host, self.port = host, port

    def login(self, *a):
        pass

    def set_pasv(self, v):
        pass

    def voidcmd(self, cmd):
        pass

    def quit(self):
        pass

    def close(self):
        pass

    def mkd(self, path):
        self.dirs.add(path.rstrip("/"))

    def size(self, path):
        if path not in self.files:
            raise self.missing()
        return len(self.files[path])

    def storbinary(self, cmd, f, blocksize=8192, callback=None):
        path = cmd[5:]
        data = b""
        while True:
            b = f.read(blocksize)
            if not b:
                break
            data += b
            if callback:
                callback(b)
            if self.fail_after is not None and len(data) >= self.fail_after:
                self.files[path] = data
                raise ftplib.error_temp("426 connection closed")
        self.files[path] = data

    def retrbinary(self, cmd, callback):
        path = cmd[5:]
        if path not in self.files:
            raise self.missing()
        callback(self.files[path])

    def rename(self, a, b):
        if a not in self.files:
            raise self.missing()
        if b in self.files:
            raise ftplib.error_perm("550 exists")
        self.files[b] = self.files.pop(a)

    def delete(self, path):
        if path not in self.files:
            raise self.missing()
        del self.files[path]

    def nlst(self, path):
        # full paths, as some servers send them (to-switch takes the last part)
        pre = path.rstrip("/") + "/"
        found = sorted({pre + p[len(pre):].split("/")[0] for p in self.files if p.startswith(pre)})
        if not found and self.missing().args[0].startswith("450"):
            raise self.missing()
        return found


class DirCard:
    def __init__(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name

    def target(self, fail_after=None):
        t = ts.DirTarget(self.root)
        if fail_after is not None:
            real = t.put

            def put(local, remote, progress):
                with open(local, "rb") as f:
                    head = f.read(fail_after)
                p = os.path.join(self.root, remote)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "wb") as o:
                    o.write(head)
                raise OSError("the SD card was removed")
            t.put = put
        return t

    def write(self, rel, data):
        p = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)

    def read(self, rel):
        p = os.path.join(self.root, rel)
        if not os.path.isfile(p):
            return None
        with open(p, "rb") as f:
            return f.read()

    def names(self):
        out = []
        for d, _, fs in os.walk(self.root):
            out += [os.path.relpath(os.path.join(d, f), self.root).replace(os.sep, "/") for f in fs]
        return sorted(out)

    def cleanup(self):
        self.tmp.cleanup()


class FtpCard:
    def __init__(self):
        self.files = {}

    def target(self, fail_after=None):
        return ts.FtpTarget("192.168.0.123", 5000, ftp_factory=lambda: FakeFTP(self.files, fail_after))

    def write(self, rel, data):
        self.files["/" + rel] = data

    def read(self, rel):
        return self.files.get("/" + rel)

    def names(self):
        return sorted(k[1:] for k in self.files)

    def cleanup(self):
        pass


class FtpdCard(FtpCard):
    """A server that answers 450 (try again later) for a file that isn't there, as ftpd does."""

    def target(self, fail_after=None):
        return ts.FtpTarget("192.168.0.123", 5000, ftp_factory=lambda: FakeFTP(
            self.files, fail_after, missing=lambda: ftplib.error_temp("450 Failed to open file")))


class CopyTests:
    """Mixed into one TestCase per kind of card."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.src = os.path.join(self.tmp.name, "h2nx")
        self.make_src({"h2nx.nro": b"N" * 3000, "game/maps/a.map": b"M" * 5000,
                       "game/default.xbe": b"X" * 100})
        self.card = self.Card()

    def tearDown(self):
        self.tmp.cleanup()
        self.card.cleanup()

    def make_src(self, files):
        for rel, data in files.items():
            p = os.path.join(self.src, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(data)

    def copy(self, fail_after=None):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            n = ts.copy(self.src, self.card.target(fail_after))
        return n, out.getvalue()

    def test_copies_all_first_time(self):
        n, out = self.copy()
        self.assertEqual(n, 3)
        self.assertEqual(self.card.read("switch/h2nx/h2nx.nro"), b"N" * 3000)
        self.assertEqual(self.card.read("switch/h2nx/game/maps/a.map"), b"M" * 5000)
        self.assertIn("@@percent 100", out)
        self.assertFalse(any(x.endswith(".part") for x in self.card.names()))

    def test_says_how_much(self):
        _, out = self.copy()
        self.assertIn("@@detail Copied 0 of 1 MB", out)
        self.assertEqual(ts.amount(2100000000, 4500000000), "2.1 of 4.5 GB")
        self.assertEqual(ts.amount(30000000, 120400000), "30 of 120 MB")

    def test_skips_unchanged(self):
        self.copy()
        n, _ = self.copy()
        self.assertEqual(n, 0)

    def test_copies_only_changed(self):
        self.copy()
        self.make_src({"h2nx.nro": b"new" * 1000})
        n, _ = self.copy()
        self.assertEqual(n, 1)
        self.assertEqual(self.card.read("switch/h2nx/h2nx.nro"), b"new" * 1000)

    def test_recopies_file_missing_on_card(self):
        self.copy()
        if isinstance(self.card, DirCard):
            os.unlink(os.path.join(self.card.root, "switch/h2nx/game/default.xbe"))
        else:
            del self.card.files["/switch/h2nx/game/default.xbe"]
        n, _ = self.copy()
        self.assertEqual(n, 1)

    def test_keeps_unknown_files(self):
        keep = {"switch/h2nx/h2nx env.txt": b"H2NX_X=1\n", "switch/h2nx/SaveData/x": b"save",
                "switch/h2nx/h2nx.log": b"log", "switch/other/other.nro": b"other",
                "prod.keys": b"keys"}
        for rel, data in keep.items():
            self.card.write(rel, data)
        self.copy()
        self.make_src({"h2nx.nro": b"v2"})
        self.copy()
        for rel, data in keep.items():
            self.assertEqual(self.card.read(rel), data, rel)

    def test_partial_copy_never_replaces(self):
        self.copy()
        self.make_src({"h2nx.nro": b"V" * 9000})
        with self.assertRaises(ts.CopyError):
            self.copy(fail_after=4096)
        self.assertEqual(self.card.read("switch/h2nx/h2nx.nro"), b"N" * 3000)
        n, _ = self.copy()
        self.assertEqual(n, 1)
        self.assertEqual(self.card.read("switch/h2nx/h2nx.nro"), b"V" * 9000)
        self.assertFalse(any(x.endswith(".part") for x in self.card.names()))


    # The game's pipeline cache (scripts/make-shader-cache.sh): the console
    # adds to it as it plays, and writes chunk files beside it.
    CACHE = "switch/h2nx/vk_pipeline.cache"

    def with_cache(self, data=b"C" * 700, ident=b"aa\n"):
        self.make_src({"vk_pipeline.cache": data, "vk_pipeline.cache.id": ident})

    def test_console_grown_cache_kept(self):
        self.with_cache()
        self.copy()
        self.card.write(self.CACHE, b"C" * 900)          # the console's, with more in it
        self.card.write(self.CACHE + ".d00", b"chunk")
        n, _ = self.copy()
        self.assertEqual(n, 0)
        self.assertEqual(self.card.read(self.CACHE), b"C" * 900)
        self.assertEqual(self.card.read(self.CACHE + ".d00"), b"chunk")

    def test_new_cache_replaces_and_clears_chunks(self):
        self.with_cache()
        self.copy()
        self.card.write(self.CACHE, b"C" * 900)
        for rel in (".d00", ".d07"):
            self.card.write(self.CACHE + rel, b"chunk")
        self.card.write(self.CACHE + ".keys", b"list")
        self.card.write("switch/h2nx/h2nx env.txt", b"H2NX_X=1\n")
        self.with_cache(b"D" * 800, b"bb\n")             # a new build, new shaders
        self.copy()
        self.assertEqual(self.card.read(self.CACHE), b"D" * 800)
        self.assertEqual(self.card.read(self.CACHE + ".id"), b"bb\n")
        self.assertIsNone(self.card.read(self.CACHE + ".d00"))
        self.assertIsNone(self.card.read(self.CACHE + ".d07"))
        self.assertEqual(self.card.read(self.CACHE + ".keys"), b"list")
        self.assertEqual(self.card.read("switch/h2nx/h2nx env.txt"), b"H2NX_X=1\n")

    def test_cache_removed_by_console_recopied(self):
        self.with_cache()
        self.copy()
        if isinstance(self.card, DirCard):
            os.unlink(os.path.join(self.card.root, self.CACHE))
        else:
            del self.card.files["/" + self.CACHE]
        n, _ = self.copy()
        self.assertEqual(n, 1)
        self.assertEqual(self.card.read(self.CACHE), b"C" * 700)


class DirCopyTests(CopyTests, unittest.TestCase):
    Card = DirCard


class FtpCopyTests(CopyTests, unittest.TestCase):
    Card = FtpCard


class FtpdCopyTests(CopyTests, unittest.TestCase):
    Card = FtpdCard


class AddressTests(unittest.TestCase):
    def test_ftp_address_forms(self):
        for text in ("192.168.0.123:5000", "ftp://192.168.0.123:5000", "ftp://192.168.0.123",
                     "192.168.0.123", " 192.168.0.123:5000/ "):
            t = ts.parse_target(text)
            self.assertIsInstance(t, ts.FtpTarget, text)
            self.assertEqual((t.host, t.port), ("192.168.0.123", 5000), text)
        self.assertEqual(ts.parse_target("10.0.0.5:21").port, 21)

    def test_folder_target(self):
        with tempfile.TemporaryDirectory() as d:
            t = ts.parse_target(d)
            self.assertIsInstance(t, ts.DirTarget)

    def test_check_is_about_reaching_it_only(self):
        # whatever goes wrong while looking for an earlier copy, the Switch was reached
        class Odd:
            def check(self): pass
            def read(self, rel): raise ftplib.error_temp("421 too busy")
            def close(self): pass
        real = ts.parse_target
        ts.parse_target = lambda text: Odd()
        try:
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = ts.main(["to-switch.py", "--check", "192.168.0.123:5000"])
        finally:
            ts.parse_target = real
        self.assertEqual((code, out.getvalue()), (0, ""))

    def test_check_says_installed(self):
        def check(target):
            out = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
                code = ts.main(["to-switch.py", "--check", target])
            return code, out.getvalue().strip()
        with tempfile.TemporaryDirectory() as d:
            src, card = os.path.join(d, "src"), os.path.join(d, "card")
            os.makedirs(os.path.join(src, "game"))
            os.makedirs(card)
            for rel in ("h2nx.nro", "game/default.xbe"):
                with open(os.path.join(src, rel), "wb") as f:
                    f.write(b"x")
            self.assertEqual(check(card), (0, ""))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                ts.copy(src, ts.parse_target(card))
            self.assertEqual(check(card), (0, "installed"))
            self.assertEqual(check(os.path.join(d, "none"))[0], 1)


if __name__ == "__main__":
    unittest.main()
