#!/usr/bin/env python3
"""get-nvk.py URL DIR: the Switch's Vulkan driver (Mesa NVK, MIT), as DIR/portlibs/switch."""
import io
import pathlib
import sys
import urllib.request
import zipfile

url, out = sys.argv[1], pathlib.Path(sys.argv[2]).resolve()
z = zipfile.ZipFile(io.BytesIO(urllib.request.urlopen(url).read()))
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
