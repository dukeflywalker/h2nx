#!/usr/bin/env python3
"""progress.py MODE LO HI [TEXT]: a build tool's output, with progress lines added.

Reads a tool's output on standard input and prints it again, adding the lines
the Windows setup's window shows (scripts/setup-run.sh):

    @@percent N     how far the step is, LO to HI percent of it
    @@detail TEXT   what it is doing, in plain words

MODE says what the lines look like:

    ninja   "[12/340] Building C object ..."; TEXT has two {} for the counts,
            such as "Compiled {} of {} files"
    lift    scripts/lift.sh: "[default.xbe] disasm", ...
    apt     apt-get's status lines (-o APT::Status-Fd=N): "dlstatus:..." and
            "pmstatus:..."; these are not printed again

Never fails because of a line it doesn't understand. Standard library only.
"""
import re
import sys
import threading
import time

NINJA = re.compile(r"^\[(\d+)/(\d+)\] (Re-)?")
LIFT = re.compile(r"^\[[^\]]+\] (.+)$")
READ, TRANSLATE, TIDY = "Reading the game's code", "Translating it to C", "Tidying the translation"


# what speed() takes on the PC the stage times below are from
SPEED_REF = 0.0107


def speed():
    """This PC's speed on one thread against the PC the stage times are from:
    1 is the same, 2 is half as fast. A fixed bit of work, timed."""
    best = None
    for _ in range(3):
        t = time.perf_counter()
        x = 0
        for i in range(400000):
            x = (x * 31 + i) % 1000003
        t = time.perf_counter() - t
        best = t if best is None else min(best, t)
    return max(0.3, min(6.0, best / SPEED_REF))


def lift_plan(jobs):
    """scripts/lift.sh's stages in order: (name, percent where it begins,
    what to say, seconds it takes on the reference PC). Reading the code runs
    on one thread and tidying too; translating uses every processor, so its
    share shrinks with more of them. The seconds are from a 28-thread PC (112
    reading, 53 translating, 15 tidying) and an 8-thread one (translating as
    long as reading)."""
    translate = 112.0 * (8.0 / max(1, min(jobs, 64))) ** 0.6
    starts = [("parse", 0.0, READ), ("disasm", 0.2, READ), ("identify", 112.0, READ), ("abi", 114.0, READ),
              ("lift", 116.0, TRANSLATE)]
    tidy = 116.0 + translate
    starts += [(name, tidy + at, TIDY) for name, at in (
        ("hand edits", 0.0), ("explicit stores", 2.9), ("stack accesses", 3.8), ("XMM lanes", 5.2),
        ("jump tables", 8.6), ("field accesses", 9.0))]
    total = tidy + 14.8
    out, last = [], -1
    for i, (name, at, say) in enumerate(starts):
        pct = min(99, max(last + 1, int(100 * at / total)))    # each stage moves the number
        end = starts[i + 1][1] if i + 1 < len(starts) else total
        out.append((name, pct, say, end - at))
        last = pct
    return out


def lift_stages(jobs):
    """name -> (percent where it begins, what to say)."""
    return {name: (pct, say) for name, pct, say, _ in lift_plan(jobs)}


# apt-get: the downloads are the first 60% of its work here, the installing the rest
APT_DOWNLOAD = 60


class Progress:
    """Turns lines into "@@percent"/"@@detail" lines: feed(line) returns them."""

    def __init__(self, mode, lo, hi, text="", clock=time.monotonic, slow=1.0):
        self.mode, self.lo, self.hi, self.text = mode, lo, hi, text
        self.percent = None
        self.detail = None
        self.clock, self.slow = clock, slow     # slow: this PC against the reference (speed())
        self.plan, self.at, self.since = [], None, 0.0      # lift: the stage running, and since when
        if mode == "lift":      # TEXT is how many processors translate (8 if not said)
            try:
                self.plan = lift_plan(int(text))
            except ValueError:
                self.plan = lift_plan(8)
            self.stages = {name: i for i, (name, _, _, _) in enumerate(self.plan)}

    def _out(self, part, detail):
        """part: 0 to 100 of this tool's work."""
        out = []
        pct = int(self.lo + (self.hi - self.lo) * max(0.0, min(100.0, part)) / 100)
        if self.percent is None or pct > self.percent:
            self.percent = pct
            out.append("@@percent %d" % pct)
        if detail and detail != self.detail:
            self.detail = detail
            out.append("@@detail " + detail)
        return out

    def feed(self, line):
        if self.mode == "ninja":
            m = NINJA.match(line)
            # "[1/2] Re-running CMake..." is ninja getting ready, not the compiling
            if m and int(m.group(2)) > 0 and not m.group(3):
                n, total = int(m.group(1)), int(m.group(2))
                return self._out(100.0 * n / total, self.text.format("{:,}".format(n), "{:,}".format(total)))
        elif self.mode == "lift":
            m = LIFT.match(line)
            if m and m.group(1) in self.stages:
                self.at, self.since = self.stages[m.group(1)], self.clock()
                _, pct, say, _ = self.plan[self.at]
                return self._out(pct, say)
            if m and m.group(1).startswith("done"):
                self.at = None
        elif self.mode == "apt":
            parts = line.split(":", 3)
            if len(parts) == 4 and parts[0] in ("dlstatus", "pmstatus"):
                try:
                    p = float(parts[2])
                except ValueError:
                    return []
                if parts[0] == "dlstatus":
                    return self._out(p * APT_DOWNLOAD / 100, "Downloading the build tools")
                return self._out(APT_DOWNLOAD + p * (100 - APT_DOWNLOAD) / 100, "Installing the build tools")
        return []

    def tick(self):
        """Between lines: the long stages of the translation print nothing as
        they go, so the number follows the clock from the stage's beginning
        towards the next one's, and waits just before it."""
        if self.at is None:
            return []
        _, pct, _, seconds = self.plan[self.at]
        nxt = self.plan[self.at + 1][1] if self.at + 1 < len(self.plan) else 100
        done = (self.clock() - self.since) / max(0.1, seconds * self.slow)
        return self._out(min(pct + (nxt - pct) * done, nxt - 1), None)


def main(argv):
    if len(argv) < 4 or argv[1] not in ("ninja", "lift", "apt"):
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    lift = argv[1] == "lift"
    p = Progress(argv[1], float(argv[2]), float(argv[3]), argv[4] if len(argv) > 4 else "",
                 slow=speed() if lift else 1.0)
    echo = argv[1] != "apt"
    lock = threading.Lock()
    if lift:
        def ticker():
            while True:
                time.sleep(2)
                with lock:
                    try:
                        for e in p.tick():
                            print(e, flush=True)
                    except Exception:
                        return
        threading.Thread(target=ticker, daemon=True).start()
    for line in sys.stdin:
        line = line.rstrip("\n")
        with lock:
            try:
                extra = p.feed(line)
            except Exception:       # a line it can't read is never the build's problem
                extra = []
            if echo:
                print(line, flush=True)
            for e in extra:
                print(e, flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except (BrokenPipeError, KeyboardInterrupt):
        sys.exit(0)
