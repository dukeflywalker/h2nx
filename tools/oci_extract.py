#!/usr/bin/env python3
"""Pull one folder out of a public container image, without podman or docker.

    python3 tools/oci_extract.py docker.io/devkitpro/devkita64:latest /opt/devkitpro <dest root>

Fetches the image anonymously from its registry (the linux/amd64 variant),
checks every download against its sha256, and unpacks only that folder, layer
by layer, under <dest root> (so the example makes <dest root>/opt/devkitpro).
Prints the image's manifest digest, which changes whenever the image does;
`oci_extract.py --digest <image>` prints only that, downloading no layers.

The Windows setup uses this to put devkitPro's official tools into its WSL
distribution: the same files the build container gets, without a container.
Standard library only.
"""
import hashlib
import http.client
import io
import json
import os
import posixpath
import shutil
import sys
import tarfile
import time
import urllib.error
import urllib.parse
import urllib.request

ACCEPT = ", ".join([
    "application/vnd.oci.image.index.v1+json",
    "application/vnd.docker.distribution.manifest.list.v2+json",
    "application/vnd.oci.image.manifest.v1+json",
    "application/vnd.docker.distribution.manifest.v2+json",
])


on_bytes = None   # set by --progress: called with the size of each piece http_fetch reads


def http_fetch(url, headers=None):
    req = urllib.request.Request(url, headers={"User-Agent": "h2nx-setup"})
    for k, v in (headers or {}).items():
        # Not passed on through redirects: Docker Hub sends blobs to a CDN
        # whose signed URLs refuse a second Authorization.
        req.add_unredirected_header(k, v)
    with urllib.request.urlopen(req, timeout=120) as r:
        if on_bytes is None:
            return r.read()
        parts = []
        for chunk in iter(lambda: r.read(1 << 18), b""):
            parts.append(chunk)
            on_bytes(len(chunk))
        return b"".join(parts)


WAITS = (2, 5, 15)   # seconds between tries: home connections drop now and then


class DamagedDownload(ValueError):
    pass


def _retry(work, sleep):
    """work(), tried up to four times on network errors and damaged downloads."""
    for i in range(len(WAITS) + 1):
        last = i == len(WAITS)
        try:
            return work()
        except urllib.error.HTTPError as e:
            if e.code < 500 or last:
                raise
        except (OSError, http.client.HTTPException, DamagedDownload):
            if last:
                raise
        sleep(WAITS[i])


def parse_ref(ref):
    """'docker.io/devkitpro/devkita64:latest' -> (registry host, repo, tag)."""
    host, _, rest = ref.partition("/")
    if "." not in host and ":" not in host:
        host, rest = "docker.io", ref
    repo, _, tag = rest.partition(":")
    if host == "docker.io":
        host = "registry-1.docker.io"
        if "/" not in repo:
            repo = "library/" + repo
    return host, repo, tag or "latest"


def sha256(data):
    return "sha256:" + hashlib.sha256(data).hexdigest()


def _check(data, digest, what):
    if sha256(data) != digest:
        raise DamagedDownload("%s does not match its digest %s" % (what, digest))


def _member_path(name):
    name = name.lstrip("/")
    while name.startswith("./"):
        name = name[2:]
    if ".." in name.split("/"):
        raise ValueError("refusing a path with '..': " + name)
    return name.rstrip("/")


def _inside(path, prefix):
    return path == prefix or path.startswith(prefix + "/")


def _remove(path):
    if os.path.islink(path) or os.path.isfile(path):
        os.unlink(path)
    elif os.path.isdir(path):
        shutil.rmtree(path)


def apply_layer(tar, folder, dest):
    """Apply one image layer's changes under `folder` to `dest`."""
    prefix = folder.strip("/")
    members = []
    for m in tar.getmembers():
        name = _member_path(m.name)
        if _inside(name, prefix):
            members.append((name, m))
    # Whiteouts first: they delete what lower layers made, never this layer's files.
    for name, m in members:
        base = posixpath.basename(name)
        parent = posixpath.dirname(name)
        if base == ".wh..wh..opq":
            d = os.path.join(dest, parent)
            if os.path.isdir(d) and not os.path.islink(d):
                for e in os.listdir(d):
                    _remove(os.path.join(d, e))
        elif base.startswith(".wh."):
            _remove(os.path.join(dest, parent, base[4:]))
    for name, m in members:
        if posixpath.basename(name).startswith(".wh."):
            continue
        out = os.path.join(dest, name)
        if m.isdir():
            if os.path.lexists(out) and not os.path.isdir(out):
                _remove(out)
            os.makedirs(out, exist_ok=True)
            os.chmod(out, (m.mode & 0o7777) | 0o700)
            continue
        os.makedirs(os.path.dirname(out), exist_ok=True)
        if os.path.lexists(out):
            _remove(out)
        if m.issym():
            target = m.linkname
            resolved = (posixpath.normpath(target.lstrip("/")) if target.startswith("/")
                        else posixpath.normpath(posixpath.join(posixpath.dirname(name), target)))
            if not _inside(resolved, prefix):
                # e.g. devkitPro's pacman keyrings -> /usr/share: not needed,
                # and never created, so nothing can be written through it.
                print("oci_extract: left out a link that leaves %s: %s -> %s"
                      % (folder, name, target), file=sys.stderr)
                continue
            os.symlink(target, out)
        elif m.islnk():
            src = _member_path(m.linkname)
            if not _inside(src, prefix):
                raise ValueError("refusing a hard link from outside %s: %s" % (folder, src))
            try:
                os.link(os.path.join(dest, src), out)
            except OSError:
                shutil.copy2(os.path.join(dest, src), out)
        elif m.isfile():
            with tar.extractfile(m) as f, open(out, "wb") as o:
                shutil.copyfileobj(f, o)
            os.chmod(out, m.mode & 0o7777)
        # devices and fifos: not needed for a toolchain


def _manifest(ref, fetch, sleep):
    """(registry base URL, request headers, linux/amd64 manifest, its digest)."""
    host, repo, tag = parse_ref(ref)
    headers = {"Accept": ACCEPT}
    if host == "registry-1.docker.io":
        q = urllib.parse.urlencode({"service": "registry.docker.io",
                                    "scope": "repository:%s:pull" % repo})
        token = json.loads(_retry(lambda: fetch("https://auth.docker.io/token?" + q), sleep))["token"]
        headers["Authorization"] = "Bearer " + token
    base = "https://%s/v2/%s" % (host, repo)
    data = _retry(lambda: fetch("%s/manifests/%s" % (base, tag), headers), sleep)
    doc = json.loads(data)
    digest = sha256(data)
    if "manifests" in doc:
        picks = [m for m in doc["manifests"]
                 if m.get("platform", {}).get("os") == "linux"
                 and m.get("platform", {}).get("architecture") == "amd64"]
        if not picks:
            raise ValueError("%s has no linux/amd64 image" % ref)
        digest = picks[0]["digest"]

        def get_manifest():
            d = fetch("%s/manifests/%s" % (base, digest), headers)
            _check(d, digest, "manifest")
            return d
        doc = json.loads(_retry(get_manifest, sleep))
    return base, headers, doc, digest


def digest(ref, fetch=http_fetch, sleep=time.sleep):
    """The digest of image `ref` (linux/amd64), without downloading its layers."""
    return _manifest(ref, fetch, sleep)[3]


def extract(ref, folder, dest, fetch=http_fetch, sleep=time.sleep, progress=None):
    """Unpack `folder` of image `ref` under `dest`; returns the manifest digest.
    progress(done, total), if given, is called with the layers' bytes so far."""
    global on_bytes
    base, headers, doc, digest = _manifest(ref, fetch, sleep)
    total = sum(int(d.get("size", 0)) for d in doc["layers"])
    before = 0
    for desc in doc["layers"]:
        if "zstd" in desc.get("mediaType", ""):
            raise ValueError("zstd layers are not supported: " + desc["digest"])
        got = [0]

        def count(n):
            got[0] += n
            progress(before + got[0], total)

        def get_blob():
            got[0] = 0      # a layer tried again starts again
            b = fetch("%s/blobs/%s" % (base, desc["digest"]), headers)
            _check(b, desc["digest"], "layer")
            return b
        on_bytes = count if progress else None
        try:
            blob = _retry(get_blob, sleep)
        finally:
            on_bytes = None
        before += int(desc.get("size", 0))
        if progress:
            progress(before, total)
        with tarfile.open(fileobj=io.BytesIO(blob), mode="r:*") as tar:
            apply_layer(tar, folder, dest)
        del blob
    return digest


def percent_lines(lo, hi, out=sys.stderr):
    """A progress(done, total) that prints the setup's "@@percent"/"@@detail"
    lines (scripts/setup-run.sh), LO to HI percent of the step."""
    last = [-1, -1]

    def progress(done, total):
        if total <= 0:
            return
        pct = int(lo + (hi - lo) * min(done, total) / total)
        mb = done // (1 << 20)
        if pct != last[0]:
            last[0] = pct
            print("@@percent %d" % pct, file=out, flush=True)
        if mb // 10 != last[1]:
            last[1] = mb // 10
            print("@@detail Downloading the Switch compiler: %d of %d MB" % (mb, total // (1 << 20)),
                  file=out, flush=True)
    return progress


def main(argv):
    progress = None
    if len(argv) > 3 and argv[1] == "--progress":      # --progress LO HI: see percent_lines
        try:
            progress = percent_lines(float(argv[2]), float(argv[3]))
        except ValueError:
            argv = []
        argv = argv[:1] + argv[4:]
    if len(argv) == 3 and argv[1] == "--digest":
        work = lambda: digest(argv[2])
    elif len(argv) == 4:
        work = lambda: extract(argv[1], argv[2], argv[3], progress=progress)
    else:
        print("usage: oci_extract.py [--progress LO HI] <image> <folder> <dest root> | --digest <image>",
              file=sys.stderr)
        return 2
    try:
        print(work())
    except (OSError, ValueError, http.client.HTTPException) as e:
        print("oci_extract: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
