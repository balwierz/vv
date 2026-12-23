#!/usr/bin/env python3
"""`w` wraps cells wider than their column onto more screen lines.

A row is then as tall as its tallest cell, so the rows on screen, the page
step and the scroll position follow from the rows' heights, not from the
screen's lines. 60 rows: `genes` is a list of 1 + (7 i mod 23) names
GENE<i>_<k>, `attrs` a map of 1 + i mod 9 entries, `note` text of up to five
repeated phrases.

Checked on the final frame of each run (22 screen lines: 18 of data):
- without `w`, 18 rows are drawn and a long list is cut ("…");
- with `w`, row 5's last element and its map's last entry are on screen and
  fewer rows fit;
- PgDn then PgUp returns to the first row; G shows the last row whole;
- moving the cursor down 15 rows, or searching for an element of row 44,
  brings that row on screen whole;
- the mouse wheel moves the wrapped view three rows a step and reaches the
  last row;
- `w` again restores one line a row.

Usage: tui_wrap_check.py <vv-binary> <tmpdir>
Exit 0 on success, 1 on failure.
"""
import os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tui_cursor_check import run  # noqa: E402
from tui_view_check import mouse  # noqa: E402


def final_frame(txt):
    """The last full repaint: from the last drawing of the type row."""
    at = txt.rfind("list<element: string>")
    return txt[at:] if at >= 0 else txt


def row_range(frame):
    m = re.findall(r"Row ([\d_]+)-([\d_]+)/([\d_]+)", frame)
    return tuple(int(x.replace("_", "")) for x in m[-1]) if m else (0, 0, 0)


def main():
    vv, tmp = sys.argv[1], sys.argv[2]
    try:
        import pyarrow as pa
        import pyarrow.parquet as pq
    except ImportError:
        print("tui_wrap: pyarrow missing, skipped")
        return 0
    path = os.path.join(tmp, "tui_wrap.parquet")
    n = 60
    pq.write_table(pa.table({
        "id": pa.array(range(n), pa.int32()),
        "genes": pa.array([["GENE%d_%d" % (i, k) for k in range(1 + (i * 7) % 23)] for i in range(n)],
                          pa.list_(pa.string())),
        "attrs": pa.array([[("key%d" % k, k * i) for k in range(1 + i % 9)] for i in range(n)],
                          pa.map_(pa.string(), pa.int64())),
        "note": pa.array([("row %d " % i) + "lorem ipsum dolor sit amet " * (i % 6) for i in range(n)]),
    }), path)

    bad = []

    def frame(keys):
        txt, _raw, hung = run(vv, [path], keys, cols=130, rows=22, budget=12)
        if hung:
            bad.append("%r: the viewer did not exit" % (keys,))
        return final_frame(txt)

    f = frame([])
    if row_range(f) != (1, 18, 60) or "GENE5_12" in f:
        bad.append("no wrap: rows %r, GENE5_12 drawn: %r" % (row_range(f), "GENE5_12" in f))

    f = frame([b"w"])
    a, b, _ = row_range(f)
    if a != 1 or not 2 <= b < 18 or "GENE5_12]" not in f or "key5: 25}" not in f:
        bad.append("wrap: rows %d-%d, GENE5_12]: %r, key5: 25}: %r" % (a, b, "GENE5_12]" in f, "key5: 25}" in f))
    wrapped_rows = b

    f = frame([b"w", b" ", b"b"])
    if row_range(f)[:2] != (1, wrapped_rows):
        bad.append("wrap, PgDn PgUp: rows %r, want 1-%d" % (row_range(f), wrapped_rows))

    f = frame([b"w", b"G"])
    if row_range(f)[1] != 60 or "GENE59_22]" not in f:
        bad.append("wrap, G: rows %r, GENE59_22]: %r" % (row_range(f), "GENE59_22]" in f))

    f = frame([b"w", b"15j"])
    a, b, _ = row_range(f)
    if not a <= 16 <= b or "GENE15_13]" not in f:
        bad.append("wrap, 15j: rows %d-%d, GENE15_13]: %r" % (a, b, "GENE15_13]" in f))

    f = frame([b"w", b"/GENE44_9\n"])
    a, b, _ = row_range(f)
    if not a <= 45 <= b or "GENE44_9]" not in f:
        bad.append("wrap, search: rows %d-%d, GENE44_9]: %r" % (a, b, "GENE44_9]" in f))

    f = frame([b"w"] + [mouse(65, 10, 10)] * 2)
    if row_range(f)[0] != 7:
        bad.append("wrap, wheel: rows %r, want them from 7" % (row_range(f),))
    f = frame([b"w", b"50G"] + [mouse(65, 10, 10)] * 6)
    if row_range(f)[1] != 60 or "GENE59_22]" not in f:
        bad.append("wrap, wheel to the end: rows %r" % (row_range(f),))

    f = frame([b"w", b"w"])
    if row_range(f) != (1, 18, 60) or "GENE5_12" in f:
        bad.append("wrap off again: rows %r" % (row_range(f),))

    for b_ in bad:
        sys.stderr.write("tui_wrap: %s\n" % b_)
    if not bad:
        print("tui_wrap: 9 checks passed")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
