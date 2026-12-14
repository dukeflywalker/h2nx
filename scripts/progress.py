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

NINJA = re.compile(r"^\[(\d+)/(\d+)\]")
LIFT = re.compile(r"^\[[^\]]+\] (.+)$")
# scripts/lift.sh's stages: where each begins, in percent of the whole (timed
# on an 8-thread PC), and what to say
LIFT_STAGES = {
    "parse": (0, "Reading the game's code"),
    "disasm": (1, "Reading the game's code"),
    "identify": (44, "Reading the game's code"),
    "abi": (45, "Reading the game's code"),
    "lift": (46, "Translating it to C"),
    "hand edits": (90, "Tidying the translation"),
    "explicit stores": (91, "Tidying the translation"),
    "stack accesses": (93, "Tidying the translation"),
    "XMM lanes": (95, "Tidying the translation"),
    "jump tables": (97, "Tidying the translation"),
    "field accesses": (98, "Tidying the translation"),
}
# apt-get: the downloads are the first 60% of its work here, the installing the rest
APT_DOWNLOAD = 60


class Progress:
    """Turns lines into "@@percent"/"@@detail" lines: feed(line) returns them."""

    def __init__(self, mode, lo, hi, text=""):
        self.mode, self.lo, self.hi, self.text = mode, lo, hi, text
        self.percent = None
        self.detail = None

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
            if m and int(m.group(2)) > 0:
                n, total = int(m.group(1)), int(m.group(2))
                return self._out(100.0 * n / total, self.text.format("{:,}".format(n), "{:,}".format(total)))
        elif self.mode == "lift":
            m = LIFT.match(line)
            if m and m.group(1) in LIFT_STAGES:
                at, say = LIFT_STAGES[m.group(1)]
                return self._out(at, say)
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


def main(argv):
    if len(argv) < 4 or argv[1] not in ("ninja", "lift", "apt"):
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    p = Progress(argv[1], float(argv[2]), float(argv[3]), argv[4] if len(argv) > 4 else "")
    echo = argv[1] != "apt"
    for line in sys.stdin:
        line = line.rstrip("\n")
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
