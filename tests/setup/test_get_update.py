"""Tests for scripts/get-update.py: halo2-recomp's release ZIP, checked.

Run: python3 -m unittest discover -s tests/setup -v
"""
import contextlib
import hashlib
import importlib.util
import io
import os
import tempfile
import unittest
import urllib.error

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location(
    "get_update", os.path.join(HERE, "..", "..", "scripts", "get-update.py"))
gu = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gu)

ZIP = b"PK\x03\x04 pretend release zip"
NAME = "Halo2-Recomp-v1.2.1-Windows-x64.zip"


class FakeHttp:
    def __init__(self, zip_bytes=ZIP, sha_of=ZIP, online=True, fail_first=0):
        self.zip_bytes, self.sha_of, self.online = zip_bytes, sha_of, online
        self.fail_first = fail_first   # downloads that drop before one works
        self.got = []

    def location(self, url):
        if not self.online:
            raise urllib.error.URLError("offline")
        assert url == "https://github.com/dalves408/halo2-recomp/releases/latest", url
        return "https://github.com/dalves408/halo2-recomp/releases/tag/v1.2.1"

    def get(self, url):
        if not self.online:
            raise urllib.error.URLError("offline")
        self.got.append(url)
        if self.fail_first > 0:
            self.fail_first -= 1
            raise ConnectionResetError("connection reset by peer")
        if url.endswith(".sha256"):
            return ("%s  %s\n" % (hashlib.sha256(self.sha_of).hexdigest(), NAME)).encode()
        assert url.endswith(NAME), url
        return self.zip_bytes


class GetUpdateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dest = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def run_main(self, http):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = gu.main(["get-update.py", self.dest], http=http, sleep=lambda s: None)
        return code, out.getvalue(), err.getvalue()

    def test_tag_from_redirect(self):
        self.assertEqual(gu.latest_tag(FakeHttp()), "v1.2.1")

    def test_asset_url(self):
        self.assertEqual(gu.asset_url("v1.2.1"),
                         "https://github.com/dalves408/halo2-recomp/releases/download/v1.2.1/" + NAME)

    def test_downloads_and_prints_path(self):
        code, out, _ = self.run_main(FakeHttp())
        path = os.path.join(self.dest, NAME)
        self.assertEqual(code, 0)
        self.assertEqual(out.strip().splitlines()[-1], path)
        with open(path, "rb") as f:
            self.assertEqual(f.read(), ZIP)

    def test_bad_checksum_rejected(self):
        code, _, err = self.run_main(FakeHttp(sha_of=b"something else"))
        self.assertEqual(code, 3)
        self.assertEqual(os.listdir(self.dest), [])
        self.assertIn("damaged", err)

    def test_cached_zip_reused(self):
        self.run_main(FakeHttp())
        http = FakeHttp()
        code, out, _ = self.run_main(http)
        self.assertEqual(code, 0)
        self.assertFalse(any(u.endswith(".zip") for u in http.got))

    def test_offline_uses_cached(self):
        self.run_main(FakeHttp())
        code, out, _ = self.run_main(FakeHttp(online=False))
        self.assertEqual(code, 0)
        self.assertEqual(out.strip().splitlines()[-1], os.path.join(self.dest, NAME))

    def test_retries_dropped_downloads(self):
        code, out, _ = self.run_main(FakeHttp(fail_first=2))
        self.assertEqual(code, 0)
        self.assertEqual(out.strip().splitlines()[-1], os.path.join(self.dest, NAME))

    def test_offline_nothing_cached(self):
        code, _, err = self.run_main(FakeHttp(online=False))
        self.assertEqual(code, 4)
        self.assertIn("online", err)


if __name__ == "__main__":
    unittest.main()
