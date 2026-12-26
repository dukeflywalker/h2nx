#!/usr/bin/env python3
"""get-nvk.py URL DIR: the Switch's Vulkan driver (Mesa NVK, MIT), as DIR/portlibs/switch.

The download is checked against SHA256, the file h2nx was made with: a file
changed since, by anyone, is refused. For another one, on purpose:
H2NX_NVK_SHA256=its sum, or H2NX_NVK_SHA256=any.
"""
import hashlib
import io
import os
import pathlib
import sys
import urllib.request
import zipfile

SHA256 = "21ce635c10411bf243629df089cd76c1056e171ea0120c93c8c70b9acafa0353"

url, out = sys.argv[1], pathlib.Path(sys.argv[2]).resolve()
data = urllib.request.urlopen(url).read()
want, got = os.environ.get("H2NX_NVK_SHA256") or SHA256, hashlib.sha256(data).hexdigest()
if want != "any" and got != want:
    sys.exit("the driver at %s isn't the file h2nx was made with (SHA-256 %s, not %s): not used" % (url, got, want))
z = zipfile.ZipFile(io.BytesIO(data))
names = [n for n in z.namelist() if "portlibs/switch/" in n and not n.endswith("/")]
if not names:
    sys.exit("no portlibs/switch folder in " + url)
for n in names:                         # from portlibs/ on, whatever folder it is in
    p = (out / n[n.index("portlibs/switch/"):]).resolve()
    if out not in p.parents:
        sys.exit("unexpected path in that file: " + n)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(z.read(n))
print("%d files in %s" % (len(names), out))
