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
                    lambda i: ["r" + q(), "chr1", str(i + 1), "chr2", str(i + 7), "+", "-"], 0),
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
def nested_filters_as_python(rng):
    """AND, OR, NOT and parentheses at random over plain, list, decimal and
    date columns, values and other columns: SQL's three-valued logic, where a
    null matches neither a condition nor its `not`."""
    import datetime
    import decimal
    import pyarrow as pa
    import pyarrow.parquet as pq
    n = 1500
    maybe = lambda v: None if rng.random() < 0.08 else v
    day = lambda: datetime.date(2024, 1, 1) + datetime.timedelta(days=rng.randint(0, 40))
    ints = lambda: [maybe(rng.randint(-5, 5)) for _ in range(rng.randint(0, 3))]
    t = pa.table({
        "i": pa.array([maybe(rng.randint(-5, 5)) for _ in range(n)], pa.int32()),
        "u": pa.array([maybe(rng.choice([0, 1, 3, 2**63, 2**64 - 1])) for _ in range(n)], pa.uint64()),
        "f": pa.array([maybe(rng.choice([0.5, 1.0, -3.0, 2.25, float("nan")])) for _ in range(n)], pa.float64()),
        "s": pa.array([maybe(rng.choice(["a", "b", "", "or", ") and ("])) for _ in range(n)]),
        "My s": pa.array([maybe(rng.choice(["a", "b", "c"])) for _ in range(n)]).dictionary_encode(),
        "d2": pa.array([maybe(decimal.Decimal(rng.randint(-20, 20)) / 4) for _ in range(n)], pa.decimal128(9, 2)),
        "d4": pa.array([maybe(decimal.Decimal(rng.randint(-20, 20)) / 8) for _ in range(n)], pa.decimal128(20, 4)),
        "day": pa.array([maybe(day()) for _ in range(n)], pa.date32()),
        "ts": pa.array([maybe(datetime.datetime.combine(day(), datetime.time())) for _ in range(n)], pa.timestamp("us")),
        "li": pa.array([maybe(ints()) for _ in range(n)], pa.list_(pa.int64())),
        "lf": pa.array([maybe([None if v is None else v / 2 for v in ints()]) for _ in range(n)], pa.large_list(pa.float32())),
        "row": pa.array(range(n), pa.int64()),
    })
    pq.write_table(t, path("n.parquet"), row_group_size=200)
    ok("--arrow", path("n.arrow"), path("n.parquet"))
    rows = t.to_pylist()
    for r in rows:
        r["day"] = r["day"] and datetime.datetime.combine(r["day"], datetime.time())
        for c in ("d2", "d4"):                         # quarters and eighths: exact
            r[c] = None if r[c] is None else float(r[c])
    kinds = [["i", "u", "f", "d2", "d4", "li", "lf"], ["s", "My s"], ["day", "ts"]]
    name = lambda c: "`%s`" % c if " " in c else c
    values = lambda r, c: [v for v in (r[c] if isinstance(r[c], list) else [r[c]]) if v is not None]

    def atom():
        cols = rng.choice(kinds)
        c, what = rng.choice(cols), rng.random()
        if what < 0.1:
            null = rng.random() < 0.5
            return "%s is %snull" % (name(c), "" if null else "not "), lambda r: (r[c] is None) == null
        if what < 0.45:
            other, op = rng.choice(cols), rng.choice(list(OPS))
            def pairs(r):
                hits = [OPS[op](a, b) for a in values(r, c) for b in values(r, other)]
                return any(hits) if hits else None
            return "%s %s %s" % (name(c), op, name(other)), pairs
        def pick():
            while True:
                v = values(rng.choice(rows), c)
                if v and v[0] == v[0]:
                    return v[0]
        text = lambda v: '"%s"' % v if isinstance(v, (str, datetime.datetime)) else str(v)
        if what < 0.6:
            members, no = [pick() for _ in range(3)], rng.random() < 0.5
            def member(r):
                hits = [(v in members) != no for v in values(r, c)]
                return any(hits) if hits else None
            return "%s %sin (%s)" % (name(c), "not " if no else "", ", ".join(map(text, members))), member
        op, lit = rng.choice(list(OPS)), pick()
        def one(r):
            hits = [OPS[op](v, lit) for v in values(r, c)]
            return any(hits) if hits else None
        return "%s %s %s" % (name(c), op, text(lit)), one

    def tree(depth):
        what = rng.random()
        if depth == 0 or what < 0.25:
            return atom()
        if what < 0.45:
            x, f = tree(depth - 1)
            return "not (%s)" % x, lambda r: None if f(r) is None else not f(r)
        word = "and" if what < 0.72 else "or"
        parts = [tree(depth - 1) for _ in range(rng.randint(2, 3))]
        def joined(r):
            got = [f(r) for _, f in parts]
            if (word == "or") in got:                  # one decides
                return word == "or"
            return None if None in got else word == "and"
        return (" %s " % rng.choice([word, word.upper()])).join("(%s)" % x for x, _ in parts), joined

    for _ in range(120):
        expr, f = tree(rng.randint(1, 3))
        want = [str(r["row"]) for r in rows if f(r) is True]
        file = path(rng.choice(["n.parquet", "n.arrow"]))
        same(ok("--tsv", "--no-header", "--select", "row", "--filter", expr, file).split(), want, expr)


@case(needs=("bcftools",))
def info_lists_as_bcftools(rng):
    """A comparison of a multi-value INFO field holds when any value's does."""
    lines = ["##fileformat=VCFv4.2", "##contig=<ID=chr1>",
             '##INFO=<ID=AF,Number=A,Type=Float,Description="x">',
             '##INFO=<ID=AC,Number=A,Type=Integer,Description="x">',
             '##INFO=<ID=RC,Number=R,Type=Integer,Description="x">',
             '##INFO=<ID=AN,Number=1,Type=Integer,Description="x">',
             "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO"]
    for i in range(400):
        k = rng.randint(1, 3)
        info = ["AN=%d" % rng.randint(1, 9)]
        if rng.random() < 0.9:
            info.append("AF=" + ",".join("%g" % rng.choice([0.5, 0.25, 0.125, 0.75, 1]) for _ in range(k)))
        if rng.random() < 0.9:
            info.append("AC=" + ",".join(str(rng.randint(0, 9)) for _ in range(k)))
        if rng.random() < 0.9:
            info.append("RC=" + ",".join(str(rng.randint(0, 9)) for _ in range(k + 1)))
        lines.append("chr1\t%d\t.\tA\t%s\t.\t.\t%s" % (i + 1, ",".join("CGT"[:k]), ";".join(info)))
    with open(path("i.vcf"), "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    for _ in range(40):
        c, op = rng.choice(["AF", "AC", "RC", "AN"]), rng.choice(list(OPS))
        v = rng.choice([0.5, 0.25, 0.75]) if c == "AF" else rng.randint(0, 9)
        c2, op2, v2 = rng.choice(["AC", "RC"]), rng.choice(list(OPS)), rng.randint(0, 9)
        word = rng.choice(["and", "or"])
        vv = "(%s %s %s %s %s %s %s) and POS > 20" % (c, op, v, word, c2, op2, v2)
        # bcftools takes an absent field as different from every value.
        test = lambda c, op, v: "(INFO/%s%s%s%s)" % (c, op, v, ' && INFO/%s!="."' % c if op == "!=" else "")
        bcf = "(%s %s %s) && POS>20" % (test(c, op, v), "&&" if word == "and" else "||", test(c2, op2, v2))
        out = subprocess.run(["bcftools", "query", "-i", bcf, "-f", "%POS\n", path("i.vcf")],
                             capture_output=True, text=True, check=True).stdout.split()
        got = ok("--expand", "INFO", "--tsv", "--no-header", "--select", "POS", "--filter", vv, path("i.vcf")).split()
        same(got, out, vv)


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
            "i == 1 OR s ~ chr": 2, "f > 1e-400": 2,
            "l == 1": 1, "l in (1, 2)": 2, "i > f": 1, "f < `i` and not (i == 1)": 1, "s == s": 2, "none == i": 0}
    for e, n in good.items():
        assert ok("--count", "--filter", e, path("r.parquet")).strip() == str(n), e
    bad = ["i == 1x", "i > 2024-01-01", "i == 0x10", "f > 1.5abc", "f > 1.2.3", "f == nan", "i == 1 OR",
           "i == 1 AND", 'i contains "1"', 'f ~ "1"', "d > 2024.5", 'd > "2024"', 'd > "yesterday"', "b == 1", "b > maybe",
           "l == x", 'st == "x"', "l in (y)", 'l contains "x"', "i in (1, two)", "d in (x)", "b in (1)",
           "s == chr1", "s > 5", 't > "noon"', "f > 1e400",
           "s == i", "d == t", "st == st", "i == `no`", "(i == 1", "i == 1)", "not", "()", "i == 1 and not", 's == "chr1',
           "(" * 5000 + "i == 1" + ")" * 5000,
           " and ".join("(i == %d or f > %d)" % (k, k) for k in range(12))]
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


@case()
def select_means_the_same_when_sorted(rng):
    """Positions, ranges, exclusions and type classes in --select name the
    file's columns, with --sort as without."""
    names = ["c%d" % i for i in range(8)]
    rows = [[str(rng.randint(0, 9)) if c % 2 else "t%d" % rng.randint(0, 99) for c in range(8)] for _ in range(60)]
    with open(path("sel.tsv"), "w") as f:
        f.writelines("\t".join(r) + "\n" for r in [names] + rows)
    for spec in ("2-3", "5-", "!c0", "!2-4", "@numeric", "c6,1-2"):
        head = ok("--tsv", "--select", spec, "-n", "1", path("sel.tsv")).splitlines()[0].split("\t")
        key = rng.randrange(8)
        kv = (lambda r: int(r[key])) if key % 2 else (lambda r: r[key])
        want = [head] + [[r[names.index(c)] for c in head] for r in sorted(rows, key=kv)]
        same(rows_of(ok("--tsv", "--sort", names[key], "--select", spec, path("sel.tsv"))), want,
             "--select %s --sort %s" % (spec, names[key]))


@case(needs=("pyarrow",))
def first_and_last_rows(rng):
    """--sort with -n and --tail give the ends of the whole result, from a
    file read once (CSV in several batches) and one read anywhere (Parquet)."""
    import pyarrow.parquet as pq
    t = random_table(rng, 3000)
    pq.write_table(t, path("ends.parquet"), row_group_size=rng.choice([70, 400, 5000]))
    n = 90000
    with open(path("ends.csv"), "w") as f:
        f.write("k,s,row,pad\n")
        f.writelines("%d,%s,%d,%s\n" % (rng.randint(0, 50), rng.choice("abc"), i, "p" * 400) for i in range(n))
    runs = [("ends.parquet", ["--sort", "s", "--sort", "i:desc", "--select", "row,f"]),
            ("ends.parquet", ["--sort", "f:desc", "--filter", "i > 0"]),
            ("ends.parquet", ["--sort", "s"]),
            ("ends.csv", ["--sort", "k", "--select", "2-3"]),
            ("ends.csv", ["--sort", "s:desc", "--sort", "k", "--select", "row", "--filter", "k > 25"])]
    for name, args in runs:
        whole = ok("--tsv", "--no-header", *args, path(name)).splitlines()
        for k in (1, 40, 2500, 10**6):
            same(ok("--tsv", "--no-header", *args, "-n", str(k), path(name)).splitlines(), whole[:k],
                 "%s -n %d %s" % (name, k, args))
    for name in ("ends.parquet", "ends.csv"):
        for args in ([], ["--filter", "row != 5"]):
            whole = ok("--tsv", "--no-header", "--select", "row", *args, path(name)).splitlines()
            for k in (1, 300, 41000):
                for cap in ("1", "2", "64"):
                    same(ok("--tsv", "--no-header", "--select", "row", *args, "--tail", str(k), path(name),
                            env={"VV_STREAM_BATCH_CAP": cap}).splitlines(), whole[-k:],
                         "%s --tail %d cap %s %s" % (name, k, cap, args))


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


def write_zarr2(root, arrays, groups):
    """An uncompressed Zarr v2 directory: arrays {path: ndarray}, groups
    {path: attributes}."""
    import json
    for g, attrs in groups.items():
        d = os.path.join(root, g)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, ".zgroup"), "w") as f:
            json.dump({"zarr_format": 2}, f)
        with open(os.path.join(d, ".zattrs"), "w") as f:
            json.dump(attrs, f)
    for p, a in arrays.items():
        d = os.path.join(root, p)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, ".zarray"), "w") as f:
            json.dump({"zarr_format": 2, "shape": a.shape, "chunks": a.shape, "dtype": a.dtype.str,
                       "compressor": None, "fill_value": 0, "order": "C", "filters": None}, f)
        with open(os.path.join(d, ".".join("0" * a.ndim)), "wb") as f:
            f.write(a.tobytes())


@case(needs=("h5py", "numpy"))
def anndata_masked_and_uint64(rng):
    """obs columns stored as values + mask (nullable integers, booleans), and
    uint64 columns and matrices past int64, from HDF5 and from Zarr."""
    import h5py
    import numpy as np
    n = 1300
    mask = {c: np.array([rng.random() < 0.3 for _ in range(n)]) for c in ("i", "u8", "b")}
    vals = {"i": np.arange(n, dtype="i8") * 3 - 9, "u8": np.arange(n).astype("u1"),
            "b": np.arange(n) % 2 == 0}
    big = np.arange(n, dtype="u8") + np.uint64(2**63)
    ids = np.array(["c%d" % i for i in range(n)], dtype="S8")
    grid = np.stack([big, np.arange(n, dtype="u8")], axis=1)
    kinds = {"i": "nullable-integer", "u8": "nullable-integer", "b": "nullable-boolean"}
    with h5py.File(path("m.h5ad"), "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f["X"] = np.zeros((n, 1), "f4")
        obs = f.create_group("obs")
        obs.attrs.update({"encoding-type": "dataframe", "_index": "_index"})
        obs["_index"] = ids
        for c in vals:
            g = obs.create_group(c)
            g.attrs["encoding-type"] = kinds[c]
            g["values"], g["mask"] = vals[c], mask[c]
        obs["big"] = big
        obs.create_group("odd").attrs["encoding-type"] = "awkward"
        f["var/_index"] = np.array([b"g0"])
        f["obsm/U"] = grid
    groups = {"": {"encoding-type": "anndata"}, "var": {"_index": "_index"}, "obsm": {},
              "obs": {"encoding-type": "dataframe", "_index": "_index"},
              **{"obs/" + c: {"encoding-type": kinds[c]} for c in vals}}
    arrays = {"X": np.zeros((n, 1), "f4"), "obs/_index": ids, "obs/big": big, "obsm/U": grid,
              "var/_index": np.array([b"g0"])}
    for c in vals:
        arrays["obs/" + c + "/values"], arrays["obs/" + c + "/mask"] = vals[c], mask[c]
    write_zarr2(path("m.zarr"), arrays, groups)
    text = lambda c, k: "" if mask[c][k] else str(vals[c][k]).lower()
    want = [[text(c, k) for c in ("i", "u8", "b")] + [str(big[k])] for k in range(n)]
    for f in ("m.h5ad", "m.zarr"):
        got = ok("--tab", "obs", "--tsv", "--no-header", "--select", "i,u8,b,big", path(f))
        same([r.split("\t") for r in got.splitlines()], want, f + " obs")
        got = ok("--tab", "obsm[U]", "--tsv", "--no-header", "--select", "U1,U2", path(f))
        same([r.split("\t") for r in got.splitlines()], [[str(v) for v in r] for r in grid], f + " obsm")
        same(ok("--tab", "obs", "--count", "--filter", "i is null", path(f)).strip(), str(mask["i"].sum()), f)
    _rc, _out, err = run("--tab", "obs", "--list-columns", path("m.h5ad"))
    assert "obs/odd" in err and "awkward" in err, "no note on the column left out: %r" % err


@case(needs=("h5py", "numpy"))
def hdf5_records_as_columns(rng):
    """A compound dataset is a table, one column per field; what vv cannot
    read is an error, or a note where other columns are left."""
    import json
    import h5py
    import numpy as np
    n = 9000                                      # past one block of rows
    rec = np.zeros(n, dtype=[("id", "i4"), ("u", "u8"), ("x", "f4"), ("name", "S6"), ("vs", h5py.string_dtype()),
                             ("ok", "?"), ("pos", "f8", (2,)), ("in", [("a", "i2"), ("b", "f8")])])
    rec["id"] = [rng.randrange(-10**9, 10**9) for _ in range(n)]
    rec["u"] = np.arange(n, dtype="u8") + np.uint64(2**63)
    rec["x"] = [rng.randrange(100) / 4 for _ in range(n)]
    rec["name"] = [b"n%d" % rng.randrange(1000) for _ in range(n)]
    rec["vs"] = ["v\u00e9%d" % rng.randrange(10**6) for _ in range(n)]
    rec["ok"] = [rng.random() < 0.5 for _ in range(n)]
    rec["pos"] = np.arange(2 * n).reshape(n, 2) / 2
    rec["in"]["a"], rec["in"]["b"] = np.arange(n) % 30000, np.arange(n) / 8
    blob = np.array([b"\1\2"] * 3, dtype="V2")
    with h5py.File(path("rec.h5"), "w") as f:
        f["plain"] = rec
        f.create_dataset("packed", data=rec, chunks=(1000,), compression="gzip")
        f["z"] = np.array([1 + 2j, 3 - 1j])
        f["blob"] = blob
        f["mixed"] = np.array([(1, b"\1\2")], dtype=[("n", "i4"), ("raw", "V2")])
    num = lambda v: repr(float(v))[:-2] if float(v).is_integer() else repr(float(v))
    want = [[str(r["id"]), str(r["u"]), num(r["x"]), r["name"].decode(), r["vs"], str(bool(r["ok"])).lower(),
             str(r["in"]["a"]), num(r["in"]["b"])] for r in rec]
    for tab in ("/plain", "/packed"):
        got = ok("--tab", tab, "--tsv", "--no-header", "--select", "id,u,x,name,vs,ok,in.a,in.b", path("rec.h5"))
        same([r.split("\t") for r in got.splitlines()], want, tab)
        got = ok("--tab", tab, "--json", "--select", "pos", path("rec.h5"))
        same([r["pos"] for r in json.loads(got)], rec["pos"].tolist(), tab + " pos")
    same(ok("--tab", "/z", "--tsv", path("rec.h5")), "r\ti\n1\t2\n3\t-1\n", "complex")
    rc, out, err = run("--tab", "/blob", "--tsv", path("rec.h5"))
    assert rc == 1 and "opaque" in err and "?" not in out, "opaque: exit %d %r %r" % (rc, out, err)
    rc, out, err = run("--tab", "/mixed", "--tsv", path("rec.h5"))
    assert rc == 0 and out == "n\n1\n" and "/mixed.raw" in err, "mixed: exit %d %r %r" % (rc, out, err)


@case(needs=("h5py", "numpy"))
def anndata_order_and_repeats(rng):
    """obs columns come in the data frame's order, in HDF5 and Zarr, and the
    entries a sparse matrix stores twice add up."""
    import h5py
    import numpy as np
    order = ["zeta", "alpha", "mid", "beta"]
    rng.shuffle(order)
    ids = np.array([b"c0", b"c1", b"c2"])
    with h5py.File(path("o.h5ad"), "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f["var/_index"] = np.array([b"g%d" % i for i in range(4)])
        obs = f.create_group("obs")
        obs.attrs.update({"encoding-type": "dataframe", "_index": "_index"})
        obs.attrs["column-order"] = np.array(order, dtype=object)
        obs["_index"] = ids
        for i, c in enumerate(order):
            obs[c] = np.arange(3) + i
        cells = [(rng.randrange(3), rng.randrange(4), rng.randrange(1, 9)) for _ in range(30)]
        want = np.zeros((3, 4), int)
        for r, c, v in cells:
            want[r, c] += v
        for name, major, n in (("X", 0, 3), ("layers/csc", 1, 4)):
            by = sorted(cells, key=lambda e: e[major])
            g = f.create_group(name)
            g.attrs.update({"encoding-type": "csr_matrix" if major == 0 else "csc_matrix", "shape": [3, 4]})
            g["indptr"] = np.searchsorted([e[major] for e in by], np.arange(n + 1))
            g["indices"], g["data"] = [e[1 - major] for e in by], np.array([e[2] for e in by], "f4")
    write_zarr2(path("o.zarr"), {"X": np.zeros((3, 1), "f4"), "var/_index": np.array([b"g0"]), "obs/_index": ids,
                                 **{"obs/" + c: np.arange(3) for c in order}},
                {"": {"encoding-type": "anndata"}, "var": {"_index": "_index"},
                 "obs": {"encoding-type": "dataframe", "_index": "_index", "column-order": order}})
    for f in ("o.h5ad", "o.zarr"):
        same(ok("--tab", "obs", "--list-columns", path(f)).split(), ["_index"] + order, f)
    for tab, env in (("X", {}), ("layers[csc]", {}), ("layers[csc]", {"VV_CSC_CACHE_BYTES": "1"})):
        got = ok("--tab", tab, "--tsv", "--no-header", "--select", "g0,g1,g2,g3", path("o.h5ad"), env=env)
        same([r.split("\t") for r in got.splitlines()], [[str(v) for v in r] for r in want], tab)


@case(needs=("h5py", "numpy"))
def loom_sees_every_cell(rng):
    """Comparisons and counts of a Loom cells tab use every row, not the
    1,000 a preview holds."""
    import h5py
    import numpy as np
    n = 1500
    for name in ("a", "b"):
        with h5py.File(path(name + ".loom"), "w") as f:
            f["matrix"] = np.zeros((2, n), "f4")
            v = np.arange(n) % 1400
            v[-1] += name == "b"
            f["col_attrs/CellID"] = np.array(["c%d" % i for i in range(n)], "S8")
            f["col_attrs/score"] = v
            f["col_attrs/UMAP"] = np.arange(2 * n).reshape(n, 2)
            f["row_attrs/Gene"] = np.array([b"g0", b"g1"])
            for g in ("layers", "col_graphs", "row_graphs"):
                f.create_group(g)
    rc, out, _err = run("--diff", "--tab", "cells", path("a.loom"), path("b.loom"))
    assert rc == 1 and "1 of 1500" in out, "--diff: exit %d %r" % (rc, out[:200])
    got = ok("--tab", "cells", "--distinct", "--select", "score", "--tsv", "--no-header", path("a.loom"))
    same(len(got.splitlines()), 1400, "--distinct")
    same(len(ok("--tab", "cells", "--tsv", "--no-header", "-n", "0", path("a.loom")).splitlines()), n, "-n 0")
    same(ok("--tab", "cells", "--count", "-n", "5", path("a.loom")).strip(), str(n), "--count -n 5")
    got = ok("--tab", "cells", "--tsv", "--no-header", "--select", "UMAP.1,UMAP.2", path("a.loom"))
    same(got.split(), [str(v) for v in range(2 * n)], "a two-column attribute")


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


@case(needs=("sqlite3",))
def sqlite_values_as_stored(rng):
    """Columns hold what was stored, whatever type they were declared with."""
    import sqlite3
    db = path("t.sqlite")
    c = sqlite3.connect(db)
    c.execute("CREATE TABLE t(i INTEGER, x INT, n NUMERIC, d DATE, u, big DECIMAL, z TEXT)")
    c.executemany("INSERT INTO t VALUES (?,?,?,?,?,?,?)", [
        (1, "abc", 2, "2024-01-02", "a", 9007199254740993, "p"), (2, 1.25, 2.5, None, "b", 0.5, "q"),
        (3, 7, 9, "2024-01-03", None, None, "007")])
    generated = sqlite3.sqlite_version_info >= (3, 31)
    if generated:
        c.execute("CREATE TABLE g(i INTEGER, twice INT GENERATED ALWAYS AS (i * 2), z TEXT)")
        c.execute("INSERT INTO g(i, z) VALUES (4, 'end')")
    c.execute("CREATE TABLE late(v INTEGER)")
    c.executemany("INSERT INTO late VALUES (?)", [(k,) for k in range(100001)] + [("text",)])
    c.commit()
    c.close()
    same(rows_of(ok("--tab", "t", "--tsv", "--no-header", db)),
         [["1", "abc", "2", "2024-01-02", "a", "9007199254740993", "p"],
          ["2", "1.25", "2.5", "", "b", "0.5", "q"], ["3", "7", "9", "2024-01-03", "", "", "007"]], "table t")
    same(ok("--tab", "t", "--filter", "n > 2 AND i < 3", "--count", db).strip(), "1", "a NUMERIC column is a number")
    if generated:
        same(rows_of(ok("--tab", "g", "--tsv", db)), [["i", "twice", "z"], ["4", "8", "end"]], "generated column")
    rc, _out, err = run("--tab", "late", "--tsv", db)
    assert rc == 1 and "row 100002" in err and "'text'" in err, "late text: exit %d %r" % (rc, err)
    same(ok("--tab", "late", "--count", db).strip(), "100002", "--count")


@case(needs=("samtools",))
def pileup_indels_match_samtools(rng):
    """Insertions beside deletions, pads and skips, both strands."""
    import re
    cigars = ["10M2D3I10M", "10M3I2D10M", "10M3I10M", "10M2D10M", "5S10M2I3D5M4S", "10M1P2I10M", "10M2I1P1I10M",
              "8M2D8M2I2D6M", "10M3N10M", "20M"]
    reads = []
    for i in range(120):
        c = rng.choice(cigars)
        n = sum(int(k) for k, op in re.findall(r"(\d+)([MIDNSP])", c) if op in "MIS")
        reads.append((rng.randint(1, 200), i, "\t".join(
            ["r%d" % i, str(rng.choice([0, 16])), "1", "%d", "60", c, "*", "0", "0",
             "".join(rng.choice("ACGT") for _ in range(n)), "I" * n])))
    reads.sort()
    with open(path("i.sam"), "w") as f:
        f.write("@HD\tVN:1.6\tSO:coordinate\n@SQ\tSN:1\tLN:300\n")
        f.writelines(line % pos + "\n" for pos, _i, line in reads)
    with open(path("i.fa"), "w") as f:
        f.write(">1\n" + "".join(rng.choice("ACGT") for _ in range(300)) + "\n")
    subprocess.run(["samtools", "view", "-b", "-o", path("i.bam"), path("i.sam")], check=True)
    subprocess.run(["samtools", "index", path("i.bam")], check=True)
    subprocess.run(["samtools", "faidx", path("i.fa")], check=True)
    for ref in ([], ["-f", path("i.fa")]):
        want = subprocess.run(["samtools", "mpileup", "-B", "-Q", "0", *ref, path("i.bam")], check=True,
                              capture_output=True, text=True).stdout.splitlines()
        got = ok("--pileup", "--min-bq", "0", *ref, "--tsv", "--no-header", path("i.bam")).splitlines()
        same([g.split("\t")[:5] for g in got], [w.split("\t")[:5] for w in want], "mpileup %s" % " ".join(ref))


@case()
def files_without_records(rng):
    """A header and no records is an empty table; so is an empty BED."""
    vcf = "##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO"
    for name, text, cols in (
            ("n.vcf", vcf + "\n", 8), ("ns.vcf", vcf + "\tFORMAT\tS1\n", 10),
            ("n.sam", "@HD\tVN:1.6\n@SQ\tSN:1\tLN:9\n", 11), ("n.gff3", "##gff-version 3\n", 9),
            ("n.gtf", "#!genome-build x\n", 9), ("n.bed", "track name=x\n# none\n", 3), ("e.bed", "", 3),
            ("n.mtx", "%%MatrixMarket matrix coordinate integer general\n3 2 0\n", 3),
            ("p.mtx", "%%MatrixMarket matrix coordinate pattern general\n3 2 0\n", 2)):
        with open(path(name), "w") as f:
            f.write(text)
        got = ok("--tsv", path(name))
        same([len(r) for r in rows_of(got)], [cols], name)
        same(ok("--count", path(name)).strip(), "0", name + " --count")
        ok("-n", "3", path(name))
    with open(path("short.mtx"), "w") as f:
        f.write("%%MatrixMarket matrix coordinate integer general\n3 2 4\n")
    assert run("--tsv", path("short.mtx"))[0] == 1, "a .mtx missing its entries is an error"


@case()
def bed_lines_that_are_no_records(rng):
    """`#`, track and browser lines anywhere in a BED, small and in blocks."""
    notes = ["#mid", "# a comment\twith tab", "track name=b", "track", "browser position chr1:1-2", "track\tx=1"]
    for name, n, pad in (("s.bed", 40, 1), ("l.bed", 9000, 2400)):
        recs = [["track1" if i % 7 == 0 else "chr%d" % (i % 5), str(i), str(i + 9),
                 "n%d" % i + "x" * rng.randint(1, pad)] for i in range(n)]
        with open(path(name), "w") as f:
            f.write("track name=a\n")
            for i, r in enumerate(recs):
                if rng.random() < 0.05:
                    f.write(rng.choice(notes) + "\n")
                f.write("\t".join(r) + "\n")
            f.write("#last")
        for threads in ("1", "4"):
            same(rows_of(ok("-@", threads, "--tsv", "--no-header", path(name))), recs, name + " -@" + threads)
        same(rows_of(ok("--on-bad-row", "skip", "--tsv", "--no-header", path(name))), recs, name + " --on-bad-row")


@case(needs=("pyarrow",))
def parquet_windows_of_any_type(rng):
    """-r on every chromosome / position type, by either chromosome naming."""
    import pyarrow as pa
    import pyarrow.parquet as pq
    n = 3000
    chrom = [1 + i // 1000 for i in range(n)]
    start = [(i % 1000) * 10 + rng.randint(0, 9) for i in range(n)]
    end = [s + rng.randint(1, 40) for s in start]
    names = [str(c) for c in chrom]
    kinds = {
        "int64": (pa.array(chrom, pa.int64()), pa.int64()), "uint8": (pa.array(chrom, pa.uint8()), pa.uint32()),
        "string": (pa.array(["chr" + c for c in names]), pa.int32()),
        "large_string": (pa.array(names, pa.large_string()), pa.uint64()),
        "binary": (pa.array([c.encode() for c in names]), pa.float64()),
        "dictionary": (pa.array(names).dictionary_encode(), pa.float32()),
        "int_dictionary": (pa.array(chrom, pa.int32()).dictionary_encode(), pa.int16()),
    }
    if hasattr(pa, "string_view"):
        kinds["string_view"] = (pa.array(names, pa.string_view()), pa.int32())
    windows = [(rng.randint(1, 4), a, a + rng.randint(1, 3000)) for a in (rng.randint(0, 9000) for _ in range(3))]
    for kind, (c, t) in kinds.items():
        f = path("w_%s.parquet" % kind)
        pq.write_table(pa.table({"chrom": c, "start": pa.array(start, t), "end": pa.array(end, t),
                                 "row": pa.array(range(n))}), f, row_group_size=700)
        for w, a, b in windows:
            want = [str(i) for i in range(n) if chrom[i] == w and start[i] < b and end[i] > a]
            for name in ("%d", "chr%d"):
                got = ok("-r", "%s:%d-%d" % (name % w, a, b), "--select", "row", "--tsv", "--no-header", f)
                same(got.split(), want, "%s %s:%d-%d" % (kind, name % w, a, b))
    pq.write_table(pa.table({"chrom": ["1"] * 3, "start": pa.array([3000000000, 4000000000, 5], pa.uint32()),
                             "end": pa.array([3000000010, 4000000010, 9], pa.uint32())}), path("w_big.parquet"))
    same(ok("-r", "1:2999999999-4100000000", "--count", path("w_big.parquet")).strip(), "2", "uint32 past 2^31")
    pq.write_table(pa.table({"chrom": ["1"], "start": ["a"], "end": ["b"]}), path("w_bad.parquet"))
    rc, _out, err = run("-r", "1:0-9", path("w_bad.parquet"))
    assert rc == 1 and "'start' is string" in err, "text positions: exit %d %r" % (rc, err)


@case()
def windows_from_a_file(rng):
    """--regions-file: compressed, separated by spaces, empty, malformed."""
    import gzip
    recs = [["chr%d" % rng.randint(1, 3), str(p), str(p + 5), "n%d" % p] for p in range(0, 2000, 10)]
    with open(path("r.bed"), "w") as f:
        f.writelines("\t".join(r) + "\n" for r in recs)
    want = [r for r in recs if r[0] == "chr2" and int(r[1]) < 900 and int(r[2]) > 100]

    def ask(text, zipped):
        with (gzip.open(path("w.gz"), "wt") if zipped else open(path("w.gz"), "w")) as f:
            f.write(text)
        return run("--regions-file", path("w.gz"), "--tsv", "--no-header", path("r.bed"))
    for z in (False, True):
        for text, rows in (("chr2\t100\t900\n", want), ("track x\n# c\n\nchr2 100  900 name\r\n", want), ("", []),
                           ("# none\n", []), ("chr2\t100\t100\n", [])):
            rc, out, err = ask(text, z)
            assert rc == 0, (text, rc, err)
            same(rows_of(out), rows, "windows %r" % text)
        for text, line in (("chr2\t1\t9\nchr2\tx\t9\n", 2), ("chr2\t5\n", 1), ("chr2\t9\t5\n", 1), ("chr2\t-5\t9\n", 1)):
            rc, out, err = ask(text, z)
            assert rc == 1 and not out and "line %d:" % line in err, (text, rc, err)
    assert run("-r", "chr2:9-5", path("r.bed"))[0] == 1, "-r with its end before its start"


@case()
def many_samples_and_info_keys(rng):
    """A VCF of 150 samples as struct text and JSON, and --expand INFO."""
    import json
    kinds = {"GT": "String", "DP": "Integer", "GQ": "Float"}
    head = "##fileformat=VCFv4.2\n" + "".join(
        '##FORMAT=<ID=%s,Number=1,Type=%s,Description="d">\n' % kv for kv in kinds.items())
    keys = ["I%d" % k for k in range(40)]
    head += "".join('##INFO=<ID=%s,Number=1,Type=%s,Description="d">\n' % (k, "Integer" if i % 2 else "String")
                    for i, k in enumerate(keys))
    names = ["S%d" % i for i in range(150)]
    recs = []
    for r in range(120):
        fmt = rng.sample(list(kinds), rng.randint(1, 3))
        cells = []
        for _ in names:
            v = {"GT": rng.choice(("0/1", "1|1", "./.")), "DP": rng.choice((".", str(rng.randint(0, 99)))),
                 "GQ": rng.choice((".", "7.5", "99"))}
            cells.append("." if rng.random() < 0.05 else ":".join(v[k] for k in fmt))
        info = [(k, str(rng.randint(0, 999))) for k in rng.sample(keys, rng.randint(1, 30))]
        info += rng.sample(info, 1)[:1] if rng.random() < 0.3 else []
        recs.append((r + 1, info, fmt, cells))
    with open(path("many.vcf"), "w") as f:
        f.write(head + "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\t" + "\t".join(names) + "\n")
        f.writelines("chr1\t%d\t.\tA\tC\t.\t.\t%s\t%s\t%s\n"
                     % (p, ";".join("%s=%s" % kv for kv in info), ":".join(fmt), "\t".join(cells))
                     for p, info, fmt, cells in recs)

    def fields(fmt, cell):
        if cell == ".":
            return None
        d = dict(zip(fmt, cell.split(":")))
        return {k: d.get(k, ".") for k in kinds}
    want_text = [["" if (d := fields(fmt, c)) is None else
                  "{" + ", ".join("%s: %s" % kv for kv in d.items() if kv[1] != ".") + "}" for c in cells]
                 for _, _, fmt, cells in recs]
    got = rows_of(ok("--tsv", "--no-header", "--select", ",".join(names), path("many.vcf"),
                     env={"VV_FORMAT_CHECK": "1"}))
    same(got, want_text, "samples as text")
    num = {"GT": str, "DP": int, "GQ": float}
    want_json = [[None if (d := fields(fmt, c)) is None else
                  {k: None if v == "." else num[k](v) for k, v in d.items()} for c in cells]
                 for _, _, fmt, cells in recs]
    got = json.loads(ok("--json", "--select", ",".join(names), path("many.vcf")))
    same([[r[n] for n in names] for r in got], want_json, "samples as JSON")
    want_info = [[next((v for k2, v in info if k2 == k), "") for k in keys] for _, info, _, _ in recs]
    same(rows_of(ok("--expand", "INFO", "--select", ",".join(keys), "--tsv", "--no-header", path("many.vcf"))),
         want_info, "--expand INFO")


@case()
def headerless_text_is_whole(rng):
    """A CSV without a header past the 16 MiB type sample, with leading zeros."""
    n = 60000
    pad = "x" * 300
    with open(path("nohead.csv"), "w") as f:
        f.writelines("%d,%03d,%s%d\n" % (i, i % 1000, pad, i % 7) for i in range(n))
    got = rows_of(ok("--tsv", "--no-header", "--select", "f0,f1", path("nohead.csv")))
    same(got, [[str(i), "%03d" % (i % 1000)] for i in range(n)], "headerless CSV")
    os.unlink(path("nohead.csv"))


def some_windows(rng, contigs):
    """A -r list and what it means: windows that overlap, touch, hold each
    other or lie apart, on contigs the file has and one it lacks."""
    w = []
    for _ in range(rng.randint(2, 7)):
        a = rng.randint(0, 5000)
        w.append((rng.choice(contigs), a, a + rng.choice((1, 30, 700, 4000))))
    if rng.random() < 0.3:
        w.append((rng.choice(contigs), None, None))
    w.append(("nowhere", 1, 9))
    rng.shuffle(w)

    def text(c, a, b):
        num = (lambda v: "{:,}".format(v)) if rng.random() < 0.3 else str
        c = "{%s}" % c if "," in c or rng.random() < 0.2 else c
        return c if a is None else "%s:%s-%s" % (c, num(a), num(b))
    return ("," if rng.random() < 0.5 else ", ").join(text(*x) for x in w), w


def in_windows(w, contig, start, end):
    return any(c == contig and (a is None or (start < b and end > a)) for c, a, b in w)


@case(needs=("bgzip", "tabix", "pyarrow"))
def a_row_once_in_every_format(rng):
    """Any list of windows gives each overlapping row once, in the file's
    order, from the text, tabix, Parquet and pileup readers alike."""
    import pyarrow as pa
    import pyarrow.parquet as pq
    contigs = ["chr1", "chr2", "HLA-A*01:01:01:01", "odd,name"]
    recs = []
    for c in contigs:
        at = sorted(rng.randint(0, 9000) for _ in range(400))
        recs += [(c, a, a + rng.choice((1, 5, 60, 2500))) for a in at]
    lines = ["%s\t%d\t%d\tr%d\n" % (*r, i) for i, r in enumerate(recs)]
    with open(path("o.bed"), "w") as f:
        f.writelines(lines)
    with open(path("o.bed.gz"), "wb") as f:
        subprocess.run(["bgzip", "-c", path("o.bed")], check=True, stdout=f)
    subprocess.run(["tabix", "-f", "-p", "bed", path("o.bed.gz")], check=True)
    pq.write_table(pa.table({"chrom": [r[0] for r in recs], "start": [r[1] for r in recs],
                             "end": [r[2] for r in recs], "name": ["r%d" % i for i in range(len(recs))]}),
                   path("o.parquet"), row_group_size=150)
    head = "##fileformat=VCFv4.2\n" + "".join("##contig=<ID=%s>\n" % c for c in contigs[:3]) + \
           '##INFO=<ID=END,Number=1,Type=Integer,Description="e">\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n'
    with open(path("o.vcf"), "w") as f:
        f.write(head)
        f.writelines("%s\t%d\tr%d\tN\t<DEL>\t.\t.\tEND=%d\n" % (c, a + 1, i, b)
                     for i, (c, a, b) in enumerate(recs) if c != "odd,name")
    files = ["o.bed", "o.bed.gz", "o.parquet", "o.vcf"]
    if shutil.which("bcftools"):
        subprocess.run(["bcftools", "view", "-Ob", "-o", path("o.bcf"), path("o.vcf")], check=True,
                       stderr=subprocess.DEVNULL)
        subprocess.run(["bcftools", "index", "-f", path("o.bcf")], check=True)
        files.append("o.bcf")
    column = {"o.bed": "f3", "o.bed.gz": "f3", "o.parquet": "name", "o.vcf": "ID", "o.bcf": "ID"}
    head = rows_of(ok("--tsv", "-n", "1", path("o.bed")))[0]
    column["o.bed"] = column["o.bed.gz"] = head[3]
    for _ in range(12):
        spec, w = some_windows(rng, contigs)
        for f in files:
            want = ["r%d" % i for i, r in enumerate(recs) if in_windows(w, *r)
                    and (r[0] != "odd,name" or f in ("o.bed", "o.bed.gz", "o.parquet"))]
            rc, out, err = run("-r", spec, "--select", column[f], "--tsv", "--no-header", path(f))
            assert rc == 0 and "no contig" in err and "nowhere" in err, "%s -r '%s': exit %d %s" % (f, spec, rc, err)
            same(out.split(), want, "%s -r '%s'" % (f, spec))
    assert run("-r", "chr1:5x", path("o.bed"))[0] == 1, "-r chr1:5x"


@case(needs=("samtools",))
def reads_and_pileups_once(rng):
    """BAM -r and --pileup -r over several windows, as `samtools view -M` and
    `samtools mpileup -l` print them."""
    names = ["chr1", "HLA-A*01:01:01:01"]
    out, k = ["@SQ\tSN:%s\tLN:9000\n" % n for n in names], 0
    for n in names:
        for p in sorted(rng.randint(1, 6000) for _ in range(300)):
            k += 1
            out.append("r%d\t0\t%s\t%d\t60\t%s\t*\t0\t0\t%s\t%s\n"
                       % (k, n, p, rng.choice(("20M", "10M900N10M")), "ACGTA" * 4, "I" * 20))
    with open(path("p.sam"), "w") as f:
        f.writelines(out)
    subprocess.run(["samtools", "view", "-b", "--write-index", "-o", path("p.bam") + "##idx##" + path("p.bam.bai"),
                    path("p.sam")], check=True)
    for _ in range(6):
        spec, w = some_windows(rng, names)
        w = [(c, a or 0, 9000 if b is None else min(b, 9000)) for c, a, b in w if c != "nowhere"]
        with open(path("p.bed"), "w") as f:
            f.writelines("%s\t%d\t%d\n" % x for x in w)
        sam = subprocess.run(["samtools", "view", "-M", "-L", path("p.bed"), path("p.bam")], check=True,
                             capture_output=True, text=True).stdout
        same(ok("-r", spec, "--select", "QNAME", "--tsv", "--no-header", path("p.bam")).split(),
             [r[0] for r in rows_of(sam)], "bam -r '%s'" % spec)
        pile = subprocess.run(["samtools", "mpileup", "-l", path("p.bed"), path("p.bam")], check=True,
                              capture_output=True, text=True).stdout
        got = rows_of(ok("--pileup", "-r", spec, "--tsv", "--no-header", path("p.bam")))
        same([r[:2] + r[3:4] for r in got if r[3] != "0"],
             [r[:2] + r[3:4] for r in csv.reader(io.StringIO(pile), delimiter="\t", quoting=csv.QUOTE_NONE)
              if r[3] != "0"], "pileup -r '%s'" % spec)


@case(needs=("bgzip", "tabix"))
def damaged_file_behind_an_index(rng):
    """A block that cannot be read is an error, not the end of the window."""
    with open(path("d.bed"), "w") as f:
        f.writelines("chr1\t%d\t%d\t%s\n" % (i, i + 5, "".join(rng.choice("abcdef") for _ in range(40)))
                     for i in range(20000))
    with open(path("d.bed.gz"), "wb") as f:
        subprocess.run(["bgzip", "-c", path("d.bed")], check=True, stdout=f)
    subprocess.run(["tabix", "-f", "-p", "bed", path("d.bed.gz")], check=True)
    same(ok("-r", "chr1:0-30000", "--count", path("d.bed.gz")).strip(), "20000", "whole")
    data = bytearray(open(path("d.bed.gz"), "rb").read())
    mid = len(data) // 2
    data[mid:mid + 400] = bytes(400)
    with open(path("d.bed.gz"), "wb") as f:
        f.write(data)
    os.utime(path("d.bed.gz.tbi"))
    for mode in ("--tsv", "--count"):
        rc, _out, _err = run("-r", "chr1:0-30000", mode, path("d.bed.gz"))
        assert rc == 1, "%s: exit %d" % (mode, rc)


@case(needs=("pyarrow",))
def answers_are_whole_or_errors(rng):
    """--tail / --sample / --distinct before the reports, exact extremes, a
    lost output, a damaged page and options that cannot be meant."""
    import json
    import pyarrow as pa
    import pyarrow.parquet as pq
    n = 5000
    big = [rng.choice((1, -1)) * (2 ** 53 + rng.randint(0, 10 ** 6)) for _ in range(n)]
    past = [2 ** 63 + rng.randint(0, 10 ** 6) for _ in range(n)]
    name = [rng.choice("abcde") for _ in range(n)]
    t = pa.table({"i": pa.array(big), "u": pa.array(past, pa.uint64()), "s": name})
    f = path("a.parquet")
    pq.write_table(t, f, row_group_size=700)
    k = rng.randint(1, n)
    for cut, rows in ((["--tail", str(k)], range(n - k, n)), ([], range(n))):
        got = {c["column"]: c for c in json.loads(ok(*cut, "--describe", "--json", f))}
        for col, v in (("i", big), ("u", past)):
            same((got[col]["min"], got[col]["max"], got[col]["count"]),
                 (min(v[i] for i in rows), max(v[i] for i in rows), len(rows)), "%s %s" % (cut, col))
        same(ok(*cut, "--count", f).strip(), str(len(rows)), "count %s" % cut)
    same(ok("--sample", str(k), "--count", f).strip(), str(k), "sample")
    same(json.loads(ok("--distinct", "--select", "s", "--describe", "--json", f))[0]["count"], len(set(name)), "distinct")

    pq.write_table(pa.table({"x": pa.array([5, None, 7, None])}), path("one.parquet"))
    same([r[0] for r in rows_of(ok("--csv", path("one.parquet")), ",")], ["x", "5", "", "7", ""], "one column")
    with open(path("one.csv"), "w") as o:
        o.write(ok("--csv", path("one.parquet")))
    same(ok("--count", path("one.csv")).strip(), "4", "one column, read again")

    if os.path.exists("/dev/full"):
        for mode in (["--tsv"], ["--json"], ["-t", "-n", "3"], ["--count"], ["--describe"]):
            with open("/dev/full", "w") as full:
                r = subprocess.run([VV, *mode, f], stdout=full, stderr=subprocess.PIPE, timeout=60)
            assert r.returncode == 1 and b"No space" in r.stderr, (mode, r)
    p = subprocess.Popen([VV, "--tsv", f], stdout=subprocess.PIPE, stderr=subprocess.PIPE, restore_signals=False)
    p.stdout.readline()
    p.stdout.close()
    err = p.stderr.read()
    p.stderr.close()
    same((p.wait(), err), (0, b""), "a reader that stops early")

    pq.write_table(pa.table({"chrom": ["chr1"] * n, "start": range(n), "end": range(1, n + 1)}),
                   path("ok.parquet"), row_group_size=n, use_dictionary=False)
    at = pq.ParquetFile(path("ok.parquet")).metadata.row_group(0).column(0).data_page_offset
    data = bytearray(open(path("ok.parquet"), "rb").read())
    data[at:at + 60] = bytes(60)
    with open(path("bad.parquet"), "wb") as o:
        o.write(data)
    for mode in (["-t", "-n", "3"], ["--vertical", "-n", "3"], ["--count", "-r", "chr1:10-4000"], ["--tsv"]):
        rc, _out, _err = run(*mode, path("bad.parquet"))
        assert rc == 1, "damaged page, %s: exit %d" % (mode, rc)

    for bad in (["-n", "abc"], ["-n", "5x"], ["--tail", "1.5"], ["--sample", ""], ["--slop", "-1"], ["-@", "x"],
                ["--tsv", "--json"], ["--count", "--describe"], ["--tsv", "--parquet", path("no.parquet")],
                ["--describe", "--arrow", path("no.arrow")]):
        rc, out, _err = run(*bad, f)
        assert rc == 2 and not out, "%s: exit %d" % (bad, rc)
    assert not os.path.exists(path("no.parquet"))


def available(name):
    """A Python module or a program."""
    import importlib.util
    return bool(importlib.util.find_spec(name) or shutil.which(name))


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
