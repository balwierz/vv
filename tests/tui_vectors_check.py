#!/usr/bin/env python3
"""The viewer formats a long vector only as far as its column shows, and the
value it copies is still the whole one.

tiny.vectors.arrow row 0: `vec` holds 300 floats (-7.5, -7.375, ...), `llist`
a list whose first inner list has 150 integers. Checked on the screen:
- the `vec` cell shows its leading elements and ends ", …)";
- the `llist` cell shows its leading elements;
- with `w` (wrapped rows) the `vec` cell carries on with later elements.
Then `y` on `vec` (OSC 52) copies all 300 elements, as `--tsv` prints them.

Usage: tui_vectors_check.py <vv-binary> <data-dir>
Exit 0 on success, 1 on failure.
"""
import base64, os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tui_cursor_check import run  # noqa: E402


def main():
    vv, data = sys.argv[1], sys.argv[2]
    path = os.path.join(data, "tiny.vectors.arrow")
    ok = True

    text, _, hung = run(vv, [path], [b"q"], cols=160, rows=20)
    if hung:
        print("viewer did not quit"); return 1
    if not re.search(r"\(-7\.5, -7\.375, -7\.25, [^│]*…\)", text):
        print("vec cell not shown as its leading elements:\n" + text[-1500:]); ok = False
    if "[[0, 1, 2, 3" not in text:
        print("llist cell not shown:\n" + text[-1500:]); ok = False

    # Wrapped rows: the cell goes on past what one line shows.
    text, _, _ = run(vv, ["--select", "id,vec", path], [b"w", b"q"], cols=80, rows=20)
    if "-5.875" not in text:      # element 13, past one 50-column line
        print("wrapped vec cell shows no later elements:\n" + text[-1500:]); ok = False

    # The copy is the whole value.
    want = subprocess.run([vv, "--tsv", "--no-header", "--select", "vec", "-n", "1", path],
                          capture_output=True, text=True).stdout.rstrip("\n")
    _, raw, _ = run(vv, ["--select", "id,vec", path], [b"l", b"y", b"q"], cols=120, rows=20)
    got = [base64.b64decode(v).decode() for v in re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", raw)]
    if not got or got[-1] != want:
        print("yanked vec cell is not the whole value: %r ... (%d chars, want %d)"
              % (got[-1][:60] if got else None, len(got[-1]) if got else 0, len(want)))
        ok = False
    elif want.count(", ") != 299:
        print("--tsv vec cell has %d elements, want 300" % (want.count(", ") + 1)); ok = False

    print("long vectors: cut on screen, whole when copied" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
