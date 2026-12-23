#!/usr/bin/env python3
"""--expand CSQ / ANN / BCSQ and --per-transcript on seeded random VCF text:
against the values the records were written from, and against
`bcftools +split-vep` when bcftools has the plugin.

usage: annotation_check.py VV SCRATCH_DIR [SEED]
"""
import csv
import io
import json
import pathlib
import random
import shutil
import subprocess
import sys

VV, OUT = sys.argv[1], pathlib.Path(sys.argv[2])
SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
rnd = random.Random(SEED)
checks = failed = 0

VEP = ["Allele", "Consequence", "IMPACT", "SYMBOL", "Protein_position", "DISTANCE", "STRAND", "gnomADe_AF", "PICK"]
SNPEFF = ["Allele", "Annotation", "Gene_Name", "cDNA.pos / cDNA.length", "Distance", "ERRORS / WARNINGS / INFO"]
CSQ_TOOL = ["Consequence", "gene", "transcript", "biotype", "strand"]
VALUES = {
    "Allele": ["A", "G", "TTC"], "Consequence": ["missense_variant", "intron_variant&nc", "stop_gained"],
    "Annotation": ["missense_variant", "upstream_gene_variant"], "IMPACT": ["HIGH", "LOW", "MODIFIER"],
    "SYMBOL": ["BRCA2", "TP53", "", "HLA-A"], "Gene_Name": ["BRCA2", "é1"], "Protein_position": ["12", "12-14", "?-9", ""],
    "cDNA.pos / cDNA.length": ["12/900", ""], "DISTANCE": ["", "4", "1021"], "Distance": ["", "17"],
    "STRAND": ["1", "-1"], "gnomADe_AF": ["", "0.25", "1e-05", "1"], "PICK": ["1", ""],
    "ERRORS / WARNINGS / INFO": ["", "W1"], "gene": ["G1", "G2"], "transcript": ["T1", "T2"],
    "biotype": ["protein_coding", ""], "strand": ["+", "-"],
}


def check(name, ok, detail=""):
    global checks, failed
    checks += 1
    if not ok:
        failed += 1
        print(f"  FAIL {name}: {str(detail)[:500]}")


def vv(*args, rc=0):
    p = subprocess.run([VV, *map(str, args)], capture_output=True, text=True, timeout=60)
    check(f"exit code of {args}", p.returncode == rc, p.stderr)
    return p


def rows(*args):
    return list(csv.reader(io.StringIO(vv("--tsv", "--no-header", *args).stdout), delimiter="\t"))


def record_values(fields, n):
    return [[rnd.choice(VALUES[f]) for f in fields] for _ in range(n)]


# ── the file ────────────────────────────────────────────────────────────────
N = 3000
recs = []
for i in range(N):
    r = {"pos": 100 + i * 3, "s": rnd.choice(["0/1:7", "1/1:9"])}
    for key, fields in (("CSQ", VEP), ("ANN", SNPEFF), ("BCSQ", CSQ_TOOL)):
        r[key] = record_values(fields, rnd.choice([0, 1, 1, 2, 5]))
    r["shape"] = rnd.random()
    recs.append(r)


def info(r):
    parts = [f"{k}=" + ",".join("|".join(t) for t in r[k]) for k in ("CSQ", "ANN", "BCSQ") if r[k]]
    parts += ["XCSQ=not|this", "DP=5"]
    # Keys in any order, so a value is found at the start, inside and at the end.
    random.Random(r["pos"]).shuffle(parts)
    return ";".join(parts)


header = ["##fileformat=VCFv4.2", "##contig=<ID=chr1,length=1000000>",
          '##INFO=<ID=DP,Number=1,Type=Integer,Description="Depth">',
          '##INFO=<ID=XCSQ,Number=.,Type=String,Description="Text without subfields">',
          '##INFO=<ID=CSQ,Number=.,Type=String,Description="Consequence annotations from Ensembl VEP. Format: '
          + "|".join(VEP) + '">',
          "##INFO=<ID=ANN,Number=.,Type=String,Description=\"Functional annotations: '" + " | ".join(SNPEFF) + "' \">",
          '##INFO=<ID=BCSQ,Number=.,Type=String,Description="Local consequence annotation from BCFtools/csq. Format: '
          + "|".join(CSQ_TOOL) + '">',
          '##FORMAT=<ID=GT,Number=1,Type=String,Description="Genotype">',
          '##FORMAT=<ID=DP,Number=1,Type=Integer,Description="Depth">',
          "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1"]
vcf = OUT / "ann.vcf"
vcf.write_text("\n".join(header + [f"chr1\t{r['pos']}\t.\tC\tG\t.\tPASS\t{info(r)}\tGT:DP\t{r['s']}" for r in recs])
               + "\n", encoding="utf-8")
files = [vcf]
bcftools = shutil.which("bcftools")
if bcftools:
    bcf = OUT / "ann.bcf"
    subprocess.run([bcftools, "view", "-Ob", "-o", bcf, vcf], check=True, capture_output=True)
    files.append(bcf)

# ── columns ─────────────────────────────────────────────────────────────────
for f in files:
    cols = vv("--list-columns", "--expand", "CSQ", f).stdout.split("\n")[:-1]
    check("columns of CSQ", cols[-len(VEP):] == ["CSQ." + c for c in VEP] and "INFO" in cols, cols)
    cols = vv("--list-columns", "--expand", "INFO,ANN", f).stdout.split("\n")[:-1]
    check("columns of INFO,ANN", {"DP", "CSQ", "ANN"} <= set(cols) and cols[-1] == "ANN." + SNPEFF[-1], cols)

    for key, fields in (("CSQ", VEP), ("ANN", SNPEFF), ("BCSQ", CSQ_TOOL)):
        sel = ",".join(["POS"] + [f"{key}.{c}" for c in fields])
        # As bcftools joins them: "." for a transcript without a value.
        want = [[str(r["pos"])] + ["" if not any(t[i] for t in r[key]) else ",".join(t[i] or "." for t in r[key])
                                   for i in range(len(fields))] for r in recs]
        check(f"{key} joined", rows("--expand", key, "--select", sel, f) == want)
        want = [[str(r["pos"]), *t] for r in recs for t in (r[key] or [[""] * len(fields)])]
        got = rows("--expand", key, "--per-transcript", "--select", sel, f)
        num = [i + 1 for i, c in enumerate(fields) if c in ("DISTANCE", "STRAND", "gnomADe_AF", "Distance")]
        same = len(got) == len(want) and all(
            (float(a) == float(b) if a and b else a == b) if i in num else a == b
            for g, w in zip(got, want) for i, (a, b) in enumerate(zip(g, w)))
        check(f"{key} per transcript", same, (len(got), len(want), got[:2], want[:2]))
        n = len(want)
        check(f"{key} --count", vv("--count", "--expand", key, "--per-transcript", f).stdout == f"{n}\n")
        k = rnd.randrange(1, 40)
        check(f"{key} -n {k}", rows("-n", k, "--expand", key, "--per-transcript", "--select", sel, f) == got[:k])
        check(f"{key} --tail {k}", rows("--tail", k, "--expand", key, "--per-transcript", "--select", sel, f) == got[-k:])

    schema = json.loads(vv("--schema", "--json", "--expand", "CSQ", "--per-transcript", f).stdout)
    types = {c["name"]: c["type"] for c in schema["columns"]}
    check("types per transcript", (types["CSQ.DISTANCE"], types["CSQ.gnomADe_AF"], types["CSQ.Protein_position"])
          == ("int64", "double", "string"), types)
    want = sum(1 for r in recs for t in r["CSQ"] if t[2] == "HIGH" and t[5] and int(t[5]) > 10)
    check("filter per transcript", vv("--count", "--expand", "CSQ", "--per-transcript", "--filter",
                                      'CSQ.IMPACT == "HIGH" and CSQ.DISTANCE > 10', f).stdout == f"{want}\n")
    want = sum(1 for r in recs for t in r["ANN"] if t[3] == "12/900")
    check("filter on a name with spaces", vv("--count", "--expand", "ANN", "--per-transcript", "--filter",
                                             '`ANN.cDNA.pos / cDNA.length` == "12/900"', f).stdout == f"{want}\n")
    # The sample column is that of the record, once per transcript.
    got = rows("--expand", "BCSQ", "--per-transcript", "--samples", "text", "--select", "POS,S1", f)
    check("other columns repeat", got == [[str(r["pos"]), r["s"]] for r in recs for _ in (r["BCSQ"] or [0])], got[:3])

# ── bcftools +split-vep ─────────────────────────────────────────────────────
plugin = bcftools and subprocess.run([bcftools, "+split-vep", "-l", vcf], capture_output=True, text=True)
if plugin and plugin.returncode == 0:
    # Every subfield as text: by default bcftools reads some as numbers, which
    # ones depends on its version (1.19: cDNA_position 12-14 is 12).
    types = OUT / "types.txt"
    types.write_text("NO_SUCH_FIELD Integer\n")
    for key, fields in (("CSQ", VEP), ("BCSQ", CSQ_TOOL)):
        listed = subprocess.run([bcftools, "+split-vep", "-a", key, "-l", vcf], capture_output=True, text=True).stdout
        check(f"{key} names as split-vep", [x.split("\t")[1] for x in listed.splitlines()] == fields, listed)
        fmt = "%POS" + "".join(f"\\t%{c}" for c in fields) + "\\n"
        sel = ",".join(["POS"] + [f"{key}.{c}" for c in fields])
        ren = [f"--types={','.join(f'{key}.{c}:string' for c in fields)}"]
        for extra, mine in (([], []), (["-d"], ["--per-transcript"])):
            theirs = subprocess.run([bcftools, "+split-vep", "-a", key, "--columns-types", str(types), *extra, "-f", fmt, vcf],
                                    capture_output=True, text=True).stdout.splitlines()
            ours = rows("--expand", key, *mine, "--types", ren[0][8:], "--select", sel, vcf)
            has = {str(r["pos"]) for r in recs if r[key]}      # it drops records without the key
            ours = [r for r in ours if r[0] in has]
            norm = [[x if x.strip(".,") else "" for x in line.split("\t")] for line in theirs]
            check(f"{key} {extra} as split-vep", ours == norm,
                  next(((a, b) for a, b in zip(ours, norm) if a != b), (len(ours), len(norm))))
else:
    print("  note: no bcftools +split-vep; compared with the written values only")

# ── errors, and a number that comes late ────────────────────────────────────
e = vv("--count", "--expand", "EFF", vcf, rc=1).stderr
check("unknown annotation names the known ones", "CSQ, ANN, BCSQ" in e, e)
e = vv("--count", "--per-transcript", vcf, rc=1).stderr
check("--per-transcript alone", "needs --expand" in e, e)
e = vv("--count", "--per-transcript", "--expand", "CSQ,ANN", vcf, rc=1).stderr
check("--per-transcript of two", "takes one annotation" in e, e)
e = vv("--count", "--per-transcript", "--expand", "INFO", vcf, rc=1).stderr
check("--per-transcript of INFO", "CSQ, ANN, BCSQ" in e, e)

late = OUT / "late.vcf"
line = "chr1\t{}\t.\tC\tG\t.\tPASS\tCSQ=G|x|LOW|S||4|1|{}|1\tGT:DP\t0/1:7"
n_late = 300000
with open(late, "w") as fh:
    fh.write("\n".join(header) + "\n")
    for i in range(n_late):
        fh.write(line.format(i + 1, "0.5" if i < n_late - 1 else "0.1&0.2") + "\n")
late_args = ["--expand", "CSQ", "--per-transcript", "--select", "CSQ.gnomADe_AF"]
p = vv("--describe", "--json", *late_args, late)     # nothing written yet: read again as text
check("a report reads a late text value", "reading it again with --types CSQ.gnomADe_AF:string" in p.stderr
      and json.loads(p.stdout)[0]["count"] == n_late, (p.stdout, p.stderr))
p = vv("--tsv", *late_args, late, rc=1)
check("an export stops at it", "--types CSQ.gnomADe_AF:string reads it" in p.stderr, p.stderr)
p = vv("--tsv", "--no-header", "--expand", "CSQ", "--per-transcript", "--types", "CSQ.gnomADe_AF:string",
       "--filter", "POS >= %d" % n_late, "--select", "CSQ.gnomADe_AF", late)
check("--types of an annotation column", p.stdout == "0.1&0.2\n" and not p.stderr, (p.stdout, p.stderr))
late.unlink()

print(f"annotations: {checks} checks, {failed} failed (seed {SEED})")
sys.exit(1 if failed else 0)
