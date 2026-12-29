#!/usr/bin/env python3
"""The terminal viewers in windows too small for their content.

    tui_small_window_check.py VV TABLE SCRATCH_DIR

A narrowed number ends in an ellipsis instead of losing its first digits, a
narrowed text keeps whole characters, and no window size stops the table or
JSON viewer while its overlays are opened and closed.
"""
import fcntl
import os
import re
import select
import struct
import subprocess
import sys
import termios
import time
from concurrent.futures import ThreadPoolExecutor


def drive(vv, data, keys, cols, rows, answer=0.08):
    """Send `keys` one by one; the wait status and everything drawn.

    The first key waits for the viewer's screen, however long vv takes to
    start; each later one for `answer` seconds without output, or 0.08 s after
    the last of it."""
    m, s = os.openpty()
    fcntl.ioctl(s, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    p = subprocess.Popen([vv, "-i", data], stdin=s, stdout=s, stderr=s, start_new_session=True,
                         env=dict(os.environ, TERM="xterm-256color", LC_ALL="C.UTF-8", XDG_CONFIG_HOME=sys.argv[3]))
    os.close(s)
    # The first key can go to the query for the terminal's background colour.
    out, todo = b"", ["k"] + list(keys) + ["q"]
    deadline = time.time() + 20
    quiet = 0.08
    while time.time() < deadline:
        r, _, _ = select.select([m], [], [], quiet)
        if r:
            quiet = 0.08
            try:
                out += os.read(m, 65536)
            except OSError:
                break
        elif b"\x1b[?1049h" not in out:  # not on its screen yet
            continue
        elif todo:                       # it has drawn: the next key
            quiet = answer
            try:
                os.write(m, todo.pop(0).encode())
            except OSError:
                break
        else:
            break
    try:
        status = p.wait(5)
    except subprocess.TimeoutExpired:
        p.kill()
        status = "none (stuck), %d" % p.wait()
    os.close(m)
    text = re.sub(rb"\x1b(\[[0-9;?]*[a-zA-Z]|\([A-Z0-9])", b"", out).decode("utf-8", "replace")
    return status, text


def main():
    vv, table, scratch = sys.argv[1:4]
    bad = []
    f = os.path.join(scratch, "narrow.tsv")
    with open(f, "w", encoding="utf-8") as o:
        o.write("n\tname\n" + "9182736455\t\u017c\u00f3\u0142\u0107\u017c\u00f3\u0142\u0107\u017c\u00f3\u0142\u0107\n" * 3)
    tree = os.path.join(scratch, "tree.json")
    with open(tree, "w") as o:
        o.write('{"a": [1, 2, {"b": "%s"}], "c": null}\n' % ("long text " * 9))
    # `,` narrows the cursor's column by 4; the help drawn over the table and
    # closed again makes curses write the cells whole.
    status, text = drive(vv, f, [",", ",", "H", "H"], 80, 24, 1)
    if status != 0 or "9_18\u2026" not in text:
        bad.append("a narrowed number has no ellipsis (status %s)" % status)
    status, text = drive(vv, f, ["l", ",", ",", "H", "H"], 80, 24, 1)
    if status != 0 or "\ufffd" in text or "\u017c\u00f3\u0142\u2026" not in text:
        bad.append("a narrowed text is not cut between characters (status %s)" % status)

    keys = ["H", "H", "S", "S", "F", "F", "c", "c", "T", "T", "\r", "\r", "w", "l", ",", "."]
    sizes = [(c, r) for c in (1, 2, 3, 4, 5, 7, 11, 23) for r in (1, 2, 3, 5, 24)] + [(80, r) for r in (1, 2, 3, 5)]
    jobs = [(d, c, r) for d in (table, tree) for c, r in sizes]
    with ThreadPoolExecutor(8) as pool:
        for (d, c, r), (status, _text) in zip(jobs, pool.map(lambda j: drive(vv, j[0], keys, j[1], j[2]), jobs)):
            if status != 0:
                bad.append("%s in %d x %d: status %s" % (os.path.basename(d), c, r, status))
    for b in bad:
        print(b)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
