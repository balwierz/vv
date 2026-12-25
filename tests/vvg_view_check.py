#!/usr/bin/env python3
"""What vvg keeps and shows when the rows of a tab change.

Slices with a filter and a sort, Filter to / Exclude many values, Go to Row
under a filter or a sort, Reload of a JSON tree, the cursor after a find
without a match or a canceled filter, the note that a file goes on, copied
cells with line breaks, hidden columns in Find, the Row page of an empty
result, and a double click in a plot while the table is busy. Each scenario
is one offscreen vvg driven through VVG_STEPS (MainWindow::stepsForTest).

Usage: vvg_view_check.py <vvg-binary>
Exit 0 on success, 1 on failure.
"""
import concurrent.futures, os, subprocess, sys, tempfile

VVG = os.path.abspath(sys.argv[1])
DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")
SLICES = ["--tab", "cube_f", os.path.join(DATA, "tiny.slices.npz")]


def write_inputs():
    with open("rows.tsv", "w") as f:
        f.write("id\tname\tscore\n" + "".join(f"r{i}\tn{i}\t{i}\n" for i in range(600)))
    with open("many.tsv", "w") as f:
        f.write("id\n" + "".join(f"r{i}\n" for i in range(10001)))
    with open("lines.csv", "w") as f:
        f.write('a,b\n"x\ny",2\n"""q",4\n')
    with open("doc.json", "w") as f:
        f.write('{"a":{"b":[1,2,3]},"c":5}')
    with open("s.fa", "w") as f:
        f.write("".join(f">s{i}\n{'ACGT' * 50}\n" for i in range(3000)))


# (name, steps, arguments, extra environment, lines or parts of lines wanted in this order)
CHECKS = [
    ("a filter holds for the next slice", "filter=c0 > 5;show;slice=1;show", SLICES, {},
     ["rows=1 at=-1,-1 cell=10 filter=[c0 > 5] slice=0", "rows=2 at=-1,-1 cell=100 filter=[c0 > 5] slice=1"]),
    ("canceled on a new slice", "filter=c0 > 5;slicenow=1;cancel;show", SLICES, {}, ["rows=2 at=-1,-1 cell=100 filter=[] slice=1"]),
    ("a sort holds for the next slice", "sort=c0;slice=1;show", SLICES, {}, ["rows=2 at=-1,-1 cell=110 filter=[] slice=1"]),
    ("Filter to 300 values", "only=0,299;show", ["rows.tsv"], {}, ["rows=300 at=-1,-1 cell=r0 "]),
    ("Exclude 300 values", "exclude=0,299;show", ["rows.tsv"], {}, ["rows=300 at=-1,-1 cell=r300 "]),
    ("Filter to 10,000 values", "only=0,9999;show", ["many.tsv"], {}, ["rows=10000 "]),
    ("Filter to 10,001 values", "only=0,10000;status;show", ["many.tsv"], {}, ["more than 10", "rows=10001 at=-1,-1 cell=r0 filter=[]"]),
    ("Go to Row under a filter", "filter=score > 50;goto=100;show;goto=7;status", ["rows.tsv"], {},
     ["at=49,0 cell=r100 ", "status=The filter hides row 7"]),
    ("Go to Row under a sort", "sort=score;goto=100;show", ["rows.tsv"], {}, ["at=499,0 cell=r100 "]),
    ("Reload of a JSON tree", 'at=.a.b[1];rewrite={"zz":[0,0,0],"a":{"b":[1,22,3]}};reload;show', ["doc.json"], {},
     ["tabs=1 at=.a.b[1] value=22"]),
    ("the cursor after find and cancel", "cursor=50,1;find=zzz;show;filternow=score > 5;cancel;show", ["rows.tsv"], {},
     ["rows=600 at=50,1 cell=r50 filter=[]", "rows=600 at=50,1 cell=r50 filter=[]"]),
    ("the file goes on, until it is read", "end;show;find=s5$;show", ["s.fa"],
     {"VV_STREAM_BATCH_CAP": "2", "VV_FASTX_BATCH_BYTES": "50000", "VVG_STREAM_BUDGET": "100000"},
     ["more=1", "rows=3000 at=5,0 cell=s5 filter=[] slice=-1 detail=3 more=0"]),
    ("copied cells", "copy=0,0,1,1;copy=0,0,0,0", ["lines.csv"], {}, ['copy="x\ny"\t2\n"""q"\t4\ncopy=x\ny\n']),
    ("Find and a hidden column", "hide=name;find=n5;status;find=r7$;show", ["rows.tsv"], {}, ["status=find: no match", "cell=r7 "]),
    ("the Row page of no rows", "cursor=3,0;show;filter=score > 5000;show", ["rows.tsv"], {}, ["detail=3", "rows=0 ", "detail=0"]),
]


def run(check):
    name, steps, args, env, want = check
    with tempfile.TemporaryDirectory() as d:
        full = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "XDG_CONFIG_HOME": d, "VVG_WINTEST": "1", **env}
        full["VVG_STEPS" if "gobusy" not in steps else "VVG_PLOT"] = steps
        try:
            out = subprocess.run([VVG, *args], env=full, capture_output=True, text=True, timeout=60).stdout
        except subprocess.TimeoutExpired:
            return name + ": timed out"
    at = 0
    for w in want:
        found = out.find(w, at)
        if found < 0:
            return f"{name}: {w!r} not in {out[at:at + 400]!r}"
        at = found + len(w)
    return ""


def main():
    checks = CHECKS + [("a double click while obs is filtered", "gobusy=2,2,n_counts > 5",
                        ["--tab", "obsm[X_umap]", os.path.join(DATA, "tiny.h5ad")],
                        {"VVG_TEST_READ_DELAY_MS": "100"}, ["gobusy busy=1 tab=obs cell=cell2"])]
    with tempfile.TemporaryDirectory() as d:
        os.chdir(d)
        write_inputs()
        with concurrent.futures.ThreadPoolExecutor(min(6, os.cpu_count() or 2)) as pool:
            bad = [r for r in pool.map(run, checks) if r]
        os.chdir("/")
    for b in bad:
        sys.stderr.write("vvg_view: " + b + "\n")
    if not bad:
        print(f"vvg_view: {len(checks)} checks passed")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
