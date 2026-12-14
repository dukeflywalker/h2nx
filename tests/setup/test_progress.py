"""Tests for scripts/progress.py, which adds the setup's progress lines to a tool's output.
Run: python3 -m unittest discover -s tests/setup -v
"""
import importlib.util
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "scripts", "progress.py")
spec = importlib.util.spec_from_file_location("progress", SCRIPT)
progress = importlib.util.module_from_spec(spec)
spec.loader.exec_module(progress)


class ProgressTests(unittest.TestCase):
    def test_ninja_counts(self):
        p = progress.Progress("ninja", 0, 100, "Compiled {} of {} files")
        self.assertEqual(p.feed("[1/4] Building C object a.o"), ["@@percent 25", "@@detail Compiled 1 of 4 files"])
        self.assertEqual(p.feed("warning: something"), [])
        self.assertEqual(p.feed("[2/4] Building C object b.o"), ["@@percent 50", "@@detail Compiled 2 of 4 files"])

    def test_ninja_scaled_and_never_backwards(self):
        p = progress.Progress("ninja", 20, 60, "{} of {}")
        self.assertEqual(p.feed("[50/100] x")[0], "@@percent 40")
        # a second ninja run inside the same step starts its count again
        self.assertEqual(p.feed("[1/1000] x"), ["@@detail 1 of 1,000"])
        self.assertEqual(p.feed("[1000/1000] x")[0], "@@percent 60")

    def test_ninja_thousands(self):
        p = progress.Progress("ninja", 0, 100, "Compiled {} of {} files")
        self.assertIn("@@detail Compiled 1,204 of 2,408 files", p.feed("[1204/2408] x"))

    def test_lift_stages(self):
        p = progress.Progress("lift", 0, 100)
        self.assertEqual(p.feed("[default.xbe] parse"), ["@@percent 0", "@@detail Reading the game's code"])
        self.assertEqual(p.feed("[default.xbe] disasm"), ["@@percent 1"])
        self.assertEqual(p.feed("[default.xbe] lift"), ["@@percent 46", "@@detail Translating it to C"])
        self.assertEqual(p.feed("[default.xbe] done: 131 files in x"), [])

    def test_apt_download_then_install(self):
        p = progress.Progress("apt", 10, 60)
        self.assertEqual(p.feed("dlstatus:1:50.0000:Retrieving file 3 of 215"),
                         ["@@percent 25", "@@detail Downloading the build tools"])
        self.assertEqual(p.feed("pmstatus:cmake:50.0000:Unpacking cmake (amd64)"),
                         ["@@percent 50", "@@detail Installing the build tools"])
        self.assertEqual(p.feed("pmstatus:dpkg-exec:100.0000:Running dpkg"), ["@@percent 60"])

    def test_lines_it_does_not_know(self):
        for mode in ("ninja", "lift", "apt"):
            p = progress.Progress(mode, 0, 100, "{} {}")
            for line in ("", "[", "[a/b]", "[3/0] x", "dlstatus:1:abc:x", "pmstatus", "::::", "[x] nothing"):
                self.assertEqual(p.feed(line), [], (mode, line))

    def test_as_a_filter(self):
        r = subprocess.run([sys.executable, SCRIPT, "ninja", "0", "100", "Compiled {} of {} files"],
                           input="hello\n[1/2] a\n[2/2] b\n", capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        self.assertEqual(r.stdout.splitlines(),
                         ["hello", "[1/2] a", "@@percent 50", "@@detail Compiled 1 of 2 files",
                          "[2/2] b", "@@percent 100", "@@detail Compiled 2 of 2 files"])

    def test_apt_lines_not_echoed(self):
        r = subprocess.run([sys.executable, SCRIPT, "apt", "0", "100"],
                           input="dlstatus:1:10.0:x\nnoise\n", capture_output=True, text=True)
        self.assertEqual(r.stdout.splitlines(), ["@@percent 6", "@@detail Downloading the build tools"])


if __name__ == "__main__":
    unittest.main()
