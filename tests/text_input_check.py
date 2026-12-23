#!/usr/bin/env python3
"""Text tables and unlabelled files are read for what they hold.

  1. A CSV / TSV on a pipe gives what the same file gives: a table without a
     header keeps its first row, R's row names and leading zeros survive.
  2. Integers keep their digits: 007 anywhere in the first 16 MiB is text,
     2^63 .. 2^64-1 is uint64, anything longer is text.
  3. Bytes that are not UTF-8 are read as Windows-1252, whichever reader
     (serial, parallel, pipe) meets them.
  4. A score that turns real, or missing, after 16 MiB of whole numbers.
  5. A file whose name says nothing opens by its content; .sam.gz is SAM;
     --tags reads SAM from a pipe.

Usage: text_input_check.py VV DATA_DIR SCRATCH_DIR
"""
import codecs
import gzip
import os
import random
import shutil
import subprocess
import sys

VV, DATA, TMP = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
os.makedirs(TMP, exist_ok=True)
os.chdir(TMP)
bad = checks = 0


def vv(*args, stdin=None):
    p = subprocess.run([VV, *args], input=stdin, capture_output=True, timeout=120)
    return p.stdout.replace(b"\r\n", b"\n")


def check(name, got, want):
    global bad, checks
    checks += 1
    if got != want:
        bad += 1
        print(f"{name}: got {got[-200:]!r}, want {want[-200:]!r}")


def put(name, data):
    with open(name, "wb") as f:
        f.write(data)
    return data


# 1. pipe = file
for name, data in {
    "headerless": b"1\t2\n3\t4\n5\t6\n",
    "rnames": b"a\tb\nr1\t1\t2\nr2\t3\t4\n",
    "zeros": b"id\tv\n007\t1\n12\t2\n",
    "plain": b"id\tv\n7\tx\n12\ty\n",
}.items():
    put(name + ".tsv", data)
    for how in (["--tsv"], ["--count"], ["--count", "--header", "off"], ["--count", "--header", "on"]):
        check(f"pipe {name} {how}", vv(*how, "-", stdin=data), vv(*how, name + ".tsv"))
check("headerless rows", vv("--count", "-", stdin=b"1\t2\n3\t4\n5\t6\n"), b"3\n")

# 2. digits
late = b"id\tday\n" + b"".join(b"%d\t0%d/02/2024\n" % (i + 1, i % 9 + 1) for i in range(3000)) + b"007\t01/02/2024\n"
put("late_zero.tsv", late)
check("007 after 3,000 rows", vv("--tsv", "late_zero.tsv"), late)
for name, data in {
    "u64": b"id,v\n18446744073709551615,1\n9223372036854775808,2\n5,3\n",
    "longer": b"id,v\n184467440737095516150,1\n5,3\n",
    "minus": b"id,v\n-5,1\n18446744073709551615,2\n",
}.items():
    put(name + ".csv", data)
    check(name, vv("--csv", name + ".csv"), data)
check("uint64 filter", vv("--count", "--filter", "id == 18446744073709551615", "u64.csv"), b"1\n")
check("quoted zeros", vv("--csv", put("q.csv", b'a,b\n"x, 1",9\n"y, 2",010\n') and "q.csv"),
      b'a,b\n"x, 1",9\n"y, 2",010\n')
put("name.bed", b"chr1\t5\t10\t007\t3\t+\n")
check("BED name 007", vv("--tsv", "--no-header", "name.bed"), b"chr1\t5\t10\t007\t3\t+\n")

# 3. encodings, against Python's decoder
HIGH = {0x80 + i: c for i, c in enumerate("€\x81‚ƒ„…†‡ˆ‰Š‹Œ\x8dŽ\x8f\x90‘’“”•–—˜™š›œ\x9džŸ")}
codecs.register_error("w1252", lambda e: (HIGH.get(e.object[e.start], chr(e.object[e.start])), e.start + 1))
rnd = random.Random(5)
PARTS = ["é".encode(), b"\xe9", b"\x80", "漢".encode(), "😀".encode(), b"\xc3", b"ab", b"xyz", b"\xf0\x9f"]
for name, rows, share in (("enc_small", 60, 0.3), ("enc_large", 300000, 0.002)):
    lines = [b"n\xe4me\tv\n"]
    for i in range(rows):
        word = b"".join(rnd.choice(PARTS) if rnd.random() < share else b"qqqqqqqq" for _ in range(9))
        lines.append(b"%d\tz%se\n" % (i, word))
    data = put(name + ".tsv", b"".join(lines))
    want = data.decode("utf-8", "w1252").encode()
    check(name + " file", vv("--tsv", name + ".tsv"), want)
    check(name + " one thread", vv("-@", "1", "--tsv", name + ".tsv"), want)
    check(name + " pipe", vv("--tsv", "-", stdin=data), want)

# 4. late reals
N = 420000
for name, line, ends, want in (
    ("late.bed", "chr1\t%d\t%d\tpeak_number_%d\t7\t+\n", "chr2\t5\t10\tx\t12.5\t+\nchr2\t15\t20\tx\t.\t+\n", b"12.5\n\n"),
    ("late.narrowPeak", "chr1\t%d\t%d\tpeak_number_%d\t7\t.\t3\t-1\t-1\t2\n",
     "chr2\t5\t10\tx\t12.5\t.\t2.5\t1e-5\t2\t2\nchr2\t5\t10\tx\t.\t.\t2.5\t1.5\t2\t2\n", b"12.5\n\n"),
):
    with open(name, "w", newline="\n") as f:
        f.writelines(line % (i * 10, i * 10 + 5, i) for i in range(N + 100000))
        f.write(ends)
    assert os.path.getsize(name) > 17 << 20, name
    check(name, vv("--tail", "2", "--tsv", "--no-header", "--select", "Score", name), want)
    os.remove(name)

# 5. by content
for name, src in {"a.dat": "tiny.parquet", "b.dat": "tiny.bam", "c.dat": "tiny.vcf", "d.dat": "tiny.bcf",
                  "e.dat": "tiny.npy", "f.dat": "tiny.arrow", "g": "tiny.bam"}.items():
    if os.path.exists(os.path.join(DATA, src)):
        shutil.copy(os.path.join(DATA, src), name)
        check("by content " + src, vv("--tsv", name), vv("--tsv", os.path.join(DATA, src)))
SAM = (b"@HD\tVN:1.6\n@SQ\tSN:chr1\tLN:1000\nr1\t0\tchr1\t10\t60\t5M\t*\t0\t0\tACGTA\tIIIII\tNM:i:2\tRG:Z:a\n")
put("a.sam", SAM)
with gzip.open("a.sam.gz", "wb") as f:
    f.write(SAM)
put("sam.weird", SAM)
want = vv("--tsv", "--tags", "NM,RG", "a.sam")
check("--tags columns", want.splitlines()[-1].split(b"\t")[-2:], [b"2", b"a"])
check("--tags on a pipe", vv("--tsv", "--tags", "NM,RG", "-", stdin=SAM), want)
check("--tags on .sam.gz", vv("--tsv", "--tags", "NM,RG", "a.sam.gz"), want)
check("--tags by content", vv("--tsv", "--tags", "NM,RG", "sam.weird"), want)
check(".sam.gz", vv("--tsv", "a.sam.gz"), vv("--tsv", "a.sam"))
check("words are no magic", vv("--tsv", "-", stdin=b"ORCID\tname\n7\tx\n"), b"ORCID\tname\n7\tx\n")

if bad:
    sys.exit(f"text_input: {bad} of {checks} checks failed")
print(f"text_input: {checks} checks passed")
