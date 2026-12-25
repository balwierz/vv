#!/usr/bin/env python3
"""The table viewer on rows built before it opened, row numbers, hidden columns.

  1. two --sort keys, --distinct, --tail: `:w` writes the rows on screen, `Y`
     copies a command that prints them (or says that none does), `:region`
     reads the file again;
  2. `:N` goes to the row numbered N under a sort or a filter, and says when
     the filter hides it;
  3. `/` skips hidden columns.

The scenarios run at the same time, each in its own directory.

Usage: tui_made_view_check.py <vv-binary> <scratch-dir>
Exit 0 on success, 1 on failure.
"""
import base64, multiprocessing, os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tui_cursor_check import run  # noqa: E402

VV = os.path.abspath(sys.argv[1])
TWO = ["--sort", "g", "--sort", "k:desc"]


def keys(s):
    return [s.encode()]


def write_inputs():
    with open("rows.tsv", "w") as f:
        f.write("id\tname\tscore\n" + "".join("r%d\tn%d\t%d\n" % (i, i, i) for i in range(300)))
    with open("w.bed", "w") as f:
        f.writelines("chr1\t%d\t%d\tp%d\n" % (i * 10, i * 10 + 5, i) for i in range(50))
    with open("ties.tsv", "w") as f:
        f.write("g\tk\tv\n" + "".join("g%d\t%d\t%d\n" % (i % 4, i % 5, i) for i in range(40)))


def yanked(args, view):
    """What the keys `view` copy, or the end of the screen."""
    txt, raw, _hung = run(VV, args, budget=25.0, keys=view)
    m = re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]+)", raw)
    return base64.b64decode(m[-1]).decode("utf8", "replace").strip() if m else "screen: " + txt[-200:]


def cli(*args):
    return subprocess.run([VV, *args, "--tsv", "ties.tsv"], capture_output=True, text=True).stdout


def written(args, view):
    txt, _raw, _hung = run(VV, [*args, "ties.tsv"], budget=25.0, keys=view + keys(":w out.tsv\r"))
    return open("out.tsv").read() if os.path.exists("out.tsv") else "screen: " + txt[-200:]


def w_check(args, view, same):
    return written(args, view), cli(*same)


def y_check(args, view, same):
    cmd = yanked([*args, "ties.tsv"], view + [b"Y"])
    if not cmd.startswith("vv "):
        return cmd, "a command"
    got = subprocess.run(["sh", "-c", 'vv() { "$VV" "$@"; }; ' + cmd + " --tsv"], capture_output=True,
                         text=True, env={**os.environ, "VV": VV})
    return (got.stdout or cmd + ": " + got.stderr), cli(*same)


def y_text(args, view, want):
    return yanked(args, view), want


def shows(args, view, want):
    txt, _raw, _hung = run(VV, args, budget=25.0, keys=view)
    return (want if want in txt else "screen: " + txt[-300:]), want


VIEWS = [
    ("two sorts", TWO, [], TWO),
    ("two sorts, a filter", TWO, keys("&v > 20\r"), TWO + ["--filter", "v > 20"]),
    ("two sorts, sorted again", TWO, keys("l") + keys("s"), ["--sort", "k", *TWO]),
    ("distinct, two filters", ["--distinct", "--select", "g,k", "--filter", "k < 2 or k > 3"],
     keys('&g != "g1"\r'),
     ["--distinct", "--select", "g,k", "--filter", 'k < 2 AND g != "g1" OR k > 3 AND g != "g1"']),
]
CHECKS = [("%s, :w" % v[0], w_check, v[1:]) for v in VIEWS] + [("%s, Y" % v[0], y_check, v[1:]) for v in VIEWS] + [
    ("--tail and a filter, :w", w_check, (["--tail", "8"], keys("&v > 35\r"), ["--filter", "v > 35"])),
    ("--tail and a filter, Y", shows, (["--tail", "8", "ties.tsv"], keys("&v > 35\r") + [b"Y"], "no vv command")),
    ("--tail, Y", y_text, (["--tail", "8", "ties.tsv"], [b"Y"], "vv --tail 8 ties.tsv")),
    (":region after two sorts", y_text, (["--sort", "Chr", "--sort", "Name", "w.bed"],
                                         keys(":region chr1:100-125\r") + keys("ll") + [b"y"], "105")),
    (":100 under a sort", y_text, (["rows.tsv"], keys("ll") + keys("ss") + keys(":100\r") + keys("hh") + [b"y"], "r100")),
    (":100 under a filter", y_text, (["rows.tsv"], keys("&score > 50\r") + keys(":100\r") + [b"y"], "r100")),
    (":7 under a filter", shows, (["rows.tsv"], keys("&score > 50\r") + keys(":7\r"), "row 7 is hidden by the filter")),
    ("7G under a filter", shows, (["rows.tsv"], keys("&score > 50\r") + keys("7G"), "row 7 is hidden by the filter")),
    ("/n5 with name hidden", y_text, (["rows.tsv"], keys("l") + keys("c") + keys(" ") + keys("q") + keys("/n5\r") + [b"h", b"y"], "r0")),
]


def one(i):
    name, fn, args = CHECKS[i]
    d = "s%d" % i
    os.makedirs(d, exist_ok=True)
    os.chdir(d)
    write_inputs()
    if os.path.exists("out.tsv"):
        os.remove("out.tsv")
    got, want = fn(*args)
    return "" if got == want else "%s: got %r, want %r" % (name, got[:300], want[:120])


def main():
    os.chdir(sys.argv[2])
    with multiprocessing.get_context("fork").Pool(min(8, os.cpu_count() or 2), maxtasksperchild=1) as pool:
        bad = [r for r in pool.map(one, range(len(CHECKS)), chunksize=1) if r]
    for b in bad:
        sys.stderr.write("tui_made_view: " + b + "\n")
    if not bad:
        print("tui_made_view: %d checks passed" % len(CHECKS))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
