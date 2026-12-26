#!/usr/bin/env python3
"""h2nx on a Mac: the page.

A page in the browser, served by this program to this computer alone
(127.0.0.1, with a new key each time it starts). It runs
scripts/mac-build.sh, which does the work, and shows how far it is from the
@@ lines it writes. The page sends nothing to the Internet.

Python's standard library only (3.9 or newer, Apple's own).
"""
import argparse
import hmac
import http.server
import json
import os
import pty
import re
import secrets
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path
from urllib.parse import parse_qs, urlparse

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
OUT = ROOT / "out" / "switch" / "h2nx"
LAST = ROOT / "build" / "last-disc.txt"
LOG = ROOT / "build" / "mac.log"
SCRIPT = ROOT / "scripts" / "mac-build.sh"
VOLUMES = Path(os.environ.get("H2NX_VOLUMES", "/Volumes"))
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[()][A-Z0-9]")
STEPS = [("tools", "Tools"), ("update", "The game's 1.5 update"), ("disc", "Reading your disc"),
         ("lift", "Translating the code"), ("effects", "Sound effects"), ("switch", "Building for the Switch"),
         ("image", "Image for the SD card")]
ADDRESS = re.compile(r"^[A-Za-z0-9.-]{1,100}(:\d{1,5})?$")
XBOX = b"MICROSOFT*XBOX*MEDIA"


def is_xbox_image(path):
    try:
        with open(path, "rb") as f:
            for base in (0, 0xFD90000, 0x18300000, 0x2080000):
                f.seek(base + 32 * 2048)
                if f.read(20) == XBOX:
                    return True
    except OSError:
        pass
    return False


def osascript(*lines, args=()):
    cmd = ["osascript"]
    for line in lines:
        cmd += ["-e", line]
    r = subprocess.run(cmd + list(args), capture_output=True, text=True)
    return r.stdout.rstrip("\n") if r.returncode == 0 else None


class Worker:
    """scripts/mac-build.sh at work, and what it said."""

    def __init__(self):
        self.lock = threading.Lock()
        self.pid = None
        self.reset("idle", [])

    def reset(self, phase, steps):
        self.phase = phase              # idle, build, split, copy ; done, cut, copied ; stopping, stopped, failed
        self.steps = steps
        self.step = None
        self.percent = None
        self.detail = self.error = ""
        self.notes = []
        self.log = []
        self.began, self.ended = time.time(), None

    def line(self, text):
        text = ANSI.sub("", text).rstrip()
        if not text:
            return
        with self.lock:
            if text.startswith("@@"):
                word, _, rest = text[2:].partition(" ")
                if word == "step":
                    if rest == "copy" or any(rest == s for s, _ in STEPS):
                        self.step, self.percent, self.detail = rest, None, ""
                elif word == "percent" and rest.isdigit():
                    self.percent = min(100, int(rest))
                elif word == "detail":
                    self.detail = rest
                elif word == "error":
                    self.error = rest[:1].upper() + rest[1:]
                return
            if "sound effects (reverb" in text:
                self.notes.append("The sound effects couldn't be read on this Mac: the game works, without reverb "
                                  "or radio voices.")
            self.log.append(text)
            del self.log[:-400]

    def start(self, phase, args, steps):
        with self.lock:
            if self.pid:
                return False
            self.reset(phase, steps)
            env = dict(os.environ, H2NX_GUI="1", TERM="dumb", LANG=os.environ.get("LANG", "en_US.UTF-8"),
                       SUDO_ASKPASS=str(HERE / "askpass.sh"), HOMEBREW_NO_ENV_HINTS="1", HOMEBREW_NO_COLOR="1")
            # a terminal of its own: sudo remembers the password there for a few minutes, instead of asking again
            self.pid, fd = pty.fork()
            if self.pid == 0:
                os.chdir(ROOT)
                os.execve("/bin/bash", ["/bin/bash", str(SCRIPT)] + args, env)
        threading.Thread(target=self._follow, args=(fd,), daemon=True).start()
        return True

    def _follow(self, fd):
        LOG.parent.mkdir(exist_ok=True)
        rest = b""
        with open(LOG, "ab") as log:
            log.write(("\n---- %s\n" % time.strftime("%Y-%m-%d %H:%M:%S")).encode())
            while True:
                try:
                    data = os.read(fd, 65536)
                except OSError:             # Linux: the end of a terminal is an error
                    data = b""
                if not data:
                    break
                log.write(data)
                log.flush()
                *lines, rest = re.split(rb"\r\n|\n|\r", rest + data)
                for one in lines:
                    self.line(one.decode("utf-8", "replace"))
        self.line(rest.decode("utf-8", "replace"))
        os.close(fd)
        _, status = os.waitpid(self.pid, 0)
        with self.lock:
            self.pid, self.ended = None, time.time()
            if self.phase == "stopping":
                self.phase = "stopped"
            elif status:
                self.phase = "failed"
                self.error = self.error or "The program stopped without saying why: see the log."
            else:
                self.phase = {"copy": "copied", "split": "cut"}.get(self.phase, "done")

    def stop(self):
        with self.lock:
            if self.pid:
                self.phase = "stopping"
                os.killpg(self.pid, signal.SIGTERM)     # pty.fork made it the leader of its group

    def state(self):
        with self.lock:
            at = [s for s, _ in self.steps].index(self.step) if self.step in dict(self.steps) else -1
            return {
                "phase": self.phase, "step": self.step, "percent": self.percent, "detail": self.detail,
                "error": self.error, "notes": self.notes, "log": self.log[-120:],
                "seconds": int((self.ended or time.time()) - self.began),
                "steps": [{"label": label, "state": "done" if i < at or self.phase in ("done", "cut", "copied")
                           else "now" if i == at else "todo"} for i, (_, label) in enumerate(self.steps)],
            }


class App:
    def __init__(self, disc=""):
        self.worker = Worker()
        self.key = secrets.token_urlsafe(24)
        self.seen = time.time()
        self.disc = disc
        if not self.disc and LAST.is_file():
            last = LAST.read_text().strip()
            self.disc = last if os.path.isfile(last) else ""
        if (OUT / "h2nx.nro").is_file():        # built already: the copy's page first
            self.worker.reset("done", [])

    def cards(self):
        """The SD cards that have been used in a Switch."""
        try:
            return [str(v) for v in sorted(VOLUMES.iterdir())
                    if any((v / d).is_dir() for d in ("Nintendo", "atmosphere", "switch")) and os.access(v, os.W_OK)]
        except OSError:
            return []

    def leftovers(self):
        """A whole image left on a card beside the one in parts: h2nx could take it."""
        out = []
        for card in self.cards():
            folder = Path(card) / "switch" / "h2nx"
            if (folder / "halo2.xiso.00").is_file():
                out += [p.name for p in sorted(folder.glob("*")) if re.search(r"\.x?iso$", p.name, re.I)
                        and not p.name.startswith(".")]
        return out

    def state(self):
        s = self.worker.state()
        s["disc"] = {"path": self.disc, "name": os.path.basename(self.disc),
                     "gb": round(os.path.getsize(self.disc) / 1e9, 1)} if os.path.isfile(self.disc) else None
        s["out"] = [{"name": p.name, "mb": round(p.stat().st_size / 1e6)} for p in sorted(OUT.glob("*"))
                    if p.name == "h2nx.nro" or re.search(r"\.xiso\.\d\d$", p.name)]
        s["parts"] = sum(1 for f in s["out"] if f["name"] != "h2nx.nro")
        s["nro"] = len(s["out"]) > s["parts"]
        s["cards"] = self.cards()
        s["leftovers"] = self.leftovers()
        return s

    def do(self, what, form):
        """Something the page asks for: None, or what is wrong."""
        busy = self.worker.pid is not None
        if what == "pick" and not busy:
            path = osascript("activate", 'POSIX path of (choose file with prompt "Your Halo 2 disc image '
                             '(Xbox, USA/Europe)")')
            if path and not is_xbox_image(path):
                return "\"%s\" isn't an Xbox disc image." % os.path.basename(path)
            self.disc = path or self.disc
        elif what == "build" and not busy:
            if not os.path.isfile(self.disc):
                return "Choose your Halo 2 image first."
            args, steps = ["--disc", self.disc], list(STEPS)
            if form.get("image"):
                args.append("--with-disc")
            else:
                steps.pop()
            if not form.get("effects"):
                args.append("--no-effects")
                steps = [s for s in steps if s[0] != "effects"]
            self.worker.start("build", args, steps)
        elif what == "split" and not busy:
            if not os.path.isfile(self.disc):
                return "Choose your Halo 2 image first."
            self.worker.start("split", ["--split", "--disc", self.disc], [])
        elif what == "copy" and not busy:
            to = form.get("to", "").strip()
            if to not in self.cards() and not ADDRESS.match(to):
                return "Give the address the Switch shows, like 192.168.0.12:5000."
            self.worker.start("copy", ["--copy", "--to", to], [])
        elif what == "stop":
            self.worker.stop()
        elif what == "back" and not busy:
            self.worker.reset("done" if form.get("done") and any(OUT.glob("h2nx.nro")) else "idle", [])
        elif what == "show":
            subprocess.run(["open", "-R", str(next(iter(sorted(OUT.glob("h2nx.nro")) or sorted(OUT.glob("*.xiso.00"))), OUT))])
        elif what == "log":
            subprocess.run(["open", str(LOG)])
        elif what == "quit" and not busy:
            threading.Timer(0.3, lambda: os._exit(0)).start()
        return None


def handler(app, port):
    hosts = {"127.0.0.1:%d" % port, "localhost:%d" % port}

    class Handler(http.server.BaseHTTPRequestHandler):
        def answer(self, code, body, kind="application/json; charset=utf-8"):
            data = body if isinstance(body, bytes) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Frame-Options", "DENY")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; "
                             "script-src 'unsafe-inline'; connect-src 'self'; form-action 'none'; base-uri 'none'")
            self.end_headers()
            self.wfile.write(data)

        def allowed(self, key):
            """From another web page, neither the host nor the key is right."""
            return self.headers.get("Host") in hosts and hmac.compare_digest(key or "", app.key)

        def do_GET(self):
            url = urlparse(self.path)
            if url.path == "/" and self.allowed(parse_qs(url.query).get("k", [""])[0]):
                page = (HERE / "index.html").read_text(encoding="utf-8").replace("@KEY@", app.key)
                self.answer(200, page.encode(), "text/html; charset=utf-8")
            elif url.path == "/state" and self.allowed(self.headers.get("X-Key")):
                app.seen = time.time()
                self.answer(200, app.state())
            elif url.path == "/favicon.ico":
                self.answer(200, b"", "image/x-icon")
            else:
                self.answer(404, {"error": "no"})

        def do_POST(self):
            try:
                n = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                n = -1
            if not self.allowed(self.headers.get("X-Key")) or not 0 <= n <= 10000:
                self.answer(404, {"error": "no"})
                return
            try:
                form = json.loads(self.rfile.read(n) or b"{}")
            except ValueError:
                form = None
            if not isinstance(form, dict):
                self.answer(400, {"error": "no"})
                return
            error = app.do(self.path.lstrip("/"), form)
            self.answer(200, dict(app.state(), problem=error))

        def log_message(self, *args):
            pass

    return Handler


def main():
    ap = argparse.ArgumentParser(description="h2nx on a Mac: the page")
    ap.add_argument("--disc", default="", help="the disc image")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--no-open", action="store_true", help="give the address without opening the browser")
    a = ap.parse_args()
    app = App(a.disc)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", a.port), http.server.BaseHTTPRequestHandler)
    port = server.server_address[1]
    server.RequestHandlerClass = handler(app, port)
    server.daemon_threads = True
    url = "http://127.0.0.1:%d/?k=%s" % (port, app.key)
    print("h2nx is open in your browser. If it isn't, open this address:\n\n  %s\n\n"
          "Keep this window open while it works." % url, flush=True)
    if not a.no_open:
        subprocess.run(["open", url])

    def idle():         # the page closed for an hour, and nothing at work
        while True:
            time.sleep(60)
            if app.worker.pid is None and time.time() - app.seen > 3600:
                os._exit(0)

    threading.Thread(target=idle, daemon=True).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        app.worker.stop()


if __name__ == "__main__":
    sys.exit(main())
