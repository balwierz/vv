#!/usr/bin/env python3
"""
Generate small fixture files for the smoke test suite.
Run from the repo root: `python3 tests/data/generate.py`.
"""
from __future__ import annotations
import gzip
import zlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

try:
    import pyarrow as pa
    import pyarrow.parquet as pq
    import pyarrow.ipc as ipc
except ImportError:
    sys.exit("pyarrow is required: pip install pyarrow")

# ── Parquet ──────────────────────────────────────────────────────────────────
schema = pa.schema([
    ("Chr",   pa.string()),
    ("Start", pa.int64()),
    ("End",   pa.int64()),
    ("Score", pa.float32()),
    ("Tags",  pa.list_(pa.string())),
])
def gen_rows():
    rows = []
    # 12 sorted chr1 rows then 8 sorted chr2 rows (tabix requires sorted input).
    for i in range(12):
        rows.append(("chr1", 100 + i * 1000, 200 + i * 1000))
    for i in range(8):
        rows.append(("chr2", 100 + i * 1000, 200 + i * 1000))
    return rows

_rows = gen_rows()
_tag_cycle = [["promoter"], ["enhancer", "open"], [], ["TF"], ["promoter", "TF"]]
table = pa.table({
    "Chr":   [r[0] for r in _rows],
    "Start": [r[1] for r in _rows],
    "End":   [r[2] for r in _rows],
    "Score": [round(0.05 * i, 4) for i in range(20)],
    "Tags":  [_tag_cycle[i % len(_tag_cycle)] for i in range(20)],
}, schema=schema)
# Split into 4 row groups so generic-Parquet region-query tests actually
# exercise row-group pruning (otherwise everything fits in row group 0).
pq.write_table(table, HERE / "tiny.parquet", compression="snappy", row_group_size=5)

# tiny.pushdown.parquet: 4 row groups of 3 rows whose statistics a --filter
# can skip by — and the types where a statistic must not be trusted to:
# flat nulls (and an all-null group), float32 (compared at float32
# precision), NaN in a float64 group, dictionary strings, uint64 past
# int64, a decimal, dates and timestamps. Row groups: g0 rows 0-2, ...
import datetime as _pd_dt
import decimal as _pd_dec
_pd_n = 12
pq.write_table(pa.table({
    "i":    pa.array(list(range(_pd_n)), pa.int64()),
    "f32":  pa.array([0.05 * k for k in range(_pd_n)], pa.float32()),
    "f64":  pa.array([1.0, 2.0, float("nan"), 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0],
                     pa.float64()),
    "s":    pa.array(["a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l"]),
    "cat":  pa.array(["x", "x", "y", "y", "y", "z", "z", "z", "z", "w", "w", "w"]).dictionary_encode(),
    "u64":  pa.array([1, 2, 3, 4, 5, 6, 2**63, 2**63 + 1, 2**64 - 1, 7, 8, 9], pa.uint64()),
    "dec":  pa.array([_pd_dec.Decimal(f"{k}.50") for k in range(_pd_n)], pa.decimal128(5, 2)),
    "d":    pa.array([_pd_dt.date(2024, 1, 1) + _pd_dt.timedelta(days=30 * k) for k in range(_pd_n)],
                     pa.date32()),
    "ts":   pa.array([_pd_dt.datetime(2024, 1, 1) + _pd_dt.timedelta(hours=k) for k in range(_pd_n)],
                     pa.timestamp("ms")),
    "nul":  pa.array([None, None, None, 1, None, 2, 3, 4, 5, 6, 7, None], pa.int64()),
}), HERE / "tiny.pushdown.parquet", row_group_size=3)

# tiny.uint32.parquet: Start/End stored as UInt32 (a common compact encoding
# for genomic positions). The region predicate used to read only Int32/Int64
# and returned 0 for any other width, silently emptying the result.
pq.write_table(pa.table({
    "Chr":   pa.array(["chr1", "chr1", "chr1", "chr2"], pa.string()),
    "Start": pa.array([100, 1100, 2100, 500], pa.uint32()),
    "End":   pa.array([200, 1200, 2200, 600], pa.uint32()),
    "Score": pa.array([0.0, 0.1, 0.2, 0.3], pa.float64()),
}), HERE / "tiny.uint32.parquet")

# tiny.temporal.parquet: date / timestamp / decimal columns. These are
# is_numeric_type() but the numeric value extractor used to skip them, so
# --heatmap rendered them blank and --describe showed no min/max. The decimal
# min/max must honour the column scale (0.01 .. 99.99).
import datetime as _dt
import decimal as _dec
pq.write_table(pa.table({
    "n":   pa.array([1, 2, 3, 4], pa.int32()),
    "d":   pa.array([_dt.date(2024, 1, 1), _dt.date(2024, 6, 1),
                     _dt.date(2024, 12, 31), _dt.date(2025, 3, 15)], pa.date32()),
    "ts":  pa.array([_dt.datetime(2024, 1, 1, 12), _dt.datetime(2024, 6, 1, 8),
                     _dt.datetime(2024, 12, 31, 23), _dt.datetime(2025, 3, 15, 6)],
                    pa.timestamp("us")),
    "dec": pa.array([_dec.Decimal("1.50"), _dec.Decimal("2.25"),
                     _dec.Decimal("99.99"), _dec.Decimal("0.01")],
                    pa.decimal128(10, 2)),
}), HERE / "tiny.temporal.parquet")

# tiny.nested.parquet: a 2-leaf struct column sits *before* Start/End, so the
# Parquet leaf-column index of Start/End is shifted past their Arrow field
# index. Region pruning reads column statistics by leaf index; using the field
# index would read the struct's stats as "Start". meta.b is set huge (100000)
# so that wrong read makes Start.min look >= the query window end and the
# (only, matching) row group gets pruned — a region query would return 0 rows.
# With the correct leaf mapping, chr1:150-160 overlaps the row (Start 100, End
# 200) and returns 1.
_struct_t = pa.struct([("a", pa.int32()), ("b", pa.int32())])
pq.write_table(pa.table({
    "Chr":   pa.array(["chr1"], pa.string()),
    "meta":  pa.array([{"a": 0, "b": 100000}], _struct_t),
    "Start": pa.array([100], pa.int64()),
    "End":   pa.array([200], pa.int64()),
}), HERE / "tiny.nested.parquet")

# tiny.jsonvals.{arrow,parquet}: struct / map / list / fixed-size-list /
# dictionary columns with nulls at every nesting level, for --json / --ndjson,
# which writes nested values as JSON arrays and objects. 2-row batches / row
# groups put later rows at non-zero list offsets. The Parquet copy has no null
# fixed-size-list (pyarrow 22 cannot read one back from Parquet).
_jv_st = pa.struct([("a", pa.int64()), ("b", pa.list_(pa.string()))])
_jv_ls = pa.list_(pa.struct([("p", pa.float64()), ("q", pa.bool_())]))
_jv_fl = pa.list_(pa.float64(), 2)
_jv = pa.table({
    "id": pa.array([1, 2, 3, 4, 5, 6], pa.int64()),
    "st": pa.array([{"a": 1, "b": ["x", "y"]}, None, {"a": None, "b": None},
                    {"a": 4, "b": []}, {"a": 5, "b": [None, 'q"uote']},
                    {"a": -6, "b": ["z"]}], _jv_st),
    "ms": pa.array([[("k1", 1), ("k2", 2)], None, [], [("k", None)],
                    [("tab\t", 5)], [("z", 6)]], pa.map_(pa.string(), pa.int64())),
    "mi": pa.array([[(1, "one")], [(2, None)], None, [(-4, "minus")], [],
                    [(6, "six"), (7, "seven")]], pa.map_(pa.int32(), pa.string())),
    "ls": pa.array([[{"p": 1.5, "q": True}], [], None,
                    [None, {"p": None, "q": False}], [{"p": 0.1, "q": None}],
                    [{"p": -2.0, "q": True}, {"p": 1e300, "q": False}]], _jv_ls),
    "fl": pa.array([[1.0, 2.0], None, [3.5, None], [4.0, 5.0], [6.0, 7.0],
                    [8.0, 9.25]], _jv_fl),
    "dc": pa.array(["a", "b", None, "a", "c", "b"]).dictionary_encode(),
    "li": pa.array([[1, 2, 3], [None], None, [], [4], [5, 6]], pa.list_(pa.int32())),
})
# tiny.kvmeta.{parquet,arrow}: key-value metadata beside the data — a short
# value, one with a newline, and a 200-byte value — for --schema / --stats and
# their --json forms. zstd on one column, 2 row groups of 2 rows, one null.
_kv = pa.table({
    "id":   pa.array([1, 2, 3, 4], pa.int64()),
    "name": pa.array(["a", None, "c", "d"], pa.string()),
}).replace_schema_metadata({"genome": "GRCh38", "note": "line one\nline two",
                            "long": "x" * 200})
pq.write_table(_kv, HERE / "tiny.kvmeta.parquet", row_group_size=2,
               compression={"id": "snappy", "name": "zstd"})
with pa.OSFile(str(HERE / "tiny.kvmeta.arrow"), "wb") as f:
    with ipc.new_file(f, _kv.schema) as w:
        w.write_table(_kv)

with pa.OSFile(str(HERE / "tiny.jsonvals.arrow"), "wb") as f:
    with ipc.new_file(f, _jv.schema) as w:
        w.write_table(_jv, max_chunksize=2)
_jv = _jv.set_column(_jv.schema.get_field_index("fl"), "fl", pa.array(
    [[1.0, 2.0], [None, None], [3.5, None], [4.0, 5.0], [6.0, 7.0], [8.0, 9.25]], _jv_fl))
pq.write_table(_jv, HERE / "tiny.jsonvals.parquet", row_group_size=2)

# List columns whose rows are all empty: the IPC reader gives their values a
# data buffer with no address (--sort / --distinct / --tail gather from it).
_el = pa.table({
    "k": pa.array([2, 3, 1], pa.int64()),
    "v": pa.array([[], [], []], pa.list_(pa.int64())),
    "w": pa.array([[], [], []], pa.large_list(pa.float64())),
})
with pa.OSFile(str(HERE / "tiny.emptylists.arrow"), "wb") as f:
    with ipc.new_file(f, _el.schema) as w:
        w.write_table(_el, max_chunksize=2)

# ── Arrow IPC ────────────────────────────────────────────────────────────────
with pa.OSFile(str(HERE / "tiny.arrow"), "wb") as f:
    with ipc.new_file(f, schema) as w:
        # Two batches so we exercise lazy loading.
        w.write_batch(table.slice(0, 10).to_batches()[0])
        w.write_batch(table.slice(10, 10).to_batches()[0])

# tiny.arrows: the same rows in the Arrow IPC *stream* format (no footer; read
# front to back), in three record batches of 7 / 7 / 6 rows.
with pa.OSFile(str(HERE / "tiny.arrows"), "wb") as f:
    with ipc.new_stream(f, schema) as w:
        w.write_table(table, max_chunksize=7)

# tiny.feather: Feather V2 (an Arrow IPC file, read lazily like .arrow), in
# three record batches; tiny.v1.feather: Feather V1 ("FEA1", read whole by
# Arrow's deprecated feather::Reader), without the list column V1 cannot hold.
import pyarrow.feather as feather  # noqa: E402
feather.write_feather(table, str(HERE / "tiny.feather"), chunksize=7, compression="uncompressed")
feather.write_feather(table.drop_columns(["Tags"]), str(HERE / "tiny.v1.feather"), version=1)

# tiny.dict.arrow: an Arrow IPC file that carries dictionary (categorical)
# encoding through to the reader. The filter / stats accessors handled only
# plain String / Int / Double arrays, so a predicate on a dictionary column
# matched nothing (== / in) or every row (!= / not in), silently. The accessors
# now decode the dictionary. cat: b a b c a ; dnum (dict-int): 100 200 100 300 200
_dict_tbl = pa.table({
    "cat":  pa.array(["b", "a", "b", "c", "a"], pa.string()).dictionary_encode(),
    "dnum": pa.array([100, 200, 100, 300, 200], pa.int64()).dictionary_encode(),
    "val":  pa.array([10, 20, 30, 40, 50], pa.int64()),
})
with pa.OSFile(str(HERE / "tiny.dict.arrow"), "wb") as f:
    with ipc.new_file(f, _dict_tbl.schema) as w:
        w.write_table(_dict_tbl)

# tiny.corrupt.arrow: an Arrow IPC whose footer declares 20 record batches but
# whose batch 1 is corrupt. The file opens (schema + batch 0 are intact), so
# num_chunks() reports 20, but batches after the failed one never load. Paging
# to the last chunk read past batches_ / batch_first_row_ (a wild-pointer
# dereference — SIGSEGV in a release build, heap-buffer-overflow under ASan).
# The over-read is only reachable through the TUI / GUI (chunk_meta), so the
# regression is driven by tests/tui_corrupt_chunk_check.py. 20 batches make the
# out-of-bounds index far enough to fault reliably; the values stay small so no
# 0xFFFFFFFF byte run collides with the IPC message framing scanned below.
_cs = pa.schema([("chr", pa.string()), ("x", pa.int64())])
_tmp = HERE / "tiny.corrupt.arrow"
with pa.OSFile(str(_tmp), "wb") as f:
    with ipc.new_file(f, _cs) as w:
        for _k in range(20):
            w.write_batch(pa.record_batch({"chr": pa.array([f"chr{_k}"] * 2),
                                           "x":   pa.array([_k * 2, _k * 2 + 1],
                                                           pa.int64())}))
_data = bytearray(_tmp.read_bytes())
# Encapsulated IPC messages are each framed by a 0xFFFFFFFF continuation marker:
# [schema][batch 0][batch 1]...[EOS]. The 3rd marker starts batch 1; scramble
# 16 bytes of its flatbuffer so ReadRecordBatch(1) fails while the footer and
# batch 0 stay valid.
_marker = b"\xff\xff\xff\xff"
_pos, _i = [], 0
while True:
    _j = _data.find(_marker, _i)
    if _j < 0:
        break
    _pos.append(_j)
    _i = _j + 1
if len(_pos) >= 3:
    _b1 = _pos[2]
    for _k in range(_b1 + 8, _b1 + 8 + 16):
        _data[_k] ^= 0xFF
    _tmp.write_bytes(bytes(_data))
    # Confirm the intended shape: footer=20, batch 0 decodes, batch 1 does not.
    _r = ipc.open_file(str(_tmp))
    assert _r.num_record_batches == 20
    _r.get_batch(0)
    try:
        _r.get_batch(1)
        print("warn: tiny.corrupt.arrow batch 1 still decodes; fixture ineffective",
              file=sys.stderr)
    except Exception:
        pass
else:
    print("warn: could not locate batch 1 framing; skipping tiny.corrupt.arrow",
          file=sys.stderr)

# tiny.ext.arrow / tiny.ext.parquet: binary and extension columns — BINARY
# with control / non-UTF-8 bytes, printable BINARY (a legacy string), empty and
# null large_binary, fixed_size_binary, and the canonical arrow.uuid /
# arrow.json / arrow.bool8 extension types (pyarrow >= 18). vv must render
# binary as text or 0x-hex (never raw bytes), uuid as 8-4-4-4-12, json as its
# text, bool8 as true / false, and sort / distinct over them.
if all(hasattr(pa, t) for t in ("uuid", "json_", "bool8")):
    import uuid as _uuid
    _ext = pa.table({
        "id": pa.array([1, 2, 3]),
        "bin": pa.array([b"\x00\x01ab", b"\xff\xfe\n\t", b"plain"], pa.binary()),
        "lbin": pa.array([b"x\x00y", b"", None], pa.large_binary()),
        "fsb": pa.array([b"\x00" * 4, b"\x01\x02\x03\x04", b"abcd"], pa.binary(4)),
        "uuid": pa.ExtensionArray.from_storage(
            pa.uuid(), pa.array([_uuid.UUID(int=i * 0x1111).bytes for i in range(3)],
                                pa.binary(16))),
        "js": pa.ExtensionArray.from_storage(pa.json_(), pa.array(['{"a": 1}', "[1,2]", None])),
        "b8": pa.ExtensionArray.from_storage(pa.bool8(), pa.array([1, 0, None], pa.int8())),
    })
    with pa.OSFile(str(HERE / "tiny.ext.arrow"), "wb") as f:
        with ipc.new_file(f, _ext.schema) as w:
            w.write_table(_ext)
    pq.write_table(_ext, HERE / "tiny.ext.parquet")
else:
    print("warn: pyarrow < 18 (no uuid/json/bool8); skipping tiny.ext.*", file=sys.stderr)

# tiny.dates.parquet: date32, timestamp (s -> stored as ms by Parquet), a
# timezone-aware timestamp and a microsecond timestamp, with a null row. A
# quoted date literal in --filter compares as a point in time in the column's
# unit; --describe shows the min / max / mean as dates.
import datetime as _dt
_d = [_dt.date(2023, 12, 31), _dt.date(2024, 1, 1), _dt.date(2024, 6, 15), None]
_ts = [_dt.datetime(2023, 12, 31, 23, 59, 59), _dt.datetime(2024, 1, 1),
       _dt.datetime(2024, 6, 15, 12, 30), None]
pq.write_table(pa.table({
    "id": pa.array([1, 2, 3, 4]),
    "d": pa.array(_d, pa.date32()),
    "ts": pa.array(_ts, pa.timestamp("s")),
    "tsz": pa.array(_ts, pa.timestamp("ms", tz="UTC")),
    "tus": pa.array(_ts, pa.timestamp("us")),
}), HERE / "tiny.dates.parquet")

# tiny.alltypes.arrow: one column per Arrow type an export writes as text,
# with edge values (pre-1970 instants with a fraction, years before 1000 and
# after 9999, values outside the formatters' range, NaN / infinities,
# integer extremes, strings that need CSV quoting, the null
# symbol as a string) and a null in every column. Arrow IPC, not Parquet,
# so date64, time32[s], durations and decimal256 keep their exact types.
# The export goldens of this file pin the text of every type.
def _alltypes():
    N = 8
    def col(vals, typ):
        vals = list(vals) + [None] * (N - len(vals))
        return pa.array(vals, typ)
    day_ms, day_s = 86400000, 86400
    big = 11248738          # first day Arrow's formatters reject
    cols = {
        "i8":   col([-128, 127, 0, -1], pa.int8()),
        "i16":  col([-32768, 32767, 0], pa.int16()),
        "i32":  col([-2**31, 2**31 - 1, 0], pa.int32()),
        "i64":  col([-2**63, 2**63 - 1, 0, 1234567890123], pa.int64()),
        "u8":   col([0, 255], pa.uint8()),
        "u16":  col([0, 65535], pa.uint16()),
        "u32":  col([0, 2**32 - 1], pa.uint32()),
        "u64":  col([0, 2**64 - 1, 2**63], pa.uint64()),
        # No subnormals: where the C++ runtime lacks floating-point
        # to_chars (macOS), their text is longer (still exact).
        "f32":  col([0.1, -0.0, float("nan"), float("inf"), float("-inf"),
                     1e-30, 3.4028234663852886e38], pa.float32()),
        "f64":  col([0.1, -0.0, float("nan"), float("-inf"), 1e-300, 1e300,
                     0.30000000000000004], pa.float64()),
        "b":    col([True, False], pa.bool_()),
        "s":    col(["plain", "comma,here", 'quote"here', "line\nbreak",
                     "cr\rhere", "tab\there", "∅", ""], pa.string()),
        "ls":   col(["large", "été 日本"], pa.large_string()),
        "bin":  col([b"text", b"\x00\x01\xff", b""], pa.binary()),
        "d32":  col([0, -1, 19782, -719162, 2932896, 3000000, -800000, big],
                    pa.date32()),
        "d64":  col([0, -1, 19782 * day_ms, -day_ms - 1, 1709210096789,
                     3000000 * day_ms, big * day_ms], pa.date64()),
        "t32s": col([0, 86399, 3661, 86400, -1], pa.time32("s")),
        "t32m": col([0, 86399999, 45296789, 86400000], pa.time32("ms")),
        "t64u": col([0, 86399999999, 45296789012, -5], pa.time64("us")),
        "t64n": col([0, 86399999999999, 45296789012345, 86400 * 10**9],
                    pa.time64("ns")),
        "dur_s":  col([0, -5, 123456789], pa.duration("s")),
        "dur_ms": col([0, -5, 123456789], pa.duration("ms")),
        "dur_us": col([0, -5, 123456789], pa.duration("us")),
        "dur_ns": col([0, -5, 123456789], pa.duration("ns")),
        "dec":    col([_dec.Decimal("1.50"), _dec.Decimal("-0.01"),
                       _dec.Decimal("0.00"), _dec.Decimal("99999999.99")],
                      pa.decimal128(10, 2)),
        "dec0":   col([_dec.Decimal("12345"), _dec.Decimal("-1")],
                      pa.decimal128(5, 0)),
        "dec256": col([_dec.Decimal("1234567890123456789012345678901234.56789"),
                       _dec.Decimal("-0.00001")], pa.decimal256(40, 5)),
        "dict":   pa.array(["a", "b", "a", None, "c", "a", "b", "c"]).dictionary_encode(),
    }
    for unit, scale in (("s", 1), ("ms", 10**3), ("us", 10**6), ("ns", 10**9)):
        vals = [0, -1, 1709210096 * scale + (scale - 1),
                -(day_s * 365) * scale - 1]
        if unit != "ns":
            vals += [253402300799 * scale,          # 9999-12-31 23:59:59
                     big * day_s * scale]           # out of range (not for ns)
        else:
            vals += [2**63 - 1, -2**63]             # the ns extremes
        for tz in (None, "UTC", "Europe/Warsaw"):
            name = "ts_%s%s" % (unit, "" if tz is None else
                                "_utc" if tz == "UTC" else "_waw")
            cols[name] = col(vals, pa.timestamp(unit, tz=tz))
    return pa.table(cols)

with pa.OSFile(str(HERE / "tiny.alltypes.arrow"), "wb") as _f:
    _t = _alltypes()
    with pa.ipc.new_file(_f, _t.schema) as _w:
        _w.write_table(_t)

# tiny.empty.arrow: a valid Arrow IPC with a schema but zero record batches.
# The reader seeds a zero-row batch so the schema renders, but num_chunks()
# used to report 0 (num_record_batches_) and the table view drew nothing.
with pa.OSFile(str(HERE / "tiny.empty.arrow"), "wb") as f:
    ipc.new_file(f, schema).close()

# ── BED ──────────────────────────────────────────────────────────────────────
# Use round() to avoid float32 noise leaking into the text fixture.
bed = "\n".join(
    f"{chrom}\t{start}\t{end}\tpeak_{i}\t{round(score, 4)}"
    for i, (chrom, start, end, score) in enumerate(
        zip(table["Chr"].to_pylist(),
            table["Start"].to_pylist(),
            table["End"].to_pylist(),
            table["Score"].to_pylist()))
) + "\n"
(HERE / "tiny.bed").write_text(bed)

# ── BED.gz + tabix ───────────────────────────────────────────────────────────
def have(cmd):
    return shutil.which(cmd) is not None

if have("bgzip") and have("tabix"):
    bed_gz = HERE / "tiny.bed.gz"
    if bed_gz.exists():
        bed_gz.unlink()
    # `bgzip -k` (keep input) only exists in htslib >= 1.14. Ubuntu 22.04
    # ships htslib 1.13. Stream form (`bgzip -c < src > out`) is portable.
    with open(HERE / "tiny.bed", "rb") as fin, open(bed_gz, "wb") as fout:
        subprocess.run(["bgzip", "-c"], stdin=fin, stdout=fout, check=True)
    subprocess.run(["tabix", "-f", "-p", "bed", str(bed_gz)], check=True)

    # Ensembl-named tabix BED (contigs `1` and `MT`) to exercise UCSC<->Ensembl
    # region-chromosome aliasing: a `-r chr1` / `-r chrM` query must find `1` /
    # `MT`. Sorted; MT sorts after the numeric contig.
    ens_bed = HERE / "tiny.ens.bed"
    ens_bed.write_text("1\t100\t200\tp1\n1\t500\t800\tp2\nMT\t10\t20\tmt1\n")
    ens_gz = HERE / "tiny.ens.bed.gz"
    if ens_gz.exists():
        ens_gz.unlink()
    with open(ens_bed, "rb") as fin, open(ens_gz, "wb") as fout:
        subprocess.run(["bgzip", "-c"], stdin=fin, stdout=fout, check=True)
    subprocess.run(["tabix", "-f", "-p", "bed", str(ens_gz)], check=True)
    ens_bed.unlink()   # keep only the bgzipped + indexed form
else:
    print("warn: bgzip/tabix not found; skipping tiny.bed.gz", file=sys.stderr)

# ── VCF ──────────────────────────────────────────────────────────────────────
vcf = """##fileformat=VCFv4.2
##INFO=<ID=AF,Number=1,Type=Float,Description="Allele frequency">
#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO
chr1\t100\trs1\tA\tG\t30\tPASS\tAF=0.5
chr1\t500\t.\tC\tT\t40\tPASS\tAF=0.1
chr1\t1500\t.\tG\tA\t50\tPASS\tAF=0.3
chr2\t200\t.\tT\tC\t35\tPASS\tAF=0.2
"""
(HERE / "tiny.vcf").write_text(vcf)

# tiny.csq.vcf: VEP's CSQ, no, one and several transcripts per record, with a
# sample column (--expand CSQ, --per-transcript; vvg's annotation choice).
(HERE / "tiny.csq.vcf").write_text("\n".join([
    "##fileformat=VCFv4.2",
    "##contig=<ID=chr1,length=10000>",
    '##INFO=<ID=DP,Number=1,Type=Integer,Description="Depth">',
    '##INFO=<ID=CSQ,Number=.,Type=String,Description="Consequence annotations from Ensembl VEP. '
    'Format: Allele|Consequence|IMPACT|SYMBOL|DISTANCE|gnomADe_AF">',
    '##FORMAT=<ID=GT,Number=1,Type=String,Description="Genotype">',
    "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1",
    "chr1\t100\trs1\tA\tG\t30\tPASS\tDP=8;CSQ=G|missense_variant|HIGH|BRCA2||0.01,"
    "G|upstream_gene_variant|MODIFIER|ZAR1L|412|\tGT\t0/1",
    "chr1\t200\t.\tC\tT\t40\tPASS\tDP=9\tGT\t1/1",
    "chr1\t300\t.\tG\tA\t50\tPASS\tCSQ=A|stop_gained|HIGH|TP53||0.25;DP=7\tGT\t0/1",
]) + "\n")
if have("bgzip") and have("tabix"):
    vcf_gz = HERE / "tiny.vcf.gz"
    if vcf_gz.exists():
        vcf_gz.unlink()
    with open(HERE / "tiny.vcf", "rb") as fin, open(vcf_gz, "wb") as fout:
        subprocess.run(["bgzip", "-c"], stdin=fin, stdout=fout, check=True)
    subprocess.run(["tabix", "-f", "-p", "vcf", str(vcf_gz)], check=True)

    # A TSV indexed by tabix, with a plain header line (skipped by -S 1) and
    # without one.
    recs = "".join(f"chr1\t{p}\t{2 * p}\tr{i:03d}\n" for i, p in enumerate(range(100, 2100, 100)))
    recs += "chr2\t5\t9\t007\n"
    for name, text, skip in (("tiny.header.tsv.gz", "chrom\tpos\tval\tid\n" + recs, "1"),
                             ("tiny.noheader.tsv.gz", recs, "0")):
        with open(HERE / name, "wb") as fout:
            subprocess.run(["bgzip", "-c"], input=text.encode(), stdout=fout, check=True)
        subprocess.run(["tabix", "-f", "-S", skip, "-s", "1", "-b", "2", "-e", "2", str(HERE / name)], check=True)

# ── FASTA ────────────────────────────────────────────────────────────────────
fa = """>seq1 chromosome 1
ACGTACGTACGTACGT
ACGTACGTACGTACGT
>seq2
GGGCCCAAATTT
>seq3 mitochondrial
TTTAAAACCCCGGGGAAAA
"""
(HERE / "tiny.fa").write_text(fa, newline="\n")   # LF: tiny.fa.fai's offsets assume it
with open(HERE / "tiny.fa", "rb") as src, gzip.open(HERE / "tiny.fa.gz", "wb") as dst:
    shutil.copyfileobj(src, dst)


def fai_lines(text):
    """The .fai of a FASTA (samtools faidx's five columns: name, length,
    offset of the first base, bases per line, bytes per line)."""
    out, off, name, length, first, lb, lw = [], 0, None, 0, 0, 0, 0
    for line in text.splitlines(keepends=True):
        if line.startswith(">"):
            if name is not None:
                out.append(f"{name}\t{length}\t{first}\t{lb}\t{lw}\n")
            name, length, first, lb, lw = line[1:].split()[0], 0, off + len(line), 0, 0
        else:
            if lb == 0:
                lb, lw = len(line.rstrip("\n")), len(line)
            length += len(line.rstrip("\n"))
        off += len(line)
    out.append(f"{name}\t{length}\t{first}\t{lb}\t{lw}\n")
    return "".join(out)

# -r on FASTA: the .fai next to tiny.fa, and a bgzipped copy with its .gzi
# (bgzip -i) and the same .fai (offsets are in uncompressed bytes).
(HERE / "tiny.fa.fai").write_text(fai_lines(fa), newline="\n")
if have("bgzip"):
    bgz_fa = HERE / "tiny.faidx.fa.gz"
    with open(HERE / "tiny.fa", "rb") as fin, open(bgz_fa, "wb") as fout:
        subprocess.run(["bgzip", "-c", "-i", "-I", str(bgz_fa) + ".gzi"],
                       stdin=fin, stdout=fout, check=True)
    (HERE / "tiny.faidx.fa.gz.fai").write_text(fai_lines(fa), newline="\n")

# ── 2bit (UCSC sequence container, hand-rolled) ─────────────────────────────
# Minimal 32-bit little-endian 2bit file with three short sequences.
# Format reference: https://genome.ucsc.edu/FAQ/FAQformat.html#format7
#
# Bases pack into 2 bits: T=0, C=1, A=2, G=3 (MSB-first within each byte).
import struct
def _encode_2bit(seq: str) -> tuple[bytes, list[tuple[int,int]]]:
    # Returns (packed_dna, n_blocks). N-blocks are contiguous runs of Ns;
    # the packed bytes for those bases use any value (we use T=0 fill).
    code = {"T": 0, "C": 1, "A": 2, "G": 3, "t": 0, "c": 1, "a": 2, "g": 3}
    n_blocks = []
    nrun_start = None
    cleaned = []
    for i, b in enumerate(seq):
        if b in ("N", "n"):
            cleaned.append("T")
            if nrun_start is None: nrun_start = i
        else:
            cleaned.append(b)
            if nrun_start is not None:
                n_blocks.append((nrun_start, i - nrun_start))
                nrun_start = None
    if nrun_start is not None:
        n_blocks.append((nrun_start, len(seq) - nrun_start))
    cleaned_s = "".join(cleaned)
    out = bytearray()
    for i in range(0, len(cleaned_s), 4):
        v = 0
        for j in range(4):
            v <<= 2
            if i + j < len(cleaned_s):
                v |= code[cleaned_s[i + j]]
        out.append(v)
    return bytes(out), n_blocks

_seqs = [
    ("chr1", "ACGTACGTACGTACGTACGT"),                # 20 bp, no Ns
    ("chr2", "ACGTNNNACGTACGTACGTACGTACGT"),         # 27 bp, one N-run
    ("chrM", "GGGCCCAAATTT"),                        # 12 bp
]
# Compute layout: header (16) + index entries (1+name+4 each) +
# per-seq seqRecords. We need the offsets before writing — compute
# in two passes.
index_bytes = sum(1 + len(n) + 4 for n, _ in _seqs)
header_size = 16
cursor = header_size + index_bytes
seq_records = []
offsets = []
for _name, _seq in _seqs:
    offsets.append(cursor)
    dna, nb = _encode_2bit(_seq)
    rec = struct.pack("<I", len(_seq))                    # dnaSize
    rec += struct.pack("<I", len(nb))                     # nBlockCount
    rec += b"".join(struct.pack("<I", s) for s, _ in nb)  # nBlockStarts
    rec += b"".join(struct.pack("<I", l) for _, l in nb)  # nBlockSizes
    rec += struct.pack("<I", 0)                           # maskBlockCount
    rec += struct.pack("<I", 0)                           # reserved
    rec += dna
    seq_records.append(rec)
    cursor += len(rec)

out = bytearray()
out += struct.pack("<IIII", 0x1A412743, 0, len(_seqs), 0)
for (name, _), off in zip(_seqs, offsets):
    nb = name.encode()
    out.append(len(nb))
    out += nb
    out += struct.pack("<I", off)
for rec in seq_records:
    out += rec
(HERE / "tiny.2bit").write_bytes(bytes(out))

# tiny.malformed.2bit: a header declaring 0xFFFFFFFF sequences over a 16-byte
# (header-only) file. The reader used to reserve() ~170 GB for the index up
# front (abort/OOM on systems without memory overcommit); it must now reject
# the impossible count cleanly.
(HERE / "tiny.malformed.2bit").write_bytes(
    struct.pack("<IIII", 0x1A412743, 0, 0xFFFFFFFF, 0))

# ── FASTQ ────────────────────────────────────────────────────────────────────
fq = """@read1 lane=1
ACGTACGTACGTACGT
+
IIIIIIIIIIIIIIII
@read2
TTTTAAAA
+
HHHHGGGG
@read3 short
GGG
+
III
"""
(HERE / "tiny.fq").write_text(fq)
with open(HERE / "tiny.fq", "rb") as src, gzip.open(HERE / "tiny.fq.gz", "wb") as dst:
    shutil.copyfileobj(src, dst)

# ── PAF (minimap2 pairwise alignments) ──────────────────────────────────────
paf = (
    "read1\t1000\t100\t900\t+\tchr1\t250000000\t5000\t5800\t750\t800\t60\tNM:i:50\n"
    "read2\t2000\t0\t2000\t-\tchr2\t300000000\t10000\t12000\t1900\t2000\t60\n"
    "read3\t500\t0\t500\t+\tchr1\t250000000\t30000\t30500\t480\t500\t30\tNM:i:20\tms:i:480\n"
)
(HERE / "tiny.paf").write_text(paf)
with open(HERE / "tiny.paf", "rb") as src, gzip.open(HERE / "tiny.paf.gz", "wb") as dst:
    shutil.copyfileobj(src, dst)

# ── LociSSD (Parquet + lociSSD_manifest in file-level KV metadata) ──────────
# Reference: /home/piotr/Sources/LociSSD/FORMAT_SPEC.md
# Only the manifest's presence matters for vv detection; we hand-craft a
# minimal valid manifest here instead of pulling in the full lociSSD package.
import json
loc = pa.table({
    "Chromosome":  pa.array(["chr1","chr1","chr1","chr2","chr2"], pa.string()),
    "Start":       pa.array([100, 500, 1000, 200, 1500], pa.int32()),
    "End":         pa.array([200, 800, 1200, 400, 1800], pa.int32()),
    "Name":        pa.array(["peak_0","peak_1","peak_2","peak_3","peak_4"], pa.string()),
    "Score":       pa.array([0.5, 0.7, 0.2, 0.9, 0.1], pa.float64()),
    "MaxEndSoFar": pa.array([200, 800, 1200, 400, 1800], pa.int32()),
})
manifest = json.dumps({
    "format_version": 2,
    "writer_version": "vv tests/data/generate.py",
    "created_utc":    "2026-05-07T00:00:00+00:00",
    "row_count":      5,
    "assembly":       "hg38",   # species omitted -> derived (Homo sapiens) in the banner
    "chromosomes": [
        {"name": "chr1", "rows": 3, "row_offset": 0,
         "min_start": 100,  "max_start": 1000, "max_end": 1200},
        {"name": "chr2", "rows": 2, "row_offset": 3,
         "min_start": 200,  "max_start": 1500, "max_end": 1800},
    ],
    "sort_keys": ["Chromosome", "Start", "End"],
    "default_compression": ["zstd", 3],
    "coord_dtype": "int32",
})
loc = loc.replace_schema_metadata({"lociSSD_manifest": manifest})
# Force 2 row groups (rows 0..1 and 2..4) so vv's row-group statistics
# pruning is actually exercised by region-query tests.
pq.write_table(loc, HERE / "tiny.lociss", compression="zstd", row_group_size=2)

# tiny.v3.lociss / tiny.v5.lociss / tiny.v9.lociss: the format-3 layout (no
# MaxEndSoFar column) in five row groups of two rows, so a window late in
# chr1 can skip the row groups that end before it — but not the first, whose
# (150, 5000) interval reaches every window. v3 lists its chromosomes as
# `chromosomes`, v5 as a `chromosome_table` (parallel arrays, no row_offset),
# and v9 states a format_version no reader knows.
_v3 = pa.table({
    "Chromosome": pa.array(["chr1"] * 6 + ["chr2"] * 3, pa.string()),
    "Start":      pa.array([100, 150, 500, 1000, 2000, 3000, 200, 1500, 2500], pa.int32()),
    "End":        pa.array([200, 5000, 800, 1200, 2100, 3300, 400, 1800, 2600], pa.int32()),
    "Name":       pa.array(["p%d" % i for i in range(9)], pa.string()),
})
_v3_common = {
    "writer_version": "vv tests/data/generate.py", "created_utc": "2026-12-03T00:00:00+00:00",
    "row_count": 9, "sort_keys": ["Chromosome", "Start", "End"], "row_group_size": 2,
    "coord_dtype": "int32", "coord_encoding": "end", "assembly": "hg38",
}
_v3_chroms = [
    {"name": "chr1", "rows": 6, "row_offset": 0, "min_start": 100, "max_start": 3000, "max_end": 5000, "max_length": None},
    {"name": "chr2", "rows": 3, "row_offset": 6, "min_start": 200, "max_start": 2500, "max_end": 2600, "max_length": None},
]
_v5_table = {"name": ["chr1", "chr2"], "rows": [6, 3], "min_start": [100, 200],
             "max_start": [3000, 2500], "max_end": [5000, 2600]}
for _name, _extra in (("tiny.v3.lociss", {"format_version": 3, "chromosomes": _v3_chroms}),
                      ("tiny.v5.lociss", {"format_version": 5, "chromosome_table": _v5_table}),
                      ("tiny.v9.lociss", {"format_version": 9, "chromosome_runs": [["chr1", 6], ["chr2", 3]]})):
    _t = _v3.replace_schema_metadata({"lociSSD_manifest": json.dumps({**_extra, **_v3_common})})
    pq.write_table(_t, HERE / _name, compression="zstd", row_group_size=2, write_page_index=True)

# tiny.paged.lociss: format 3 with a page index and many data pages per row
# group (two groups of 2,000 rows, a page per 100 rows), so a narrow window is
# read from single pages. Row 5 of chr1 is a long interval, (50, 20000): the
# first page stays a candidate for every window before 20000.
_pg_n1, _pg_n2 = 3000, 1000
_pg_start = [i * 10 for i in range(_pg_n1)] + [i * 25 for i in range(_pg_n2)]
_pg_end = [st + 15 for st in _pg_start]
_pg_end[5] = 20000
_pg = pa.table({
    "Chromosome": pa.array(["chr1"] * _pg_n1 + ["chr2"] * _pg_n2, pa.string()),
    "Start":      pa.array(_pg_start, pa.int32()),
    "End":        pa.array(_pg_end, pa.int32()),
    "Name":       pa.array(["n%d" % i for i in range(_pg_n1 + _pg_n2)], pa.string()),
    "Score":      pa.array([(i * 7919 % 1000) / 1000 for i in range(_pg_n1 + _pg_n2)], pa.float32()),
})
_pg_manifest = json.dumps({
    "format_version": 3, "writer_version": "vv tests/data/generate.py",
    "created_utc": "2026-12-03T00:00:00+00:00", "row_count": _pg_n1 + _pg_n2,
    "sort_keys": ["Chromosome", "Start", "End"], "row_group_size": 2000,
    "coord_dtype": "int32", "coord_encoding": "end", "assembly": "hg38",
    "chromosomes": [
        {"name": "chr1", "rows": _pg_n1, "row_offset": 0, "min_start": 0, "max_start": 29990, "max_end": 30005, "max_length": None},
        {"name": "chr2", "rows": _pg_n2, "row_offset": _pg_n1, "min_start": 0, "max_start": 24975, "max_end": 24990, "max_length": None},
    ],
})
pq.write_table(_pg.replace_schema_metadata({"lociSSD_manifest": _pg_manifest}), HERE / "tiny.paged.lociss",
               compression="zstd", row_group_size=2000, write_page_index=True, data_page_size=1,
               write_batch_size=100, use_dictionary=["Chromosome"])

# tiny.badcoord.lociss: a LociSSD file with a NULL in the (nullable) int Start
# column. --validate's per-row scan read each coordinate via std::stoll on the
# rendered cell; a null renders as the null symbol, which stoll cannot parse, so
# it threw std::invalid_argument and aborted the process. The columns are all the
# right (integer/string) types, so every schema check passes first — the crash
# hit on exactly the malformed file --validate exists to diagnose. Must now be a
# reported failure, not an abort.
badcoord = pa.table({
    "Chromosome":  pa.array(["chr1", "chr1", "chr1"], pa.string()),
    "Start":       pa.array([100, None, 300], pa.int32()),   # null coordinate
    "End":         pa.array([200, 250, 400], pa.int32()),
    "MaxEndSoFar": pa.array([200, 250, 400], pa.int32()),
})
_bc_manifest = json.dumps({
    "format_version": 2, "row_count": 3, "assembly": "hg38",
    "chromosomes": [{"name": "chr1", "rows": 3, "row_offset": 0}],
    "sort_keys": ["Chromosome", "Start", "End"], "coord_dtype": "int32",
})
badcoord = badcoord.replace_schema_metadata({"lociSSD_manifest": _bc_manifest})
pq.write_table(badcoord, HERE / "tiny.badcoord.lociss", compression="zstd")

# ── LociSSD v4 "colblock" (tiny.v4.lociss + .idx) ───────────────────────────
# A minimal hand-rolled v4 fixture (only pyarrow for the zstd frames). 2
# chromosomes, block_rows=3 → 2 blocks (a block never spans a chromosome),
# exercising codecs DELTA(Start)/LENGTH(End)/DICT(Strand)/FRONTCODE(ID)/RAW(Count)
# /BOOL(Flag), a NULL (Count row 1) and an empty string (ID row 1, distinct from
# null). Spec: Loci1/docs/lociss_columnar_format_spec.md. Lets the v4 reader be
# tested without the private `loci` package.
def _v4_zstd(b):
    return pa.compress(memoryview(b), codec="zstd", asbytes=True)
def _v4_chunk(payload, n, valid=None):
    if valid is None:
        body = b"\x00" + payload
    else:
        bm = bytearray((n + 7) // 8)
        for i, v in enumerate(valid):
            if v: bm[i >> 3] |= 1 << (i & 7)
        body = b"\x01" + bytes(bm) + payload
    return _v4_zstd(body)
def _v4_i32(vals):  # RAW int32 (placeholder 0 for null positions)
    return b"".join(struct.pack("<i", v if v is not None else 0) for v in vals)
def _v4_delta(vals):
    out = bytearray(); prev = 0
    for i, v in enumerate(vals):
        out += struct.pack("<i", v - (prev if i else 0)); prev = v
    return bytes(out)
def _v4_length(starts, ends):
    return b"".join(struct.pack("<i", e - s) for s, e in zip(starts, ends))
def _v4_dict(vals):
    uniq, idx = [], {}
    for v in vals:
        if v not in idx: idx[v] = len(uniq); uniq.append(v)
    blob = b"".join(u.encode() for u in uniq)
    offs = [0]
    for u in uniq: offs.append(offs[-1] + len(u.encode()))
    out = struct.pack("<I", len(uniq)) + b"".join(struct.pack("<I", o) for o in offs) + blob
    out += b"".join(struct.pack("<B", idx[v]) for v in vals)  # n_dict<=256 -> u8 codes
    return out
def _v4_frontcode(vals):
    lcp, slen, suf, prev = [], [], bytearray(), b""
    for v in vals:
        vb = v.encode(); l = 0
        while l < min(len(prev), len(vb)) and prev[l] == vb[l]: l += 1
        lcp.append(l); slen.append(len(vb) - l); suf += vb[l:]; prev = vb
    return (b"".join(struct.pack("<I", x) for x in lcp) +
            b"".join(struct.pack("<I", x) for x in slen) + bytes(suf))
def _v4_bool(vals):
    bm = bytearray((len(vals) + 7) // 8)
    for i, v in enumerate(vals):
        if v: bm[i >> 3] |= 1 << (i & 7)
    return bytes(bm)

_v4_blocks = [
    (0, {"Start": [100, 150, 200], "End": [101, 152, 201],
         "Strand": ["+", "-", "+"], "ID": ["rs1", "", "rs10"],
         "Count": [10, None, 30], "Flag": [True, False, True]}),
    (1, {"Start": [300, 350], "End": [301, 360],
         "Strand": ["-", "+"], "ID": ["rs100", "rs101"],
         "Count": [40, 50], "Flag": [False, True]}),
]
_v4_stored = ["Start", "End", "Strand", "ID", "Count", "Flag"]
_v4_schema = {"Start": "int32", "End": "int32", "Strand": "utf8",
              "ID": "utf8", "Count": "int32", "Flag": "bool"}
_v4_codecs = {"Start": 1, "End": 2, "Strand": 3, "ID": 4, "Count": 0, "Flag": 6}

_data = bytearray(b"LSB1" + bytes([4]) + b"\x00\x00\x00")
_off, _clen, _cids, _mins, _maxs, _nr, _pmax = [], [], [], [], [], [], []
_run = {}
for _cid, _rows in _v4_blocks:
    _n = len(_rows["Start"])
    _cids.append(_cid); _nr.append(_n)
    _mins.append(min(_rows["Start"])); _me = max(_rows["End"]); _maxs.append(_me)
    _run[_cid] = max(_run.get(_cid, -(1 << 62)), _me); _pmax.append(_run[_cid])
    for _col in _v4_stored:
        _vals = _rows[_col]
        _valid = [v is not None for v in _vals] if any(v is None for v in _vals) else None
        _cc = _v4_codecs[_col]
        if   _cc == 0: _pay = _v4_i32(_vals)
        elif _cc == 1: _pay = _v4_delta(_vals)
        elif _cc == 2: _pay = _v4_length(_rows["Start"], _vals)
        elif _cc == 3: _pay = _v4_dict([v if v is not None else "" for v in _vals])
        elif _cc == 4: _pay = _v4_frontcode([v if v is not None else "" for v in _vals])
        elif _cc == 6: _pay = _v4_bool([bool(v) for v in _vals])
        _ck = _v4_chunk(_pay, _n, _valid)
        _off.append(len(_data)); _clen.append(len(_ck)); _data += _ck

_meta = {"format_version": 4, "writer_version": "vv tests/data/generate.py",
         "stored": _v4_stored, "schema": _v4_schema, "codecs": _v4_codecs,
         "coord_dtype": "int32", "block_rows": 3, "row_count": sum(_nr),
         "rank_to_name": {"0": "chr1", "1": "chr2"},
         "assembly": "hg38", "species": None}
_mb = json.dumps(_meta).encode()
_idx = bytearray(b"LSI1" + bytes([1]) + b"\x00\x00\x00")
_idx += struct.pack("<IIII", len(_v4_blocks), len(_v4_stored), 0, len(_mb)) + _mb
_idx += b"".join(struct.pack("<i", x) for x in _cids)
_idx += b"".join(struct.pack("<i", x) for x in _mins)
_idx += b"".join(struct.pack("<i", x) for x in _maxs)
_idx += b"".join(struct.pack("<I", x) for x in _nr)
_idx += b"".join(struct.pack("<i", x) for x in _pmax)
_idx += b"".join(struct.pack("<Q", x) for x in _off)
_idx += b"".join(struct.pack("<I", x) for x in _clen)
(HERE / "tiny.v4.lociss").write_bytes(bytes(_data))
(HERE / "tiny.v4.lociss.idx").write_bytes(bytes(_idx))

# V4.1 single-file variant (tiny.v41.lociss, no sidecar): same chunks + the LSI1
# index stored INLINE, located by a 24-byte LSIX trailer at EOF. Header offset-5
# flags byte has bit0 (INLINE_INDEX) set; the chunks keep their offsets (8+), so
# the index's col_offset pointers stay valid. (Spec §8a.)
_v41 = bytearray(b"LSB1" + bytes([4, 1, 0, 0])) + bytes(_data[8:])  # version 4, flags bit0=1
_v41_off = len(_v41)                                                # == len(_data)
_v41 += _idx
_v41 += struct.pack("<QQ", _v41_off, len(_idx)) + b"LSIX" + bytes([1, 0, 0, 0])
(HERE / "tiny.v41.lociss").write_bytes(bytes(_v41))

# ── Hostile / malformed v4 fixtures (memory-safety hardening) ────────────────
# A single-block v4 sidecar file whose one column carries a hand-crafted chunk
# body (pre-zstd: has_nulls byte + codec payload). Used to prove the reader
# rejects corrupt DICT/ARENA offsets and decompression bombs instead of reading
# out of bounds. `vv` must exit non-zero cleanly (never crash) on these.
def _v4_hostile(name, colname, type_str, codec_id, n, body):
    data = bytearray(b"LSB1" + bytes([4, 0, 0, 0]))   # v4 sidecar header, flags=0
    ck = _v4_zstd(body)
    off, clen = len(data), len(ck)
    data += ck
    meta = {"format_version": 4, "writer_version": "vv test-hostile",
            "stored": [colname], "schema": {colname: type_str},
            "codecs": {colname: codec_id}, "coord_dtype": "int32",
            "block_rows": n, "row_count": n, "rank_to_name": {"0": "chr1"},
            "assembly": "hg38", "species": None}
    mb = json.dumps(meta).encode()
    idx = bytearray(b"LSI1" + bytes([1, 0, 0, 0]))
    idx += struct.pack("<IIII", 1, 1, 0, len(mb)) + mb
    idx += struct.pack("<iiiIi", 0, 0, 1, n, 1)       # cid,min_start,max_end,n_rows,pmax
    idx += struct.pack("<Q", off) + struct.pack("<I", clen)
    (HERE / name).write_bytes(bytes(data))
    (HERE / (name + ".idx")).write_bytes(bytes(idx))

# 1) DICT with a non-monotone offset (off[1] < off[0]) → length would underflow.
_baddict = struct.pack("<I", 1) + struct.pack("<II", 5, 0) + b"\x00\x00"  # n_dict=1, off=[5,0], codes
_v4_hostile("tiny.v4.baddict.lociss", "Name", "utf8", 3, 2, b"\x00" + _baddict)
# 2) ARENA with an offset past the blob (o1=100 > 3-byte blob).
_badarena = struct.pack("<III", 0, 100, 100) + b"abc"                     # off[n+1]=off[3]
_v4_hostile("tiny.v4.badarena.lociss", "Name", "utf8", 5, 2, b"\x00" + _badarena)
# 3) Valid single-string column with NO Start/End — a -r query must error, not OOB.
_okdict = struct.pack("<I", 1) + struct.pack("<II", 0, 3) + b"abc" + b"\x00\x00"
_v4_hostile("tiny.v4.nocoord.lociss", "Name", "utf8", 3, 2, b"\x00" + _okdict)
# 5) Start / End declared as a non-int type (int8). decode_colblock honours the
#    declared schema type, but the region-overlap path cast the decoded array to
#    Int32Array unconditionally, reading 4 bytes per 1-byte element — a heap
#    over-read past the padded Arrow buffer once the column is wide enough (n=64
#    here). Must be rejected at open. Two columns, so it can't use _v4_hostile.
def _v4_badcoordtype():
    def _raw(payload):
        return _v4_zstd(b"\x00" + payload)   # has_nulls=0, then raw int8 payload
    _n = 64
    _sc = _raw(bytes([(10 + i) & 0x7f for i in range(_n)]))
    _ec = _raw(bytes([(50 + i) & 0x7f for i in range(_n)]))
    _data = bytearray(b"LSB1" + bytes([4, 0, 0, 0]))
    _os = len(_data); _data += _sc
    _oe = len(_data); _data += _ec
    _meta = {"format_version": 4, "writer_version": "vv test-hostile",
             "stored": ["Start", "End"], "schema": {"Start": "int8", "End": "int8"},
             "codecs": {"Start": 0, "End": 0}, "coord_dtype": "int32",
             "block_rows": _n, "row_count": _n, "rank_to_name": {"0": "chr1"},
             "assembly": "hg38", "species": None}
    _mb = json.dumps(_meta).encode()
    _idx = bytearray(b"LSI1" + bytes([1, 0, 0, 0]))
    _idx += struct.pack("<IIII", 1, 2, 0, len(_mb)) + _mb          # n_blocks=1, n_cols=2
    _idx += struct.pack("<i", 0) + struct.pack("<i", 0) + struct.pack("<i", 200)
    _idx += struct.pack("<I", _n) + struct.pack("<i", 200)         # n_rows, prefix_max_end
    _idx += struct.pack("<QQ", _os, _oe)                          # col_offset (SoA)
    _idx += struct.pack("<II", len(_sc), len(_ec))                # col_clen  (SoA)
    (HERE / "tiny.v4.badcoordtype.lociss").write_bytes(bytes(_data))
    (HERE / "tiny.v4.badcoordtype.lociss.idx").write_bytes(bytes(_idx))
_v4_badcoordtype()

# 4) zstd decompression bomb: a tiny compressed chunk inflating past the ~64 MiB
#    cap (n=1 → max_out ≈ 64 MiB). Body is 65 MiB of zeros → a few bytes zstd'd.
_v4_hostile("tiny.v4.zbomb.lociss", "V", "int8", 0, 1, bytes(65 << 20))

# ── SQLite (two tables: peaks + samples) ────────────────────────────────────
import sqlite3
sqlite_path = HERE / "tiny.sqlite"
if sqlite_path.exists():
    sqlite_path.unlink()
con = sqlite3.connect(sqlite_path)
cur = con.cursor()
cur.execute("""CREATE TABLE peaks(
    chrom TEXT NOT NULL, start INTEGER, end INTEGER,
    score REAL, name TEXT)""")
cur.executemany("INSERT INTO peaks VALUES(?,?,?,?,?)", [
    ("chr1", 100, 200, 5.2, "p1"),
    ("chr1", 500, 800, 8.1, "p2"),
    ("chr2", 1000, 1300, 3.4, "p3"),
])
cur.execute("""CREATE TABLE samples(
    sample_id INTEGER PRIMARY KEY, name TEXT, depth REAL)""")
cur.executemany("INSERT INTO samples VALUES(?,?,?)", [
    (1, "sampleA", 12.5),
    (2, "sampleB", 8.7),
    (3, "sampleC", 15.1),
])
con.commit()
con.close()

# tiny.types.sqlite: exercises NUMERIC-affinity columns (DATE / NUMERIC /
# DATETIME / BOOLEAN). These used to be mapped to Arrow double and read via
# sqlite3_column_double, which corrupted text dates ('2026-06-10' → 2026.0)
# and rounded 64-bit integers beyond a double's 2^53 exact range.
types_path = HERE / "tiny.types.sqlite"
if types_path.exists():
    types_path.unlink()
con = sqlite3.connect(types_path)
cur = con.cursor()
cur.execute("""CREATE TABLE events(
    d DATE, ts DATETIME, big NUMERIC, flag BOOLEAN, label TEXT)""")
cur.executemany("INSERT INTO events VALUES(?,?,?,?,?)", [
    # 9007199254740993 == 2**53 + 1, NOT exactly representable as a double.
    ("2026-06-10", "2026-06-10 12:34:56", 9007199254740993, 1, "alpha"),
    ("2025-01-02", "2025-01-02 00:00:00", 9007199254740995, 0, "beta"),
])
con.commit()
con.close()

# tiny.quoteid.sqlite: a table whose name contains a double quote (a"b). vv
# quotes the table name when building its PRAGMA / SELECT, so without escaping
# the embedded quote it produced the malformed (and, for an untrusted DB,
# injectable) SQL `"a"b"` and failed to open the table.
quote_path = HERE / "tiny.quoteid.sqlite"
if quote_path.exists():
    quote_path.unlink()
con = sqlite3.connect(quote_path)
cur = con.cursor()
cur.execute('CREATE TABLE "a""b" (id INTEGER, label TEXT)')
cur.executemany('INSERT INTO "a""b" VALUES(?,?)', [(1, "hello"), (2, "world")])
con.commit()
con.close()

# ── GTF (gencode-shaped, for --expand attributes) ────────────────────────────
# No .gff/.gtf fixture existed. Shaped like real gencode: GTF-style
# `key "value";` attributes, a repeated `tag` key (gencode repeats it), and a
# key that appears only on LATER rows (`exon_number`) so the documented
# "-n preview and a full scan can disagree on the schema" case is testable.
with open(HERE / "tiny.gtf", "w") as f:
    f.write("##description: evidence-based test fixture\n")
    f.write("##provider: GENCODE\n")
    rows = [
        ("gene",       11869, 14409,
         'gene_id "ENSG00000223972.5"; gene_type "pseudogene"; '
         'gene_name "DDX11L1"; level 2; tag "basic"; tag "Ensembl_canonical";'),
        ("transcript", 11869, 14409,
         'gene_id "ENSG00000223972.5"; transcript_id "ENST00000456328.2"; '
         'gene_name "DDX11L1"; transcript_support_level "1"; tag "basic";'),
        ("exon",       11869, 12227,
         'gene_id "ENSG00000223972.5"; transcript_id "ENST00000456328.2"; '
         'exon_number 1; gene_name "DDX11L1";'),
        ("exon",       12613, 12721,
         'gene_id "ENSG00000223972.5"; transcript_id "ENST00000456328.2"; '
         'exon_number 2; gene_name "DDX11L1";'),
    ]
    for feat, beg, end, attrs in rows:
        f.write("chr1\tHAVANA\t%s\t%d\t%d\t.\t+\t.\t%s\n" % (feat, beg, end, attrs))

# ── BAM (for --pileup tests; needs pysam) ────────────────────────────────────
# Generate a sorted + indexed BAM with three reads on chr1:100 covering
# positions 100–119, so the pileup engine emits 20 rows when invoked.
try:
    import pysam                                              # type: ignore
except ImportError:
    print("warn: pysam not found; skipping tiny.bam", file=sys.stderr)
else:
    bam_path = HERE / "tiny.bam"
    if bam_path.exists():
        bam_path.unlink()
    bai_path = HERE / "tiny.bam.bai"
    if bai_path.exists():
        bai_path.unlink()
    bam_header = {
        "HD": {"VN": "1.6", "SO": "coordinate"},
        "SQ": [
            {"SN": "chr1", "LN": 1000},
            {"SN": "chr2", "LN": 1000},
        ],
    }
    # 3 reads spanning chr1:100-119 with deliberate mismatches at pos 105
    # so the decoded pileup shows non-zero off-ref counts.
    reads = [
        # forward strand, 20bp, all match-T except pos 105 (offset 5) = G
        ("r1", 99,  "TTTTTGTTTTTTTTTTTTTT", 0,    True),
        # reverse strand, 20bp, all match-T except pos 105 = G
        ("r2", 99,  "TTTTTGTTTTTTTTTTTTTT", 16,   True),
        # forward strand starting at pos 102, only 17bp long (covers 102-118)
        ("r3", 101, "TTTGTTTTTTTTTTTTT",     0,    True),
    ]
    # Optional (aux) tags for --tags. NM/AS (integer) and BC (string) on every
    # read; the float Xf only on r1/r3, so r2's Xf column reads null. The mix of
    # SAM types exercises the int / double / string tag columns.
    bam_tags = {
        "r1": [("NM", 1, "i"), ("AS", 98,  "i"), ("BC", "AAAA", "Z"), ("Xf", 0.5, "f")],
        "r2": [("NM", 1, "i"), ("AS", 98,  "i"), ("BC", "CCCC", "Z")],
        "r3": [("NM", 0, "i"), ("AS", 100, "i"), ("BC", "GGGG", "Z"), ("Xf", 0.9, "f")],
    }
    with pysam.AlignmentFile(str(bam_path), "wb", header=bam_header) as bf:
        for (qn, pos0, seq, flag, _) in reads:
            r = pysam.AlignedSegment(header=bf.header)
            r.query_name = qn
            r.flag = flag
            r.reference_id = 0
            r.reference_start = pos0
            r.mapping_quality = 60
            r.cigarstring = f"{len(seq)}M"
            r.query_sequence = seq
            r.query_qualities = pysam.qualitystring_to_array("I" * len(seq))
            r.next_reference_id = -1
            r.next_reference_start = -1
            r.template_length = 0
            r.set_tags(bam_tags[qn])
            bf.write(r)
    pysam.index(str(bam_path))

    # tiny.pileupfilters.bam: one read per samtools mpileup default filter —
    # a duplicate, a secondary, a QC-fail and a placed unmapped read (excluded
    # by --ff UNMAP,SECONDARY,QCFAIL,DUP), a read with base qualities below 13
    # (dropped by -Q 13), a MAPQ 5 read (kept; -q 20 drops it), an orphan
    # (paired, not proper; dropped unless -A), an overlapping proper pair
    # (overlap removal merges their qualities), a deletion, a spliced read and
    # a stretch covered only by low-quality bases (depth 0, `*`). The --pileup
    # tests compare vv against samtools' output on it.
    pf_path = HERE / "tiny.pileupfilters.bam"
    for stale in (pf_path, HERE / "tiny.pileupfilters.bam.bai"):
        if stale.exists():
            stale.unlink()
    pf_sam = HERE / "_pileupfilters.sam"
    pf_sam.write_text(
        "@HD\tVN:1.6\tSO:coordinate\n@SQ\tSN:chr1\tLN:1000\n"
        "ok\t0\tchr1\t100\t60\t8M\t*\t0\t0\tACGTACGT\tIIIIIIII\n"
        "dup\t1024\tchr1\t100\t60\t8M\t*\t0\t0\tACGTACGT\tIIIIIIII\n"
        "sec\t256\tchr1\t100\t60\t8M\t*\t0\t0\tACGTACGT\tIIIIIIII\n"
        "qc\t512\tchr1\t100\t60\t8M\t*\t0\t0\tACGTACGT\tIIIIIIII\n"
        "unmap\t4\tchr1\t100\t0\t*\t*\t0\t0\tACGTACGT\tIIIIIIII\n"
        "lowbq\t0\tchr1\t100\t60\t8M\t*\t0\t0\tTTTTTTTT\t+++++III\n"
        "lowmq\t0\tchr1\t101\t5\t8M\t*\t0\t0\tGGGGGGGG\tIIIIIIII\n"
        "orphan\t65\tchr1\t102\t60\t8M\t*\t500\t0\tCCCCCCCC\tIIIIIIII\n"
        "pairA\t99\tchr1\t103\t60\t6M\t=\t105\t8\tAAAAAA\tIIIIII\n"
        "pairA\t147\tchr1\t105\t60\t6M\t=\t103\t-8\tAAAAAA\t555555\n"
        "del2\t16\tchr1\t199\t60\t8M\t*\t0\t0\tGGGGGGGG\t5555+555\n"
        "del\t0\tchr1\t200\t60\t3M2D3M\t*\t0\t0\tACGTAC\tI+III+\n"
        "spl\t0\tchr1\t300\t60\t3M10N3M\t*\t0\t0\tACGACG\tIII+II\n"
        "spl2\t0\tchr1\t305\t60\t6M\t*\t0\t0\tTTTTTT\t++++++\n"
        "onlylow\t0\tchr1\t400\t60\t4M\t*\t0\t0\tAAAA\t++++\n")
    pysam.sort("-o", str(pf_path), str(pf_sam))
    pysam.index(str(pf_path))
    pf_sam.unlink()

    # Reference FASTA for reference-aware pileup (`vv --pileup -f`). chr1 is all
    # T over the covered region 100-119 EXCEPT it keeps T at pos 105 — where the
    # reads carry a G — so that column shows a mismatch (G/g) while every other
    # column matches (./,). Pos 110 is lowercase 't' to exercise ref-column
    # uppercasing + case-insensitive matching. Byte-checked vs `samtools mpileup
    # -B -f` (vv does no BAQ, hence -B).
    ref_fa = HERE / "tiny.pileup.fa"
    win = "T" * 10 + "t" + "T" * 9                 # positions 100..119 (110 = 't')
    chr1_ref = "A" * 99 + win + "A" * (1000 - 119)  # 1-based; length 1000
    assert len(chr1_ref) == 1000
    with open(ref_fa, "w") as f:
        f.write(">chr1\n" + chr1_ref + "\n")
        f.write(">chr2\n" + "A" * 1000 + "\n")
    if (HERE / "tiny.pileup.fa.fai").exists():
        (HERE / "tiny.pileup.fa.fai").unlink()
    pysam.faidx(str(ref_fa))

    # tiny.cram: the same three reads as tiny.bam, CRAM-encoded against
    # tiny.pileup.fa (which was just written above, so no network reference
    # lookup is needed). Exercises `-r` on CRAM and `-f/--fasta` as the
    # reference for CRAM decoding — CRAM stores bases as differences from a
    # reference, so without one htslib falls back to $REF_PATH / $REF_CACHE.
    cram_path = HERE / "tiny.cram"
    for stale in (cram_path, HERE / "tiny.cram.crai"):
        if stale.exists():
            stale.unlink()
    pysam.view("-C", "-T", str(ref_fa), "-o", str(cram_path), str(bam_path),
               catch_stdout=False)
    pysam.index(str(cram_path))

    # tiny.noref.cram: tiny.cram with its @SQ UR pointing at a FASTA that does
    # not exist — a CRAM whose reference has to be found (-f, the config's
    # "reference =" lines, vvg's Choose Reference). Run with REF_PATH /
    # REF_CACHE pointing nowhere so htslib cannot fetch it by MD5.
    if have("samtools"):
        hdr = pysam.view("-H", str(cram_path))
        hdr_file = HERE / "tiny.noref.header.sam"
        hdr_file.write_text(re.sub(r"UR:[^\t\n]*", "UR:/nonexistent/tiny.pileup.fa", hdr))
        (HERE / "tiny.noref.cram").write_bytes(
            subprocess.run(["samtools", "reheader", str(hdr_file), str(cram_path)],
                           check=True, capture_output=True).stdout)
        hdr_file.unlink()
    else:
        print("warn: samtools not found; keeping tiny.noref.cram", file=sys.stderr)

    # tiny.splice.bam: reads with a reference skip (CIGAR N, e.g. an RNA-seq
    # intron) and a deletion (CIGAR D), on both strands, so --pileup can be
    # checked byte-for-byte against `samtools mpileup`. Refskips must render as
    # '>' / '<' (not '*'), and del/refskip quality columns use the real base
    # quality, never '*'.
    sp_path = HERE / "tiny.splice.bam"
    for p in (sp_path, HERE / "tiny.splice.bam.bai"):
        if p.exists():
            p.unlink()
    sp_reads = [
        ("sfwd", 0,  "5M3N5M", "AAAAACCCCC", 0),    # refskip, forward → '>'
        ("srev", 0,  "5M3N5M", "GGGGGTTTTT", 16),   # refskip, reverse → '<'
        ("sdel", 20, "5M3D5M", "AAAAACCCCC", 0),    # deletion → '*'
    ]
    with pysam.AlignmentFile(str(sp_path), "wb", header=bam_header) as bf:
        for (qn, pos0, cig, seq, flag) in sp_reads:
            r = pysam.AlignedSegment(header=bf.header)
            r.query_name = qn
            r.flag = flag
            r.reference_id = 0
            r.reference_start = pos0
            r.mapping_quality = 60
            r.cigarstring = cig
            r.query_sequence = seq
            r.query_qualities = pysam.qualitystring_to_array("I" * len(seq))
            r.next_reference_id = -1
            r.next_reference_start = -1
            bf.write(r)
    pysam.index(str(sp_path))

    # tiny.noseq.bam / tiny.noseqins.bam: reads with SEQ='*' (l_qseq == 0) but a
    # full CIGAR. This is legal SAM — an aligner may store the alignment without
    # the query bases — and htslib decodes it, so it reaches the pileup. The
    # pileup base is read at a CIGAR-derived query offset; with no query bases
    # that offset ran past the packed SEQ array, an out-of-bounds read of heap
    # bytes rendered as base calls, and past the allocation it faulted. The
    # 20000M read exercises the base-column read; the 1M20000I1M read exercises
    # the insertion-expansion read. The CIGAR lengths are large enough that the
    # over-read crosses the record allocation, so the ASan/UBSan job aborts on a
    # regression; a bounded reader prints 'N' for the missing bases and exits 0.
    for _name, _cigar in (("tiny.noseq.bam", "20000M"),
                          ("tiny.noseqins.bam", "1M20000I1M")):
        _p = HERE / _name
        if _p.exists():
            _p.unlink()
        with pysam.AlignmentFile(str(_p), "wb", header=bam_header) as bf:
            r = pysam.AlignedSegment(header=bf.header)
            r.query_name = "r1"
            r.flag = 0
            r.reference_id = 0
            r.reference_start = 0
            r.mapping_quality = 60
            r.cigarstring = _cigar
            r.query_sequence = None          # SEQ = '*'  -> l_qseq = 0
            r.next_reference_id = -1
            r.next_reference_start = -1
            r.template_length = 0
            bf.write(r)
        # Whole-file --pileup does not need an index, so none is written.

    # tiny.unmapped.bam: mapped, placed-unmapped (flag 4 with a position, as a
    # mate's) and unplaced unmapped reads, coordinate-sorted and indexed, for
    # the index record counts of --contigs / --count. samtools idxstats:
    #   chr1 1000 3 0 / chr2 1000 1 2 / * 0 0 3   (9 records)
    _um = HERE / "tiny.unmapped.bam"
    _um_reads = [  # (name, flag, ref_id, pos0, cigar)
        ("m1", 0,   0, 10,  "4M"), ("m2", 16,  0, 20, "4M"), ("m3", 256, 0, 30, "4M"),
        ("m4", 0,   1, 5,   "4M"), ("p1", 4,   1, 50, None), ("p2", 4,   1, 60, None),
        ("u1", 4,  -1, -1,  None), ("u2", 4,  -1, -1, None), ("u3", 4,  -1, -1, None),
    ]
    with pysam.AlignmentFile(str(_um), "wb", header=bam_header) as bf:
        for (qn, flag, ref, pos0, cig) in _um_reads:
            r = pysam.AlignedSegment(header=bf.header)
            r.query_name = qn
            r.flag = flag
            r.reference_id = ref
            r.reference_start = pos0
            r.mapping_quality = 60 if cig else 0
            if cig:
                r.cigarstring = cig
            r.query_sequence = "ACGT"
            r.query_qualities = pysam.qualitystring_to_array("IIII")
            r.next_reference_id = -1
            r.next_reference_start = -1
            bf.write(r)
    pysam.index(str(_um))

# ── samtools mpileup (single-sample + two-sample fixtures) ──────────────────
# Real samtools mpileup output. Six columns for single-sample; the
# two-sample variant has 3 + 3*2 = 9 columns.
# Hand-crafted to be self-consistent: depth == count of base events in the
# bases column == length of the quals column (after the decoder consumes
# `^X` start markers, `$` end markers, and `+N<seq>` / `-N<seq>` indels).
# Row 1 carries a single mismatch (C) on each strand, plus one insertion
# and one deletion attached to forward-strand reads, so the decoded view
# has non-zero values across the allele / indel columns.
mpileup_single = (
    "chr1\t100\tA\t12\t.+2AC.,,..C,c-1G,..\tIHGFGHIGFGFG\n"
    "chr1\t101\tG\t13\t..,GG.gg..,.,\tIHHHGGGHGFFFG\n"
    "chr1\t102\tT\t8\t..,..,,.\tHHHGGGFG\n"
    "chr2\t500\tC\t20\t..,,...,..,.,..,..,.\tHGFFGGGFGGFFGGFFGGFG\n"
)
(HERE / "tiny.mpileup").write_text(mpileup_single)

mpileup_multi = (
    "chr1\t100\tA\t12\t..,,..C,c,..\tIHGFGHIGFGFG\t5\t..,.,\tHGFGF\n"
    "chr1\t101\tG\t13\t..,GG.gg..,.,\tIHHHGGGHGFFFG\t4\t...G\tHGFG\n"
    "chr2\t500\tC\t20\t..,,...,..,.,..,..,.\tHGFFGGGFGGFFGGFFGGFG\t7\t..,..,.\tGFGFGFG\n"
)
(HERE / "tiny.multi.mpileup").write_text(mpileup_multi)

# Bgzip + tabix index the single-sample file so range queries are exercised.
# Mpileup uses single-position records, so tabix gets `-s 1 -b 2 -e 2`.
if have("bgzip") and have("tabix"):
    mp_gz = HERE / "tiny.mpileup.gz"
    if mp_gz.exists():
        mp_gz.unlink()
    with open(HERE / "tiny.mpileup", "rb") as fin, open(mp_gz, "wb") as fout:
        subprocess.run(["bgzip", "-c"], stdin=fin, stdout=fout, check=True)
    subprocess.run(["tabix", "-f", "-s", "1", "-b", "2", "-e", "2", str(mp_gz)],
                   check=True)

# ── OpenDocument Spreadsheet (.ods, two sheets, requires odfpy) ──────────────
try:
    from odf.opendocument import OpenDocumentSpreadsheet
    from odf.table import Table, TableRow, TableCell
    from odf.text import P
except ImportError:
    print("warn: odfpy not found; skipping tiny.ods", file=sys.stderr)
else:
    ods_path = HERE / "tiny.ods"
    if ods_path.exists():
        ods_path.unlink()
    ods = OpenDocumentSpreadsheet()

    def _add_sheet(name, rows):
        t = Table(name=name)
        for row in rows:
            tr = TableRow()
            for cell in row:
                # Distinguish strings from numerics so the typed value
                # attributes get set (lets Arrow CSV infer correctly).
                if isinstance(cell, str):
                    tc = TableCell(valuetype="string")
                else:
                    tc = TableCell(valuetype="float", value=str(cell))
                tc.addElement(P(text=str(cell)))
                tr.addElement(tc)
            t.addElement(tr)
        ods.spreadsheet.addElement(t)

    _add_sheet("peaks", [
        ["chrom", "start", "end", "score", "name"],
        ["chr1",  100,     200,   5.2,     "p1"],
        ["chr1",  500,     800,   8.1,     "p2"],
        ["chr2",  1000,    1300,  3.4,     "p3"],
    ])
    _add_sheet("samples", [
        ["sample_id", "name", "depth"],
        [1, "sampleA", 12.5],
        [2, "sampleB", 8.7],
        [3, "sampleC", 15.1],
    ])
    ods.save(str(ods_path))

    # tiny.fods: the same workbook as flat OpenDocument — content.xml as a
    # standalone XML document (root office:document instead of
    # office:document-content), the way `soffice --convert-to fods` stores it.
    import zipfile
    with zipfile.ZipFile(ods_path) as z:
        content = z.read("content.xml").decode("utf-8")
    content = content.replace(
        "<office:document-content",
        '<office:document office:mimetype="application/vnd.oasis.opendocument.spreadsheet"', 1)
    content = content.replace("</office:document-content>", "</office:document>")
    (HERE / "tiny.fods").write_text(content, encoding="utf-8")

# ── Ragged ODS: a row wider than the header (.ods) ───────────────────────────
# A 3-column header followed by a 4-column data row. The reader used to lock the
# width to the header and Arrow's CSV reader then rejected the whole sheet
# ("Expected 3 columns, got 4"). The fix pads every row to the widest, naming
# the header's overflow column "col4".
try:
    from odf.opendocument import OpenDocumentSpreadsheet
    from odf.table import Table, TableRow, TableCell
    from odf.text import P
except ImportError:
    print("warn: odfpy not found; skipping tiny.ragged.ods", file=sys.stderr)
else:
    rg_path = HERE / "tiny.ragged.ods"
    if rg_path.exists():
        rg_path.unlink()
    doc = OpenDocumentSpreadsheet()
    t = Table(name="ragged")
    for row in [["chrom", "start", "end"],
                ["chr1", 100, 200],
                ["chr2", 300, 400, "EXTRA"],   # wider than the header
                ["chr3", 500]]:                # shorter than the header
        tr = TableRow()
        for cell in row:
            tc = (TableCell(valuetype="string") if isinstance(cell, str)
                  else TableCell(valuetype="float", value=str(cell)))
            tc.addElement(P(text=str(cell)))
            tr.addElement(tc)
        t.addElement(tr)
    doc.spreadsheet.addElement(t)
    doc.save(str(rg_path))

    # tiny.merged.ods: a horizontally-merged (column-spanned) cell. The value
    # sits in the merge's top-left cell; the spanned columns are filled by
    # table:covered-table-cell elements. The reader dropped those covered cells,
    # so every column after a merge shifted left — here "x"/"y" landed under
    # b/c instead of c/d. The merge is on the second row: [M spans a+b], then
    # x under c and y under d, so the aligned row is M, "", x, y.
    from odf.table import CoveredTableCell        # type: ignore
    mg_path = HERE / "tiny.merged.ods"
    if mg_path.exists():
        mg_path.unlink()
    mdoc = OpenDocumentSpreadsheet()
    mt = Table(name="merged")
    hr = TableRow()
    for h in ("a", "b", "c", "d"):
        hc = TableCell(valuetype="string"); hc.addElement(P(text=h))
        hr.addElement(hc)
    mt.addElement(hr)
    dr = TableRow()
    mc = TableCell(valuetype="string", numbercolumnsspanned=2,
                   numberrowsspanned=1)
    mc.addElement(P(text="M")); dr.addElement(mc)
    dr.addElement(CoveredTableCell())            # the covered grid position
    for val in ("x", "y"):
        c = TableCell(valuetype="string"); c.addElement(P(text=val))
        dr.addElement(c)
    mt.addElement(dr)
    mdoc.spreadsheet.addElement(mt)
    mdoc.save(str(mg_path))

    # tiny.rowrep.ods: a *non-empty* row carrying table:number-rows-repeated.
    # The reader used to ignore the attribute and emit the row once, silently
    # dropping the duplicates. The "dup" row (repeat=3) must yield 3 rows, so
    # the sheet has 5 data rows total (a + dup×3 + z) under a 2-column header.
    rr_path = HERE / "tiny.rowrep.ods"
    if rr_path.exists():
        rr_path.unlink()
    rdoc = OpenDocumentSpreadsheet()
    rt = Table(name="rep")

    def _rr_cell(c):
        tc = (TableCell(valuetype="string") if isinstance(c, str)
              else TableCell(valuetype="float", value=str(c)))
        tc.addElement(P(text=str(c)))
        return tc

    def _rr_row(cells, repeat=None):
        tr = TableRow(numberrowsrepeated=str(repeat)) if repeat else TableRow()
        for c in cells:
            tr.addElement(_rr_cell(c))
        rt.addElement(tr)

    _rr_row(["k", "v"])                # header
    _rr_row(["a", 1])
    _rr_row(["dup", 9], repeat=3)      # non-empty row repeated 3×
    _rr_row(["z", 2])
    rdoc.spreadsheet.addElement(rt)
    rdoc.save(str(rr_path))

# ── HDF5 / AnnData fixtures ──────────────────────────────────────────────────
# tiny.h5ad: small AnnData with a CSR-sparse X, two obs columns
# (one categorical), one var column, one obsm embedding. Exercises
# the AnnData layout parser (summary + obs + var + X-preview + obsm tabs).
# tiny.h5: plain HDF5 with nested groups + a 1-D and a 2-D dataset to
# exercise the generic hierarchy walker + dataset readers.
try:
    import h5py                                              # type: ignore
    import numpy as np                                       # type: ignore
except ImportError:
    print("warn: h5py / numpy not found; skipping tiny.h5 / tiny.h5ad",
          file=sys.stderr)
else:
    # Plain HDF5 file with a group hierarchy and two datasets.
    h5_path = HERE / "tiny.h5"
    if h5_path.exists():
        h5_path.unlink()
    with h5py.File(h5_path, "w") as f:
        grp = f.create_group("counts")
        grp.create_dataset("rows", data=np.arange(10, dtype=np.int64))
        grp.create_dataset("matrix",
                            data=np.arange(20, dtype=np.float64).reshape(10, 2))
        meta = f.create_group("meta")
        meta.attrs["created_by"] = "vv tests"
        meta.create_dataset("labels",
                              data=np.array(["a", "b", "c"], dtype="S2"))

    # tiny.big1d.h5: a generic HDF5 whose 1-D dataset (1500 elements) exceeds
    # the 1000-row preview cap, so the Dataset1D tab must render "first 1000 of
    # 1500 rows" instead of reading the whole array into RAM.
    big1d_path = HERE / "tiny.big1d.h5"
    if big1d_path.exists():
        big1d_path.unlink()
    with h5py.File(big1d_path, "w") as f:
        f.create_dataset("big", data=np.arange(1500, dtype=np.int64))

    # tiny.wideenum.h5: an enum column whose BASE integer type is 32 bytes
    # wide. H5Tget_member_value writes one value in the base type, so reading
    # a member into a bare int64 wrote 24 bytes past it. The values are 0/1/2,
    # whose low 8 little-endian bytes are correct, so the RENDERED OUTPUT IS
    # THE SAME with and without the fix — this fixture discriminates only
    # under the ASan/UBSan CI job, where the unfixed code aborts with
    # stack-buffer-overflow inside H5Tget_member_value.
    #
    # h5py cannot express this: enum_insert() takes a C long long, so it
    # cannot write a value wider than 8 bytes, and its low-level dataset
    # writer produces a type h5dump itself rejects. Drive libhdf5 through
    # ctypes instead, mirroring the C API call sequence exactly.
    wideenum_path = HERE / "tiny.wideenum.h5"
    try:
        import ctypes, ctypes.util
        _hdf5 = ctypes.util.find_library("hdf5")
        if not _hdf5 and sys.platform == "win32":
            # Windows: the hdf5.dll bundled in the h5py wheel.
            import h5py
            _dlls = sorted(Path(h5py.__file__).parent.glob("hdf5*.dll"))
            _hdf5 = str(_dlls[0]) if _dlls else None
        _lib = ctypes.CDLL(_hdf5 or "libhdf5.so")
        _lib.H5open()          # populates the predefined-type globals below
        _hid = ctypes.c_int64  # hid_t (c_long is 32-bit on Windows)
        for _fn, _arg, _res in (
            ("H5Fcreate", [ctypes.c_char_p, ctypes.c_uint, _hid, _hid], _hid),
            ("H5Tcopy", [_hid], _hid),
            ("H5Tset_size", [_hid, ctypes.c_size_t], ctypes.c_int),
            ("H5Tenum_create", [_hid], _hid),
            ("H5Tenum_insert", [_hid, ctypes.c_char_p, ctypes.c_void_p], ctypes.c_int),
            ("H5Screate_simple",
             [ctypes.c_int, ctypes.POINTER(ctypes.c_ulonglong), ctypes.c_void_p], _hid),
            ("H5Dcreate2", [_hid, ctypes.c_char_p, _hid, _hid, _hid, _hid, _hid], _hid),
            ("H5Dwrite", [_hid, _hid, _hid, _hid, _hid, ctypes.c_void_p], ctypes.c_int),
            ("H5Dclose", [_hid], ctypes.c_int), ("H5Sclose", [_hid], ctypes.c_int),
            ("H5Tclose", [_hid], ctypes.c_int), ("H5Fclose", [_hid], ctypes.c_int),
        ):
            _f = getattr(_lib, _fn); _f.argtypes = _arg; _f.restype = _res
        if wideenum_path.exists():
            wideenum_path.unlink()
        _W = 32                                  # enum base width, in bytes
        _fid = _lib.H5Fcreate(str(wideenum_path).encode(), 0x0002, 0, 0)
        if _fid < 0:
            raise RuntimeError("H5Fcreate failed")
        _base = _lib.H5Tcopy(_hid.in_dll(_lib, "H5T_STD_I64LE_g").value)
        _lib.H5Tset_size(_base, _W)
        _et = _lib.H5Tenum_create(_base)
        for _name, _v in ((b"LOW", 0), (b"MID", 1), (b"HIGH", 2)):
            _buf = (ctypes.c_ubyte * _W)(); _buf[0] = _v      # little-endian
            _lib.H5Tenum_insert(_et, _name, ctypes.byref(_buf))
        _dims = (ctypes.c_ulonglong * 1)(3)
        _sid = _lib.H5Screate_simple(1, _dims, None)
        _did = _lib.H5Dcreate2(_fid, b"grade", _et, _sid, 0, 0, 0)
        _data = (ctypes.c_ubyte * (3 * _W))()
        for _i, _v in enumerate((0, 1, 2)):
            _data[_i * _W] = _v
        _lib.H5Dwrite(_did, _et, 0, 0, 0, ctypes.byref(_data))
        for _close, _obj in ((_lib.H5Dclose, _did), (_lib.H5Sclose, _sid),
                             (_lib.H5Tclose, _et), (_lib.H5Tclose, _base),
                             (_lib.H5Fclose, _fid)):
            _close(_obj)
    except Exception as _e:                      # noqa: BLE001
        print(f"warn: could not build tiny.wideenum.h5 via libhdf5 ctypes ({_e}); "
              "keeping any committed copy", file=sys.stderr)

    # tiny.badsparse.h5ad: a HOSTILE AnnData. The CSR `X` group's `shape`
    # attribute lies (claims 100 rows) but `indptr` holds only 2 rows; and the
    # `obs` DataFrame has children of unequal length. vv used to derive row
    # counts / nnz from the untrusted shape (OOB hyperslab read) and to build a
    # table from unequal-length columns (invalid → OOB paging). It must now
    # clamp to the real extents and render a bounded, valid preview — no crash.
    bad_path = HERE / "tiny.badsparse.h5ad"
    if bad_path.exists():
        bad_path.unlink()
    with h5py.File(bad_path, "w") as f:
        f.attrs["encoding-type"] = "anndata"      # marks it as AnnData to vv
        X = f.create_group("X")
        X.attrs["encoding-type"] = "csr_matrix"
        X.attrs["shape"] = np.array([100, 5], dtype=np.int64)   # lies: 2 real rows
        X.create_dataset("indptr",  data=np.array([0, 1, 2], dtype=np.int64))
        X.create_dataset("indices", data=np.array([0, 3], dtype=np.int64))
        X.create_dataset("data",    data=np.array([1.0, 2.0], dtype=np.float64))
        obs = f.create_group("obs")
        obs.attrs["_index"] = "idx"
        obs.create_dataset("idx", data=np.array([0, 1, 2], dtype=np.int64))  # 3
        obs.create_dataset("bad", data=np.array([10, 20], dtype=np.int64))   # 2

    # tiny.nullstr.h5ad: obs/var string columns + the DataFrame _index encoded as
    # `nullable-string-array` groups ({values, mask}) — anndata >= 0.13's on-disk
    # form. Hand-written with h5py so this path is covered regardless of the
    # installed anndata version. `label` has one NA (mask=True) to exercise the
    # mask → null path (which the anndata-generated fixtures don't).
    nsa_path = HERE / "tiny.nullstr.h5ad"
    if nsa_path.exists():
        nsa_path.unlink()
    _sdt = h5py.string_dtype(encoding="utf-8")
    def _nsa(parent, name, values, mask):
        g = parent.create_group(name)
        g.attrs["encoding-type"] = "nullable-string-array"
        g.attrs["encoding-version"] = "0.1.0"
        g.create_dataset("values", data=np.array(values, dtype=object), dtype=_sdt)
        g.create_dataset("mask", data=np.array(mask, dtype=bool))
    with h5py.File(nsa_path, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        f.create_dataset("X", data=np.array([[1., 2.], [3., 4.], [5., 6.]],
                                            dtype=np.float32))
        obs = f.create_group("obs")
        obs.attrs["encoding-type"] = "dataframe"
        obs.attrs["encoding-version"] = "0.2.0"
        obs.attrs["_index"] = "_index"
        obs.attrs["column-order"] = np.array(["label"], dtype=object)
        _nsa(obs, "_index", ["r0", "r1", "r2"], [False, False, False])
        _nsa(obs, "label",  ["alpha", "beta", "gamma"], [False, True, False])  # beta→NA
        var = f.create_group("var")
        var.attrs["encoding-type"] = "dataframe"
        var.attrs["encoding-version"] = "0.2.0"
        var.attrs["_index"] = "_index"
        var.attrs["column-order"] = np.array(["gene_name"], dtype=object)
        _nsa(var, "_index", ["g0", "g1"], [False, False])
        _nsa(var, "gene_name", ["GENE0", "GENE1"], [False, False])

    # An AnnData written with h5py's LZF compression — HDF5 filter 32000, the
    # codec `write_h5ad(compression="lzf")` uses. LZF is not part of libhdf5:
    # h5py registers it in its own process. Values repeat so the chunks
    # compress; a chunk LZF cannot shrink is stored raw and bypasses the filter
    # (X/indptr, strictly increasing, is one), so the datasets the tests read
    # are asserted to be filtered.
    def _write_lzf_anndata(path):
        n_obs, n_var = 64, 8
        sdt = h5py.string_dtype(encoding="utf-8")
        lzf = dict(compression="lzf")
        def _df(parent, name, index, cols):
            g = parent.create_group(name)
            g.attrs["encoding-type"] = "dataframe"
            g.attrs["encoding-version"] = "0.2.0"
            g.attrs["_index"] = "_index"
            g.attrs.create("column-order", np.array(cols, dtype=object), dtype=sdt)
            d = g.create_dataset("_index", data=np.array(index, dtype=object),
                                 dtype=sdt, **lzf)
            d.attrs["encoding-type"] = "string-array"
            d.attrs["encoding-version"] = "0.2.0"
            return g
        with h5py.File(path, "w") as f:
            f.attrs["encoding-type"] = "anndata"
            f.attrs["encoding-version"] = "0.1.0"
            obs = _df(f, "obs", ["cell%03d" % i for i in range(n_obs)],
                      ["n_counts", "cell_type"])
            obs.create_dataset("n_counts",
                               data=(np.arange(n_obs, dtype="i8") % 5) * 100, **lzf)
            ct = obs.create_group("cell_type")
            ct.attrs["encoding-type"] = "categorical"
            ct.attrs["encoding-version"] = "0.2.0"
            ct.attrs["ordered"] = False
            ct.create_dataset("categories", data=np.array(["B", "T"], dtype=object),
                              dtype=sdt)
            ct.create_dataset("codes", data=(np.arange(n_obs) % 2).astype("i1"), **lzf)
            _df(f, "var", ["gene%d" % j for j in range(n_var)], [])
            # CSR X: row i has 2 nonzeros, value (i % 3) + 1, in columns
            # i % n_var and (i + 1) % n_var.
            X = f.create_group("X")
            X.attrs["encoding-type"] = "csr_matrix"
            X.attrs["encoding-version"] = "0.1.0"
            X.attrs["shape"] = np.array([n_obs, n_var])
            X.create_dataset("indptr", data=np.arange(0, 2 * n_obs + 1, 2, dtype="i4"), **lzf)
            X.create_dataset("indices", data=np.array(
                [c for i in range(n_obs) for c in (i % n_var, (i + 1) % n_var)],
                dtype="i4"), **lzf)
            X.create_dataset("data", data=np.repeat(
                (np.arange(n_obs) % 3 + 1).astype("f4"), 2), **lzf)
            obsm = f.create_group("obsm")
            obsm.attrs["encoding-type"] = "dict"
            obsm.attrs["encoding-version"] = "0.1.0"
            obsm.create_dataset("X_pca", data=np.tile(
                np.array([[1.5, -2.0]]), (n_obs, 1)), **lzf)
        filtered = ["obs/_index", "obs/n_counts", "obs/cell_type/codes",
                    "var/_index", "X/indices", "X/data", "obsm/X_pca"]
        with h5py.File(path, "r") as f:
            for name in filtered:
                assert f[name].id.get_chunk_info(0).filter_mask == 0, \
                    name + ": chunk stored unfiltered; LZF path not exercised"
        return filtered

    # tiny.badfilter.h5ad: the LZF AnnData above with each dataset's filter
    # pipeline re-pointed at an id no HDF5 build registers (32099, name "zzz"),
    # so reading fails whichever codecs vv carries. vv used to render such
    # datasets as zeros and empty strings with exit 0.
    bf_path = HERE / "tiny.badfilter.h5ad"
    if bf_path.exists():
        bf_path.unlink()
    _filtered = _write_lzf_anndata(bf_path)
    # Filter pipeline message (v1): id u16, name length u16, flags u16,
    # cd_nelmts u16, then the NUL-padded name. cd_nelmts varies: h5py records
    # 3 LZF parameters for fixed-size types, and some h5py/HDF5 builds record
    # none for variable-length strings.
    _raw = bf_path.read_bytes()
    _pat = re.compile(rb"\x00\x7d(\x08\x00....)lzf\x00", re.S)
    _raw, _n = _pat.subn(lambda m: b"\x63\x7d" + m.group(1) + b"zzz\x00", _raw)
    assert _n >= len(_filtered), "expected an LZF pipeline per dataset, found %d" % _n
    bf_path.write_bytes(_raw)
    with h5py.File(bf_path, "r") as f:
        for name in _filtered:
            assert f[name].id.get_create_plist().get_filter(0)[0] == 32099, \
                name + ": filter pipeline not re-pointed"

    # tiny.lzf.h5ad: the same LZF AnnData, unmodified — vv decodes filter 32000.
    lzf_path = HERE / "tiny.lzf.h5ad"
    if lzf_path.exists():
        lzf_path.unlink()
    _write_lzf_anndata(lzf_path)

    # tiny.badlzf.h5ad: tiny.lzf.h5ad with obs/n_counts' compressed chunk
    # starting with a back reference (control byte 0x20) — a reference before
    # the start of the output, which a decoder must reject rather than read out
    # of bounds.
    badlzf_path = HERE / "tiny.badlzf.h5ad"
    if badlzf_path.exists():
        badlzf_path.unlink()
    _write_lzf_anndata(badlzf_path)
    with h5py.File(badlzf_path, "r") as f:
        _ci = f["obs/n_counts"].id.get_chunk_info(0)
    with open(badlzf_path, "r+b") as fh:
        fh.seek(_ci.byte_offset)
        fh.write(b"\x20")

    # tiny.sparselayer.h5ad: layers stored as CSR / CSC groups (how scanpy writes
    # the layers of a sparse X) next to a dense layer, plus a CSR obsm entry.
    # 3 obs x 4 var, M = [[1,0,2,0],[0,3,0,0],[4,0,0,5]]; X = M, layers/counts
    # and layers/counts_csc = 10*M, layers/dense = 100*M, obsm/X_sp = a 3 x 2
    # CSR [[1,0],[0,2],[3,0]].
    sl_path = HERE / "tiny.sparselayer.h5ad"
    if sl_path.exists():
        sl_path.unlink()
    _sdt = h5py.string_dtype(encoding="utf-8")
    _M = np.array([[1, 0, 2, 0], [0, 3, 0, 0], [4, 0, 0, 5]], dtype="f4")
    def _sparse(parent, name, m, fmt):
        g = parent.create_group(name)
        g.attrs["encoding-type"] = fmt + "_matrix"
        g.attrs["encoding-version"] = "0.1.0"
        g.attrs["shape"] = np.array(m.shape)
        major = m if fmt == "csr" else m.T
        indptr, indices, data = [0], [], []
        for row in major:
            nz = np.nonzero(row)[0]
            indices.extend(nz.tolist()); data.extend(row[nz].tolist())
            indptr.append(len(indices))
        g.create_dataset("indptr",  data=np.array(indptr,  dtype="i4"))
        g.create_dataset("indices", data=np.array(indices, dtype="i4"))
        g.create_dataset("data",    data=np.array(data,    dtype="f4"))
    def _index_df(parent, name, index):
        g = parent.create_group(name)
        g.attrs["encoding-type"] = "dataframe"
        g.attrs["encoding-version"] = "0.2.0"
        g.attrs["_index"] = "_index"
        g.attrs.create("column-order", np.array([], dtype=object), dtype=_sdt)
        d = g.create_dataset("_index", data=np.array(index, dtype=object), dtype=_sdt)
        d.attrs["encoding-type"] = "string-array"
        d.attrs["encoding-version"] = "0.2.0"
    with h5py.File(sl_path, "w") as f:
        f.attrs["encoding-type"] = "anndata"
        f.attrs["encoding-version"] = "0.1.0"
        _index_df(f, "obs", ["c0", "c1", "c2"])
        _index_df(f, "var", ["g0", "g1", "g2", "g3"])
        _sparse(f, "X", _M, "csr")
        layers = f.create_group("layers")
        layers.attrs["encoding-type"] = "dict"
        layers.attrs["encoding-version"] = "0.1.0"
        _sparse(layers, "counts", _M * 10, "csr")
        _sparse(layers, "counts_csc", _M * 10, "csc")
        layers.create_dataset("dense", data=_M * 100)
        obsm = f.create_group("obsm")
        obsm.attrs["encoding-type"] = "dict"
        obsm.attrs["encoding-version"] = "0.1.0"
        _sparse(obsm, "X_sp", np.array([[1, 0], [0, 2], [3, 0]], dtype="f4"), "csr")

    # tiny.wide2d.h5: a generic HDF5 file with a 2-D dataset wider than 200
    # columns (3 x 250, value = 1000*row + col), which used to get no tab.
    w2_path = HERE / "tiny.wide2d.h5"
    if w2_path.exists():
        w2_path.unlink()
    with h5py.File(w2_path, "w") as f:
        f.create_dataset("grp/wide", data=(np.arange(3)[:, None] * 1000 +
                                            np.arange(250)[None, :]).astype("i8"))

    # tiny.loom: Loom spec 3.0.0 laid out as loompy writes it (h5py only, so
    # no loompy dependency). /matrix is genes × cells, 3 × 4:
    #   GeneA/ENS1 [1 0 2 0], GeneA/ENS2 [0 3 0 4], GeneC/ENS3 [5 0 0 6]
    # (a repeated gene name); layers spliced = 10 × matrix (float) and
    # unspliced = matrix > 0 (uint16, the integer path).
    loom_path = HERE / "tiny.loom"
    if loom_path.exists():
        loom_path.unlink()
    _M = np.array([[1, 0, 2, 0], [0, 3, 0, 4], [5, 0, 0, 6]], dtype="f4")
    _lsdt = h5py.string_dtype(encoding="utf-8")
    with h5py.File(loom_path, "w") as f:
        f.create_dataset("matrix", data=_M, chunks=(3, 4), compression="gzip")
        lay = f.create_group("layers")
        lay.create_dataset("spliced", data=_M * 10, chunks=(3, 4), compression="gzip")
        lay.create_dataset("unspliced", data=(_M > 0).astype("u2"), chunks=(3, 4))
        ra = f.create_group("row_attrs")
        ra.create_dataset("Gene", data=np.array(["GeneA", "GeneA", "GeneC"], dtype=object), dtype=_lsdt)
        ra.create_dataset("Accession", data=np.array(["ENS1", "ENS2", "ENS3"], dtype=object), dtype=_lsdt)
        ca = f.create_group("col_attrs")
        ca.create_dataset("CellID", data=np.array(["c0", "c1", "c2", "c3"], dtype=object), dtype=_lsdt)
        ca.create_dataset("ClusterID", data=np.array([0, 1, 0, 1], dtype="i8"))
        f.create_group("row_graphs")
        cg = f.create_group("col_graphs")
        kg = cg.create_group("knn")
        kg.create_dataset("a", data=np.array([0, 1], dtype="i8"))
        kg.create_dataset("b", data=np.array([1, 2], dtype="i8"))
        kg.create_dataset("w", data=np.array([1.0, 1.0], dtype="f4"))
        at = f.create_group("attrs")
        at.create_dataset("LOOM_SPEC_VERSION", data="3.0.0", dtype=_lsdt)

    # tiny.10x.h5 / tiny.10x_v2.h5: Cell Ranger HDF5 layouts, written the way
    # Cell Ranger writes them (fixed-length byte strings, int32 counts, the
    # matrix stored features × barcodes as CSC). 4 features × 3 barcodes;
    # cells × features: c0 = (f0 1, f2 3), c1 = (f1 2), c2 = (f0 4, f3 5).
    # Names repeat (GeneA twice) to exercise unique headers; f3 is an antibody.
    def _tenx(path, v3):
        cells = [[(0, 1), (2, 3)], [(1, 2)], [(0, 4), (3, 5)]]
        indptr, indices, data = [0], [], []
        for c in cells:
            for f, v in c:
                indices.append(f); data.append(v)
            indptr.append(len(indices))
        ids = np.array([b"ENSG0A", b"ENSG0B", b"ENSG0C", b"CD3_TotalSeqB"])
        names = np.array([b"GeneA", b"GeneA", b"GeneC", b"CD3"])
        types = np.array([b"Gene Expression"] * 3 + [b"Antibody Capture"], dtype="S16")
        with h5py.File(path, "w") as f:
            g = f.create_group("matrix" if v3 else "GRCh38")
            if v3:
                f.attrs["filetype"] = "matrix"
                f.attrs["chemistry_description"] = "Single Cell 3' v3"
            g.create_dataset("barcodes", data=np.array([b"AAAC-1", b"AAAG-1", b"AAAT-1"]),
                             compression="gzip")
            g.create_dataset("data", data=np.array(data, dtype="i4"), compression="gzip")
            g.create_dataset("indices", data=np.array(indices, dtype="i8"), compression="gzip")
            g.create_dataset("indptr", data=np.array(indptr, dtype="i8"), compression="gzip")
            g.create_dataset("shape", data=np.array([4, 3], dtype="i4"))
            if v3:
                fe = g.create_group("features")
                fe.create_dataset("id", data=ids)
                fe.create_dataset("name", data=names)
                fe.create_dataset("feature_type", data=types)
                fe.create_dataset("genome", data=np.array([b"GRCh38"] * 4))
                fe.create_dataset("_all_tag_keys", data=np.array([b"genome"]))
            else:
                g.create_dataset("genes", data=ids)
                g.create_dataset("gene_names", data=names)
    for _name, _v3 in (("tiny.10x.h5", True), ("tiny.10x_v2.h5", False)):
        if (HERE / _name).exists():
            (HERE / _name).unlink()
        _tenx(HERE / _name, _v3)

try:
    import anndata as ad                                     # type: ignore
    import numpy as np                                       # type: ignore
    from scipy import sparse                                 # type: ignore
except ImportError:
    print("warn: anndata / scipy not found; skipping tiny.h5ad",
          file=sys.stderr)
else:
    h5ad_path = HERE / "tiny.h5ad"
    if h5ad_path.exists():
        h5ad_path.unlink()
    # Tiny dataset: 5 "cells" × 4 "genes" with a CSR-sparse X.
    rng = np.random.default_rng(42)
    rows, cols, vals = [], [], []
    for r in range(5):
        for c in range(4):
            if rng.random() < 0.5:
                rows.append(r); cols.append(c)
                vals.append(float(rng.integers(1, 100)))
    X = sparse.csr_matrix((vals, (rows, cols)), shape=(5, 4),
                            dtype=np.float64)
    obs = ad.AnnData.__module__  # marker for older anndata versions
    import pandas as pd                                       # type: ignore
    obs_df = pd.DataFrame({
        "cluster":  pd.Categorical(["A", "B", "A", "B", "A"]),
        "n_counts": np.array([12, 7, 19, 4, 25], dtype=np.float64),
    }, index=[f"cell{i}" for i in range(5)])
    var_df = pd.DataFrame({
        "gene_name": ["G1", "G2", "G3", "G4"],
        "mt":        [False, False, True, False],
    }, index=[f"gene{i}" for i in range(4)])
    # The three dense-2D shapes are deliberately all present and all distinct,
    # because vv labels their axes differently and used to label them the same:
    #   obsm/X_umap  (5 obs x 2 dims)  -> cells x embedding dimensions
    #   varm/PCs     (4 var x 3 comps) -> GENES x components (rows are var!)
    #   layers/counts(5 obs x 4 var)   -> same shape as X, so genes as columns
    # A width of 2 / 3 / 4 keeps them mutually distinguishable in assertions.
    adata = ad.AnnData(X=X, obs=obs_df, var=var_df,
                          obsm={"X_umap": np.array(
                              [[0.1, 0.2], [-0.3, 0.4],
                               [0.5, -0.1], [-0.2, -0.5],
                               [0.0, 0.0]], dtype=np.float64)},
                          varm={"PCs": np.array(
                              [[1.0, 2.0, 3.0], [4.0, 5.0, 6.0],
                               [7.0, 8.0, 9.0], [10.0, 11.0, 12.0]],
                              dtype=np.float64)},
                          layers={"counts": np.arange(
                              20, dtype=np.float64).reshape(5, 4)})
    adata.write_h5ad(h5ad_path)

    # tiny.chunked.h5ad: a CSR X with a known storage layout for the summary
    # tab's storage rows — data chunked by 30 with shuffle + gzip 5, indices
    # chunked by 30 with gzip 5, indptr contiguous. 10 rows × 8 columns, 40
    # stored values (4 per row), so one data chunk spans about 8 rows.
    import h5py                                               # type: ignore
    import scipy.sparse as sp                                 # type: ignore
    _ck = HERE / "tiny.chunked.h5ad"
    if _ck.exists():
        _ck.unlink()
    _ckX = sp.csr_matrix((np.arange(1, 41, dtype=np.float64),
                          np.tile(np.array([0, 2, 4, 6], dtype=np.int32), 10),
                          np.arange(0, 41, 4, dtype=np.int32)), shape=(10, 8))
    with h5py.File(_ck, "w") as h:
        h.attrs["encoding-type"] = "anndata"
        h.attrs["encoding-version"] = "0.1.0"
        g = h.create_group("X")
        g.attrs["encoding-type"] = "csr_matrix"
        g.attrs["encoding-version"] = "0.1.0"
        g.attrs["shape"] = np.array(_ckX.shape)
        g.create_dataset("data", data=_ckX.data, chunks=(30,), compression="gzip",
                         compression_opts=5, shuffle=True)
        g.create_dataset("indices", data=_ckX.indices, chunks=(30,), compression="gzip",
                         compression_opts=5)
        g.create_dataset("indptr", data=_ckX.indptr)
        # layers/counts: the same matrix in unfiltered chunks of 30 (the
        # last one partial) — 2 chunks × 30 × 8 bytes = 480 B on disk, which
        # vv computes from the shape, without reading the chunk index.
        lc = h.create_group("layers").create_group("counts")
        lc.attrs["encoding-type"] = "csr_matrix"
        lc.attrs["encoding-version"] = "0.1.0"
        lc.attrs["shape"] = np.array(_ckX.shape)
        lc.create_dataset("data", data=_ckX.data, chunks=(30,))
        lc.create_dataset("indices", data=_ckX.indices, chunks=(30,))
        lc.create_dataset("indptr", data=_ckX.indptr)
        assert lc["data"].id.get_storage_size() == 480
        for grp, n in (("obs", 10), ("var", 8)):
            gg = h.create_group(grp)
            gg.attrs["encoding-type"] = "dataframe"
            gg.attrs["encoding-version"] = "0.2.0"
            gg.attrs["_index"] = "_index"
            gg.attrs["column-order"] = np.array([], dtype="S")
            gg.create_dataset("_index", data=np.array([f"{grp}{i}" for i in range(n)], dtype="S"))

    # tiny.cattypes.h5ad: obs columns whose on-disk types vv collapsed to
    # `string` — a bool column (an HDF5 enum {FALSE, TRUE}), a categorical of
    # bools, a categorical of strings (with a missing value, code -1) and an
    # ordered categorical. They read as bool, category[bool],
    # category[string] and category[string, ordered]; a reader converting a
    # categorical of strings to bool would get every value True.
    _ct = HERE / "tiny.cattypes.h5ad"
    if _ct.exists():
        _ct.unlink()
    _cobs = pd.DataFrame({
        "doublet":     np.array([True, False, True, False]),
        "doublet_cat": pd.Categorical([True, False, False, True]),
        "cell_type":   pd.Categorical(["T", "B", None, "T"]),
        "grade":       pd.Categorical(["low", "high", "mid", "low"],
                                      categories=["low", "mid", "high"], ordered=True),
    }, index=[f"c{i}" for i in range(4)])
    ad.AnnData(X=np.zeros((4, 2), dtype=np.float32), obs=_cobs).write_h5ad(_ct)

    # tiny.legacy_cat.h5ad: the anndata < 0.8 categorical encoding, written by
    # hand because modern anndata cannot emit it. A categorical column is a
    # plain integer code array whose `categories` attribute is an HDF5 object
    # reference to a lookup table parked in a `__categories` group beside the
    # columns — NOT the modern {codes, categories} sub-group. vv read the codes
    # raw, so a real Perturb-seq file showed `gene = 1_157` and `strand = 0`
    # instead of gene names and +/-.
    legacy_path = HERE / "tiny.legacy_cat.h5ad"
    if legacy_path.exists():
        legacy_path.unlink()
    with h5py.File(legacy_path, "w") as h:
        n = 4
        obs = h.create_group("obs")
        obs.attrs["_index"] = "cell_barcode"
        obs.attrs["column-order"] = np.array(["gene", "strand", "n_counts"],
                                             dtype=object)
        obs.attrs["encoding-type"] = "dataframe"
        obs.attrs["encoding-version"] = "0.1.0"
        obs.create_dataset("cell_barcode",
                           data=np.array([f"cell{i}".encode() for i in range(n)]))
        obs.create_dataset("n_counts", data=np.array([10, 20, 30, 40],
                                                     dtype=np.float32))
        cats = obs.create_group("__categories")
        # int16 codes + a 3-entry dictionary; code 2 is used twice and the
        # order is deliberately not sorted, so a wrong decode is visible.
        cats.create_dataset("gene",
                            data=np.array([b"BRCA1", b"TP53", b"EGFR"]))
        g = obs.create_dataset("gene", data=np.array([2, 0, 1, 2],
                                                     dtype=np.int16))
        g.attrs["categories"] = cats["gene"].ref
        # int8 codes, and the classic genomics case: +/- must not read as 0/1.
        cats.create_dataset("strand", data=np.array([b"+", b"-"]))
        st = obs.create_dataset("strand", data=np.array([0, 1, 1, 0],
                                                        dtype=np.int8))
        st.attrs["categories"] = cats["strand"].ref
        var = h.create_group("var")
        var.attrs["_index"] = "gene_id"
        var.attrs["encoding-type"] = "dataframe"
        var.attrs["encoding-version"] = "0.1.0"
        var.create_dataset("gene_id",
                           data=np.array([b"ENSG1", b"ENSG2"]))
        h.create_dataset("X", data=np.arange(n * 2, dtype=np.float32).reshape(n, 2))

    # tiny.dense.h5ad: a *dense* X that is wider than the 200-column dense
    # preview cap (3 cells × 250 genes). scan_anndata emits a Matrix2D tab for
    # a dense X with no column gate, so without the cap this densifies the whole
    # matrix into RAM (the OOM/DoS guarded by read_2d_dataset_table). Here it
    # must preview as 3 × 200 with a "first 200 of 250 cols" footer.
    dense_path = HERE / "tiny.dense.h5ad"
    if dense_path.exists():
        dense_path.unlink()
    n_obs, n_var = 3, 250
    Xd = np.arange(n_obs * n_var, dtype=np.float64).reshape(n_obs, n_var)
    dobs = pd.DataFrame({"cluster": pd.Categorical(["A", "B", "A"])},
                        index=[f"cell{i}" for i in range(n_obs)])
    dvar = pd.DataFrame(index=[f"gene{i}" for i in range(n_var)])
    ad.AnnData(X=Xd, obs=dobs, var=dvar).write_h5ad(dense_path)

    # tiny.bigobs.h5ad: 1500 obs rows — exceeds the 1000-row component preview
    # cap, so the obs / X tabs must render "preview: first 1000 of 1500 rows"
    # instead of reading every row (the fix for stalling on huge AnnData
    # components over a slow mount).
    big_path = HERE / "tiny.bigobs.h5ad"
    if big_path.exists():
        big_path.unlink()
    nbig = 1500
    Xb = sparse.random(nbig, 4, density=0.3, format="csr", dtype=np.float64,
                       random_state=0)
    bobs = pd.DataFrame({
        "grp": pd.Categorical((["A", "B", "C"] * ((nbig // 3) + 1))[:nbig]),
        "val": np.arange(nbig, dtype=np.float64),
    }, index=[f"cell{i}" for i in range(nbig)])
    bvar = pd.DataFrame(index=[f"gene{i}" for i in range(4)])
    ad.AnnData(X=Xb, obs=bobs, var=bvar).write_h5ad(big_path)

    # tiny.raw.h5ad / tiny.rawdense.h5ad: AnnData with `.raw` — the raw counts
    # over all 5 genes (raw/X, raw/var with a gene_ids column) kept beside a
    # log-normalised X subset to 2 genes (g1, g3), the scanpy layout after
    # highly-variable-gene selection. raw/X is CSR in one, dense in the other.
    # raw.X columns must be labelled from raw/var, not var.
    for raw_name, raw_sparse in (("tiny.raw.h5ad", True), ("tiny.rawdense.h5ad", False)):
        raw_path = HERE / raw_name
        if raw_path.exists():
            raw_path.unlink()
        counts = np.array([[1, 0, 3, 0, 5], [0, 2, 0, 4, 0], [6, 0, 0, 0, 7]],
                          dtype=np.float32)
        full = ad.AnnData(
            X=sparse.csr_matrix(counts) if raw_sparse else counts,
            obs=pd.DataFrame(index=["c0", "c1", "c2"]),
            var=pd.DataFrame({"gene_ids": [f"ENSG{i:04d}" for i in range(5)]},
                             index=[f"g{i}" for i in range(5)]))
        full.raw = full
        sub = full[:, ["g1", "g3"]].copy()
        sub.X = np.log1p(counts[:, [1, 3]])
        sub.write_h5ad(raw_path)

    # tiny.obsp.h5ad: pairwise graphs — obsp/connectivities (CSR) and
    # obsp/distances (CSC, so the axis swap is exercised) over 4 cells, and
    # varp/corr (CSR) over 3 genes. Each opens as a streamed edge-list tab
    # (i, j, obs_i/var_i, obs_j/var_j, weight). Fixed values for assertions.
    obsp_path = HERE / "tiny.obsp.h5ad"
    if obsp_path.exists():
        obsp_path.unlink()
    conn = sparse.csr_matrix((np.array([0.5, 0.25, 0.5, 1.0], dtype=np.float32),
                              (np.array([0, 0, 1, 3]), np.array([1, 2, 0, 2]))),
                             shape=(4, 4))
    dist = sparse.csc_matrix((np.array([2.0, 3.0], dtype=np.float64),
                              (np.array([0, 2]), np.array([1, 3]))), shape=(4, 4))
    corr = sparse.csr_matrix((np.array([0.9], dtype=np.float64),
                              (np.array([2]), np.array([0]))), shape=(3, 3))
    ad.AnnData(X=np.zeros((4, 3), dtype=np.float32),
               obs=pd.DataFrame(index=[f"cell{i}" for i in range(4)]),
               var=pd.DataFrame(index=["gA", "gB", "gC"]),
               obsp={"connectivities": conn, "distances": dist},
               varp={"corr": corr}).write_h5ad(obsp_path)

    # tiny.obsmdf.h5ad: DataFrames inside obsm / varm (anndata allows them;
    # CITE-seq / cell-hashing pipelines store per-cell antibody or hashtag
    # scores this way), next to an ordinary obsm array.
    obsmdf_path = HERE / "tiny.obsmdf.h5ad"
    if obsmdf_path.exists():
        obsmdf_path.unlink()
    cells = [f"cell{i}" for i in range(4)]
    ad.AnnData(X=np.zeros((4, 3), dtype=np.float32),
               obs=pd.DataFrame(index=cells),
               var=pd.DataFrame(index=["gA", "gB", "gC"]),
               obsm={"HTO": pd.DataFrame({"CMO_301": np.array([1.5, 0.0, -0.25, 2.0], dtype=np.float32),
                                          "CMO_302": np.array([0.0, 3.0, 0.5, 0.0], dtype=np.float32)},
                                         index=cells),
                     "X_pca": np.array([[1, 2], [3, 4], [5, 6], [7, 8]], dtype=np.float32)},
               varm={"meta": pd.DataFrame({"biotype": ["coding", "lncRNA", "coding"],
                                           "length": [1200, 800, 4500]},
                                          index=["gA", "gB", "gC"])}).write_h5ad(obsmdf_path)

    # tiny.badobsp.h5ad: tiny.obsp.h5ad with a HOSTILE obsp/connectivities —
    # indptr runs backwards and past the 3 stored entries, the shape attribute
    # claims 1000 × 1000, and two column indices are out of range. The edge
    # list must stay inside indices / data (3 rows) with null names for the
    # out-of-range columns — no out-of-bounds read.
    import h5py                                               # type: ignore
    badobsp_path = HERE / "tiny.badobsp.h5ad"
    shutil.copy(obsp_path, badobsp_path)
    with h5py.File(badobsp_path, "r+") as bf:
        bg = bf["obsp/connectivities"]
        for k in ("indptr", "indices", "data"):
            del bg[k]
        bg["indptr"] = np.array([0, 5, 2, 100, 7], dtype=np.int64)
        bg["indices"] = np.array([1, 99, -3], dtype=np.int64)
        bg["data"] = np.array([1.0, 2.0, 3.0])
        bg.attrs["shape"] = np.array([1000, 1000])

    # tiny.uns.h5ad: a populated uns (unstructured) dict — string/int/float
    # scalars, a string array, and a nested dict — to exercise the uns key/value
    # tab. Fixed values so the test can assert them (incl. the dotted key from
    # the nested dict). uns was previously skipped entirely by the reader.
    uns_path = HERE / "tiny.uns.h5ad"
    if uns_path.exists():
        uns_path.unlink()
    aun = ad.AnnData(X=sparse.csr_matrix(np.eye(3, dtype=np.float64)),
                     obs=pd.DataFrame(index=[f"cell{i}" for i in range(3)]),
                     var=pd.DataFrame(index=[f"gene{i}" for i in range(3)]))
    aun.uns["title"]     = "demo dataset"
    aun.uns["n_pcs"]     = 50
    aun.uns["threshold"] = 0.05
    aun.uns["method"]    = "leiden"
    aun.uns["X_colors"]  = np.array(["#FF0000", "#00FF00", "#0000FF"])
    aun.uns["pca"]       = {"variance_ratio": np.array([0.5, 0.3, 0.2])}
    aun.write_h5ad(uns_path)
    # tiny.csc.h5ad: a CSC-sparse X (encoding-type csc_matrix). The preview must
    # densify identically to CSR — rows × columns — by walking each column's
    # indptr range (indices are row indices). Fixed values so the test can
    # assert exact cells; gene/cell identifiers exercise the X-labels path too.
    csc_path = HERE / "tiny.csc.h5ad"
    if csc_path.exists():
        csc_path.unlink()
    dense = np.array([[1., 0., 0., 2.],
                      [0., 3., 0., 0.],
                      [0., 0., 4., 5.]], dtype=np.float64)
    Xc = sparse.csc_matrix(dense)
    cobs = pd.DataFrame({"cluster": pd.Categorical(["A", "B", "A"])},
                        index=[f"cell{i}" for i in range(3)])
    cvar = pd.DataFrame({"gene_name": ["G1", "G2", "G3", "G4"]},
                        index=[f"gene{i}" for i in range(4)])
    ad.AnnData(X=Xc, obs=cobs, var=cvar).write_h5ad(csc_path)

# tiny.malformed.h5ad: a hostile AnnData that previously crashed the reader.
# Derived from the valid tiny.h5ad (so it stays AnnData-detectable and reaches
# the sparse-X path) by poking two attributes that HDF5's H5Aread fills one
# element per dataspace point:
#   - /X "shape": 16 int64 values instead of 2 → smashed the fixed int64[2]
#   - /obs "_index": a 6-element string array → smashed a single-string buffer
# vv must now open it without crashing (it reads only the first two dims and
# treats the array-valued string attr as absent).
try:
    import h5py                                              # type: ignore
    import numpy as np                                       # type: ignore
except ImportError:
    pass
else:
    base = HERE / "tiny.h5ad"
    if base.exists():
        import shutil
        mal = HERE / "tiny.malformed.h5ad"
        if mal.exists():
            mal.unlink()
        shutil.copy(base, mal)
        with h5py.File(mal, "r+") as f:
            if "X" in f:
                if "shape" in f["X"].attrs:
                    del f["X"].attrs["shape"]
                f["X"].attrs.create("shape", np.arange(16, dtype=np.int64))
            if "obs" in f:
                if "_index" in f["obs"].attrs:
                    del f["obs"].attrs["_index"]
                f["obs"].attrs.create(
                    "_index", np.array([b"i0", b"i1", b"i2",
                                        b"i3", b"i4", b"i5"], dtype="S2"))

# ── NumPy .npz fixtures ──────────────────────────────────────────────────────
# tiny.npz: a valid archive with a 1-D, 2-D and 3-D array — exercises the
# NPZ summary tab and the per-array densification paths.
# tiny.malformed.npz: a hostile archive whose single member's .npy header
# declares shape (1000000000,) <f8 (8 GB) but stores only 16 bytes. The reader
# derived element counts / byte offsets straight from the shape, so this drove
# an out-of-bounds read; vv must now reject it at open with a clear error.
try:
    import numpy as np                                       # type: ignore
    import zipfile, struct                                   # type: ignore
except ImportError:
    print("warn: numpy not found; skipping tiny.npz / tiny.malformed.npz",
          file=sys.stderr)
else:
    np.savez(HERE / "tiny.npz",
             vec=np.arange(6, dtype=np.int64),
             mat=np.arange(12, dtype=np.float64).reshape(3, 4),
             cube=np.arange(24, dtype=np.float32).reshape(2, 3, 4))

    # Leading-axis slices keep the other axes in logical order, even when
    # Fortran storage interleaves the slices. Include empty axes with an
    # explicit F-order header (NumPy otherwise writes empty arrays as C-order).
    import io
    cube = np.fromfunction(lambda i, j, k: 100*i + 10*j + k,
                           (2, 2, 3), dtype=int).astype(np.int32)
    tensor = np.fromfunction(lambda i, j, k, l: 1000*i + 100*j + 10*k + l,
                             (2, 2, 2, 3), dtype=int).astype(np.int32)
    with zipfile.ZipFile(HERE / "tiny.slices.npz", "w") as z:
        for name, array in (
            ("cube_c", cube), ("cube_f", cube),
            ("tensor_c", tensor), ("tensor_f", tensor),
            ("empty_leading_f", np.zeros((0, 2, 3), dtype=np.int32)),
            ("empty_rows_f", np.zeros((2, 0, 3), dtype=np.int32)),
            ("empty_cols_f", np.zeros((2, 2, 0), dtype=np.int32)),
        ):
            order = "F" if name.endswith("_f") else "C"
            buf = io.BytesIO()
            np.lib.format.write_array_header_1_0(buf, {
                "descr": np.lib.format.dtype_to_descr(array.dtype),
                "fortran_order": order == "F", "shape": array.shape,
            })
            buf.write(array.tobytes(order=order))
            z.writestr(name + ".npy", buf.getvalue())

    # tiny.dtypes.npz: one 1-D array per NumPy dtype vv's slab_to_arrow()
    # can build. arrow_type_for_id() used to map only INT64/DOUBLE/BINARY and
    # fall through to utf8() for the rest, so the declared schema said `string`
    # while the chunk carried the real array. Arrow does not check that on the
    # write path: `--parquet` failed loudly but `--arrow` exited 0 and wrote an
    # IPC file nothing could read back, for 7 of these 9 dtypes.
    np.savez(HERE / "tiny.dtypes.npz",
             i8=np.array([-8, 0, 8], dtype=np.int8),
             i16=np.array([-16, 0, 16], dtype=np.int16),
             i32=np.array([-32, 0, 32], dtype=np.int32),
             i64=np.array([-64, 0, 64], dtype=np.int64),
             u8=np.array([0, 8, 255], dtype=np.uint8),
             u16=np.array([0, 16, 65535], dtype=np.uint16),
             u32=np.array([0, 32, 4294967295], dtype=np.uint32),
             u64=np.array([0, 64, 18446744073709551615], dtype=np.uint64),
             f32=np.array([-1.5, 0.0, 1.5], dtype=np.float32),
             f64=np.array([-2.5, 0.0, 2.5], dtype=np.float64),
             b=np.array([True, False, True], dtype=bool))

    # tiny.strings.npz: fixed-width strings and datetimes — <U (UTF-32, also
    # big-endian), |S (bytes; one non-UTF-8 member stays binary), datetime64
    # in calendar (Y / M / W / D) and clock (h / s / ns, a [10s] multiplier)
    # units, timedelta64, NaT, and a C- and an F-ordered 2-D string array.
    np.savez(HERE / "tiny.strings.npz",
             labels=np.array(["CD4 T", "B cell", "\u00df\u65e5\u672c"], dtype="U6"),
             big=np.array(["ab", "x"], dtype=">U3"),
             codes=np.array([b"AC", b"G", b""], dtype="S4"),
             raw=np.array([b"\xff\x00a", b"ok"], dtype="S3"),
             day=np.array(["2024-01-02", "NaT", "1969-12-31"], dtype="M8[D]"),
             mon=np.array(["2024-03", "1969-11"], dtype="M8[M]"),
             yr=np.array(["2024", "1900"], dtype="M8[Y]"),
             wk=np.array([0, 1], dtype="M8[W]"),
             ts=np.array(["2024-01-02T03:04:05.123456789", "NaT"], dtype="M8[ns]"),
             hrs=np.array(["2024-01-02T05"], dtype="M8[h]"),
             ten=np.array([3], dtype="M8[10s]"),
             dur=np.array([90, -5, np.timedelta64("NaT")], dtype="m8[s]"),
             mat=np.array([["a", "bb"], ["ccc", "d"]], dtype="U3"),
             fmat=np.asfortranarray(np.array([["a", "bb"], ["ccc", "d"]], dtype="U3")),
             ps=np.array([1], dtype="M8[ps]"))

    # tiny.zerorow.npz: a Fortran-ordered 2-D array with zero rows. The
    # per-column gather sized its scratch buffer to rows * item_size, so at
    # zero rows the buffer was empty and its data() null — and the F-order
    # branch then called memcpy(nullptr, ..., 0), which is undefined even at
    # zero length. Found by the .npy fuzzer; this fixture pins it so the
    # ASan/UBSan CI job catches a regression without relying on the fuzzer
    # reaching the same input again.
    np.savez(HERE / "tiny.zerorow.npz",
             empty_f=np.asfortranarray(np.zeros((0, 3), dtype=np.float64)),
             empty_c=np.zeros((0, 3), dtype=np.float64))

    # tiny.dupmember.npz: a HOSTILE archive with two members both named
    # "arr.npy" — shapes (3,) then (5,). numpy's np.load keeps the last (its
    # central-directory dict overwrites earlier keys); vv used to keep the
    # first, so it displayed a different array than numpy and left the second
    # as an unreachable, shadowed tab. vv now keeps the last, matching numpy,
    # and warns. numpy's savez refuses duplicate keys, so write the ZIP by hand.
    import io, warnings                                       # type: ignore
    def _npy_bytes(a):
        b = io.BytesIO(); np.save(b, a); return b.getvalue()
    with zipfile.ZipFile(HERE / "tiny.dupmember.npz", "w") as _z, \
         warnings.catch_warnings():
        warnings.simplefilter("ignore")                      # dup-name UserWarning
        _z.writestr("arr.npy",  _npy_bytes(np.array([1, 2, 3], dtype=np.int64)))
        _z.writestr("keep.npy", _npy_bytes(np.array([7, 7], dtype=np.int64)))
        _z.writestr("arr.npy",  _npy_bytes(np.arange(100, 105, dtype=np.int64)))

    # tiny.shapeovf.npz: a shape that declares an EMPTY array (trailing 0) while
    # its leading dimensions multiply past int64. One zero dim makes the total
    # element count zero, so the size check passes for free — but the 3-D+
    # reader collapses the trailing dims into a stride and overflowed doing it.
    # Found by the .npy fuzzer; reachable just by opening the file. numpy won't
    # write such a header, so build it by hand.
    _ovf_hdr = ("{'descr': '|b1', 'fortran_order': False, "
                "'shape': (1, 1, 392361265078550784, 29, 0), }")
    _ovf_hdr += " " * ((64 - (10 + len(_ovf_hdr) + 1)) % 64) + "\n"
    _ovf_npy = (b"\x93NUMPY\x01\x00" + struct.pack("<H", len(_ovf_hdr))
                + _ovf_hdr.encode())
    _ovf = HERE / "tiny.shapeovf.npz"
    if _ovf.exists():
        _ovf.unlink()
    with zipfile.ZipFile(_ovf, "w", zipfile.ZIP_STORED) as z:
        z.writestr("a.npy", _ovf_npy)

    # tiny.wide.npz: a 2-D array wider than the NPZ column cap
    # (kNpzMaxCols = 4096). vv builds one Arrow column per declared column,
    # so a genuinely-wide (or hostile) array would otherwise allocate
    # unboundedly; vv must render only the first 4096 columns and flag the
    # truncation in the footer.
    np.savez(HERE / "tiny.wide.npz",
             wide=np.arange(2 * 5000, dtype=np.int32).reshape(2, 5000))

    def _make_npy(descr, shape, data):
        tup = "(" + ", ".join(str(s) for s in shape) + \
              ("," if len(shape) == 1 else "") + ")"
        hdr = "{'descr': '%s', 'fortran_order': False, 'shape': %s, }" % (descr, tup)
        pad = (64 - (10 + len(hdr) + 1) % 64) % 64
        hdr = hdr + " " * pad + "\n"
        return (b"\x93NUMPY\x01\x00" + struct.pack("<H", len(hdr))
                + hdr.encode() + data)

    mal_npz = HERE / "tiny.malformed.npz"
    if mal_npz.exists():
        mal_npz.unlink()
    with zipfile.ZipFile(mal_npz, "w", zipfile.ZIP_STORED) as z:
        # header claims 1e9 float64 elements; body is only 16 bytes
        z.writestr("a.npy", _make_npy("<f8", (1000000000,), b"\x00" * 16))

    # tiny.badsize.npz: a VALID array, but the central-directory
    # `uncompressed_size` field — which is attacker-controllable and was passed
    # straight to vector::reserve() — is patched to a bogus ~2 GiB. The body is
    # still read from the real stored stream, so vv must read the array
    # correctly without trusting the size hint for allocation.
    bad_size_npz = HERE / "tiny.badsize.npz"
    if bad_size_npz.exists():
        bad_size_npz.unlink()
    np.savez(bad_size_npz, arr=np.arange(5, dtype=np.int64))
    raw = bytearray(bad_size_npz.read_bytes())
    cd = raw.find(b"\x50\x4b\x01\x02")          # central-directory file header
    if cd >= 0:                                  # uncompressed_size: +24 past sig
        struct.pack_into("<I", raw, cd + 24, 0x7FFFFFFF)
        bad_size_npz.write_bytes(raw)

# ── Apache ORC (columnar; pyarrow.orc is built into pyarrow when Arrow was
# compiled with -DARROW_ORC=ON, which is the wheel default since pyarrow
# 12.0). Soft-skip otherwise.
try:
    import pyarrow.orc as paorc                            # type: ignore
except ImportError:
    print("warn: pyarrow.orc not available; skipping tiny.orc", file=sys.stderr)
else:
    orc_path = HERE / "tiny.orc"
    if orc_path.exists():
        orc_path.unlink()
    orc_tbl = pa.table({
        "chrom": pa.array(["chr1", "chr1", "chr2"], type=pa.string()),
        "start": pa.array([100, 500, 1000], type=pa.int64()),
        "end":   pa.array([200, 800, 1300], type=pa.int64()),
        "score": pa.array([5.2, 8.1, 3.4],  type=pa.float64()),
        "name":  pa.array(["p1", "p2", "p3"], type=pa.string()),
    })
    # 2 rows per stripe → 2 stripes so num_chunks > 1 in vv's output.
    paorc.write_table(orc_tbl, orc_path, compression="zstd", stripe_size=2)

    # Malformed ORC files. liborc parses the footer and each stripe footer
    # with protobuf, reading through its decompressing stream; when that stream
    # throws part-way (a chunk claiming more bytes than its section holds), a
    # protobuf built without NDEBUG aborts in the message's destructor. vv
    # refuses these sections first. Each file rewrites one section of a valid
    # file in place, at the same length.
    def _orc_varint(b, i):
        v = sh = 0
        while True:
            c = b[i]; i += 1
            v |= (c & 0x7f) << sh; sh += 7
            if not c & 0x80:
                return v, i

    def _orc_fields(b):
        """(field, wire type, value, start) of each field of message b."""
        i, out = 0, []
        while i < len(b):
            start = i
            tag, i = _orc_varint(b, i)
            f, wt = tag >> 3, tag & 7
            if wt == 0:
                v, i = _orc_varint(b, i)
            elif wt == 2:
                n, i = _orc_varint(b, i); v = b[i:i + n]; i += n
            else:
                i += 8 if wt == 1 else 4; v = None
            out.append((f, wt, v, start))
        return out

    def _orc_tail(raw):
        """The postscript's varint fields and the footer's [start, end)."""
        ps_len = raw[-1]
        ps = {f: v for f, wt, v, _ in _orc_fields(raw[-1 - ps_len:-1]) if wt == 0}
        end = len(raw) - 1 - ps_len
        return ps, end - ps[1], end

    def _orc_inflate(sec):
        out, j = b"", 0
        while j < len(sec):
            h = sec[j] | sec[j + 1] << 8 | sec[j + 2] << 16
            j += 3
            out += sec[j:j + (h >> 1)] if h & 1 else zlib.decompress(sec[j:j + (h >> 1)], -15)
            j += h >> 1
        return out

    def _orc_overrun(sec):
        """A zlib section as one stored chunk whose header claims 64 bytes more
        than the section holds, followed by as much of its decoded message as
        fits: protobuf reads those fields, then the stream throws."""
        dec, room = _orc_inflate(sec), len(sec) - 3
        assert len(dec) > room, "decoded section fits its compressed length"
        h = (room + 64) << 1 | 1
        return bytes([h & 0xff, h >> 8 & 0xff, h >> 16]) + dec[:room]

    orc_z = HERE / "tiny.badfooter.orc"
    paorc.write_table(orc_tbl, orc_z, compression="zlib", stripe_size=2)
    good = orc_z.read_bytes()
    raw = bytearray(good)
    ps, fs, fe = _orc_tail(raw)
    assert ps[2] == 1
    raw[fs:fe] = _orc_overrun(bytes(raw[fs:fe]))
    orc_z.write_bytes(bytes(raw))

    # Stripe 0's footer overrun the same way; the file footer stays valid.
    raw = bytearray(good)
    stripe = next(v for f, wt, v, _ in _orc_fields(_orc_inflate(good[fs:fe])) if f == 3)
    si = {f: v for f, wt, v, _ in _orc_fields(stripe) if wt == 0}
    s0 = si.get(1, 0) + si.get(2, 0) + si.get(3, 0)
    raw[s0:s0 + si[4]] = _orc_overrun(bytes(raw[s0:s0 + si[4]]))
    (HERE / "tiny.badstripe.orc").write_bytes(bytes(raw))

    # An uncompressed footer whose last field is a length running past the
    # message (protobuf fails the parse and returns false).
    orc_p = HERE / "tiny.badproto.orc"
    paorc.write_table(orc_tbl, orc_p, compression="uncompressed")
    raw = bytearray(orc_p.read_bytes())
    ps, fs, fe = _orc_tail(raw)
    start = _orc_fields(bytes(raw[fs:fe]))[-1][3]
    raw[fs + start:fe] = b"\x0a\x7f" + bytes(fe - fs - start - 2)
    orc_p.write_bytes(bytes(raw))

    # A decimal(10, 2) column whose footer type says precision 64: Arrow's
    # decimal128(64, 2) aborts (ARROW_CHECK) when the schema is read.
    import decimal as _orc_dec
    orc_d = HERE / "tiny.baddecimal.orc"
    paorc.write_table(pa.table({"d": pa.array([_orc_dec.Decimal("1.25")], pa.decimal128(10, 2))}),
                      orc_d, compression="uncompressed")
    raw = bytearray(orc_d.read_bytes())
    ps, fs, fe = _orc_tail(raw)
    footer = bytes(raw[fs:fe])
    body, at = [(v, st) for f, wt, v, st in _orc_fields(footer) if f == 4 and wt == 2][1]
    body_at = fs + footer.index(body, at)                 # type 1 (0 is the root struct)
    p_at = next(st for f, wt, v, st in _orc_fields(body) if f == 5)
    assert body[p_at:p_at + 2] == b"\x28\x0a", body[p_at:p_at + 2]
    raw[body_at + p_at + 1] = 64                          # precision 10 -> 64
    orc_d.write_bytes(bytes(raw))

# ── Excel (.xlsx, two sheets, requires openpyxl) ─────────────────────────────
# Soft-skip if openpyxl isn't installed (CI installs it in the venv alongside
# pyarrow; local dev can `pip install openpyxl` to regenerate).
try:
    import openpyxl                                        # type: ignore
except ImportError:
    print("warn: openpyxl not found; skipping tiny.xlsx", file=sys.stderr)
else:
    xlsx_path = HERE / "tiny.xlsx"
    if xlsx_path.exists():
        xlsx_path.unlink()
    wb = openpyxl.Workbook()
    # First sheet — replace the default name to assert sheet-naming works.
    s1 = wb.active
    assert s1 is not None
    s1.title = "peaks"
    s1.append(["chrom", "start", "end", "score", "name"])
    s1.append(["chr1", 100, 200, 5.2, "p1"])
    s1.append(["chr1", 500, 800, 8.1, "p2"])
    s1.append(["chr2", 1000, 1300, 3.4, "p3"])
    # Second sheet — exercises sibling-tab expansion in main().
    s2 = wb.create_sheet("samples")
    s2.append(["sample_id", "name", "depth"])
    s2.append([1, "sampleA", 12.5])
    s2.append([2, "sampleB", 8.7])
    s2.append([3, "sampleC", 15.1])
    wb.save(xlsx_path)

    # Ragged workbook: a row wider than the header (.xlsx). See the matching
    # tiny.ragged.ods note — the wider row used to make Arrow reject the sheet.
    rg_xlsx = HERE / "tiny.ragged.xlsx"
    if rg_xlsx.exists():
        rg_xlsx.unlink()
    rwb = openpyxl.Workbook()
    rs = rwb.active
    assert rs is not None
    rs.title = "ragged"
    rs.append(["chrom", "start", "end"])
    rs.append(["chr1", 100, 200])
    rs.append(["chr2", 300, 400, "EXTRA"])   # wider than the header
    rs.append(["chr3", 500])                  # shorter than the header
    rwb.save(rg_xlsx)

# ── BCF (binary VCF, requires bcftools) ──────────────────────────────────────
if have("bcftools"):
    # Make a self-contained VCF (with explicit ##contig lines) so bcftools is
    # happy; tiny.vcf above lacks those.
    bcf_input = HERE / "_bcf_input.vcf"
    bcf_input.write_text(
        "##fileformat=VCFv4.2\n"
        "##contig=<ID=chr1>\n"
        "##contig=<ID=chr2>\n"
        '##INFO=<ID=AF,Number=A,Type=Float,Description="Allele frequency">\n'
        "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n"
        "chr1\t100\trs1\tA\tG\t30\tPASS\tAF=0.5\n"
        "chr1\t500\t.\tC\tT\t40\tPASS\tAF=0.1\n"
        "chr1\t1500\t.\tG\tA\t50\tPASS\tAF=0.3\n"
        "chr2\t200\t.\tT\tC\t35\tPASS\tAF=0.2\n"
    )
    subprocess.run(["bcftools", "view", "-O", "b",
                    str(bcf_input), "-o", str(HERE / "tiny.bcf")], check=True)
    subprocess.run(["bcftools", "index", "-f",
                    str(HERE / "tiny.bcf")], check=True)
    bcf_input.unlink()

    # tiny.samples.bcf: a BCF WITH genotype samples, so the reader emits a
    # FORMAT_SAMPLES column. Exercises that the FORMAT spec (GT:AD:DP) is kept,
    # not dropped in favour of the sample columns alone.
    smp_input = HERE / "_bcf_samples.vcf"
    smp_input.write_text(
        "##fileformat=VCFv4.2\n"
        "##contig=<ID=chr1>\n"
        '##INFO=<ID=AF,Number=A,Type=Float,Description="Allele frequency">\n'
        '##FORMAT=<ID=GT,Number=1,Type=String,Description="Genotype">\n'
        '##FORMAT=<ID=AD,Number=R,Type=Integer,Description="Allelic depths">\n'
        '##FORMAT=<ID=DP,Number=1,Type=Integer,Description="Read depth">\n'
        "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\n"
        "chr1\t100\trs1\tA\tG\t30\tPASS\tAF=0.5\tGT:AD:DP\t0/1:5,6:11\t1/1:0,9:9\n"
        "chr1\t500\t.\tC\tT\t40\tPASS\tAF=0.1\tGT:AD:DP\t0/0:10,0:10\t0/1:4,4:8\n"
    )
    subprocess.run(["bcftools", "view", "-O", "b",
                    str(smp_input), "-o", str(HERE / "tiny.samples.bcf")],
                   check=True)
    subprocess.run(["bcftools", "index", "-f",
                    str(HERE / "tiny.samples.bcf")], check=True)
    smp_input.unlink()
else:
    print("warn: bcftools not found; skipping tiny.bcf", file=sys.stderr)

# ── bigBed / bigWig ──────────────────────────────────────────────────────────
# Need UCSC's bedToBigBed / bedGraphToBigWig. They're in the
# `ucsc-bedtobigbed` and `ucsc-bedgraphtobigwig` Bioconda packages, on
# Arch under `kentutils`, in /opt/ucsc-kent-genome-tools on this dev box.
# tiny.h5mu: a MuData file (h5py only, no mudata dependency) — joint obs / var
# at the root and two modalities under /mod: rna (dense 4 × 3, genes g0..g2) and
# prot (CSR 4 × 2, markers CD3 / CD19). tiny.fast5 / tiny.nc4: plain HDF5 under
# the Nanopore and NetCDF-4 extensions.
try:
    import h5py                                              # type: ignore
    import numpy as np                                       # type: ignore
except ImportError:
    print("warn: h5py / numpy not found; skipping tiny.h5mu / tiny.fast5 / tiny.nc4",
          file=sys.stderr)
else:
    _s = h5py.string_dtype(encoding="utf-8")
    def _df(group, name, index, cols=None):
        g = group.create_group(name)
        g.attrs["encoding-type"] = "dataframe"
        g.attrs["encoding-version"] = "0.2.0"
        g.attrs["_index"] = "_index"
        g.attrs["column-order"] = np.array(list((cols or {}).keys()), dtype=_s)
        g.create_dataset("_index", data=np.array(index, dtype=_s))
        for k, v in (cols or {}).items():
            g.create_dataset(k, data=v)
        return g
    def _ann(group, name, X, obs, var):
        a = group.create_group(name)
        a.attrs["encoding-type"] = "anndata"
        a.attrs["encoding-version"] = "0.1.0"
        if isinstance(X, tuple):                 # CSR (data, indices, indptr, shape)
            x = a.create_group("X")
            x.attrs["encoding-type"] = "csr_matrix"
            x.attrs["encoding-version"] = "0.1.0"
            x.attrs["shape"] = np.array(X[3], dtype=np.int64)
            x.create_dataset("data", data=X[0]); x.create_dataset("indices", data=X[1])
            x.create_dataset("indptr", data=X[2])
        else:
            a.create_dataset("X", data=X)
        _df(a, "obs", obs); _df(a, "var", var)
    cells = ["c0", "c1", "c2", "c3"]
    mu_path = HERE / "tiny.h5mu"
    if mu_path.exists():
        mu_path.unlink()
    with h5py.File(mu_path, "w") as f:
        f.attrs["encoding-type"] = "MuData"
        f.attrs["encoding-version"] = "0.1.0"
        _df(f, "obs", cells, {"sample": np.array(["s1", "s1", "s2", "s2"], dtype=_s)})
        _df(f, "var", ["g0", "g1", "g2", "CD3", "CD19"])
        m = f.create_group("mod")
        _ann(m, "rna", np.arange(12, dtype="f4").reshape(4, 3), cells, ["g0", "g1", "g2"])
        _ann(m, "prot", (np.array([5.0, 7.0], dtype="f4"), np.array([0, 1], dtype=np.int32),
                         np.array([0, 1, 1, 2, 2], dtype=np.int32), (4, 2)),
             cells, ["CD3", "CD19"])
    for name in ("tiny.fast5", "tiny.nc4"):
        pth = HERE / name
        if pth.exists():
            pth.unlink()
        with h5py.File(pth, "w") as f:
            g = f.create_group("read_0001")
            g.create_dataset("signal", data=np.arange(8, dtype=np.int16))


# tiny.cool / tiny.mcool: Cooler (format-version 3) laid out as the cooler
# package writes it (h5py only). Genome chr1 (1000 bp) + chr2 (500 bp).
# tiny.cool: 100 bp bins, bins/chrom an HDF5 enum, a weight column with one
# NaN, upper-triangle pixels with a few trans contacts. tiny.mcool: the same
# cooler under /resolutions/100 plus a 250 bp one (int32 bins/chrom, no
# weight).
try:
    import h5py                                              # type: ignore
    import numpy as np                                       # type: ignore
except ImportError:
    print("warn: h5py / numpy not found; skipping tiny.cool / tiny.mcool", file=sys.stderr)
else:
    def _cooler(g, binsize, enum_chrom, weight):
        chroms = [("chr1", 1000), ("chr2", 500)]
        bc, bs, be = [], [], []
        for ci, (_, ln) in enumerate(chroms):
            for st in range(0, ln, binsize):
                bc.append(ci); bs.append(st); be.append(min(st + binsize, ln))
        n = len(bc)
        pix = []
        for b1 in range(n):
            for b2 in range(b1, n):
                if (bc[b1] == bc[b2] and b2 - b1 < 3) or (b1 % 4 == 0 and bc[b2] != bc[b1] and b2 % 3 == 0):
                    pix.append((b1, b2, 1 + (b1 * 7 + b2 * 3) % 5))
        g.attrs["format"] = "HDF5::Cooler"
        g.attrs["format-version"] = 3
        g.attrs["bin-type"] = "fixed"
        g.attrs["bin-size"] = binsize
        g.attrs["storage-mode"] = "symmetric-upper"
        g.attrs["genome-assembly"] = "toy"
        g.attrs["generated-by"] = "vv tests/data/generate.py"
        g.attrs["creation-date"] = "2026-10-03T00:00:00"
        g.attrs["nbins"] = n
        g.attrs["nchroms"] = len(chroms)
        g.attrs["nnz"] = len(pix)
        g.attrs["sum"] = sum(p[2] for p in pix)
        g.attrs["metadata"] = '{"protocol": "toy"}'
        ch = g.create_group("chroms")
        ch.create_dataset("name", data=np.array([c[0].encode() for c in chroms], dtype="S4"))
        ch.create_dataset("length", data=np.array([c[1] for c in chroms], dtype=np.int32))
        b = g.create_group("bins")
        if enum_chrom:
            et = h5py.enum_dtype({c[0]: i for i, (c) in enumerate(chroms)}, basetype="i4")
            b.create_dataset("chrom", data=np.array(bc, dtype=np.int32), dtype=et)
        else:
            b.create_dataset("chrom", data=np.array(bc, dtype=np.int32))
        b.create_dataset("start", data=np.array(bs, dtype=np.int32))
        b.create_dataset("end", data=np.array(be, dtype=np.int32))
        if weight:
            w = np.array([1.0 / (1 + i % 3) for i in range(n)], dtype=np.float64)
            w[3] = np.nan
            b.create_dataset("weight", data=w)
        p = g.create_group("pixels")
        p.create_dataset("bin1_id", data=np.array([x[0] for x in pix], dtype=np.int64))
        p.create_dataset("bin2_id", data=np.array([x[1] for x in pix], dtype=np.int64))
        p.create_dataset("count", data=np.array([x[2] for x in pix], dtype=np.int32))
        ix = g.create_group("indexes")
        co = [0]
        for ci in range(len(chroms)):
            co.append(co[-1] + bc.count(ci))
        ix.create_dataset("chrom_offset", data=np.array(co, dtype=np.int64))
        b1o, k = [], 0
        for b1 in range(n + 1):
            while k < len(pix) and pix[k][0] < b1:
                k += 1
            b1o.append(k)
        ix.create_dataset("bin1_offset", data=np.array(b1o, dtype=np.int64))
    for name in ("tiny.cool", "tiny.mcool"):
        pth = HERE / name
        if pth.exists():
            pth.unlink()
    with h5py.File(HERE / "tiny.cool", "w") as f:
        _cooler(f, 100, True, True)
    with h5py.File(HERE / "tiny.mcool", "w") as f:
        f.attrs["format"] = "HDF5::MCOOL"
        f.attrs["format-version"] = 2
        r = f.create_group("resolutions")
        _cooler(r.create_group("100"), 100, True, True)
        _cooler(r.create_group("250"), 250, False, False)

    # tiny.scool: single-cell Cooler as cooler.create_scool writes it — the
    # shared /chroms and /bins at the root, one cooler per cell under
    # /cells/<id> whose bins / chroms are hard links to the root's, its own
    # pixels, indexes and nnz / sum attributes. chr1 50 bp + chr2 30 bp, 10 bp
    # bins; three cells (cellB has no sum attribute).
    scool = HERE / "tiny.scool"
    if scool.exists():
        scool.unlink()
    sc_bins = [(0, s_) for s_ in range(0, 50, 10)] + [(1, s_) for s_ in range(0, 30, 10)]
    sc_cells = {"cellA": [(0, 0, 3), (0, 2, 1), (1, 1, 2), (5, 7, 4)],
                "cellB": [(2, 4, 5), (3, 3, 6)],
                "cellC": [(6, 7, 1)]}
    with h5py.File(scool, "w") as f:
        f.attrs.update({"format": "HDF5::SCOOL", "format-version": 1, "bin-type": "fixed",
                        "bin-size": 10, "nbins": len(sc_bins), "nchroms": 2, "ncells": len(sc_cells),
                        "genome-assembly": "toy", "generated-by": "vv tests/data/generate.py",
                        "creation-date": "2026-10-07T00:00:00"})
        ch = f.create_group("chroms")
        ch.create_dataset("name", data=np.array([b"chr1", b"chr2"], dtype="S4"))
        ch.create_dataset("length", data=np.array([50, 30], dtype=np.int32))
        b = f.create_group("bins")
        b.create_dataset("chrom", data=np.array([c for c, _ in sc_bins], dtype=np.int32))
        b.create_dataset("start", data=np.array([s_ for _, s_ in sc_bins], dtype=np.int32))
        b.create_dataset("end", data=np.array([s_ + 10 for _, s_ in sc_bins], dtype=np.int32))
        cg = f.create_group("cells")
        for name, pix in sc_cells.items():
            g = cg.create_group(name)
            g.attrs.update({"format": "HDF5::Cooler", "format-version": 3, "bin-size": 10,
                            "storage-mode": "symmetric-upper", "nnz": len(pix)})
            if name != "cellB":
                g.attrs["sum"] = sum(p_[2] for p_ in pix)
            g["bins"] = f["bins"]          # hard links, as cooler does
            g["chroms"] = f["chroms"]
            px = g.create_group("pixels")
            px.create_dataset("bin1_id", data=np.array([p_[0] for p_ in pix], dtype=np.int64))
            px.create_dataset("bin2_id", data=np.array([p_[1] for p_ in pix], dtype=np.int64))
            px.create_dataset("count", data=np.array([p_[2] for p_ in pix], dtype=np.int32))
            ix = g.create_group("indexes")
            ix.create_dataset("chrom_offset", data=np.array([0, 5, 8], dtype=np.int64))
            b1o, k = [], 0
            for b1 in range(len(sc_bins) + 1):
                while k < len(pix) and pix[k][0] < b1:
                    k += 1
                b1o.append(k)
            ix.create_dataset("bin1_offset", data=np.array(b1o, dtype=np.int64))


# tiny.gb / tiny.embl: the same two records written by Biopython as GenBank
# and EMBL. TOY1 (linear, 120 bp): a gene + CDS on the minus strand as a join
# of two exons, a partial misc_feature (<1..>20), repeated db_xref, a flag
# qualifier (/pseudo) and a note long enough to wrap. TOY2 (circular, 60 bp):
# a source and a rep_origin.
try:
    from Bio.Seq import Seq                                  # type: ignore
    from Bio.SeqRecord import SeqRecord                      # type: ignore
    from Bio.SeqFeature import SeqFeature, SimpleLocation, CompoundLocation, BeforePosition, AfterPosition  # type: ignore
    from Bio import SeqIO                                    # type: ignore
except ImportError:
    print("warn: Biopython not found; skipping tiny.gb / tiny.embl", file=sys.stderr)
else:
    def _rec1():
        seq = Seq(("ATGGCGTTAGCCTAA" * 8))
        r = SeqRecord(seq, id="TOY00001.1", name="TOY00001",
                      description="Toy organism gene X, complete cds")
        r.annotations = {"molecule_type": "DNA", "topology": "linear", "data_file_division": "SYN",
                         "date": "03-OCT-2026", "accessions": ["TOY00001"], "sequence_version": 1,
                         "keywords": ["toy", "test"], "source": "Toy organism",
                         "organism": "Toy organism", "taxonomy": ["Synthetic", "Toys"]}
        f = []
        f.append(SeqFeature(SimpleLocation(0, 120, strand=1), type="source",
                            qualifiers={"organism": ["Toy organism"], "mol_type": ["genomic DNA"],
                                        "db_xref": ["taxon:32630"]}))
        exons = CompoundLocation([SimpleLocation(10, 40, strand=-1), SimpleLocation(60, 90, strand=-1)])
        f.append(SeqFeature(exons, type="gene", qualifiers={"gene": ["toyX"], "locus_tag": ["TOY_0001"]}))
        f.append(SeqFeature(exons, type="CDS",
                            qualifiers={"gene": ["toyX"], "locus_tag": ["TOY_0001"], "codon_start": ["1"],
                                        "product": ["toy protein X"], "protein_id": ["TOYP0001.1"],
                                        "db_xref": ["GeneID:1", "UniProtKB:Q00001"],
                                        "note": ["a note long enough to wrap onto a second line of the "
                                                 "feature table, with \"quotes\" inside"],
                                        "translation": ["MASLAKMASLAKMASLAKMASL"]}))
        f.append(SeqFeature(SimpleLocation(BeforePosition(0), AfterPosition(20), strand=1),
                            type="misc_feature", qualifiers={"pseudo": [""], "note": ["partial"]}))
        r.features = f
        return r
    def _rec2():
        r = SeqRecord(Seq("GATTACA" * 8 + "GATT"), id="TOY00002.3", name="TOY00002",
                      description="Toy plasmid pTOY, complete sequence")
        r.annotations = {"molecule_type": "DNA", "topology": "circular", "data_file_division": "SYN",
                         "date": "03-OCT-2026", "accessions": ["TOY00002"], "sequence_version": 3,
                         "organism": "Toy organism", "taxonomy": ["Synthetic", "Toys"]}
        r.features = [SeqFeature(SimpleLocation(0, 60, strand=1), type="source",
                                 qualifiers={"organism": ["Toy organism"], "plasmid": ["pTOY"]}),
                      SeqFeature(SimpleLocation(4, 30, strand=1), type="rep_origin",
                                 qualifiers={"note": ["ori"]})]
        return r
    for _name, _fmt in (("tiny.gb", "genbank"), ("tiny.embl", "embl")):
        SeqIO.write([_rec1(), _rec2()], HERE / _name, _fmt)
        # a flag qualifier is written bare in real files (Biopython adds ="")
        _p = HERE / _name
        _p.write_text(_p.read_text().replace('/pseudo=""', "/pseudo"))


# Zarr fixtures, zipped with the members sorted (metadata first) and stored
# uncompressed, as zarr's ZipStore writes them; the tests also unzip them to a
# directory. *.zarr.zip: AnnData fixtures above rewritten with write_zarr (v2),
# so each tab must match the .h5ad's; tiny.mudata.zarr.zip: tiny.h5mu copied
# node by node; codecs.zarr.zip: one array per codec / layout (blosc lz4 /
# zstd with shuffle / bitshuffle, zstd, gzip, zlib, lz4, bz2, none, Fortran
# order, big-endian, float16, "/" chunk keys, missing chunks = fill,
# <U / |S / vlen strings); filters.zarr.zip: one array per v2 filter. *.v3.zarr.zip / codecs.v3.zarr.zip: the same as
# Zarr v3 (transpose, big-endian bytes, blosc, gzip, zstd, crc32c, "v2" chunk
# keys, fixed and vlen strings, a NaN fill). sharded.zarr.zip: v3 sharded
# arrays (2-D, 1-D, strings, unstored shards / inner chunks, an inner
# transpose, the index at the start of a zstd-compressed shard).
try:
    import anndata                                           # type: ignore
    import numcodecs                                         # type: ignore
    import numpy as np                                       # type: ignore
    import zarr                                              # type: ignore
    import h5py                                              # type: ignore
except ImportError:
    print("warn: anndata / zarr / numcodecs / h5py not found; skipping *.zarr.zip", file=sys.stderr)
else:
    import tempfile, warnings, zipfile
    warnings.filterwarnings("ignore")
    # One I/O worker: many small writes to a local store intermittently
    # deadlocked zarr-python's async layer (3.2.1, Python 3.14).
    zarr.config.set({"async.concurrency": 1, "threading.max_workers": 1})
    def _zip_store(src, dst):
        if dst.exists():
            dst.unlink()
        names = sorted(str(p.relative_to(src)) for p in Path(src).rglob("*") if p.is_file())
        with zipfile.ZipFile(dst, "w", zipfile.ZIP_STORED) as z:
            for n in names:
                z.write(Path(src) / n, n)
    anndata.settings.allow_write_nullable_strings = True
    # The Zarr format write_zarr uses, set explicitly. anndata < 0.14 takes
    # it from its own setting; 0.14 has no such setting and opens the store
    # in zarr-python's default format.
    import contextlib
    @contextlib.contextmanager
    def _write_zarr_format(fmt):
        own = getattr(anndata.settings, "zarr_write_format", None)
        if own is not None:
            anndata.settings.zarr_write_format = fmt
        try:
            with zarr.config.set({"default_zarr_format": fmt}):
                yield
        finally:
            if own is not None:
                anndata.settings.zarr_write_format = own
    with tempfile.TemporaryDirectory() as tmp:
        with _write_zarr_format(2):
            for name in ("tiny", "tiny.csc", "tiny.raw", "tiny.obsp", "tiny.nullstr", "tiny.uns",
                         "tiny.cattypes", "tiny.sparselayer", "tiny.obsmdf"):
                d = Path(tmp) / (name + ".zarr")
                anndata.read_h5ad(HERE / (name + ".h5ad")).write_zarr(d)
                _zip_store(d, HERE / (name + ".zarr.zip"))
        with _write_zarr_format(3):
            for name in ("tiny", "tiny.csc", "tiny.raw", "tiny.obsp"):
                d = Path(tmp) / (name + ".v3.zarr")
                anndata.read_h5ad(HERE / (name + ".h5ad")).write_zarr(d)
                _zip_store(d, HERE / (name + ".v3.zarr.zip"))
        # MuData: copy tiny.h5mu's groups, arrays and attributes.
        def _attrs(src, dst):
            for k, v in src.attrs.items():
                if isinstance(v, bytes): v = v.decode()
                elif isinstance(v, np.ndarray): v = [x.decode() if isinstance(x, bytes) else x.item() if hasattr(x, "item") else x for x in v]
                elif hasattr(v, "item"): v = v.item()
                dst.attrs[k] = v
        def _copy(src, dst):
            _attrs(src, dst)
            for k, v in src.items():
                if isinstance(v, h5py.Group):
                    _copy(v, dst.create_group(k))
                else:
                    data = v[()]
                    if v.dtype.kind == "O" or h5py.check_string_dtype(v.dtype):
                        vals = np.array([x.decode() if isinstance(x, bytes) else x for x in np.ravel(data)], dtype=object)
                        a = (dst.create_array(k, shape=vals.shape, dtype=str, filters=[numcodecs.VLenUTF8()],
                                              compressors=numcodecs.Blosc("lz4", 5, numcodecs.Blosc.SHUFFLE))
                             if dst.metadata.zarr_format == 2 else dst.create_array(k, shape=vals.shape, dtype=str))
                        a[...] = vals
                    else:
                        a = (dst.create_array(k, shape=data.shape, dtype=data.dtype,
                                              compressors=numcodecs.Blosc("lz4", 5, numcodecs.Blosc.SHUFFLE))
                             if dst.metadata.zarr_format == 2 else dst.create_array(k, shape=data.shape, dtype=data.dtype))
                        a[...] = data
                    _attrs(v, a)
        for fmt, out in ((2, "tiny.mudata.zarr.zip"), (3, "tiny.mudata.v3.zarr.zip")):
            d = Path(tmp) / ("mudata%d.zarr" % fmt)
            root = zarr.open_group(d, mode="w", zarr_format=fmt)
            with h5py.File(HERE / "tiny.h5mu", "r") as f:
                _copy(f, root)
            _zip_store(d, HERE / out)
        # The codec / layout matrix.
        d = Path(tmp) / "codecs.zarr"
        root = zarr.open_group(d, mode="w", zarr_format=2)
        def _arr(name, data, chunks, comp=None, filters=None, order="C", sep=".", dtype=None, fill=None):
            a = root.create_array(name, shape=data.shape, chunks=chunks,
                                  dtype=dtype if dtype is not None else data.dtype, compressors=comp,
                                  filters=filters, order=order, fill_value=fill,
                                  chunk_key_encoding={"name": "v2", "separator": sep})
            a[...] = data
        r, c = np.mgrid[0:37, 0:23]
        B = numcodecs.Blosc
        _arr("f8_blosc_lz4", (r * 100 + c + 0.5).astype("<f8"), (8, 5), B("lz4", 5, B.SHUFFLE))
        _arr("i4_zstd_F", (r * 100 + c).astype("<i4"), (8, 5), numcodecs.Zstd(3), order="F")
        _arr("f4_blosc_zstd_bitshuffle", (r * 0.25 - c).astype("<f4"), (6, 7), B("zstd", 3, B.BITSHUFFLE))
        _arr("i8_slash_keys", (r * 2 + c).astype("<i8"), (10, 10), B("blosclz"), sep="/")
        _arr("u2_gzip", np.arange(50, dtype="<u2") * 3, (7,), numcodecs.GZip(5))
        _arr("i8_lz4", np.arange(50, dtype="<i8") * -1000000007, (16,), numcodecs.LZ4())
        _arr("f4_bz2", np.linspace(-1, 1, 50).astype("<f4"), (9,), numcodecs.BZ2())
        _arr("b1_zlib", np.arange(11) % 3 == 0, (4,), numcodecs.Zlib(1))
        _arr("f8_bigendian", np.arange(10, dtype=">f8") / 8, (3,))
        _arr("i2_bigendian_zstd", (np.arange(10) - 5).astype(">i2"), (4,), numcodecs.Zstd(1))
        _arr("f2_half", np.array([0, 1.5, -2.25, 65504, 0.0001, np.inf], dtype="<f2"), (4,))
        _arr("str_vlen", np.array(["alpha", "", "\u03b3\u03ac\u03bc\u03bc\u03b1", "delta", "e" * 40,
                                   "f", "g", "h", "i", "j", "k", "l", "m"], dtype=object), (5,),
             B("zstd", 1, B.BITSHUFFLE), filters=[numcodecs.VLenUTF8()], dtype=str)
        _arr("str_U", np.array(["ab", "\u00fcn\u00ef", "", "xyzxyzx", "q", "rr"], dtype="<U7"), (4,), numcodecs.Zstd(1))
        _arr("str_S", np.array([b"ab", b"", b"xyz", b"12345", b"q", b"rr"], dtype="|S5"), (4,))
        m = root.create_array("i4_missing_chunks", shape=(20,), chunks=(6,), dtype="<i4", fill_value=7, compressors=None)
        m[0:6] = np.arange(6)                      # chunks 1-3 never written: fill value 7
        _zip_store(d, HERE / "codecs.zarr.zip")
        # v2 filters: one array per numcodecs filter vv undoes, a chain of
        # them, and one it does not know (base64).
        d = Path(tmp) / "filters.zarr"
        root = zarr.open_group(d, mode="w", zarr_format=2)
        N = numcodecs
        Z = N.Zstd(1)
        walk = np.array([0, 3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5]) * 7
        _arr("delta_i4_i1", walk.astype("<i4"), (5,), Z, [N.Delta("<i4", "|i1")])
        _arr("delta_f4", (walk / 7 * 0.5).astype("<f4"), (5,), Z, [N.Delta("<f4")])
        _arr("delta_bigendian", walk.astype(">i2"), (5,), Z, [N.Delta(">i2")])
        _arr("delta_2d_F", (r * 100 + c)[:6, :4].astype("<i4"), (4, 3), Z, [N.Delta("<i4")], order="F")
        _arr("scale_f8_u1", 1000 + walk / 10, (5,), Z, [N.FixedScaleOffset(1000, 10, "<f8", "|u1")])
        _arr("quantize_f8_f4", np.linspace(0, 1, 7), (5,), Z, [N.Quantize(1, "<f8", "<f4")])
        _arr("astype_i8_i2", walk.astype("<i8"), (5,), Z, [N.AsType("<i2", "<i8")])
        _arr("bitround_f4", np.linspace(0, 1, 7).astype("<f4"), (5,), Z, [N.BitRound(3)])
        _arr("packbits", np.arange(20) % 3 == 0, (7,), Z, [N.PackBits()])
        _arr("shuffle", walk.astype("<i4"), (5,), Z, [N.Shuffle(4)])
        _arr("crc32", walk.astype("<i4"), (5,), None, [N.CRC32()])
        _arr("zstd_as_filter", walk.astype("<i4"), (5,), None, [N.Delta("<i4"), N.Zstd(1)])
        _arr("chain", 1000 + walk / 10, (5,), Z, [N.FixedScaleOffset(1000, 10, "<f8", "<u2"), N.Delta("<u2", "<i2"),
                                                 N.Shuffle(2), N.CRC32()])
        _arr("categorize", np.array(["ab", "\u00fcn\u00ef", "", "ab", "q", "ab"], dtype="<U4"), (4,), Z,
             [N.Categorize(["ab", "\u00fcn\u00ef", "q"], "<U4", "u1")])
        _arr("unknown_base64", walk.astype("<i4"), (5,), None, [N.Base64()])
        _zip_store(d, HERE / "filters.zarr.zip")
        # The v3 codec matrix.
        from zarr.codecs import BloscCodec, GzipCodec, ZstdCodec, Crc32cCodec, BytesCodec, TransposeCodec  # type: ignore
        d = Path(tmp) / "codecs3.zarr"
        root = zarr.open_group(d, mode="w", zarr_format=3)
        def _arr3(name, data, chunks, comp=None, filters=None, serializer="auto", keys=None, dtype=None, fill=None):
            kw = dict(shape=data.shape, chunks=chunks, dtype=dtype if dtype is not None else data.dtype,
                      compressors=comp, filters=filters, serializer=serializer, fill_value=fill)
            if keys: kw["chunk_key_encoding"] = keys
            root.create_array(name, **kw)[...] = data
        _arr3("f8_blosc", (r * 100 + c + 0.5), (8, 5), [BloscCodec(cname="lz4", clevel=5, shuffle="shuffle")])
        _arr3("i4_transpose_bigendian", (r * 100 + c).astype("i4"), (8, 5), [ZstdCodec(level=3), Crc32cCodec()],
              filters=[TransposeCodec(order=(1, 0))], serializer=BytesCodec(endian="big"))
        _arr3("f4_blosc_bitshuffle", (r * 0.25 - c).astype("f4"), (6, 7),
              [BloscCodec(cname="zstd", clevel=3, shuffle="bitshuffle")])
        _arr3("u2_gzip_v2keys", np.arange(50, dtype="u2") * 3, (7,), [GzipCodec(level=5)],
              keys={"name": "v2", "separator": "."})
        _arr3("i8_crc32c", np.arange(50, dtype="i8") * -1000000007, (16,), [Crc32cCodec()])
        _arr3("b1_zstd", np.arange(11) % 3 == 0, (4,), [ZstdCodec(level=1)])
        _arr3("f2_half", np.array([0, 1.5, -2.25, 65504, 0.0001, np.inf], dtype="f2"), (4,))
        _arr3("str_vlen", np.array(["alpha", "", "\u03b3\u03ac\u03bc\u03bc\u03b1", "delta", "e" * 40, "f", "g"],
                                   dtype=object), (3,), [ZstdCodec(level=1)], dtype=str)
        _arr3("str_U", np.array(["ab", "\u00fcn\u00ef", "", "xyzxyzx", "q", "rr"], dtype="<U7"), (4,))
        m = root.create_array("f8_missing_chunks", shape=(20,), chunks=(6,), dtype="f8", fill_value=np.nan,
                              compressors=None)
        m[0:6] = np.arange(6)                      # chunks 1-3 never written: fill value NaN
        _zip_store(d, HERE / "codecs.v3.zarr.zip")
        # Sharded arrays.
        from zarr.codecs import ShardingCodec  # type: ignore
        d = Path(tmp) / "sharded.zarr"
        root = zarr.open_group(d, mode="w", zarr_format=3)
        r, c = np.mgrid[0:45, 0:31]
        root.create_array("f8_shards_2d", shape=(45, 31), chunks=(4, 5), shards=(16, 15), dtype="f8",
                          compressors=[BloscCodec(cname="zstd", clevel=3, shuffle="shuffle")])[...] = r * 100 + c + 0.25
        root.create_array("i4_shards_1d", shape=(100,), chunks=(7,), shards=(28,), dtype="i4",
                          compressors=[ZstdCodec(level=2)])[...] = np.arange(100) * 3 - 50
        root.create_array("str_shards", shape=(17,), chunks=(3,), shards=(6,), dtype=str)[...] = \
            np.array([("w%d" % i) * (i % 4) for i in range(17)], dtype=object)
        p = root.create_array("i8_partial_shards", shape=(40,), chunks=(4,), shards=(12,), dtype="i8", fill_value=-1)
        p[0:5] = np.arange(5)                      # inner chunks / whole shards left unstored: fill -1
        p[30:33] = [9, 9, 9]
        root.create_array("i4_shards_inner_transpose", shape=(20, 9), chunks=(4, 3), shards=(8, 9), dtype="i4",
                          filters=[TransposeCodec(order=(1, 0))])[...] = r[:20, :9] * 10 + c[:20, :9]
        root.create_array("i4_index_at_start", shape=(50,), chunks=(10,), dtype="i4",
                          serializer=ShardingCodec(chunk_shape=(5,), codecs=[BytesCodec(), ZstdCodec(level=1)],
                                                   index_location="start"))[...] = np.arange(50) * 7
        _zip_store(d, HERE / "sharded.zarr.zip")


def find_kent_tool(name):
    if shutil.which(name): return name
    cand = "/opt/ucsc-kent-genome-tools/" + name
    if (HERE.parent.parent.parent / cand[1:]).exists() or shutil.which(cand): return cand
    import os
    if os.path.exists(cand): return cand
    return None

bb_tool = find_kent_tool("bedToBigBed")
bw_tool = find_kent_tool("bedGraphToBigWig")
if bb_tool and bw_tool:
    sizes = HERE / "_sizes.txt"
    sizes.write_text("chr1\t50000\nchr2\t50000\n")
    # bigBed with BED6+3 autoSql so the autoSql parser is actually exercised.
    bb_bed = HERE / "_peaks.bed"
    bb_bed.write_text(
        "chr1\t100\t200\tpeak_0\t500\t+\t12.5\t30.2\t25.1\n"
        "chr1\t500\t800\tpeak_1\t800\t-\t8.0\t15.0\t12.0\n"
        "chr1\t1000\t1200\tpeak_2\t300\t+\t5.5\t8.1\t7.0\n"
        "chr2\t200\t400\tpeak_3\t950\t.\t20.1\t40.5\t35.2\n"
        "chr2\t1500\t1800\tpeak_4\t150\t+\t2.0\t3.0\t2.5\n"
    )
    bb_as = HERE / "_peaks.as"
    bb_as.write_text(
        'table bigBed6Plus3\n'
        '"BED6 + 3 narrow-peak columns"\n'
        '(\n'
        '    string chrom;        "Reference sequence"\n'
        '    uint   chromStart;   "Start"\n'
        '    uint   chromEnd;     "End"\n'
        '    string name;         "Item name"\n'
        '    uint   score;        "0..1000"\n'
        '    char[1] strand;      "+/-/."\n'
        '    float  signalValue;  "Enrichment"\n'
        '    float  pValue;       "-log10 p"\n'
        '    float  qValue;       "-log10 q"\n'
        ')\n')
    subprocess.run([bb_tool, "-type=bed6+3", "-as=" + str(bb_as),
                    str(bb_bed), str(sizes), str(HERE / "tiny.bb")], check=True)
    # tiny.color.bb: a UCSC BED9 declaration (`uint reserved` holds the colour
    # as "255,0,0") with a float and a double field; the second row's values
    # are below the smallest float / double.
    cbed, cas = HERE / "_color.bed", HERE / "_color.as"
    cbed.write_text("chr1\t10\t20\ta\t5\t+\t10\t20\t255,0,0\t0.5\t0.1\n"
                    "chr1\t50\t60\tb\t6\t-\t50\t60\t0,0,255\t1e-50\t1e-400\n"
                    "chr1\t70\t80\tc\t7\t.\t70\t80\t0\tinf\tnan\n")
    cas.write_text('table color\n"BED9 + 2"\n(\nstring chrom; "c"\nuint chromStart; "s"\nuint chromEnd; "e"\n'
                   'string name; "n"\nuint score; "s"\nchar[1] strand; "s"\nuint thickStart; "t"\n'
                   'uint thickEnd; "t"\nuint reserved; "colour"\nfloat pValue; "p"\ndouble qValue; "q"\n)\n')
    subprocess.run([bb_tool, "-tab", "-type=bed9+2", "-as=" + str(cas),
                    str(cbed), str(sizes), str(HERE / "tiny.color.bb")], check=True)
    # tiny.array.bb: arrays, as BED12 and the gene prediction tables declare.
    cbed.write_text("chr1\t100\t1100\ttx1\t2\t10,20,\ta,b,\n")
    cas.write_text('table arrays\n"arrays"\n(\nstring chrom; "c"\nuint chromStart; "s"\nuint chromEnd; "e"\n'
                   'string name; "n"\nint blockCount; "b"\nint[blockCount] blockSizes; "b"\nstring[blockCount] names; "n"\n)\n')
    subprocess.run([bb_tool, "-tab", "-type=bed4+3", "-as=" + str(cas),
                    str(cbed), str(sizes), str(HERE / "tiny.array.bb")], check=True)
    cbed.unlink(); cas.unlink()
    # bigWig from a bedGraph.
    bg = HERE / "_signal.bedGraph"
    bg.write_text(
        "chr1\t100\t200\t0.5\n"
        "chr1\t500\t800\t0.7\n"
        "chr1\t1000\t1200\t0.2\n"
        "chr2\t200\t400\t0.9\n"
        "chr2\t1500\t1800\t0.1\n"
    )
    subprocess.run([bw_tool, str(bg), str(sizes), str(HERE / "tiny.bw")], check=True)

    # tiny.badnitems.bw: HOSTILE bigWig. An uncompressed data block's header
    # declares nItems=65535 while the block holds only four intervals. libBigWig
    # trusted nItems and read 24 + 65535*12 bytes from a 72-byte block — an
    # out-of-bounds heap read (glibc/ASan abort). vv now bounds each record to
    # the block, reading the four real intervals and stopping. Built with -unc so
    # the nItems field can be patched in place without recompression.
    nbg = HERE / "_nitems.bedGraph"
    nbg.write_text("chr1\t0\t10\t1.0\nchr1\t10\t20\t2.0\n"
                   "chr1\t20\t30\t3.0\nchr1\t30\t40\t4.0\n")
    subprocess.run([bw_tool, "-unc", str(nbg), str(sizes),
                    str(HERE / "tiny.badnitems.bw")], check=True)
    _nb = bytearray((HERE / "tiny.badnitems.bw").read_bytes())
    _ndo = struct.unpack_from("<Q", _nb, 0x10)[0]        # dataOffset
    struct.pack_into("<H", _nb, _ndo + 8 + 22, 65535)    # inflate the block nItems
    (HERE / "tiny.badnitems.bw").write_bytes(bytes(_nb))
    nbg.unlink()

    # tiny.unterminated.bb: HOSTILE bigBed. The final entry's name string has its
    # NUL terminator overwritten, so it runs to the end of the uncompressed data
    # block. libBigWig's strlen then read past the buffer (out-of-bounds heap
    # read, ASan abort). vv now bounds the string to the block and stops at the
    # unterminated entry. Built with -unc so the edit needs no recompression.
    ubed = HERE / "_unterm.bed"
    ubed.write_text("chr1\t100\t200\tpeakAAAA\t500\t+\t12.5\t30.2\t25.1\n"
                    "chr1\t500\t800\tpeakBBBB\t800\t-\t8.0\t15.0\t12.0\n"
                    "chr1\t1000\t1200\tpeakCCCC\t300\t+\t5.5\t8.1\t7.0\n")
    subprocess.run([bb_tool, "-unc", "-type=bed6+3", "-as=" + str(bb_as),
                    str(ubed), str(sizes), str(HERE / "tiny.unterminated.bb")],
                   check=True)
    _ub = bytearray((HERE / "tiny.unterminated.bb").read_bytes())
    _uio = struct.unpack_from("<Q", _ub, 0x18)[0]        # indexOffset = data end
    if _ub[_uio - 1] == 0:                               # final block byte is a NUL
        _ub[_uio - 1] = ord("X")
        (HERE / "tiny.unterminated.bb").write_bytes(bytes(_ub))
    else:
        print("warn: tiny.unterminated.bb final byte not NUL; skipping edit",
              file=sys.stderr)
    ubed.unlink()

    sizes.unlink(); bb_bed.unlink(); bb_as.unlink(); bg.unlink()
else:
    print("warn: bedToBigBed / bedGraphToBigWig not found; "
          "skipping tiny.bb and tiny.bw", file=sys.stderr)

# tiny.oobchrom.bw: a HOSTILE bigWig. The chromosome B-tree leaf names a
# chromId (64) outside the itemCount the same file declares (2). libBigWig used
# that value directly as the subscript for writes into cl->len and cl->chrom,
# both calloc'd to itemCount entries, so opening the file wrote four
# file-chosen bytes and a pointer past the end of two heap allocations —
# glibc aborted on the corrupted heap; ASan reports heap-buffer-overflow.
# vv must now reject the file instead.
#
# Derived by patching the committed tiny.bw rather than built from scratch, so
# it is reproducible without UCSC's kent tools (absent on macOS CI and most
# dev boxes, which is why tiny.bw itself is gated above).
bw_src = HERE / "tiny.bw"
if bw_src.exists():
    _d = bytearray(bw_src.read_bytes())
    _ct = struct.unpack_from("<Q", _d, 8)[0]            # chromosomeTreeOffset
    _keySize = struct.unpack_from("<I", _d, _ct + 8)[0]
    _node = _ct + 32                                     # past the cirTree header
    _isLeaf, _pad, _nVals = struct.unpack_from("<BBH", _d, _node)
    if _isLeaf and _nVals:
        # item layout: key[keySize], chromId(u32), chromSize(u32)
        struct.pack_into("<I", _d, _node + 4 + _keySize, 64)
        (HERE / "tiny.oobchrom.bw").write_bytes(bytes(_d))
    else:
        print("warn: tiny.bw chrom tree is not a populated leaf; "
              "skipping tiny.oobchrom.bw", file=sys.stderr)
else:
    print("warn: tiny.bw absent; skipping tiny.oobchrom.bw", file=sys.stderr)

# ── TSV / CSV ────────────────────────────────────────────────────────────────
tsv = "name\tcount\tratio\nfoo\t100\t0.5\nbar\t250\t0.75\nbaz\t9999\t0.1\n"
(HERE / "tiny.tsv").write_text(tsv)
csv = tsv.replace("\t", ",")
(HERE / "tiny.csv").write_text(csv)

# ── Multiple sequence alignments ──────────────────────────────────────────────
# One made-up protein alignment (4 sequences × 24 columns) in each format vv
# reads, so that the readers can be checked against each other:
#   human  MKVLAAGIVG-LLAFSQTEAHPKD   (23 residues)
#   mouse  MKVLATGIVG-LLAFSQSEAHPKD   (23)
#   yeast  --MLSAGLVGALL-FSQ-EAN---   (17)
#   plant  MRVL-AGIIGSLLAFAQTE-HPRD   (22)
msa = {
    "tiny.sto": """# STOCKHOLM 1.0
#=GF ID   TINY_DOMAIN
#=GF DE   A tiny made-up protein family
#=GF AC   PF99999.1
#=GS human/1-23 AC P00001.1
#=GS yeast/5-21 AC Q00003.2

human/1-23     MKVLAAGIVG-LLAF
mouse/1-23     MKVLATGIVG-LLAF
yeast/5-21     --MLSAGLVGALL-F
#=GR yeast/5-21 SS --HHHHHHHHHHH-C
plant/1-22     MRVL-AGIIGSLLAF
#=GC SS_cons   HHHHHHHHHHHHHHC

human/1-23     SQTEAHPKD
mouse/1-23     SQSEAHPKD
yeast/5-21     SQ-EAN---
#=GR yeast/5-21 SS CC-CCC---
plant/1-22     AQTE-HPRD
#=GC SS_cons   CCCCCCCCC
//
""",
    # The second block's conservation line is all blank, saved as nothing.
    "tiny.aln": """CLUSTAL W (1.83) multiple sequence alignment


human           MKVLAAGIVG-LLAF
mouse           MKVLATGIVG-LLAF
yeast           --MLSAGLVGALL-F
plant           MRVL-AGIIGSLLAF
                  :* .*:.* ** *

human           SQTEAHPKD
mouse           SQSEAHPKD
yeast           SQ-EAN---
plant           AQTE-HPRD

""",
    # Interleaved, relaxed names.
    "tiny.phy": """ 4 24
human      MKVLAAGIVG -LLAF
mouse      MKVLATGIVG -LLAF
yeast      --MLSAGLVG ALL-F
plant      MRVL-AGIIG SLLAF

SQTEAHPKD
SQSEAHPKD
SQ-EAN---
AQTE-HPRD
""",
    # Sequential, strict 10-character names with spaces, wrapped lines.
    "tiny.seq.phy": """4 24
H sapiens MKVLAAGIVG-LLAF
SQTEAHPKD
M musculusMKVLATGIVG-LLAF
SQSEAHPKD
S cerevisi--MLSAGLVGALL-F
SQ-EAN---
A thaliana MRVL-AGIIGSLLAF
AQTE-HPRD
""",
    # Interleaved, a quoted name, MATCHCHAR, a comment.
    "tiny.nex": """#NEXUS
[ a tiny made-up protein alignment ]
BEGIN DATA;
  DIMENSIONS NTAX=4 NCHAR=24;
  FORMAT DATATYPE=PROTEIN GAP=- MATCHCHAR=. INTERLEAVE;
  MATRIX
    'H. sapiens' MKVLAAGIVG-LLAF
    mouse        .....T....-....
    yeast        --MLSAGLVGALL-F
    plant        MRVL-AGIIGSLLAF

    'H. sapiens' SQTEAHPKD
    mouse        ..S......
    yeast        SQ-EAN---
    plant        AQTE-HPRD
  ;
END;
""",
    # GCG MSF: '.' for gaps, residues in groups of ten.
    "tiny.msf": """!!AA_MULTIPLE_ALIGNMENT 1.0

 tiny.msf  MSF: 24  Type: P  23/10/26  Check: 1234  ..

 Name: human   Len: 24  Check: 1111  Weight: 1.00
 Name: mouse   Len: 24  Check: 2222  Weight: 1.00
 Name: yeast   Len: 24  Check: 3333  Weight: 1.00
 Name: plant   Len: 24  Check: 4444  Weight: 1.00

//

           1                                       24
human      MKVLAAGIVG .LLAFSQTEA HPKD
mouse      MKVLATGIVG .LLAFSQSEA HPKD
yeast      ..MLSAGLVG ALL.FSQ.EA N...
plant      MRVL.AGIIG SLLAFAQTE. HPRD
""",
    # A3M: lower case are insert states (mouse 2, plant 1).
    "tiny.a3m": """#A3M#
>human query
MKVLAAGIVG-LLAFSQTEAHPKD
>mouse
MKVLATGIVGkk-LLAFSQSEAHPKD
>yeast
--MLSAGLVGALL-FSQ-EAN---
>plant
MRVL-AGIIGSLLAFAQTE-HPRDg
""",
}
afa = """>human/1-23 Homo sapiens
MKVLAAGIVG-LLAF
SQTEAHPKD
>mouse/1-23 Mus musculus
MKVLATGIVG-LLAFSQSEAHPKD
>yeast/5-21 Saccharomyces cerevisiae
--MLSAGLVGALL-FSQ-EAN---
>plant/1-22 Arabidopsis thaliana
MRVL-AGIIGSLLAFAQTE-HPRD
"""
# UCSC MAF: two blocks of five species ("i" lines are skipped).
msa["tiny.ucsc.maf"] = """##maf version=1 scoring=tba.v8
# tba.v8 (((human chimp) baboon) (mouse rat))

a score=23262.0
s hg38.chr7    27578828 38 + 158545518 AAA-GGGAATGTTAACCAAATGA---ATTGTCTCTTACGGTG
s panTro4.chr6 28741140 38 + 161576975 AAA-GGGAATGTTAACCAAATGA---ATTGTCTCTTACGGTG
s baboon         116834 38 +   4622798 AAA-GGGAATGTTAACCAGATGA---ATTGTCTCTTACGGTG
s mm10.chr6    53215344 38 + 151104725 -AATGGGAATGTTAAGCAAACGA---ATTGTCTCTCAGTGTG
s rn5.chr4     81344243 40 + 187371129 -AA-GGGGATGCTAAGCCAATGAGTTGTTGTCTCTCAATGTG

a score=5062.0
s hg38.chr7    27699739 6 + 158545518 TAAAGA
s panTro4.chr6 28862317 6 + 161576975 TAAAGA
s baboon         241163 6 +   4622798 TAAAGA
s mm10.chr6    53303881 6 - 151104725 TAAAGA
s rn5.chr4     81444246 6 + 187371129 taagga
i rn5.chr4     C 0 C 0
"""
msa["tiny.afa"] = afa
msa["tiny.aligned.fa"] = afa      # a .fa that is an alignment
for name, text in msa.items():
    (HERE / name).write_text(text, newline="\n")

# tiny.vectors.arrow: nested cells far wider than a column. The table and
# the viewer format such a cell only as far as the column shows
# (cell_text_for_width); the goldens pin that the result is the same as
# cutting the full text. Columns: long vectors, a long first inner list,
# struct and map values holding long lists, binary shown as hex, strings of
# zero-width marks (the full-text fallback), wide CJK text, a JSON array
# kept as a string, and nulls inside and around lists. Arrow IPC, so the
# table's footer does not depend on the Parquet writer's compression.
_vec = [[(r * 300 + i) * 0.125 - 7.5 for i in range(300)] for r in range(4)]
_vt = pa.table({
    "id": pa.array([0, 1, 2, 3], pa.int64()),
    "vec": pa.array(_vec, pa.list_(pa.float32(), 300)),
    "vlist": pa.array([[], [1.5, None, 2.5], [i / 3 for i in range(200)], None],
                      pa.list_(pa.float64())),
    "llist": pa.array([[[i for i in range(150)], [1, 2]], [[1], [2]], None, []],
                      pa.list_(pa.list_(pa.int32()))),
    "big": pa.array([list(range(300)), [], [None, 1], list(range(5))],
                    pa.large_list(pa.int64())),
    "st": pa.array([{"name": "a", "vals": [i * 0.5 for i in range(200)]},
                    None,
                    {"name": None, "vals": [1.0]},
                    {"name": "z" * 300, "vals": []}],
                   pa.struct([("name", pa.string()), ("vals", pa.list_(pa.float32()))])),
    "m": pa.array([[("k1", list(range(100))), ("k2", [1])], [], None,
                   [("x" * 100, [7]), ("y", list(range(50)))]],
                  pa.map_(pa.string(), pa.list_(pa.int64()))),
    "blobs": pa.array([[bytes(range(256)) * 2, b"ok"], [b"\x00\x01"], None, [b"text " * 60]],
                      pa.list_(pa.binary())),
    "zw": pa.array([["a" + "́" * 120] * 4, ["b"], None, ["c" + "́" * 3] * 60],
                   pa.list_(pa.string())),
    "cjk": pa.array([["漢字テスト" * 12] * 6, ["短"], None, ["字"] * 200],
                    pa.list_(pa.string())),
    "json": pa.array(["[" + ", ".join('{"k": %d}' % i for i in range(20)) + "]",
                      "[1, 2]", None, '{"a": [' + ", ".join(str(i) for i in range(80)) + "]}"],
                     pa.string()),
})
with open(HERE / "tiny.vectors.arrow", "wb") as f:
    with ipc.new_file(f, _vt.schema) as w:
        w.write_table(_vt)

# tiny.exact.parquet: values a double cannot tell apart — 20-digit decimals,
# nanosecond timestamps, uint64 past int64 — with a float column holding
# infinities, one of NaN only, times of day and half floats.
import numpy as np
_ex = _dec.Decimal
pq.write_table(pa.table({
    "n":    pa.array([1, 2, 3, 4, 5], pa.int32()),
    "d38":  pa.array([_ex("12345678901234567890.12"), _ex("12345678901234567891.00"),
                      _ex("12345678901234567892.00"), _ex("-0.05"), None], pa.decimal128(38, 2)),
    "d5":   pa.array([_ex("99.99"), _ex("0.10"), _ex("-1.50"), _ex("2.00"), _ex("100.00")],
                     pa.decimal128(5, 2)),
    "ts":   pa.array([1700000000123456789 + k for k in range(5)], pa.timestamp("ns")),
    "t64":  pa.array([1000000, 3600000000, 7200000000, 0, 86399999999], pa.time64("us")),
    "u":    pa.array([1, 2, 18446744073709551615, 4, 9223372036854775808], pa.uint64()),
    "inf":  pa.array([1.0, 2.0] + [float("inf")] * 3),
    "nans": pa.array([float("nan")] * 5),
    "half": pa.array(np.array([0.5, 1.5, float("nan"), 2, 3], dtype=np.float16)),
}), HERE / "tiny.exact.parquet", version="2.6")

# Picard's interval list and metrics file; a PSL and a chain file with the same
# two alignments, the second with the query reversed.
def _text(name, text):
    with open(HERE / name, "w", newline="\n") as f:
        f.write(text)
_text("tiny.interval_list",
      "@HD\tVN:1.6\tSO:coordinate\n@SQ\tSN:chr1\tLN:1000\n@SQ\tSN:chrX\tLN:500\n"
      "@PG\tID:1\tPN:BedToIntervalList\tCL:BedToIntervalList -I t.bed\n"
      "chr1\t101\t200\t+\ttarget_1\nchr1\t301\t400\t-\t007\nchrX\t1\t50\t+\ttarget_3\n")
_text("tiny.picard_metrics.txt",
      "## htsjdk.samtools.metrics.StringHeader\n# CollectInsertSizeMetrics --INPUT a.bam --OUTPUT m.txt\n"
      "## htsjdk.samtools.metrics.StringHeader\n# Started on: Mon Dec 07 10:00:00 CET 2026\n\n"
      "## METRICS CLASS\tpicard.analysis.InsertSizeMetrics\n"
      "MEDIAN_INSERT_SIZE\tMEAN_INSERT_SIZE\tSTANDARD_DEVIATION\tREAD_PAIRS\tPAIR_ORIENTATION\tSAMPLE\n"
      "310\t318.401532\t75.1\t52007\tFR\t\n187\t201\t?\t12\tRF\t\n\n"
      "## HISTOGRAM\tjava.lang.Integer\ninsert_size\tAll_Reads.fr_count\n"
      "308\t401\n309\t398\n310\t417\n\n")
_text("tiny.chain",
      "##matrix=axtChain 16 91 -114 -31 -123\n"
      "chain 4900 chr1 1000 + 100 200 chr2 900 + 50 145 1\n40 10 5\n50\n\n"
      "chain 1200 chrX 500 + 10 60 chr3 300 - 20 80 2\n10 0 10\n20 5 5\n15\n\n")
import gzip as _gzip
with open(HERE / "tiny.chain.gz", "wb") as f:
    f.write(_gzip.compress((HERE / "tiny.chain").read_bytes(), mtime=0))
_text("tiny.psl",
      "psLayout version 3\n\n"
      "match\tmis- \trep. \tN's\tQ gap\tQ gap\tT gap\tT gap\tstrand\tQ        \tQ   \tQ    \tQ  \t"
      "T        \tT   \tT    \tT  \tblock\tblockSizes \tqStarts\t tStarts\n"
      "     \tmatch\tmatch\t   \tcount\tbases\tcount\tbases\t      \tname     \tsize\tstart\tend\t"
      "name     \tsize\tstart\tend\tcount\n" + "-" * 80 + "\n"
      "90\t0\t0\t0\t1\t5\t1\t10\t+\tchr2\t900\t50\t145\tchr1\t1000\t100\t200\t2\t40,50,\t50,95,\t100,150,\n"
      "45\t0\t0\t0\t2\t15\t1\t5\t-\tchr3\t300\t220\t280\tchrX\t500\t10\t60\t3\t10,20,15,\t20,40,65,\t10,20,45,\n")

# Flow cytometry: two data sets, FCS 3.1 with little-endian floats and then FCS
# 2.0 with big-endian integers of 16 and 32 bits, whose high bits $PnR masks.
import struct as _struct
def _fcs(version, text, data, last):
    d = "/"
    def build(nxt, begin, end):
        kv = [("$BEGINDATA", "%08d" % begin), ("$ENDDATA", "%08d" % end), ("$NEXTDATA", "%08d" % nxt)] + text
        return (d + "".join(k + d + v.replace(d, d + d) + d for k, v in kv)).encode()
    n = len(build(0, 0, 0))
    b0 = 58 + n
    size = b0 + len(data)
    body = build(0 if last else size, b0, size - 1)
    head = ("%s    %8d%8d%8d%8d%8d%8d" % (version, 58, 58 + n - 1, b0, size - 1, 0, 0)).encode()
    return head + body + data
_ev = [(521.25, 12.5, -3.75, 0.0), (1033.5, 48.0, 812.125, 0.25), (77.0, 9.5, 15234.0, 0.5)]
_one = _fcs("FCS3.1", [("$PAR", "4"), ("$TOT", "3"), ("$MODE", "L"), ("$DATATYPE", "F"), ("$BYTEORD", "1,2,3,4"),
     ("$CYT", "vv/test"), ("$FIL", "tiny.fcs"),
     *[(f"$P{i+1}{k}", v) for i, p in enumerate([("FSC-A", "", "262144"), ("SSC-A", "", "262144"),
        ("FL1-A", "CD3", "262144"), ("Time", "", "1024")])
        for k, v in (("N", p[0]), ("S", p[1]), ("R", p[2]), ("B", "32"), ("E", "0,0")) if v]],
     b"".join(_struct.pack("<4f", *e) for e in _ev), False)
_two = _fcs("FCS2.0", [("$PAR", "2"), ("$TOT", "2"), ("$MODE", "L"), ("$DATATYPE", "I"), ("$BYTEORD", "4,3,2,1"),
     ("$P1N", "FS"), ("$P1B", "16"), ("$P1R", "1024"), ("$P2N", "FS"), ("$P2B", "32"), ("$P2R", "262144")],
     _struct.pack(">HIHI", 0xFC00 | 1023, 200000, 5, 0xFFFC0001), True)
with open(HERE / "tiny.fcs", "wb") as f:
    f.write(_one + _two)

# PLINK 1 genotypes: five variants of six samples, two bytes for each. An allele
# nobody has is 0; two samples of different families share the ID s1.
_text("tiny.geno.fam", "F1 s1 0 0 1 -9\nF2 s1 0 0 2 -9\nF2 s2 0 0 2 1\nF3 s3 0 0 1 2\nF3 s4 0 0 0 -9\nF3 s5 0 0 1 -9\n")
_text("tiny.geno.bim", "1\trs1\t0\t100\tG\tA\n1\trs2\t0\t250\tT\tC\n1\trs3\t0\t900\t0\tC\n"
                       "2\trs4\t0\t100\tA\tACGT\nX\trs5\t0\t70\tC\tG\n")
_code = {"1/1": 0, "./.": 1, "0/1": 2, "0/0": 3}
_gts = ["0/0 0/1 1/1 ./. 0/0 0/1", "0/1 0/1 0/0 0/0 1/1 1/1", "0/0 0/0 0/0 ./. 0/0 0/0",
        "./. 0/0 0/0 0/1 0/0 1/1", "1/1 1/1 1/1 0/1 0/0 ./."]
with open(HERE / "tiny.geno.bed", "wb") as f:
    f.write(b"\x6c\x1b\x01")
    for row in _gts:
        g = [_code[x] for x in row.split()]
        for k in range(0, 6, 4):
            f.write(bytes([sum(v << (2 * j) for j, v in enumerate(g[k:k + 4]))]))

# Times beyond what 64-bit nanoseconds hold (1677 to 2262), as Spark writes
# 9999-12-31: Parquet INT96, where Arrow's writer stores a time before 1970
# with a negative count of nanoseconds, and ORC, with a struct and a list of
# them. tiny.int96ns.parquet has nanosecond digits, all in range.
def _times():
    import datetime as _dt
    D = _dt.datetime
    ts = [D(9999, 12, 31, 1, 2, 3, 456789), D(1500, 1, 1, 6, 0, 0, 1), D(1969, 12, 31, 23, 59, 59, 999999), None,
          D(2020, 5, 17, 12, 0, 0, 5)]
    us = pa.timestamp("us")
    t = pa.table({"i": pa.array(range(1, 6)), "t": pa.array(ts, us), "l": pa.array([ts[:2], [], None, ts[2:4], ts[4:]], pa.list_(us)),
                  "s": pa.array([{"t": x, "k": k} for k, x in enumerate(ts)], pa.struct([("t", us), ("k", pa.int32())]))})
    pq.write_table(t, HERE / "tiny.int96.parquet", use_deprecated_int96_timestamps=True, row_group_size=3)
    ns = pa.table({"t": pa.array([1, 1589716800000000005, None, -1], pa.timestamp("ns"))})
    pq.write_table(ns, HERE / "tiny.int96ns.parquet", use_deprecated_int96_timestamps=True)
    try:
        import pyarrow.orc as paorc
        for table, name in ((t, "tiny.times.orc"), (ns, "tiny.timesns.orc")):
            buf = pa.BufferOutputStream()        # a failed write leaves the committed file
            paorc.write_table(table, buf)
            (HERE / name).write_bytes(buf.getvalue().to_pybytes())
        # The same kind of file from a writer in another time zone (Arrow's
        # writes GMT): winter and summer, before 2038 and long after.
        buf = pa.BufferOutputStream()
        zoned = [D(2020, 1, 15, 12), D(2020, 7, 15, 12), D(9999, 1, 15, 12), D(9999, 7, 15, 12), None]
        paorc.write_table(pa.table({"t": pa.array(zoned, us)}), buf)
        raw = buf.getvalue().to_pybytes()
        assert raw.count(b"\x1a\x03GMT") == 1
        (HERE / "tiny.timeszone.orc").write_bytes(raw.replace(b"\x1a\x03GMT", b"\x1a\x03CET"))
    except (ImportError, pa.ArrowException) as e:
        # Windows: the ORC library finds no time zone database.
        print("warn: skipping tiny.times.orc:", e, file=sys.stderr)
_times()

# A Parquet file whose columns are stored in one, two and three leaves.
pq.write_table(pa.table({
    "i": pa.array([1, 2, 3]),
    "s": pa.array([{"a": 1, "b": "x" * 40}, {"a": 2, "b": "y" * 30}, None]),
    "l": pa.array([[1, 2], [], None]),
    "m": pa.array([[{"p": 1.5, "q": "aa", "r": 1}], [], [{"p": 2.5, "q": "bbb", "r": 2}]])}),
    HERE / "tiny.leaves.parquet")

# Run-end encoded and list-view columns, alone and inside others.
def _views():
    import pyarrow.compute as pc
    ree = lambda v, t=pa.int32(): pc.run_end_encode(v, run_end_type=t)
    s = pa.array(["a", "a", None, "b", "b"])
    n = pa.array([7, 7, 7, None, -1], pa.int16())
    off = lambda v, t=pa.int32(): pa.array(v, t)
    lv = pa.ListViewArray.from_arrays(off([3, 0, 0, 1, 4]), off([2, 2, 0, 3, 1]), s, mask=pa.array([False, False, False, False, True]))
    llv = pa.LargeListViewArray.from_arrays(off([0, 2, 2, 0, 0], pa.int64()), off([1, 3, 0, 5, 2], pa.int64()), n)
    st = pa.StructArray.from_arrays([ree(s), lv], ["r", "v"], mask=pa.array([False, True, False, False, False]))
    t = pa.table({"r": ree(s), "n": ree(n, pa.int16()), "v": lv, "w": llv, "s": st, "k": pa.array(range(5))})
    with pa.OSFile(str(HERE / "tiny.views.arrow"), "wb") as f, pa.ipc.new_file(f, t.schema) as w:
        w.write_table(t.slice(1))
        w.write_table(t)
    with pa.OSFile(str(HERE / "tiny.views.arrows"), "wb") as f, pa.ipc.new_stream(f, t.schema) as w:
        w.write_table(t.slice(1))
        w.write_table(t)
    # One run of 2^31 - 1 rows: a few hundred bytes that would be 16 GB.
    big = pa.table({"x": pa.RunEndEncodedArray.from_arrays(pa.array([2**31 - 1], pa.int64()), pa.array([1]))})
    with pa.OSFile(str(HERE / "tiny.longrun.arrow"), "wb") as f, pa.ipc.new_file(f, big.schema) as w:
        w.write_table(big)
_views()

# NumPy: big-endian numbers, and structured (record) arrays with sub-arrays,
# nested records, padding, a title, field names that are also the header's keys
# and a field of a type without a column of its own (complex: its bytes).
def _records():
    import numpy as np
    np.save(HERE / "tiny.bigendian.npy", np.array([[1.5, -2.25], [np.nan, 1e300]], dtype=">f8"))
    inner = np.dtype([("a", "<i2"), ("b", ">f4")])
    dt = np.dtype([("id", "<i4"), ("shape", ">f8"), ("tag", "S3"), ("name", "<U2"), ("ok", "?"), ("v", "<i2", (2, 2)),
                   ("p", inner), ("q", inner, (2,)), ("when", ">M8[s]"), ("", "V3"), (("a title", "it's"), ">u2"),
                   ("z", "<c8")])
    r = np.zeros(2, dt)
    r["id"], r["shape"], r["tag"], r["name"], r["ok"] = [1, -2], [2.5, np.nan], [b"ab", b""], ["\u017cx", "y"], [True, False]
    r["v"] = [[[1, 2], [3, 4]], [[5, 6], [7, 8]]]
    r["p"]["a"], r["p"]["b"] = [10, 20], [0.5, 1.5]
    r["q"]["a"], r["q"]["b"] = [[1, 2], [3, 4]], [[0.25, 0.5], [0.75, 1]]
    r["when"] = ["2024-02-29T12:00:00", "NaT"]
    r["it's"], r["z"] = [7, 65535], [1 + 2j, 0]
    np.save(HERE / "tiny.records.npy", r)
    grid = np.zeros((2, 2), [("x", ">i4"), ("y", "<f4")])
    grid["x"], grid["y"] = [[1, 2], [3, 4]], [[0.5, 1.5], [2.5, 3.5]]
    np.savez(HERE / "tiny.records.npz", grid=grid, fgrid=np.asfortranarray(grid), be=np.array([1, 256], dtype=">i8"))
try:
    _records()
except ImportError:
    print("warn: numpy not available; skipping tiny.records.npy", file=sys.stderr)

print("done; files in", HERE)
