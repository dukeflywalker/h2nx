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
        self.assertEqual(p.feed("[default.xbe] lift"), ["@@percent 48", "@@detail Translating it to C"])
        self.assertEqual(p.feed("[default.xbe] done: 131 files in x"), [])

    def test_lift_stages_follow_the_processors(self):
        # reading the code is one thread; translating it uses them all. Timed:
        # 28 threads: translating starts at 63% and ends at 92%; 8 threads: 46% and 90%
        def at(jobs, stage):
            p = progress.Progress("lift", 0, 100, str(jobs))
            out = p.feed("[default.xbe] " + stage)
            return int(out[0].split()[1])
        self.assertAlmostEqual(at(28, "lift"), 63, delta=4)
        self.assertAlmostEqual(at(28, "hand edits"), 92, delta=3)
        self.assertAlmostEqual(at(8, "lift"), 46, delta=4)
        self.assertAlmostEqual(at(8, "hand edits"), 90, delta=4)
        self.assertLess(at(2, "lift"), 35)
        for jobs in (1, 2, 4, 8, 16, 28, 64):
            p = progress.Progress("lift", 0, 100, str(jobs))
            seen = []
            for stage in ("parse", "disasm", "identify", "abi", "lift", "hand edits", "explicit stores",
                          "stack accesses", "XMM lanes", "jump tables", "field accesses"):
                for line in p.feed("[default.xbe] " + stage):
                    if line.startswith("@@percent"):
                        seen.append(int(line.split()[1]))
            self.assertEqual(seen, sorted(seen), jobs)
            self.assertLess(seen[-1], 100)
            self.assertGreater(len(seen), 7, jobs)
        # no number, or nonsense: as for 8
        self.assertEqual(at("", "lift"), at(8, "lift"))
        self.assertEqual(at("many", "lift"), at(8, "lift"))

    def test_lift_moves_inside_a_stage(self):
        # the long stages print nothing: the number follows the clock, at this PC's speed
        now = [0.0]
        p = progress.Progress("lift", 0, 100, "28", clock=lambda: now[0], slow=1.0)
        self.assertEqual(p.tick(), [])                      # nothing running yet
        p.feed("[default.xbe] parse")
        p.feed("[default.xbe] disasm")                      # 112 s here; ends at 60%
        now[0] = 56.0
        self.assertEqual(p.tick(), ["@@percent 30"])        # halfway
        self.assertEqual(p.tick(), [])                      # the same moment: nothing new
        now[0] = 5000.0
        last = int(p.tick()[0].split()[1])                  # long past it: waits just before the next stage
        self.assertIn(last, (58, 59))
        self.assertEqual(p.feed("[default.xbe] identify"), ["@@percent 60"])
        # on a PC half as fast, half as far in the same time
        q = progress.Progress("lift", 0, 100, "28", clock=lambda: now[0], slow=2.0)
        now[0] = 0.0
        q.feed("[default.xbe] disasm")
        now[0] = 56.0
        self.assertEqual(q.tick(), ["@@percent 15"])
        # the last stage waits at 99, and "done" ends the ticking
        now[0] = 0.0
        r = progress.Progress("lift", 0, 100, "28", clock=lambda: now[0], slow=1.0)
        self.assertEqual(r.feed("[default.xbe] field accesses")[0], "@@percent 97")
        now[0] = 900.0
        self.assertEqual(r.tick(), ["@@percent 99"])
        r.feed("[default.xbe] done: 131 files in x")
        now[0] = 2000.0
        self.assertEqual(r.tick(), [])
        # the other modes never tick
        self.assertEqual(progress.Progress("ninja", 0, 100, "{} {}").tick(), [])

    def test_speed_is_a_sane_number(self):
        s = progress.speed()
        self.assertTrue(0.3 <= s <= 6.0, s)

    def test_ninja_small_runs_are_not_the_build(self):
        # "[1/2] Re-running CMake..." is not half of the compiling
        p = progress.Progress("ninja", 0, 100, "Compiled {} of {} files")
        self.assertEqual(p.feed("[1/2] Re-running CMake..."), [])
        self.assertEqual(p.feed("[0/2] Re-checking globbed directories..."), [])
        self.assertEqual(p.feed("[5/400] Building C object a.c.obj"), ["@@percent 1", "@@detail Compiled 5 of 400 files"])
        # a short real run (an update that changed a few files) still counts
        q = progress.Progress("ninja", 0, 100, "Compiled {} of {} files")
        self.assertEqual(q.feed("[3/12] Building C object b.c.obj"), ["@@percent 25", "@@detail Compiled 3 of 12 files"])
        self.assertEqual(q.feed("[1/3] Linking C executable h2nx.elf")[0], "@@percent 33")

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
