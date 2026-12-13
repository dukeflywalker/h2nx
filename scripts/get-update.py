#!/usr/bin/env python3
"""get-update.py DEST: Halo 2's title update 1.5, from halo2-recomp's release.

Downloads the newest release ZIP of halo2-recomp
(github.com/dalves408/halo2-recomp) into DEST, checks it against the
.sha256 file published beside it, and prints its path. build.sh --update
takes that ZIP; title-update.py then checks each patched file against
tu15-manifest.json. A ZIP already in DEST that matches is used again,
also when offline.

Exit codes: 0 done, 3 the download is damaged, 4 GitHub can't be reached.
Standard library only.
"""
import glob
import hashlib
from http.client import HTTPException
import os
import sys
import time
import urllib.error
import urllib.request

REPO = "https://github.com/dalves408/halo2-recomp"


def asset_name(tag):
    return "Halo2-Recomp-%s-Windows-x64.zip" % tag


def asset_url(tag):
    return "%s/releases/download/%s/%s" % (REPO, tag, asset_name(tag))


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a, **k):
        return None


class Http:
    """The two requests this needs, over HTTPS."""

    def location(self, url):
        req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "h2nx-setup"})
        try:
            with urllib.request.build_opener(_NoRedirect).open(req, timeout=30) as r:
                return r.headers.get("Location")
        except urllib.error.HTTPError as e:
            if e.code in (301, 302, 303, 307, 308):
                return e.headers.get("Location")
            raise

    def get(self, url):
        req = urllib.request.Request(url, headers={"User-Agent": "h2nx-setup"})
        with urllib.request.urlopen(req, timeout=300) as r:
            return r.read()


WAITS = (2, 5, 15)   # seconds between tries: home connections drop now and then


def retry(work, sleep):
    """work(), tried up to four times on network errors (not on 404 and the like)."""
    for i in range(len(WAITS) + 1):
        try:
            return work()
        except urllib.error.HTTPError as e:
            if e.code < 500 or i == len(WAITS):
                raise
        except (OSError, HTTPException):
            if i == len(WAITS):
                raise
        sleep(WAITS[i])


def latest_tag(http):
    """The newest release's tag, from where /releases/latest redirects (no API limits)."""
    loc = http.location(REPO + "/releases/latest") or ""
    if "/releases/tag/" not in loc:
        raise urllib.error.URLError("no release found at %s" % REPO)
    return loc.rsplit("/releases/tag/", 1)[1].strip("/")


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def cached(dest):
    """The newest ZIP in DEST that still matches the .sha256 saved beside it."""
    for z in sorted(glob.glob(os.path.join(dest, asset_name("*"))), key=os.path.getmtime, reverse=True):
        try:
            with open(z + ".sha256") as f:
                want = f.read().split()[0].lower()
        except (OSError, IndexError):
            continue
        if file_sha256(z) == want:
            return z
    return None


def main(argv, http=None, sleep=time.sleep):
    if len(argv) != 2:
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    http = http or Http()
    dest = argv[1]
    os.makedirs(dest, exist_ok=True)
    try:
        tag = retry(lambda: latest_tag(http), sleep)
        name = asset_name(tag)
        path = os.path.join(dest, name)
        sha_text = retry(lambda: http.get(asset_url(tag) + ".sha256"), sleep).decode("ascii", "replace")
        want = sha_text.split()[0].lower()
        if os.path.isfile(path) and file_sha256(path) == want:
            print("Update 1.5: using %s, already downloaded" % name, file=sys.stderr)
        else:
            print("Update 1.5: downloading %s from %s" % (name, REPO), file=sys.stderr)
            for attempt in range(len(WAITS) + 1):   # a cut-off download fails the check: try again
                data = retry(lambda: http.get(asset_url(tag)), sleep)
                if hashlib.sha256(data).hexdigest() == want:
                    break
                if attempt < len(WAITS):
                    sleep(WAITS[attempt])
            if hashlib.sha256(data).hexdigest() != want:
                print("The update download is damaged (its checksum doesn't match). "
                      "Try again; if it keeps happening, the release may have changed.", file=sys.stderr)
                return 3
            with open(path + ".part", "wb") as f:
                f.write(data)
            os.replace(path + ".part", path)
        with open(path + ".sha256", "w") as f:
            f.write(sha_text)
    except (urllib.error.URLError, OSError, HTTPException) as e:
        path = cached(dest)
        if not path:
            print("Couldn't reach GitHub to get update 1.5 (are you online?): %s" % e, file=sys.stderr)
            return 4
        print("Update 1.5: offline, using %s" % os.path.basename(path), file=sys.stderr)
    print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
