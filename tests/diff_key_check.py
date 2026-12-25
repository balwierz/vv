#!/usr/bin/env python3
"""vv --diff --key against the same comparison done with Python dicts.

    diff_key_check.py VV SCRATCH_DIR [SEED]

Random pairs of tables: rows dropped, added, changed and shuffled, keys of one
or two columns, nulls and cells that would run together when joined. Then the
messages: a repeated key, an unknown column, --key without --diff.
"""
import csv
import json
import os
import random
import subprocess
import sys

VV, OUT = sys.argv[1], sys.argv[2]
SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
rnd = random.Random(SEED)
os.makedirs(OUT, exist_ok=True)
checks = failed = 0


def check(name, got, want):
    global checks, failed
    checks += 1
    if got != want:
        failed += 1
        print(f"FAIL {name}\n  got  {got!r}\n  want {want!r}")


def vv(*args, stdin=None):
    p = subprocess.run([VV, *args], input=stdin, capture_output=True, timeout=120)
    return p.returncode, p.stdout.decode("utf-8").replace("\r\n", "\n"), p.stderr.decode("utf-8", "replace")


def write(name, header, rows):
    path = os.path.join(OUT, name)
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, delimiter="\t", lineterminator="\n")
        w.writerow(header)
        w.writerows(rows)
    return path


def expected(header, a, b, nkey):
    ka = {tuple(r[:nkey]): r for r in a}
    kb = {tuple(r[:nkey]): r for r in b}
    changed = {}
    for k, r in ka.items():
        if k in kb and kb[k] != r:
            changed[k] = [(header[c], r[c], kb[k][c]) for c in range(nkey, len(header)) if r[c] != kb[k][c]]
    return [k for k in ka if k not in kb], [k for k in kb if k not in ka], changed, \
           [k for k in ka if k in kb] != [k for k in kb if k in ka]


VALUES = ["x", "y", "xy", "yx", "a b", "é", "null", "None", "z" * 40]
for run in range(25):
    nkey = rnd.choice([1, 2])
    header = ["k1", "k2", "v", "n", "w"]
    a, seen = [], set()
    for _ in range(rnd.choice([0, 1, 7, 300, 9000])):
        # ("ab", "c") and ("a", "bc") are different keys.
        k = (rnd.choice("ab") * rnd.randint(1, 9) + str(rnd.randint(0, 9999)), rnd.choice(["b", "bc", "c", "cc"]))
        if k[:nkey] in seen:
            continue
        seen.add(k[:nkey])
        a.append([*k, rnd.choice(VALUES), str(rnd.randint(-5, 5)), rnd.choice(["u", "uv"])])
    b = [list(r) for r in a if rnd.random() > 0.05]
    for r in b:
        if rnd.random() < 0.04:
            r[rnd.randint(nkey, 4)] = rnd.choice(["7", "8"])
    for i in range(rnd.randint(0, 5)):
        b.append([f"new{i}", "c", "x", "1", "u"])
    if rnd.random() < 0.5:
        rnd.shuffle(b)
    pa, pb = write("a.tsv", header, a), write("b.tsv", header, b)
    only_a, only_b, changed, moved = expected(header, a, b, nkey)
    key = ",".join(header[:nkey])
    types = [] if run % 2 else ["--types", "k1:string,k2:string,v:string,n:string,w:string"]
    if not a or not b:
        types = ["--types", "k1:string,k2:string,v:string,n:string,w:string"]
    rc, out, err = vv("--diff", "--key", key, "--json", "-n", "100000", *types, pa, pb)
    name = f"run {run} ({len(a)} x {len(b)}, key {key})"
    try:
        d = json.loads(out)
    except ValueError:
        check(name, (rc, out, err), "JSON")
        continue
    keys = lambda rows: [tuple(r[c] for c in header[:nkey]) for r in rows]
    check(name + " exit", rc, 1 if only_a or only_b or changed else 0)
    check(name + " counts",
          (d["rows_a"], d["rows_b"], d["rows_only_in_a"], d["rows_only_in_b"], d["rows_differing"], d["rows_reordered"]),
          (len(a), len(b), len(only_a), len(only_b), len(changed), moved))
    check(name + " only in a", keys(d["first_only_in_a"]), only_a)
    check(name + " only in b", keys(d["first_only_in_b"]), only_b)
    got = {}
    for c in d["first_differences"]:
        got.setdefault(keys([c["key"]])[0], []).append((c["column"], c["a"], c["b"]))
    check(name + " cells", got, changed)

# The text form.
H = ["id", "pos", "v"]
pa = write("t1.tsv", H, [["g1", "1", "x"], ["g2", "2", "y"], ["g3", "3", "z"], ["g4", "4", ""]])
pb = write("t2.tsv", H, [["g4", "4", "q"], ["g1", "1", "x"], ["g3", "3", "w"], ["g9", "9", "z"]])
rc, out, err = vv("--diff", "--key", "id", pa, pb)
check("text", (rc, out), (1, "note: the rows are in another order\n"
                             "rows only in t1.tsv: 1 of 4\nid\ng2\n"
                             "rows only in t2.tsv: 1 of 4\nid\ng9\n"
                             "rows that differ: 2 of the 3 with a key in both\nid\tcolumn\tt1.tsv\tt2.tsv\n"
                             "g4\tv\tnull\tq\ng3\tv\tz\tw\n"))
rc, out, _ = vv("--diff", "--key", "id", "-n", "1", pa, pb)
check("-n 1", out.count("(-n N shows more)"), 1)
# A CSV and its Parquet conversion, in another row order, are the same.
pq = os.path.join(OUT, "t1.parquet")
vv("--sort", "v", "--parquet", pq, pa)
rc, out, _ = vv("--diff", "--key", "id", pa, pq)
check("sorted copy", (rc, out.splitlines()[0]), (0, "same: 4 rows, 3 columns"))
# The other columns only; the key need not be selected.
rc, out, _ = vv("--diff", "--key", "id", "--select", "pos", "--filter", 'id in ("g1","g3")', pa, pb)
check("--select and --filter", (rc, out.splitlines()[0]), (0, "same: 2 rows, 2 columns"))
# Either side from standard input: the other one is read twice.
text = open(pa, "rb").read()
for args in ((pb, "-"), ("-", pb)):
    rc, out, err = vv("--diff", "--key", "id", *args, stdin=text)
    check(f"stdin {args.index('-')}", (rc, "rows that differ: 2 of the 3" in out, out.count("\n")), (1, True, 11))
# A null key is a key; two of them are a repeat.
pn = write("n1.tsv", H, [["g1", "1", "x"], ["", "2", "y"]])
rc, out, _ = vv("--diff", "--key", "id", pn, write("n2.tsv", H, [["", "2", "n"], ["g1", "1", "x"]]))
check("null key", (rc, "\nnull\tv\ty\tn\n" in out), (1, True))

for name, rows, want in (
        ("repeated in a", [["g1", "1", "x"], ["g2", "2", "y"], ["g1", "3", "z"]], "id=g1 is on more than one row (rows 1 and 3)"),
        ("repeated, only one side", [["n", "1", "x"], ["n", "2", "y"]], "id=n is on more than one row")):
    p = write("dup.tsv", H, rows)
    for args in ((p, pb), (pb, p)):
        rc, out, err = vv("--diff", "--key", "id", *args)
        check(name, (rc, out, want in err if args[0] == p else "is on more than one row" in err), (1, "", True))
rc, out, _ = vv("--diff", "--key", "id,pos", write("dup.tsv", H, [["g1", "1", "x"], ["g1", "2", "y"]]), pb)
check("a second key column", rc == 1 and "rows only in dup.tsv: 1 of 2" in out, True)
rc, _, err = vv("--diff", "--key", "nope", pa, pb)
check("unknown key", (rc, "nope" in err), (1, True))
rc, _, err = vv("--key", "id", pa)
check("--key alone", (rc, "--key needs --diff" in err), (2, True))

# Categorical columns: their cells are formatted on several threads.
try:
    import pyarrow as pa_
    import pyarrow.feather as feather
except ImportError:
    pa_ = None
if pa_:
    n = 400000
    cat = pa_.array([f"v{i % 50}" for i in range(n)]).dictionary_encode()
    table = pa_.table({"id": list(range(n)), **{f"c{k}": cat for k in range(12)}})
    files = [os.path.join(OUT, f) for f in ("cat1.feather", "cat2.feather")]
    for f in files:
        feather.write_feather(table, f, chunksize=16384)
    got = {vv("--diff", "--key", "id,c0", *files)[:2] for _ in range(5)}
    check("categorical columns", got, {(0, "same: 400000 rows, 13 columns\n")})

print(f"diff --key: {checks} checks, {failed} failed (seed {SEED})")
sys.exit(1 if failed else 0)
