"""Tests for tools/oci_extract.py: pulling one folder out of a container image.

Run: python3 -m unittest discover -s tests/setup -v
"""
import gzip
import hashlib
import io
import json
import os
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))
from tools import oci_extract  # noqa: E402


def layer(entries):
    """A gzipped tar layer. entries: (name, kind, data) with kind file/dir/sym/hard."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w") as t:
        for name, kind, data in entries:
            info = tarfile.TarInfo(name)
            if kind == "file":
                b = data.encode()
                info.size = len(b)
                t.addfile(info, io.BytesIO(b))
            elif kind == "dir":
                info.type = tarfile.DIRTYPE
                t.addfile(info)
            elif kind == "sym":
                info.type = tarfile.SYMTYPE
                info.linkname = data
                t.addfile(info)
            elif kind == "hard":
                info.type = tarfile.LNKTYPE
                info.linkname = data
                t.addfile(info)
    return gzip.compress(raw.getvalue())


class FakeRegistry:
    """Answers the URLs extract() asks for, from an in-memory image."""

    def __init__(self, layers, index=True, fail_first=0):
        self.blobs = {}
        self.requests = []
        self.fail_first = fail_first   # requests that time out before they work
        descs = []
        for data in layers:
            d = "sha256:" + hashlib.sha256(data).hexdigest()
            self.blobs[d] = data
            descs.append({"mediaType": "application/vnd.oci.image.layer.v1.tar+gzip",
                          "digest": d, "size": len(data)})
        self.manifest = json.dumps({"schemaVersion": 2,
                                    "mediaType": "application/vnd.oci.image.manifest.v1+json",
                                    "layers": descs}).encode()
        self.mdigest = "sha256:" + hashlib.sha256(self.manifest).hexdigest()
        arm = "sha256:" + "0" * 64
        self.index = json.dumps({"schemaVersion": 2,
                                 "mediaType": "application/vnd.oci.image.index.v1+json",
                                 "manifests": [
                                     {"digest": arm, "platform": {"os": "linux", "architecture": "arm64"}},
                                     {"digest": self.mdigest, "platform": {"os": "linux", "architecture": "amd64"}},
                                 ]}).encode() if index else None

    def __call__(self, url, headers=None):
        self.requests.append(url)
        if self.fail_first > 0:
            self.fail_first -= 1
            raise OSError("_ssl.c:1012: The handshake operation timed out")
        if "auth.docker.io/token" in url:
            return json.dumps({"token": "t"}).encode()
        if url.endswith("/manifests/latest"):
            return self.index if self.index is not None else self.manifest
        if url.endswith("/manifests/" + self.mdigest):
            return self.manifest
        tail = url.rsplit("/", 1)[-1]
        if tail in self.blobs:
            return self.blobs[tail]
        raise AssertionError("unexpected request " + url)


class OciExtractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dest = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def path(self, *p):
        return os.path.join(self.dest, *p)

    def run_extract(self, layers, **kw):
        reg = FakeRegistry(layers, **kw)
        digest = oci_extract.extract("docker.io/devkitpro/devkita64:latest", "/opt/devkitpro",
                                     self.dest, fetch=reg, sleep=lambda s: None)
        return reg, digest

    def test_extracts_only_folder(self):
        self.run_extract([layer([("opt/devkitpro/a", "file", "x"), ("etc/x", "file", "y")])])
        self.assertTrue(os.path.isfile(self.path("opt", "devkitpro", "a")))
        self.assertFalse(os.path.exists(self.path("etc")))

    def test_later_layer_overrides(self):
        self.run_extract([layer([("opt/devkitpro/a", "file", "1")]),
                          layer([("opt/devkitpro/a", "file", "2")])])
        with open(self.path("opt", "devkitpro", "a")) as f:
            self.assertEqual(f.read(), "2")

    def test_whiteout_removes(self):
        self.run_extract([layer([("opt/devkitpro/a", "file", "1"), ("opt/devkitpro/d/b", "file", "1"),
                                 ("opt/devkitpro/d/c", "file", "1")]),
                          layer([("opt/devkitpro/.wh.a", "file", ""),
                                 ("opt/devkitpro/d/.wh..wh..opq", "file", ""),
                                 ("opt/devkitpro/d/new", "file", "n")])])
        self.assertFalse(os.path.exists(self.path("opt", "devkitpro", "a")))
        self.assertEqual(sorted(os.listdir(self.path("opt", "devkitpro", "d"))), ["new"])

    def test_symlink_and_hardlink(self):
        self.run_extract([layer([("opt/devkitpro/bin/gcc-15", "file", "g"),
                                 ("opt/devkitpro/bin/gcc", "sym", "gcc-15"),
                                 ("opt/devkitpro/bin/cc", "hard", "opt/devkitpro/bin/gcc-15")])])
        self.assertEqual(os.readlink(self.path("opt", "devkitpro", "bin", "gcc")), "gcc-15")
        with open(self.path("opt", "devkitpro", "bin", "cc")) as f:
            self.assertEqual(f.read(), "g")

    def test_link_outside_skipped(self):
        # devkitPro's image links pacman's keyrings to /usr/share: such links
        # are left out (never created), and the rest still unpacks.
        self.run_extract([layer([("opt/devkitpro/evil", "sym", "/etc/passwd"),
                                 ("opt/devkitpro/evil2", "sym", "../../../etc"),
                                 ("opt/devkitpro/ok", "file", "1")])])
        self.assertFalse(os.path.lexists(self.path("opt", "devkitpro", "evil")))
        self.assertFalse(os.path.lexists(self.path("opt", "devkitpro", "evil2")))
        self.assertTrue(os.path.isfile(self.path("opt", "devkitpro", "ok")))

    def test_hardlink_from_outside_refused(self):
        with self.assertRaises(ValueError):
            self.run_extract([layer([("etc/passwd", "file", "x"),
                                     ("opt/devkitpro/p", "hard", "etc/passwd")])])

    def test_path_escape_refused(self):
        with self.assertRaises(ValueError):
            self.run_extract([layer([("opt/devkitpro/../../x", "file", "1")])])

    def test_picks_linux_amd64(self):
        reg, digest = self.run_extract([layer([("opt/devkitpro/a", "file", "x")])])
        self.assertTrue(any(u.endswith("/manifests/" + reg.mdigest) for u in reg.requests))
        self.assertFalse(any(u.endswith("0" * 64) for u in reg.requests))
        self.assertEqual(digest, reg.mdigest)

    def test_single_manifest_image(self):
        reg, digest = self.run_extract([layer([("opt/devkitpro/a", "file", "x")])], index=False)
        self.assertTrue(os.path.isfile(self.path("opt", "devkitpro", "a")))
        self.assertEqual(digest, reg.mdigest)

    def test_progress_counts_bytes(self):
        a, b = layer([("opt/devkitpro/a", "file", "x" * 5000)]), layer([("opt/devkitpro/b", "file", "y")])
        reg = FakeRegistry([a, b])
        seen = []
        oci_extract.extract("docker.io/devkitpro/devkita64:latest", "/opt/devkitpro", self.dest,
                            fetch=reg, sleep=lambda s: None, progress=lambda done, total: seen.append((done, total)))
        self.assertEqual(seen, [(len(a), len(a) + len(b)), (len(a) + len(b), len(a) + len(b))])
        self.assertIsNone(oci_extract.on_bytes)

    def test_http_fetch_reports_pieces(self):
        p = self.path("blob")
        with open(p, "wb") as f:
            f.write(b"z" * 700000)
        got = []
        oci_extract.on_bytes = got.append
        try:
            data = oci_extract.http_fetch("file://" + p)
        finally:
            oci_extract.on_bytes = None
        self.assertEqual(len(data), 700000)
        self.assertEqual(sum(got), 700000)
        self.assertGreater(len(got), 1)

    def test_percent_lines(self):
        out = io.StringIO()
        progress = oci_extract.percent_lines(60, 100, out)
        progress(0, 400 << 20)
        progress(100 << 20, 400 << 20)
        progress(101 << 20, 400 << 20)       # the same percent and ten MB: nothing new
        progress(400 << 20, 400 << 20)
        progress(5, 0)                       # no sizes in the manifest: nothing, and no error
        self.assertEqual(out.getvalue().splitlines(), [
            "@@percent 60", "@@detail Downloading the Switch compiler: 0 of 400 MB",
            "@@percent 70", "@@detail Downloading the Switch compiler: 100 of 400 MB",
            "@@percent 100", "@@detail Downloading the Switch compiler: 400 of 400 MB"])

    def test_digest_only(self):
        reg = FakeRegistry([layer([("opt/devkitpro/a", "file", "x")])])
        self.assertEqual(oci_extract.digest("docker.io/devkitpro/devkita64:latest", fetch=reg), reg.mdigest)
        self.assertFalse(any("/blobs/" in u for u in reg.requests))

    def test_retries_dropped_connections(self):
        reg, _ = self.run_extract([layer([("opt/devkitpro/a", "file", "x")])], fail_first=3)
        self.assertTrue(os.path.isfile(self.path("opt", "devkitpro", "a")))

    def test_gives_up_after_four_tries(self):
        with self.assertRaises(OSError):
            self.run_extract([layer([("opt/devkitpro/a", "file", "x")])], fail_first=4)

    def test_bad_blob_digest_refused(self):
        reg = FakeRegistry([layer([("opt/devkitpro/a", "file", "x")])])
        for d in reg.blobs:
            reg.blobs[d] = layer([("opt/devkitpro/a", "file", "tampered")])
        with self.assertRaises(ValueError):
            oci_extract.extract("docker.io/devkitpro/devkita64:latest", "/opt/devkitpro",
                                self.dest, fetch=reg, sleep=lambda s: None)


if __name__ == "__main__":
    unittest.main()
