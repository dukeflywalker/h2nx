"""Tests for scripts/setup-run.sh, the one command the Windows setup runs.

H2NX_FAKE_BUILD=1 stands in for the tools, the update download and the build
(a 1 MB h2nx.nro and a game/ folder in H2NX_OUT); the copy step is real.
Run: python3 -m unittest discover -s tests/setup -v
"""
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "scripts", "setup-run.sh")


class SetupRunTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        self.disc = os.path.join(t, "Halo 2 (ü).iso")
        with open(self.disc, "wb") as f:
            f.write(b"disc")
        self.out = os.path.join(t, "out", "switch", "h2nx")
        self.sd = os.path.join(t, "sd card")
        os.makedirs(self.sd)

    def tearDown(self):
        self.tmp.cleanup()

    def run_setup(self, *args, **env):
        e = dict(os.environ, H2NX_FAKE_BUILD="1", H2NX_OUT=self.out)
        e.update(env)
        if not args:
            args = ("--disc", self.disc, "--to", self.sd)
        r = subprocess.run(["bash", SCRIPT] + list(args), env=e, capture_output=True, text=True, timeout=60)
        lines = r.stdout.splitlines()
        return r.returncode, lines, r.stdout + r.stderr

    @staticmethod
    def steps(lines):
        return [l.split()[1] for l in lines if l.startswith("@@step ")]

    @staticmethod
    def errors(lines):
        return [l for l in lines if l.startswith("@@error ")]

    def test_steps_in_order(self):
        code, lines, log = self.run_setup()
        self.assertEqual(code, 0, log)
        self.assertEqual(self.steps(lines),
                         ["tools", "update", "disc", "lift", "effects", "switch", "shaders", "copy"])
        self.assertEqual(lines[-1], "@@done")
        self.assertTrue(os.path.isfile(os.path.join(self.sd, "switch", "h2nx", "h2nx.nro")))
        self.assertTrue(os.path.isfile(os.path.join(self.sd, "switch", "h2nx", "vk_pipeline.cache")))
        self.assertTrue(any(l.startswith("@@percent ") for l in lines))
        self.assertTrue(any(l.startswith("@@detail Copied ") for l in lines))
        self.assertFalse([l for l in lines if l.startswith("@@note ")])

    def test_plan_before_the_steps(self):
        code, lines, log = self.run_setup()
        self.assertEqual(code, 0, log)
        at = [i for i, l in enumerate(lines) if l.startswith("@@")]
        self.assertEqual(lines[at[0]], "@@plan tools update disc lift effects switch copy")
        # again, with the game on the card already: the copy is a small one
        code, lines, log = self.run_setup()
        self.assertEqual(code, 0, log)
        self.assertIn("@@plan tools update disc lift effects switch", lines)

    def test_shaders_failure_not_fatal(self):
        # graphics not prepared on the PC: the Switch prepares them on the first start
        code, lines, log = self.run_setup(H2NX_FAKE_SHADERS="fail")
        self.assertEqual(code, 0, log)
        self.assertEqual(lines[-1], "@@done")
        self.assertIn("copy", self.steps(lines))
        notes = [l for l in lines if l.startswith("@@note ")]
        self.assertTrue(notes and "15 to 25 minutes" in notes[0], log)
        self.assertFalse(os.path.exists(os.path.join(self.sd, "switch", "h2nx", "vk_pipeline.cache")))
        self.assertFalse(os.path.exists(os.path.join(self.out, "vk_pipeline.cache")))

    def test_space_check_pc(self):
        code, lines, log = self.run_setup(H2NX_FAKE_FREE_GB="5")
        self.assertNotEqual(code, 0)
        err = self.errors(lines)
        self.assertEqual(len(err), 1, log)
        self.assertTrue(err[0].startswith("@@error space "), err)
        self.assertIn("about 20 GB", err[0])
        self.assertEqual(self.steps(lines), [])

    def test_space_check_sd(self):
        code, lines, log = self.run_setup(H2NX_FAKE_SD_FREE_GB="1")
        err = self.errors(lines)
        self.assertTrue(err and err[0].startswith("@@error space "), log)
        self.assertIn("5 GB", err[0])
        self.assertEqual(self.steps(lines), [])

    def test_missing_disc(self):
        code, lines, log = self.run_setup("--disc", "/nowhere/halo2.iso", "--to", self.sd)
        self.assertNotEqual(code, 0)
        self.assertTrue(self.errors(lines)[0].startswith("@@error disc "), log)

    def test_unreachable_switch(self):
        code, lines, log = self.run_setup("--disc", self.disc, "--to", "127.0.0.1:1")
        err = self.errors(lines)
        self.assertTrue(err and err[0].startswith("@@error copy "), log)
        self.assertIn("127.0.0.1:1", err[0])
        self.assertEqual(self.steps(lines), [])

    def test_wrong_disc(self):
        code, lines, log = self.run_setup(H2NX_FAKE_BUILD="fail-disc")
        err = self.errors(lines)
        self.assertTrue(err and err[0].startswith("@@error disc "), log)
        self.assertIn("isn't Halo 2", err[0])

    def test_build_failure(self):
        code, lines, log = self.run_setup(H2NX_FAKE_BUILD="fail-switch")
        err = self.errors(lines)
        self.assertTrue(err and err[0].startswith("@@error build "), log)


if __name__ == "__main__":
    unittest.main()
