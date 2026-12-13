"""Tests for scripts/get-nvk-pc.sh: the PC copy of the Switch's graphics
driver, downloaded from h2nx's release and checked against its SHA-256.

A small stand-in package is served with a file:// address.
Run: python3 -m unittest discover -s tests/setup -v
"""
import hashlib
import os
import subprocess
import tarfile
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "scripts", "get-nvk-pc.sh")
NAME = "h2nx-nvk-pc-0000000000-00000000-x86_64"


class GetNvkPcTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = self.tmp.name
        pkg = os.path.join(t, "pkg", NAME)
        for rel, data in {"lib/libvulkan_nouveau.so": b"driver",
                          "lib/libnouveau_noop_drm_shim.so": b"shim",
                          "share/vulkan/icd.d/nvk-pc.json": b"{}",
                          "LICENSE": b"MIT"}.items():
            p = os.path.join(pkg, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(data)
        self.tar = os.path.join(t, NAME + ".tar.gz")
        with tarfile.open(self.tar, "w:gz") as tf:
            tf.add(pkg, arcname=NAME)
        with open(self.tar, "rb") as f:
            self.sha = hashlib.sha256(f.read()).hexdigest()
        self.dest = os.path.join(t, "opt", "h2nx-nvk-pc")

    def tearDown(self):
        self.tmp.cleanup()

    def run_get(self, url=None, sha=None, name=NAME):
        env = dict(os.environ, H2NX_NVK_PC_NAME=name,
                   H2NX_NVK_PC_URL=url or "file://" + self.tar,
                   H2NX_NVK_PC_SHA256=self.sha if sha is None else sha)
        r = subprocess.run(["bash", SCRIPT, self.dest], env=env,
                           capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout + r.stderr

    def test_installs(self):
        code, log = self.run_get()
        self.assertEqual(code, 0, log)
        with open(os.path.join(self.dest, "lib", "libvulkan_nouveau.so"), "rb") as f:
            self.assertEqual(f.read(), b"driver")
        self.assertTrue(os.path.isfile(os.path.join(self.dest, "share/vulkan/icd.d/nvk-pc.json")))

    def test_second_run_downloads_nothing(self):
        self.run_get()
        code, log = self.run_get(url="file://" + os.path.join(self.tmp.name, "gone.tar.gz"))
        self.assertEqual(code, 0, log)
        self.assertIn("up to date", log)

    def test_damaged_download(self):
        code, log = self.run_get(sha="0" * 64)
        self.assertEqual(code, 3, log)
        self.assertFalse(os.path.exists(self.dest))

    def test_no_download(self):
        code, log = self.run_get(url="file://" + os.path.join(self.tmp.name, "gone.tar.gz"))
        self.assertEqual(code, 4, log)
        self.assertFalse(os.path.exists(self.dest))

    def test_nothing_published(self):
        code, log = self.run_get(sha="pending")
        self.assertEqual(code, 2, log)

    def test_new_version_replaces_old(self):
        self.run_get()
        old = os.path.join(self.dest, "stale-file")
        with open(old, "w") as f:
            f.write("x")
        new = NAME.replace("0000000000", "1111111111")
        # the same package under a new name: the folder inside must carry it
        os.rename(os.path.join(self.tmp.name, "pkg", NAME), os.path.join(self.tmp.name, "pkg", new))
        with tarfile.open(self.tar, "w:gz") as tf:
            tf.add(os.path.join(self.tmp.name, "pkg", new), arcname=new)
        with open(self.tar, "rb") as f:
            self.sha = hashlib.sha256(f.read()).hexdigest()
        code, log = self.run_get(name=new)
        self.assertEqual(code, 0, log)
        self.assertFalse(os.path.exists(old))
        self.assertFalse(os.path.exists(self.dest + ".old"))


if __name__ == "__main__":
    unittest.main()
