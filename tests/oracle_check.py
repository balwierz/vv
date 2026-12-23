#!/usr/bin/env python3
"""vv against independent readers of the same data.

    oracle_check.py VV SCRATCH_DIR [SEED]

Generates awkward but valid files from a seed and compares what vv reads,
filters, sorts and exports with Python's csv module, pyarrow, and samtools /
bcftools when they are installed. Each case_* function is one check; a failure
prints the command, the first difference and the seed.
"""
import csv
import io
import os
import random
import shutil
import subprocess
import sys

VV, SCRATCH = sys.argv[1], sys.argv[2]
SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
CASES = []


def case(needs=()):
    def add(f):
        CASES.append((f, needs))
        return f
    return add


def path(name):
    return os.path.join(SCRATCH, name)


def run(*args, stdin=None, env=None):
    r = subprocess.run([VV, *args], input=stdin, capture_output=True, timeout=60,
                       env=dict(os.environ, **(env or {})))
    return r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")


def ok(*args, **kw):
    rc, out, err = run(*args, **kw)
    assert rc == 0, "exit %d from vv %s\n%s" % (rc, " ".join(args), err)
    return out


def same(got, want, what):
    if got == want:
        return
    for i, (g, w) in enumerate(zip(got, want)):
        if g != w:
            raise AssertionError("%s: row %d: got %r, want %r" % (what, i, g, w))
    raise AssertionError("%s: %d rows, want %d" % (what, len(got), len(want)))


def rows_of(text, delim="\t"):
    return list(csv.reader(io.StringIO(text, newline=""), delimiter=delim))


# ── Quotes ───────────────────────────────────────────────────────────────────

@case()
def quotes_are_text_in_genomic_formats(rng):
    """A `"` in SAM qualities, VCF ids / INFO, BED names, GFF attributes, PAF
    names, pileup qualities and pairs ids is an ordinary character."""
    q = lambda: "".join(rng.choice('"#$%I') for _ in range(8))
    n = 300
    files = {
        "q.sam": ("@SQ\tSN:chr1\tLN:100000\n", lambda i: ["r%d" % i, "0", "chr1", str(i + 1), "60", "8M", "*",
                                                          "0", "0", "ACGTACGT", q()], 10),
        "q.vcf": ("##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n",
                  lambda i: ["chr1", str(i + 1), q(), "A", "C", ".", "PASS", q()], 2),
        "q.bed": ("", lambda i: ["chr1", str(i), str(i + 5), q()], 3),
        "q.gff3": ("##gff-version 3\n", lambda i: ["chr1", "s", "gene", str(i + 1), str(i + 9), ".", "+", ".",
                                                   q()], 8),
        "q.paf": ("", lambda i: [q(), "100", "0", "9", "+", "t%d" % i, "100", "0", "9", "9", "9", "60"], 0),
        "q.pileup": ("", lambda i: ["chr1", str(i + 1), "A", "8", "........", q()], 5),
        "q.pairs": ("## pairs format v1.0\n#columns: readID chr1 pos1 chr2 pos2 strand1 strand2\n",
                    lambda i: [q(), "chr1", str(i + 1), "chr2", str(i + 7), "+", "-"], 0),
    }
    for name, (head, make, col) in files.items():
        recs = [make(i) for i in range(n)]
        with open(path(name), "w") as f:
            f.write(head + "".join("\t".join(r) + "\n" for r in recs))
        for extra in ([], ["--on-bad-row", "skip"]):
            rc, out, err = run("--ndjson", *extra, path(name))
            assert rc == 0, name + ": " + err
            import json
            got = [str(list(json.loads(l).values())[col]) for l in out.splitlines()]
            same(got, [r[col] for r in recs], name + " " + " ".join(extra))


@case()
def quoted_newlines(rng):
    """Newlines, delimiters and quotes inside quoted fields, on every path: one
    and several threads, small blocks, field counting, a pipe."""
    texts = ["plain", "with, comma", "a\ttab", 'he said "hi"', "one\ntwo\nthree", '"\n"', "x" * 3000 + "\ny", ""]
    for ext, delim in (("csv", ","), ("tsv", "\t")):
        recs = [[str(i), rng.choice(texts), "k%d" % i] for i in range(4000)]
        name = path("nl." + ext)
        with open(name, "w", newline="") as f:
            w = csv.writer(f, delimiter=delim, lineterminator="\n")
            w.writerow(["id", "text", "key"])
            w.writerows(recs)
        for extra in ([], ["-@", "1"], ["-@", "8"], ["--on-bad-row", "skip"], ["--on-bad-row", "null"]):
            same(rows_of(ok("--csv", "--no-header", *extra, name), ","), recs, " ".join(["nl." + ext] + extra))
        with open(name, "rb") as f:
            same(rows_of(ok("--csv", "--no-header", "-d", delim, "-", stdin=f.read()), ","), recs, "stdin " + ext)


@case()
def quoted_newline_after_the_sample(rng):
    """The first quoted newline comes after the 16 MiB the types are read from."""
    name = path("late.csv")
    line = 'some, "plain" text ' + "x" * 60
    recs = [[str(i), line if i < 200000 or i % 40 else "a\nb\n" * 300, str(i * 2)] for i in range(260000)]
    with open(name, "w", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["id", "text", "v"])
        w.writerows(recs)
    for extra in ([], ["-@", "1"], ["--on-bad-row", "skip"]):
        same(rows_of(ok("--csv", "--no-header", *extra, name), ","), recs, " ".join(["late.csv"] + extra))
    os.remove(name)


@case()
def stray_quote_is_counted_not_swallowing(rng):
    """--on-bad-row skip: a field that opens a quote nothing closes costs its
    own line; the lines after it are kept."""
    name = path("stray.tsv")
    with open(name, "w") as f:
        f.write("a\tb\tc\n" + "".join("%d\t%s\t%d\n" % (i, '"x' if i == 500 else "y", i) for i in range(1000)))
    out = ok("--tsv", "--no-header", "--select", "a", "--on-bad-row", "skip", name)
    same(out.split(), [str(i) for i in range(1000) if i != 500], "stray quote")


# ── samtools / bcftools ──────────────────────────────────────────────────────

@case(needs=("samtools",))
def sam_text_as_samtools(rng):
    out = subprocess.run(["samtools", "view", path("q.sam")], capture_output=True, text=True, check=True).stdout
    same(rows_of(ok("--tsv", "--no-header", path("q.sam"))),
         [l.split("\t")[:11] for l in out.splitlines()], "samtools view")


@case(needs=("bcftools",))
def vcf_text_as_bcftools(rng):
    with open(path("b.vcf"), "w") as f:
        f.write('##fileformat=VCFv4.2\n##contig=<ID=chr1>\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n')
        for i in range(500):
            f.write("chr1\t%d\t%s\tA\t%s\t.\t.\t.\n" % (i + 1, rng.choice(["rs1", ".", '"x']), rng.choice("CGT")))
    out = subprocess.run(["bcftools", "query", "-f", "%CHROM\t%POS\t%ID\t%REF\t%ALT\n", path("b.vcf")],
                         capture_output=True, text=True, check=True)
    same(rows_of(ok("--tsv", "--no-header", "--select", "1-5", path("b.vcf"))),
         [l.split("\t") for l in out.stdout.splitlines()], "bcftools query")


# ── Filters, sorts and exports against pyarrow ───────────────────────────────

def random_table(rng, n):
    import pyarrow as pa
    maybe = lambda v: None if rng.random() < 0.05 else v
    return pa.table({
        "i": pa.array([maybe(rng.randint(-50, 50)) for _ in range(n)], pa.int32()),
        "big": pa.array([maybe(rng.randint(-2**40, 2**40)) for _ in range(n)], pa.int64()),
        "f": pa.array([maybe(rng.choice([0.5, 1.25, -3.0, 1e-9, rng.random()])) for _ in range(n)], pa.float64()),
        "s": pa.array([maybe(rng.choice(["chr1", "chr2", "chrX", "", "a b", "é"])) for _ in range(n)]),
        "row": pa.array(range(n), pa.int64()),
    })


OPS = {"==": lambda a, b: a == b, "!=": lambda a, b: a != b, "<": lambda a, b: a < b,
       "<=": lambda a, b: a <= b, ">": lambda a, b: a > b, ">=": lambda a, b: a >= b}


@case(needs=("pyarrow",))
def filters_as_python(rng):
    import pyarrow.parquet as pq
    t = random_table(rng, 3000)
    pq.write_table(t, path("f.parquet"), row_group_size=500)
    rows = t.to_pylist()
    for _ in range(40):
        groups, text = [], []
        for _ in range(rng.randint(1, 2)):
            atoms, parts = [], []
            for _ in range(rng.randint(1, 2)):
                col = rng.choice(["i", "big", "f", "s"])
                op = rng.choice(list(OPS) if col != "s" else ["==", "!="])
                v = next(r[col] for r in rng.sample(rows, 50) if r[col] is not None)
                lit = '"%s"' % v if col == "s" else repr(v)
                atoms.append((col, op, v))
                parts.append("%s %s %s" % (col, op, lit))
            groups.append(atoms)
            text.append(" AND ".join(parts))
        expr = " OR ".join(text)
        want = [str(r["row"]) for r in rows
                if any(all(r[c] is not None and OPS[o](r[c], v) for c, o, v in g) for g in groups)]
        same(ok("--tsv", "--no-header", "--select", "row", "--filter", expr, path("f.parquet")).split(), want, expr)
        assert ok("--count", "--filter", expr, path("f.parquet")).strip() == str(len(want)), expr


@case(needs=("pyarrow",))
def filters_exact_numbers(rng):
    """Integers past 2^53 and past int64, float16 / float32, subnormals, and a
    fraction against an integer column compare exactly, with and without
    row-group statistics."""
    import numpy as np
    import pyarrow as pa
    import pyarrow.parquet as pq
    b = 2**53
    i = [b - 1, b, b + 1, b + 2, -b - 1, -b, 0, 5, 6, 2**63 - 1, -2**63, None]
    u = [2**63 - 1, 2**63, 2**63 + 1, 2**64 - 1, 2**64 - 2, 0, 1, b, b + 1, 7, 8, None]
    d = [0.1, 5e-324, 1e-310, 0.0, -0.0, float("nan"), float("inf"), 1.5, float(b), 2.0**63, -1e300, None]
    h = [0.1, 1.5, 2.0, 65504.0, float("nan"), 0.0, 6e-8, 0.333, -2.0, 7.0, 8.0, None]
    n = len(i)
    t = pa.table({
        "i": pa.array(i, pa.int64()), "u": pa.array(u, pa.uint64()), "d": pa.array(d, pa.float64()),
        "h": pa.array([None if v is None else np.float16(v) for v in h], pa.float16()),
        "f": pa.array(d[:3] + [0.2, 0.3, 1.5, 7.0, 8.0, 9.0, -1.0, 16777217.0, None], pa.float32()),
        "row": pa.array(range(n), pa.int64())})
    cols = {"i": i, "u": u, "d": d, "h": [None if v is None else float(np.float16(v)) for v in h],
            "f": t.column("f").to_pylist()}
    lits = {"i": i + [b + 0.5, 5.5, 2**63, 1e19, -1e19, 5.0], "u": u + [-1, 7.5, 2**64, 1e30, 3.0],
            "d": [v for v in d if v is None or np.isfinite(v)] + [b, b + 1, 2, 2**63 - 1, 1e-320],
            "h": [0.1, 0.333, 2, 65504, 1.5], "f": [0.1, 0.2, 7, 16777217, 1.5]}
    as_cell = {"h": lambda v: float(np.float16(v)), "f": lambda v: float(np.float32(v))}
    pq.write_table(t, path("x.parquet"), row_group_size=3)
    ok("--arrow", path("x.arrow"), path("x.parquet"))
    for c, vals in cols.items():
        for v in lits[c]:
            if v is None:
                continue
            w = as_cell.get(c, lambda x: x)(v)
            for op, f in OPS.items():
                want = [str(k) for k, x in enumerate(vals) if x is not None and f(x, w)]
                for file in ("x.parquet", "x.arrow"):
                    expr = "%s %s %r" % (c, op, v)
                    same(ok("--tsv", "--no-header", "--select", "row", "--filter", expr, path(file)).split(),
                         want, file + " " + expr)
            keep = [str(k) for k, x in enumerate(vals) if x is not None and x == w]
            drop = [str(k) for k, x in enumerate(vals) if x is not None and x != w]
            for word, want in (("in", keep), ("not in", drop)):
                expr = "%s %s (%r)" % (c, word, v)
                same(ok("--tsv", "--no-header", "--select", "row", "--filter", expr, path("x.parquet")).split(),
                     want, expr)


@case(needs=("pyarrow",))
def filters_refuse_what_cannot_match(rng):
    """A literal that is not wholly a value of the column's type, an operator
    the type has no answer for and an unfinished condition are errors."""
    import datetime
    import pyarrow as pa
    import pyarrow.parquet as pq
    t = pa.table({"i": [2024, 1], "s": ["chr1", "7"], "d": [datetime.date(2024, 5, 1), datetime.date(2023, 5, 1)],
                  "b": [True, False], "l": [[1], [2]], "st": [{"a": 1}, {"a": 2}],
                  "none": pa.array([None, None], pa.null()), "f": [0.5, 1.5],
                  "bin": pa.array([b"chr1", b"\xff"], pa.binary()),
                  "t": pa.array([1, 2], pa.time32("ms"))})
    pq.write_table(t, path("r.parquet"))
    with open(path("ids.txt"), "w") as f:
        f.write("id\n1\n")
    good = {"i == 1": 1, "i > 1.5": 1, "i == +1": 1, "s == 7": 1, 's == "chr1"': 1, "d > 2024-01-01": 1,
            'd > "2024-01-01"': 1, "d in (2024-05-01)": 1, "d > 19700": 1,  "b == true": 1, "b in (false, true)": 2,
            "l is not null": 2, "none is null": 2, "none > 5": 0, 'none contains "x"': 0, "f < 1": 1,
            'bin == "chr1"': 1, 'bin startswith "chr"': 1, "t > 1": 1, "i in @" + path("ids.txt"): 1,
            "i == 1 OR s ~ chr": 2, "f > 1e-400": 2}
    for e, n in good.items():
        assert ok("--count", "--filter", e, path("r.parquet")).strip() == str(n), e
    bad = ["i == 1x", "i > 2024-01-01", "i == 0x10", "f > 1.5abc", "f > 1.2.3", "f == nan", "i == 1 OR",
           "i == 1 AND", 'i contains "1"', 'f ~ "1"', "d > 2024.5", 'd > "2024"', 'd > "yesterday"', "b == 1", "b > maybe",
           "l == 1", 'st == "x"', "l in (1)", 'l contains "x"', "i in (1, two)", "d in (x)", "b in (1)",
           "s == chr1", "s > 5", 't > "noon"', "f > 1e400"]
    for e in bad:
        rc, out, err = run("--count", "--filter", e, path("r.parquet"))
        assert rc == 1 and not out and "--filter" in err, "%s: exit %d %r %r" % (e, rc, out, err)


@case(needs=("pyarrow",))
def sorts_as_python(rng):
    import pyarrow.parquet as pq
    t = random_table(rng, 2000)
    pq.write_table(t, path("s.parquet"), row_group_size=300)
    rows = t.to_pylist()
    for col in ("i", "big", "f", "s"):
        for desc in (False, True):
            have = [r for r in rows if r[col] is not None]
            key = (lambda r: r[col].encode()) if col == "s" else (lambda r: r[col])
            want = [str(r["row"]) for r in sorted(have, key=key, reverse=desc)]
            if desc:            # stable: equal keys stay in file order
                want = []
                for k in sorted({key(r) for r in have}, reverse=True):
                    want += [str(r["row"]) for r in have if key(r) == k]
            want += [str(r["row"]) for r in rows if r[col] is None]
            arg = col + (":desc" if desc else "")
            same(ok("--tsv", "--no-header", "--select", "row", "--sort", arg, path("s.parquet")).split(), want,
                 "--sort " + arg)


@case(needs=("pyarrow",))
def sorts_every_type(rng):
    """Integers past 2^53, uint64 past int64, NaN, decimals, categoricals of
    numbers, times: ordered by value, stable, NaN then nulls last."""
    import decimal
    import numpy as np
    import pyarrow as pa
    import pyarrow.parquet as pq
    n = 600
    pick = lambda vals: [rng.choice(vals + [None]) for _ in range(n)]
    b = 2**60
    nan = float("nan")
    D = decimal.Decimal
    big = D("12345678901234567890.12")
    cols = {
        "i": pa.array(pick([b, b + 1, b + 2, -b, 0]), pa.int64()),
        "u": pa.array(pick([2**64 - 1, 2**64 - 2, 2**63, 5]), pa.uint64()),
        "d": pa.array(pick([1.5, nan, -2.0, float("inf"), float("-inf"), 0.0])),
        "h": pa.array([None if v is None else np.float16(v) for v in pick([1.5, nan, -2.0, 0.25])], pa.float16()),
        "dec": pa.array(pick([big, big + D("0.01"), D("-1.00")]), pa.decimal128(30, 2)),
        "cat": pa.array(pick([10, 9, 100, -5]), pa.int64()).dictionary_encode(),
        "catf": pa.array(pick([10.0, 9.5, nan, -5.0])).dictionary_encode(),
        "ts": pa.array(pick([1700000000000000001, 1700000000000000002, 5]), pa.timestamp("ns")),
        "bl": pa.array(pick([True, False])),
        "bin": pa.array(pick([b"b", b"a", b"\xff"]), pa.binary()),
    }
    t = pa.table({**cols, "row": pa.array(range(n), pa.int64())})
    with pa.OSFile(path("st.arrow"), "wb") as f, pa.ipc.new_file(f, t.schema) as w:
        for part in t.combine_chunks().to_batches(max_chunksize=97):
            w.write_batch(part)
    for c, a in cols.items():
        vals = a.cast(pa.int64()).to_pylist() if c == "ts" else a.to_pylist()
        isnan = lambda v: isinstance(v, (float, np.floating)) and v != v
        for desc in (False, True):
            real = [k for k in range(n) if vals[k] is not None and not isnan(vals[k])]
            real.sort(key=lambda k: vals[k], reverse=desc)      # reverse keeps ties in order
            want = real + [k for k in range(n) if vals[k] is not None and isnan(vals[k])]
            want += [k for k in range(n) if vals[k] is None]
            arg = c + (":desc" if desc else "")
            same(ok("--tsv", "--no-header", "--select", "row", "--sort", arg, path("st.arrow")).split(),
                 [str(k) for k in want], "--sort " + arg)


@case(needs=("pyarrow",))
def exports_round_trip(rng):
    import pyarrow.feather as feather
    import pyarrow.parquet as pq
    t = random_table(rng, 1000)
    pq.write_table(t, path("e.parquet"))
    ok("--parquet", path("e2.parquet"), path("e.parquet"))
    assert pq.read_table(path("e2.parquet")).to_pydict() == t.to_pydict(), "--parquet"
    ok("--arrow", path("e2.arrow"), path("e.parquet"))
    assert feather.read_table(path("e2.arrow")).to_pydict() == t.to_pydict(), "--arrow"
    got = rows_of(ok("--csv", "--no-header", "--select", "f,s", path("e.parquet")), ",")
    want = [[v for v in (r["f"], r["s"])] for r in t.to_pylist()]
    for g, w in zip(got, want):
        assert (float(g[0]) if g[0] else None) == w[0], (g, w)


def available(need):
    if need == "pyarrow":
        try:
            import pyarrow  # noqa: F401
            return True
        except ImportError:
            return False
    return shutil.which(need) is not None


def main():
    failed = passed = 0
    for f, needs in CASES:
        missing = [n for n in needs if not available(n)]
        if missing:
            print("  skip  %s (needs: %s)" % (f.__name__, " ".join(missing)))
            continue
        try:
            f(random.Random("%s-%d" % (f.__name__, SEED)))
            passed += 1
        except Exception as e:  # noqa: BLE001 - every case reports, then the next runs
            failed += 1
            print("  FAIL  %s (seed %d): %s: %s" % (f.__name__, SEED, type(e).__name__, str(e)[:600]))
    print("oracle: %d cases passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
