#!/usr/bin/env python3
"""The table viewer's widths, mouse, and row numbers.

Checks:
  1. a text column right of the first screen is as wide as its cells once it
     scrolls into view, not as wide as its header;
  2. three wheel steps down move the view nine rows and the cursor with its
     upper edge; three steps back up return to the first row;
  3. a click on a column's header sorts by it and puts the cursor on it;
  4. a filter entered from the middle of the file shows its first row;
  5. the detail pane of a sorted table names the row number the table shows;
  6. `y` copies an integer without digit grouping, a BED position too;
  7. a search that is not a valid regex still finds its text after another
     tab was searched for something else.

Usage: tui_view_check.py <vv-binary> <scratch-dir>
Exit 0 on success, 1 on failure.
"""
import base64, curses, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tui_cursor_check import run  # noqa: E402

curses.setupterm("xterm-256color")
SGR_MOUSE = (curses.tigetstr("kmous") or b"").endswith(b"[<")


def mouse(button, x, y):
    """A press at (x, y), 0-based; a left button's release follows."""
    if SGR_MOUSE:
        s = b"\x1b[<%d;%d;%dM" % (button, x + 1, y + 1)
        return s + (b"\x1b[<%d;%d;%dm" % (button, x + 1, y + 1) if button < 64 else b"")
    s = b"\x1b[M" + bytes([32 + button, 33 + x, 33 + y])
    return s + (b"\x1b[M" + bytes([35, 33 + x, 33 + y]) if button < 64 else b"")


def keys(s):
    return [bytes([c]) for c in s.encode()]


def main():
    vv, scratch = os.path.abspath(sys.argv[1]), sys.argv[2]
    os.makedirs(scratch, exist_ok=True)
    os.chdir(scratch)
    with open("rows.tsv", "w") as f:
        f.write("id\tname\tscore\tbig\n")
        for i in range(300):
            f.write("r%d\tn%d\t%d\t%d\n" % (i, i, i, 1234567 + i))
    with open("wide.tsv", "w") as f:
        f.write("\t".join("c%d" % c for c in range(12)) + "\n")
        for i in range(50):
            f.write("\t".join("cell_%02d_of_row_%02d_ends_here" % (c, i) for c in range(12)) + "\n")
    with open("other.tsv", "w") as f:
        f.write("k\tv\n")
        for i in range(20):
            f.write("K%d\t%s\n" % (i, "A[1" if i in (5, 9) else "-"))
    with open("pos.bed", "w") as f:
        f.write("chr1\t1234567\t1234600\tx\n")
    rc = 0

    def check(what, args, ks, want, screen=None):
        nonlocal rc
        txt, raw, hung = run(vv, args, ks, budget=15.0)
        mm = re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", raw)
        got = base64.b64decode(mm[-1]).decode("utf8", "replace").strip() if mm else None
        if hung:
            sys.stderr.write("tui_view: %s: hung\n" % what)
        elif screen is not None and screen not in txt:
            sys.stderr.write("tui_view: %s: %r is not on the screen\n" % (what, screen))
        elif want is not None and got != want:
            sys.stderr.write("tui_view: %s: y copied %r, expected %r\n" % (what, got, want))
        else:
            return
        rc = 1

    down, up = mouse(65, 10, 10), mouse(64, 10, 10)
    check("width of a later column", ["wide.tsv"], keys("l" * 11), None,
          "cell_11_of_row_03_ends_here")
    check("wheel down", ["rows.tsv"], [down] * 3 + [b"y"], "r12")
    check("wheel up", ["rows.tsv"], [down] * 3 + [up] * 3 + [b"g", b"y"], "r0")
    check("wheel up again", ["rows.tsv"], keys("G") + [up] + [b"y"], "r293")
    check("header click", ["rows.tsv"], [mouse(0, 20, 0), b"y"], "n0")
    check("filter", ["rows.tsv"], [b"150G", b"&", b"score > 20\r", b"y"], "r21")
    check("row number", ["rows.tsv"], keys("llss") + [b"\r"], None, "Row 299 ")
    check("copied integer", ["rows.tsv"], keys("llly"), "1234567")
    check("copied position", ["pos.bed"], keys("ly"), "1234567")
    check("search after a tab switch", ["other.tsv", "rows.tsv"],
          [b"/", b"A[1\r", b"\t", b"/", b"zzz[\r", b"\x1b[Z", b"n", b"h", b"y"], "K9")
    if rc == 0:
        print("tui_view: 10 checks passed")
    return rc


if __name__ == "__main__":
    sys.exit(main())
