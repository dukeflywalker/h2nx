#!/usr/bin/env python3
"""to-switch.py SRC TARGET: copy a built h2nx (out/switch/h2nx) to the Switch.

TARGET is the root of the Switch's SD card mounted on this computer (a
folder), or the address of an FTP server running on the Switch (Sphaira or
ftpd), such as 192.168.0.123:5000. The files go to switch/h2nx/ there and
nowhere else; nothing already in that folder that the build didn't make
(settings, saves, logs, caches) is touched.

Only changed files are copied: switch/h2nx/.h2nx-copied records what was
copied (path, size, SHA-1). Each file is written as NAME.part and renamed
when complete, so a copy that stops halfway never leaves a broken file in
place; running again carries on. Prints "@@percent N" and "@@detail TEXT"
lines for the setup.

    to-switch.py --check TARGET    exit 0 if TARGET can be reached; prints
                                   "installed" if h2nx's game files are there

Exit codes: 0 done, 1 TARGET can't be reached, 5 the copy stopped.
Standard library only.
"""
import ftplib
import hashlib
import io
import os
import re
import sys

DEST = "switch/h2nx"
MANIFEST = DEST + "/.h2nx-copied"
FTP_PORT = 5000
# The game's pipeline cache (scripts/make-shader-cache.sh) is the console's to
# add to as it plays: copied when the PC made a different one or the card has
# none, not because the card's has grown. A new one makes the chunk files the
# console wrote beside the old one (vk_pipeline.cache.d00 ... d63) stale.
CONSOLE_GROWN = ("vk_pipeline.cache", "vk_pipeline.cache.id")
STALE_AFTER = {"vk_pipeline.cache": re.compile(r"^vk_pipeline\.cache\.d\d\d$")}


# The disc image the console unpacks on its first start (scripts/make-sd-image.py)
# and may then delete: not sent again to a card that has the game unpacked.
DISC_IMAGE = re.compile(r"^halo2\.xiso\.\d\d$")
UNPACKED = "game/.unpacked"
# Notes for this computer, and what macOS leaves in folders.
NOT_FOR_THE_CARD = re.compile(r"(^|/)(halo2\.xiso\.from|\.DS_Store|\._[^/]*)$")


class CopyError(Exception):
    pass


class DirTarget:
    """An SD card (or any folder) mounted on this computer."""

    def __init__(self, root):
        self.root = root

    def _p(self, rel):
        return os.path.join(self.root, *rel.split("/"))

    def check(self):
        if not os.path.isdir(self.root) or not os.access(self.root, os.W_OK):
            raise OSError("can't write to %s" % self.root)

    def exists_size(self, rel):
        p = self._p(rel)
        return os.path.getsize(p) if os.path.isfile(p) else None

    def makedirs(self, rel):
        os.makedirs(self._p(rel), exist_ok=True)

    def put(self, local, rel, progress):
        with open(local, "rb") as f, open(self._p(rel), "wb") as o:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                o.write(chunk)
                progress(len(chunk))
            o.flush()
            os.fsync(o.fileno())

    def rename(self, a, b):
        os.replace(self._p(a), self._p(b))

    def read(self, rel):
        try:
            with open(self._p(rel), "rb") as f:
                return f.read()
        except OSError:
            return None

    def write(self, rel, data):
        with open(self._p(rel + ".part"), "wb") as o:
            o.write(data)
            o.flush()
            os.fsync(o.fileno())
        self.rename(rel + ".part", rel)

    def listdir(self, rel):
        try:
            return os.listdir(self._p(rel))
        except OSError:
            return []

    def delete(self, rel):
        os.unlink(self._p(rel))

    def close(self):
        pass


# What a server answers about a file that isn't there: 550 from most (Sphaira's
# ftpsrv), 450 from ftpd. Taking either for "not there" only ever copies more.
NOT_THERE = (ftplib.error_perm, ftplib.error_temp)


class FtpTarget:
    """An FTP server on the Switch (Sphaira, ftpd), anonymous, passive."""

    def __init__(self, host, port=FTP_PORT, ftp_factory=ftplib.FTP):
        self.host, self.port = host, port
        self.factory = ftp_factory
        self.ftp = None

    def _c(self):
        if self.ftp is None:
            ftp = self.factory()
            ftp.connect(self.host, self.port, timeout=30)
            ftp.login()
            ftp.set_pasv(True)
            ftp.voidcmd("TYPE I")
            self.ftp = ftp
        return self.ftp

    def check(self):
        self._c()

    def exists_size(self, rel):
        try:
            return self._c().size("/" + rel)
        except NOT_THERE:
            return None

    def makedirs(self, rel):
        path = ""
        for part in rel.split("/"):
            path += "/" + part
            try:
                self._c().mkd(path)
            except NOT_THERE:
                pass  # already there

    def put(self, local, rel, progress):
        with open(local, "rb") as f:
            self._c().storbinary("STOR /" + rel, f, blocksize=1 << 16,
                                 callback=lambda b: progress(len(b)))

    def rename(self, a, b):
        ftp = self._c()
        try:
            ftp.rename("/" + a, "/" + b)
        except NOT_THERE:
            try:
                ftp.delete("/" + b)  # servers that won't rename over a file
            except NOT_THERE:
                pass
            ftp.rename("/" + a, "/" + b)

    def read(self, rel):
        buf = io.BytesIO()
        try:
            self._c().retrbinary("RETR /" + rel, buf.write)
        except NOT_THERE:
            return None
        return buf.getvalue()

    def write(self, rel, data):
        self._c().storbinary("STOR /" + rel + ".part", io.BytesIO(data))
        self.rename(rel + ".part", rel)

    def listdir(self, rel):
        try:
            return [n.rstrip("/").rsplit("/", 1)[-1] for n in self._c().nlst("/" + rel)]
        except NOT_THERE:
            return []

    def delete(self, rel):
        self._c().delete("/" + rel)

    def close(self):
        if self.ftp is not None:
            try:
                self.ftp.quit()
            except ftplib.all_errors:
                self.ftp.close()
            self.ftp = None


def parse_target(text):
    """A mounted folder, or an FTP address: host, host:port, ftp://host[:port]."""
    text = text.strip()
    if os.path.isdir(text):
        return DirTarget(text)
    addr = text[6:] if text.lower().startswith("ftp://") else text
    addr = addr.strip("/")
    host, _, port = addr.partition(":")
    return FtpTarget(host, int(port) if port else FTP_PORT)


def sha1(path):
    h = hashlib.sha1()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def source_files(src):
    """{relative path: (size, sha1)} of everything in SRC."""
    out = {}
    for d, dirs, files in os.walk(src):
        dirs.sort()
        for name in files:
            p = os.path.join(d, name)
            rel = os.path.relpath(p, src).replace(os.sep, "/")
            if NOT_FOR_THE_CARD.search(rel):
                continue
            out[rel] = (os.path.getsize(p), sha1(p))
    return out


def parse_manifest(data):
    done = {}
    for line in (data or b"").decode("utf-8", "replace").splitlines():
        parts = line.split(" ", 2)
        if len(parts) == 3 and parts[1].isdigit():
            done[parts[2]] = (int(parts[1]), parts[0])
    return done


def format_manifest(done):
    return "".join("%s %d %s\n" % (h, size, rel) for rel, (size, h) in sorted(done.items())).encode()


def amount(done, total):
    """"2.1 of 4.5 GB", or in MB for a small copy."""
    if total >= 1e9:
        return "%.1f of %.1f GB" % (done / 1e9, total / 1e9)
    return "%d of %d MB" % (done // 1000000, max(1, round(total / 1e6)))


def plan(src_files, done, target):
    """The files to copy: new or changed since the last copy, or missing on the card.
    The game's files come first and h2nx.nro last, so a new .nro only appears
    once everything it needs is there."""
    todo = []
    unpacked = any(DISC_IMAGE.match(r) for r in src_files) and target.exists_size(DEST + "/" + UNPACKED) is not None
    for rel, (size, h) in src_files.items():
        if unpacked and DISC_IMAGE.match(rel):
            continue
        on_card = target.exists_size(DEST + "/" + rel)
        if rel in CONSOLE_GROWN:
            changed = on_card is None
        else:
            changed = on_card != size
        if done.get(rel) != (size, h) or changed:
            todo.append(rel)
    return sorted(todo, key=lambda r: (r == "h2nx.nro", r))


def copy(src, target):
    """Copy SRC to TARGET's switch/h2nx; returns how many files were copied."""
    try:
        files = source_files(src)
        done = parse_manifest(target.read(MANIFEST))
        done = {r: v for r, v in done.items() if r in files}
        todo = plan(files, done, target)
        total = sum(files[r][0] for r in todo)
        print("Copying %d of %d files (%.1f GB) to the Switch" % (len(todo), len(files), total / 1e9),
              file=sys.stderr)
        sent = [0, -1]

        def progress(n):
            sent[0] += n
            pct = 100 * sent[0] // total if total else 100
            if pct != sent[1]:
                sent[1] = pct
                print("@@percent %d" % pct, flush=True)
                print("@@detail Copied %s" % amount(sent[0], total), flush=True)

        made = set()
        for rel in todo:
            parent = (DEST + "/" + rel).rsplit("/", 1)[0]
            if parent not in made:
                target.makedirs(parent)
                made.add(parent)
            final = DEST + "/" + rel
            target.put(os.path.join(src, *rel.split("/")), final + ".part", progress)
            target.rename(final + ".part", final)
            if rel in STALE_AFTER:
                for name in target.listdir(DEST):
                    if STALE_AFTER[rel].match(name):
                        target.delete(DEST + "/" + name)
            done[rel] = files[rel]
            target.write(MANIFEST, format_manifest(done))
        if not todo:
            target.makedirs(DEST)
            target.write(MANIFEST, format_manifest(done))
            print("@@percent 100", flush=True)
        return len(todo)
    except (OSError, EOFError) + ftplib.all_errors as e:
        raise CopyError(str(e) or e.__class__.__name__)
    finally:
        target.close()


def main(argv):
    if len(argv) == 3 and argv[1] == "--check":
        t = parse_target(argv[2])
        try:
            t.check()
        except (OSError, EOFError) + ftplib.all_errors as e:
            print("Can't reach the Switch at %s: %s" % (argv[2], e), file=sys.stderr)
            t.close()
            return 1
        try:
            # the game's files copied before: the next copy is a small one
            if any(r.startswith("game/") for r in parse_manifest(t.read(MANIFEST))):
                print("installed")
        except Exception:
            pass    # it was reached: that is all this decides
        finally:
            t.close()
        return 0
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    try:
        n = copy(argv[1], parse_target(argv[2]))
    except CopyError as e:
        print("The copy to your Switch stopped (%s). Run the setup again to carry on." % e,
              file=sys.stderr)
        return 5
    print("Copied %d file(s) to %s" % (n, DEST), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
