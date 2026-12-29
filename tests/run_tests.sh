#!/usr/bin/env bash
# Smoke tests for vv. Diffs `vv` output against checked-in golden files.
# Override the binary with VV=/path/to/vv.

set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
VV=${VV:-$ROOT/build/vv}
# Windows (MSYS2 / Git Bash): vv.exe and Windows Python are native programs.
# Hand them D:/… paths and switch MSYS's argument conversion off — it rewrites
# any argument that starts with `/`, HDF5 / Zarr tab names (`--tab /X`)
# included, and leaves paths inside other arguments (`--filter '… @/tmp/x'`)
# unconverted.
WINDOWS=""
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        WINDOWS=1
        export MSYS2_ARG_CONV_EXCL='*'
        HERE=$(cygpath -m "$HERE"); ROOT=$(cygpath -m "$ROOT"); VV=$(cygpath -m "$VV") ;;
esac
DATA=$HERE/data
GOLDEN=$HERE/golden

source "$HERE/lib.sh"

# `timeout(1)` is GNU coreutils and is absent on macOS, where Homebrew installs
# it as `gtimeout`. Resolve once; the few cases that use it degrade to running
# unbounded rather than being skipped, so a hang still shows up as a stuck CI
# job rather than a silent pass.
TIMEOUT=$(command -v timeout || command -v gtimeout || true)
run_with_timeout() {  # $1 = seconds, rest = command
    local secs="$1"; shift
    if [ -n "$TIMEOUT" ]; then "$TIMEOUT" "$secs" "$@"; else "$@"; fi
}

if [ ! -x "$VV" ]; then
    echo "vv binary not found at $VV — set VV=/path/to/vv" >&2
    exit 1
fi
if [ ! -f "$DATA/tiny.parquet" ]; then
    echo "fixtures missing — run: python3 tests/data/generate.py" >&2
    exit 1
fi

echo "Using $VV"
echo "Version: $($VV --version)"
echo

mkdir -p "$GOLDEN"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
[ -n "$WINDOWS" ] && TMP=$(cygpath -m "$TMP")

# The checks that drive vv under a pseudo-terminal need Python's pty module
# (not on Windows); those of the interactive viewer also need a vv built with
# it (VV_WITH_TUI, off on Windows). They are skipped otherwise.
HAVE_PTY=""
command -v python3 >/dev/null 2>&1 && python3 -c 'import pty' 2>/dev/null && HAVE_PTY=1
HAVE_TUI=1
# (--count never starts the viewer; without one, -i only draws a note.)
"$VV" -i --count "$DATA/tiny.tsv" </dev/null 2>&1 >/dev/null |
    grep -q "built without the interactive viewer" && HAVE_TUI=""
TUI_PTY=""
[ -n "$HAVE_PTY" ] && [ -n "$HAVE_TUI" ] && TUI_PTY=1
[ -z "$TUI_PTY" ] && echo "(skipping the pty / interactive-viewer checks: pty=${HAVE_PTY:-no} viewer=${HAVE_TUI:-no})"

# Hermetic config: a developer's real ~/.config/vv/config (theme,
# max_col_width, …) must not leak into golden output. Tests that exercise
# the config file override this per-invocation.
export XDG_CONFIG_HOME="$TMP/xdg-hermetic"

# Helper: run vv, capture stdout, compare against golden.
run_case() {
    local name="$1"; shift
    local out="$TMP/$name.out"
    "$VV" "$@" > "$out" 2>&1
    if [ -f "$GOLDEN/$name.expected" ]; then
        assert_eq_file "$name" "$out" "$GOLDEN/$name.expected"
    else
        # A missing golden is a FAILURE, never an invitation to record whatever
        # the binary under test currently prints. Blessing it here made a new
        # case pass on its first run, and — worse — made the documented "delete
        # the golden and re-run to regenerate" workflow silently re-bless from
        # the very build whose behaviour was under review.
        missing_golden "$name" "$out"
    fi
}

# vv against Python's csv module, pyarrow, samtools and bcftools on files made
# from a seed (VV_ORACLE_SEED, default 1).
if command -v python3 >/dev/null 2>&1; then
    bg_check oracle python3 "$HERE/oracle_check.py" "$VV" "$(bg_dir oracle)" "${VV_ORACLE_SEED:-1}"
fi

echo "── TSV export ─────────────────────────────────────────────"
run_case parquet_tsv  --tsv --no-header "$DATA/tiny.parquet"
run_case bed_tsv      --tsv --no-header "$DATA/tiny.bed"
run_case bed_gz_tsv   --tsv --no-header "$DATA/tiny.bed.gz"
run_case vcf_tsv      --tsv --no-header "$DATA/tiny.vcf"
run_case vcf_gz_tsv   --tsv --no-header "$DATA/tiny.vcf.gz"
run_case fasta_tsv    --tsv --no-header "$DATA/tiny.fa"
run_case fasta_gz_tsv --tsv --no-header "$DATA/tiny.fa.gz"
run_case fasta_region_tsv       --tsv -r seq1:5-12 "$DATA/tiny.fa"
run_case fasta_region_multi_tsv --tsv -r 'seq1:0-4,seq2,seq3:10-19' "$DATA/tiny.fa"
run_case fasta_region_bgzf_tsv  --tsv -r 'seq2:2-6,seq3' "$DATA/tiny.faidx.fa.gz"
run_case fastq_tsv    --tsv --no-header "$DATA/tiny.fq"
run_case fastq_gz_tsv --tsv --no-header "$DATA/tiny.fq.gz"
run_case tsv_tsv      --tsv --no-header "$DATA/tiny.tsv"
run_case csv_tsv      --tsv --no-header "$DATA/tiny.csv"
run_case arrow_tsv    --tsv --no-header "$DATA/tiny.arrow"
# Every Arrow type an export writes as text, with edge values (see
# tiny.alltypes.arrow in generate.py): pins the text the writers produce.
run_case alltypes_tsv    --tsv    "$DATA/tiny.alltypes.arrow"
run_case alltypes_csv    --csv    "$DATA/tiny.alltypes.arrow"
run_case alltypes_json   --json   "$DATA/tiny.alltypes.arrow"
run_case alltypes_ndjson --ndjson "$DATA/tiny.alltypes.arrow"
run_case alltypes_md     --md     "$DATA/tiny.alltypes.arrow"

# Exports larger than one formatting job (256 Ki cells) are formatted on
# several threads and written in row order: the bytes must not depend on the
# thread count, also when a column has many chunks (1 MiB CSV blocks) or a
# filter has cut the table into runs.
PAR="$TMP/par.tsv"
awk 'BEGIN { print "id\tx\tname\tq"; for (i = 0; i < 300000; i++)
             printf "%d\t%.17g\tn%d\t%s\n", i, i / 7.0, i, (i % 97 ? "a,b" : "say \"hi\"") }' > "$PAR"
for mode in --tsv --csv --json --ndjson; do
    "$VV" -@ 1 $mode "$PAR" > "$TMP/par1.out" 2>&1
    "$VV" -@ 4 $mode "$PAR" > "$TMP/par4.out" 2>&1
    VV_CSV_BLOCK_MB=1 "$VV" -@ 4 $mode --filter 'q == "a,b"' "$PAR" > "$TMP/par4f.out" 2>&1
    "$VV" -@ 1 $mode --filter 'q == "a,b"' "$PAR" > "$TMP/par1f.out" 2>&1
    if cmp -s "$TMP/par1.out" "$TMP/par4.out" && cmp -s "$TMP/par1f.out" "$TMP/par4f.out" &&
       [ "$(wc -l < "$TMP/par1.out")" -ge 300000 ]; then
        assert_eq_file_inline "export_threads_same_bytes_${mode#--}" ok ok
    else
        assert_eq_file_inline "export_threads_same_bytes_${mode#--}" "differs" ok
    fi
done
# A filter that keeps rows in many runs (q == "a,b" drops one row in 97:
# about 3,000 runs) returns them copied into one array per column; the rows
# are those a full export shows.
assert_eq_file_inline "filter_many_runs_rows" \
    "$("$VV" --tsv --no-header --filter 'q == "a,b"' "$PAR" | cksum)" \
    "$("$VV" --tsv --no-header "$PAR" | awk -F'\t' '$4 == "a,b"' | cksum)"
# Empty Arrow IPC (schema, zero record batches): the table view must render the
# column header + "0 rows" like an empty Parquet, not draw nothing (the seeded
# zero-row batch was unreachable when num_chunks() reported 0).
if [ -f "$DATA/tiny.empty.arrow" ]; then
    EMPTY_IPC=$("$VV" --no-interactive --color=never "$DATA/tiny.empty.arrow" 2>&1)
    assert_contains "empty_ipc_renders_header" "$EMPTY_IPC" "Chr"
    assert_contains "empty_ipc_zero_rows"      "$EMPTY_IPC" "0 rows"
fi
run_case paf_tsv      --tsv --no-header "$DATA/tiny.paf"
run_case paf_gz_tsv   --tsv --no-header "$DATA/tiny.paf.gz"

# --types COL:TYPE: a CSV / TSV column's type instead of the inferred one.
types_of() { "$VV" --schema "$@" | awk 'NR>3 && NF==3 {printf "%s:%s ", $1, $2}'; }
assert_eq_file_inline "types_named" "$(types_of --types count:string "$DATA/tiny.csv")" \
    "name:string count:string ratio:double "
assert_eq_file_inline "types_named_float" "$(types_of --types count:float "$DATA/tiny.csv")" \
    "name:string count:double ratio:double "
assert_eq_file_inline "types_star" "$(types_of --types '*:string,count:float' "$DATA/tiny.csv")" \
    "name:string count:double ratio:string "
assert_eq_file_inline "types_repeatable" "$(types_of --types count:string --types ratio:string "$DATA/tiny.csv")" \
    "name:string count:string ratio:string "
assert_eq_file_inline "types_stdin" \
    "$(printf 'id\tv\n1\t2\n' | "$VV" --types id:string --schema - | awk '$1 == "id" {print $2}')" "string"
assert_eq_file_inline "types_in_delimiter" \
    "$(printf 'a b\n1 x\n' | "$VV" -d space --types a:float --schema - | awk '$1 == "a" {print $2}')" "double"
assert_eq_file_inline "types_headerless" \
    "$(printf '1\t2\n3\t4\n' > "$TMP/types_nohdr.tsv"; types_of --types f0:float "$TMP/types_nohdr.tsv")" \
    "f0:double f1:int64 "
# The type given wins over the leading-zero guard (which keeps "007" text).
assert_eq_file_inline "types_over_leading_zero" \
    "$(printf 'id,v\n007,1\n010,2\n' > "$TMP/types_lz.csv"; "$VV" --types id:int --tsv --no-header "$TMP/types_lz.csv" | cut -f1 | tr '\n' ' ')" "7 10 "
assert_exit_code "types_unknown_column" 1 "$VV" --types nope:int --count "$DATA/tiny.csv"
assert_contains "types_unknown_column_message" \
    "$("$VV" --types nope:int --count "$DATA/tiny.csv" 2>&1)" "--types: no column 'nope' (columns: name, count, ratio)"
assert_exit_code "types_bad_type" 2 "$VV" --types count:date "$DATA/tiny.csv"
assert_exit_code "types_bad_spec" 2 "$VV" --types count "$DATA/tiny.csv"
assert_exit_code "types_not_csv" 1 "$VV" --types chrom:string -n 1 "$DATA/tiny.bed"
assert_contains "types_not_csv_message" \
    "$("$VV" --types Chr:string -n 1 "$DATA/tiny.parquet" 2>&1)" "--types sets CSV / TSV column types"
# -d/--in-delimiter: read a file with an explicit input field separator,
# overriding the extension. Opens space-, semicolon- and pipe-separated data
# that no extension identifies (e.g. R's default write.table() output). Input
# separator is independent of the --tsv/--csv OUTPUT delimiter.
IND="$TMP/ind_space.txt"
printf 'gene expr sample\nBRCA1 12.5 s1\nTP53 8 s2\n' > "$IND"
assert_eq_file_inline "in_delimiter_space_header" \
    "$("$VV" --tsv -d space "$IND" 2>&1 | head -n 1)" "$(printf 'gene\texpr\tsample')"
assert_eq_file_inline "in_delimiter_space_row" \
    "$("$VV" --tsv -d space "$IND" 2>&1 | sed -n '2p')" "$(printf 'BRCA1\t12.5\ts1')"
INS="$TMP/ind_semi.csv"
printf 'a;b;c\n1;2;3\n' > "$INS"
# semicolon input, comma output — input/output separators are independent
assert_eq_file_inline "in_delimiter_semicolon" \
    "$("$VV" --csv -d semicolon "$INS" 2>&1 | sed -n '2p')" "1,2,3"
# stdin honours -d too (pipe word form)
assert_eq_file_inline "in_delimiter_stdin_pipe" \
    "$(printf 'x|y\n7|8\n' | "$VV" --tsv -d pipe - 2>&1 | sed -n '2p')" "$(printf '7\t8')"
# --in-delimiter long form + single-char value
assert_eq_file_inline "in_delimiter_long_char" \
    "$(printf 'p:q\n5:6\n' | "$VV" --tsv --in-delimiter ':' - 2>&1 | sed -n '2p')" "$(printf '5\t6')"
# --on-bad-row / --bad-rows apply with -d as with a .csv / .tsv (the short
# row stopped the read whatever the policy).
INB="$TMP/ind_badrow.txt"
printf 'a b c\n1 2 3\n4 5\n6 7 8\n' > "$INB"
assert_eq_file_inline "in_delimiter_bad_row_skip" \
    "$("$VV" --tsv --no-header -d space --on-bad-row skip --bad-rows "$TMP/ind_badrow.log" "$INB" | tr '\t\n' ', ')" "1,2,3 6,7,8 "
assert_eq_file_inline "in_delimiter_bad_rows_log" "$(cat "$TMP/ind_badrow.log")" "$(printf '3\t4 5')"
assert_eq_file_inline "in_delimiter_bad_row_null" \
    "$("$VV" --tsv --no-header -d space --on-bad-row null "$INB" | sed -n 2p | tr '\t' ',')" "4,5,"
assert_exit_code "in_delimiter_bad_row_stop" 1 "$VV" --tsv -d space "$INB"
rm -f "$IND" "$INS" "$INB"

# Header detection: without an explicit header, decide whether CSV/TSV row 0 is
# a header or the first data row by testing it against the types of the rows
# below. A data row over numeric columns (chr1 1000 2000) is headerless → the
# columns are auto-named f0, f1, …; a label over numeric columns (gene count
# value) keeps the header; all-string data keeps the header (no signal).
HNONE="$TMP/hdr_none.tsv"
printf 'chr1\t1000\t2000\nchr2\t3000\t4000\nchr3\t5000\t6000\n' > "$HNONE"
assert_eq_file_inline "header_detect_data_row_autonamed" \
    "$("$VV" --tsv "$HNONE" 2>&1 | head -n 1)" "$(printf 'f0\tf1\tf2')"
assert_eq_file_inline "header_detect_data_row_keeps_row0" \
    "$("$VV" --tsv "$HNONE" 2>&1 | sed -n '2p')" "$(printf 'chr1\t1000\t2000')"
# footer announces the auto-naming
assert_contains "header_detect_footer_note" \
    "$("$VV" -n 3 "$HNONE" 2>&1)" "no header row detected"
HYES="$TMP/hdr_yes.tsv"
printf 'gene\tcount\tvalue\nBRCA1\t10\t1.5\nTP53\t20\t2.5\n' > "$HYES"
assert_eq_file_inline "header_detect_label_keeps_header" \
    "$("$VV" --tsv "$HYES" 2>&1 | head -n 1)" "$(printf 'gene\tcount\tvalue')"
HSTR="$TMP/hdr_str.tsv"
printf 'name\tcity\nAlice\tNYC\nBob\tLA\n' > "$HSTR"
assert_eq_file_inline "header_detect_allstring_keeps_header" \
    "$("$VV" --tsv "$HSTR" 2>&1 | head -n 1)" "$(printf 'name\tcity')"
# --header on/off force the decision either way
assert_eq_file_inline "header_force_on" \
    "$("$VV" --tsv --header on "$HNONE" 2>&1 | head -n 1)" "$(printf 'chr1\t1000\t2000')"
assert_eq_file_inline "header_force_off" \
    "$("$VV" --tsv --header off "$HYES" 2>&1 | head -n 1)" "$(printf 'f0\tf1\tf2')"
rm -f "$HNONE" "$HYES" "$HSTR"

# 10x Genomics matrix-directory sidecars have no header row and all-text data, so
# header detection would keep row 0 as the header and the first barcode /
# feature would vanish into a column name. They are matched by basename, read
# headerless and named; --header on still overrides.
TENX="$TMP/tenx"; mkdir -p "$TENX"
printf 'AAACCTGAGAAACCAT-1\nAAACCTGAGAAACCGC-1\nAAACCTGAGAAACCTA-1\n' | gzip > "$TENX/barcodes.tsv.gz"
printf 'ENSG0001\tGENE1\tGene Expression\nENSG0002\tGENE2\tGene Expression\n' > "$TENX/features.tsv"
printf 'ENSG0001\tGENE1\nENSG0002\tGENE2\n' > "$TENX/genes.tsv"
assert_eq_file_inline "tenx_barcodes_count"   "$("$VV" --count "$TENX/barcodes.tsv.gz")" "3"
assert_eq_file_inline "tenx_barcodes_columns" "$("$VV" --list-columns "$TENX/barcodes.tsv.gz")" "barcode"
assert_eq_file_inline "tenx_features_columns" \
    "$("$VV" --list-columns "$TENX/features.tsv" | tr '\n' ' ')" "id name feature_type "
assert_eq_file_inline "tenx_features_first_row" \
    "$("$VV" --tsv --no-header "$TENX/features.tsv" | head -1)" "$(printf 'ENSG0001\tGENE1\tGene Expression')"
assert_eq_file_inline "tenx_genes_v2_count"   "$("$VV" --count "$TENX/genes.tsv")" "2"
assert_contains "tenx_footer_note" "$("$VV" -n 1 --color=never "$TENX/genes.tsv")" "10x Genomics genes file (no header row)"
assert_eq_file_inline "tenx_header_on_overrides" \
    "$("$VV" --header on --list-columns "$TENX/genes.tsv" | head -1)" "ENSG0001"
rm -rf "$TENX"

# MatrixMarket coordinate files: one stored entry per row (row, col, value),
# indices shown 0-based like scipy.io.mmread; whitespace between fields may be
# any run of spaces/tabs. Layouts vv cannot list faithfully are refused.
MTX="$TMP/mtx"; mkdir -p "$MTX"
printf '%%%%MatrixMarket matrix coordinate integer general\n%% from a test\n\n4 5  4\n1 2 5\n3\t1   1\n  4 3 7\n4 5 2  \n' > "$MTX/int.mtx"
gzip -c "$MTX/int.mtx" > "$MTX/int.mtx.gz"
MTX_WANT=$(printf 'row\tcol\tvalue\n0\t1\t5\n2\t0\t1\n3\t2\t7\n3\t4\t2')
assert_eq_file_inline "mtx_integer_zero_based" "$("$VV" --tsv "$MTX/int.mtx")"    "$MTX_WANT"
assert_eq_file_inline "mtx_gzip"               "$("$VV" --tsv "$MTX/int.mtx.gz")" "$MTX_WANT"
assert_eq_file_inline "mtx_count_is_entries"   "$("$VV" --count "$MTX/int.mtx")"  "4"
assert_contains "mtx_footer_shape" "$("$VV" -n 2 --color=never "$MTX/int.mtx")" \
    "MatrixMarket coordinate integer  |  shape: 4 × 5  |  entries: 4"
printf '%%%%MatrixMarket matrix coordinate real general\n2 2 1\n2 1 -1.25\n' > "$MTX/real.mtx"
assert_contains "mtx_real_is_double" "$("$VV" --schema "$MTX/real.mtx")" "$(printf 'value   double')"
printf '%%%%MatrixMarket matrix coordinate pattern general\n2 2 2\n1 1\n2 2\n' > "$MTX/pat.mtx"
assert_eq_file_inline "mtx_pattern_no_value" \
    "$("$VV" --list-columns "$MTX/pat.mtx" | tr '\n' ' ')" "row col "
printf '%%%%MatrixMarket matrix coordinate real symmetric\n2 2 1\n2 1 3\n' > "$MTX/sym.mtx"
printf '%%%%MatrixMarket matrix array real general\n2 2\n1\n2\n3\n4\n'      > "$MTX/arr.mtx"
printf '%%%%MatrixMarket matrix coordinate integer general\n3 3 2\n1 1 4\n4 1 9\n' > "$MTX/idx.mtx"
printf '%%%%MatrixMarket matrix coordinate integer general\n3 3 5\n1 1 4\n2 1 9\n' > "$MTX/nnz.mtx"
assert_exit_code "mtx_symmetric_refused"   1 "$VV" --tsv "$MTX/sym.mtx"
assert_contains  "mtx_symmetric_says_why"  "$("$VV" --tsv "$MTX/sym.mtx" 2>&1)" "stores one triangle"
assert_exit_code "mtx_array_refused"       1 "$VV" --tsv "$MTX/arr.mtx"
assert_exit_code "mtx_index_out_of_range"  1 "$VV" --tsv "$MTX/idx.mtx"
assert_contains  "mtx_index_message"       "$("$VV" --tsv "$MTX/idx.mtx" 2>&1)" "row index 4 is outside 1..3"
assert_exit_code "mtx_entry_count_mismatch" 1 "$VV" --tsv "$MTX/nnz.mtx"
assert_exit_code "mtx_region_refused"      1 "$VV" -r chr1:1-2 "$MTX/int.mtx"
rm -rf "$MTX"

# A delimited record longer than the reader's block failed with Arrow's
# "straddling object straddles two block boundaries". Opening now retries with
# 4x larger blocks; a long record later in the stream names VV_CSV_BLOCK_MB.
# Scaled down with VV_CSV_BLOCK_MB=1: 3 MiB lines stand in for 40 MiB ones.
LL="$TMP/longlines"; mkdir -p "$LL"
python3 - "$LL" <<'PYEOF'
import sys
d = sys.argv[1]
with open(f"{d}/start.tsv", "w") as f:
    f.write("id\tseq\n")
    for i in range(3): f.write(f"{i}\t" + "C" * (3 << 20) + "\n")
with open(f"{d}/later.tsv", "w") as f:
    f.write("id\tseq\n")
    for i in range(120000): f.write(f"{i}\tACGTACGTACGT\n")
    f.write("big\t" + "C" * (3 << 20) + "\n")
PYEOF
assert_eq_file_inline "long_record_at_start" "$(VV_CSV_BLOCK_MB=1 "$VV" --count "$LL/start.tsv")" "3"
assert_eq_file_inline "long_record_value_intact" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --tsv --no-header -n 1 "$LL/start.tsv" | awk -F'\t' '{print length($2)}')" "3145728"
assert_exit_code "long_record_later_exit1" 1 env VV_CSV_BLOCK_MB=1 "$VV" --count "$LL/later.tsv"
assert_contains  "long_record_later_hint" "$(VV_CSV_BLOCK_MB=1 "$VV" --count "$LL/later.tsv" 2>&1)" "set VV_CSV_BLOCK_MB"
assert_eq_file_inline "long_record_later_with_setting" "$(VV_CSV_BLOCK_MB=8 "$VV" --count "$LL/later.tsv")" "120001"
rm -rf "$LL"

# .bgz is bgzip's suffix (gnomAD ships *.vcf.bgz); it read as plain text.
# It is now read like .gz: VCF / BED / FASTQ, and -r through the .tbi.
BGZ="$TMP/bgz"; mkdir -p "$BGZ"
cp "$DATA/tiny.vcf.gz" "$BGZ/g.vcf.bgz"; cp "$DATA/tiny.vcf.gz.tbi" "$BGZ/g.vcf.bgz.tbi"
cp "$DATA/tiny.bed.gz" "$BGZ/g.bed.bgz"; cp "$DATA/tiny.fq.gz" "$BGZ/r.fq.bgz"
assert_eq_file_inline "bgz_vcf_count"  "$("$VV" --count "$BGZ/g.vcf.bgz" 2>/dev/null)" "4"
assert_eq_file_inline "bgz_vcf_region" "$("$VV" --count -r chr1:0-200 "$BGZ/g.vcf.bgz" 2>/dev/null)" "1"
assert_eq_file_inline "bgz_bed_count"  "$("$VV" --count "$BGZ/g.bed.bgz")" "20"
assert_eq_file_inline "bgz_fastq_count" "$("$VV" --count "$BGZ/r.fq.bgz")" "3"
rm -rf "$BGZ"

# --flatten: struct columns become one column per leaf named by path; a
# null struct makes its leaves null; lists / maps are kept.
FL="$TMP/flatten.ndjson"
printf '{"a":{"b":{"c":1},"d":"x"},"e":3}\n{"a":{"b":{"c":5},"d":"y"},"e":4}\n{"a":null,"e":5}\n' > "$FL"
assert_eq_file_inline "flatten_columns" "$("$VV" --flatten --list-columns "$FL" | tr '\n' ' ')" "a.b.c a.d e "
assert_eq_file_inline "flatten_values"  "$("$VV" --flatten --tsv --no-header "$FL" | tr '\t\n' ',;')" "1,x,3;5,y,4;,,5;"
assert_eq_file_inline "flatten_filter"  "$("$VV" --flatten --count --filter 'a.b.c > 2' "$FL")" "1"
assert_eq_file_inline "flatten_parquet_struct" \
    "$("$VV" --flatten --list-columns "$DATA/tiny.jsonvals.parquet" | head -3 | tr '\n' ' ')" "id st.a st.b "
assert_eq_file_inline "flatten_no_struct_unchanged" "$("$VV" --flatten --list-columns "$DATA/tiny.parquet" | tr '\n' ' ')" \
    "$("$VV" --list-columns "$DATA/tiny.parquet" | tr '\n' ' ')"
rm -f "$FL"

# --tags on PAF: minimap2's optional TAG:type:value fields become columns
# typed by the tag's type (i -> int64, f -> double, else text); a record
# without the tag is null. --tags applied only to BAM / CRAM / SAM. tiny.paf:
# read1 NM:i:50, read2 none, read3 NM:i:20 ms:i:480.
assert_eq_file_inline "paf_tags_values" \
    "$("$VV" --tags NM,ms --tsv --no-header --select qname,NM,ms "$DATA/tiny.paf" | tr '\t\n' ',;')" \
    "read1,50,;read2,,;read3,20,480;"
assert_contains "paf_tags_typed" "$("$VV" --tags NM --schema --color=never "$DATA/tiny.paf")" "NM      int64"
assert_eq_file_inline "paf_tags_filter"  "$("$VV" --tags NM --count --filter 'NM > 30' "$DATA/tiny.paf")" "1"
assert_eq_file_inline "paf_tags_missing" "$("$VV" --tags NM --count --filter 'NM is null' "$DATA/tiny.paf")" "1"
assert_eq_file_inline "paf_tags_gz" "$("$VV" --tags NM --tsv --no-header --select NM "$DATA/tiny.paf.gz" | head -1)" "50"
assert_exit_code "tags_other_format_exit1" 1 "$VV" --tags NM "$DATA/tiny.tsv"

# Genomics TSV layouts, shown as plain text before: .bedpe (no header row →
# bedtools names), 4DN .pairs (names from "#columns:"), GenePattern .gct (the
# version and dimensions lines, and 1.3's column-metadata rows, are not data)
# and mutation .maf ("#version" lines, then a header). A UCSC alignment .maf
# ("##maf") stays plain text.
DL="$TMP/dialects"; mkdir -p "$DL"
printf 'chr1\t100\t200\tchr5\t500\t600\tp1\t10\t+\t-\nchr2\t50\t80\tchr2\t900\t950\tp2\t3\t-\t+\n' > "$DL/a.bedpe"
printf '## pairs format v1.0\n#sorted: chr1-chr2-pos1-pos2\n#chromsize: chr1 1000\n#columns: readID chr1 pos1 chr2 pos2 strand1 strand2 pair_type\nr1\tchr1\t10\tchr1\t500\t+\t-\tUU\nr2\tchr1\t20\tchr2\t30\t-\t+\tUU\n' > "$DL/a.pairs"
gzip -c "$DL/a.pairs" > "$DL/b.pairs.gz"
printf '#1.2\n2\t3\nName\tDescription\tS1\tS2\tS3\nTP53\tna\t1.5\t2.0\t0.1\nEGFR\tna\t3.2\t0.4\t1.1\n' > "$DL/a.gct"
printf '#1.3\n2\t3\t1\t2\nid\tgene\tS1\tS2\tS3\ntissue\tna\tliver\tlung\tbrain\ndose\tna\t1\t2\t3\nr1\tTP53\t1.5\t2.0\t0.1\nr2\tEGFR\t3.2\t0.4\t1.1\n' > "$DL/b.gct"
printf '#version 2.4\nHugo_Symbol\tChromosome\tStart_Position\tTumor_Sample_Barcode\nTP53\t17\t7673802\tS1\nKRAS\t12\t25245350\tS2\n' > "$DL/a.maf"
printf '##maf version=1\na score=100\ns hg38.chr1 100 10 + 248956422 ACGTACGTAC\n' > "$DL/aln.maf"
for c in "a.bedpe|chrom1 start1 end1 chrom2 start2 end2 name score strand1 strand2 |2" \
         "a.pairs|readID chr1 pos1 chr2 pos2 strand1 strand2 pair_type |2" \
         "b.pairs.gz|readID chr1 pos1 chr2 pos2 strand1 strand2 pair_type |2" \
         "a.gct|Name Description S1 S2 S3 |2" "b.gct|id gene S1 S2 S3 |2" \
         "a.maf|Hugo_Symbol Chromosome Start_Position Tumor_Sample_Barcode |2"; do
    IFS='|' read -r f cols n <<<"$c"
    assert_eq_file_inline "dialect_columns [$f]" "$("$VV" --list-columns "$DL/$f" | tr '\n' ' ')" "$cols"
    assert_eq_file_inline "dialect_rows [$f]"    "$("$VV" --count "$DL/$f")" "$n"
done
assert_eq_file_inline "dialect_gct13_values" \
    "$("$VV" --tsv --no-header --select S3 "$DL/b.gct" | tr '\n' ' ')" "0.1 1.1 "
assert_contains "dialect_gct13_meta_in_header" "$("$VV" --schema --color=never "$DL/b.gct")" "tissue"
assert_contains "dialect_gct_footer" "$("$VV" --schema --color=never "$DL/a.gct")" "GenePattern GCT 1.2"
assert_eq_file_inline "dialect_bedpe_filter" "$("$VV" --count --filter 'start2 > 700' "$DL/a.bedpe")" "1"
assert_eq_file_inline "dialect_alignment_maf_ucsc" "$("$VV" --list-columns "$DL/aln.maf" | tr '\n' ' ')" \
    "block score src start size strand srcSize text "
rm -rf "$DL"

# PLINK. A PLINK 2 .pgen is refused with the plink2 export command.
# The variant / sample tables open with PLINK 2's column names: .bim / .fam
# have no header row (.fam is space-separated as PLINK 1 writes it), .pvar /
# .psam take their # header line, and without one use .bim / .fam order.
PL="$TMP/plink"; mkdir -p "$PL"
printf 'x' > "$PL/g.pgen"
printf '1\trs1\t0\t100\tA\tG\n1\trs2\t0.5\t200\tC\tT\n' > "$PL/g.bim"
gzip -c "$PL/g.bim" > "$PL/gz.bim.gz"
printf 'F1 I1 0 0 1 -9\nF2 I2 0 0 2 1\n' > "$PL/g.fam"
printf '##fileformat=PVARv1.0\n#CHROM\tPOS\tID\tREF\tALT\n1\t100\trs1\tA\tG\n' > "$PL/g.pvar"
printf '1\trs1\t100\tG\tA\n1\trs2\t200\tT\tC\n' > "$PL/nohdr.pvar"
printf '#IID\tSEX\nI1\t1\nI2\t2\n' > "$PL/g.psam"
printf 'F1\tI1\t0\t0\t1\t-9\n' > "$PL/nohdr.psam"
assert_exit_code "plink_pgen_refused" 1 "$VV" "$PL/g.pgen"
assert_contains  "plink_pgen_command" "$("$VV" "$PL/g.pgen" 2>&1)" "plink2 --pfile $PL/g "
for c in "g.bim|CHROM ID CM POS ALT REF |2" "gz.bim.gz|CHROM ID CM POS ALT REF |2" \
         "g.fam|FID IID PAT MAT SEX PHENO1 |2" "g.pvar|CHROM POS ID REF ALT |1" \
         "nohdr.pvar|CHROM ID POS ALT REF |2" "g.psam|IID SEX |2" \
         "nohdr.psam|FID IID PAT MAT SEX PHENO1 |1"; do
    IFS='|' read -r f cols n <<<"$c"
    assert_eq_file_inline "plink_columns [$f]" "$("$VV" --list-columns "$PL/$f" | tr '\n' ' ')" "$cols"
    assert_eq_file_inline "plink_rows [$f]"    "$("$VV" --count "$PL/$f")" "$n"
done
assert_eq_file_inline "plink_fam_first_row" \
    "$("$VV" --tsv --no-header -n 1 "$PL/g.fam" | tr '\t' ' ')" "F1 I1 0 0 1 -9"
rm -rf "$PL"

# A 10x Genomics / STARsolo matrix directory (matrix.mtx + barcodes.tsv +
# features.tsv or v2 genes.tsv) opens as matrix / features / barcodes tabs, the
# matrix entries labelled with their feature and barcode, instead of failing
# dataset concatenation on mismatched schemas. The matrix is features ×
# barcodes: here 3 genes × 2 cells, entries (gene, cell, n) = (1,1,5) (3,1,2)
# (2,2,7).
TX="$TMP/tenxdir"; mkdir -p "$TX/v3" "$TX/v2" "$TX/tr" "$TX/bad"
printf '%%%%MatrixMarket matrix coordinate integer general\n3 2 3\n1 1 5\n3 1 2\n2 2 7\n' | gzip > "$TX/v3/matrix.mtx.gz"
printf 'CELL_A\nCELL_B\n' | gzip > "$TX/v3/barcodes.tsv.gz"
printf 'G1\tGeneOne\tGene Expression\nG2\tGeneTwo\tGene Expression\nG3\tGeneThree\tAntibody Capture\n' | gzip > "$TX/v3/features.tsv.gz"
assert_eq_file_inline "tenx_dir_tabs" "$("$VV" --list-tabs "$TX/v3" | tr '\n' ' ')" "matrix features barcodes "
assert_eq_file_inline "tenx_dir_labelled_entries" "$("$VV" --tsv "$TX/v3")" \
    "$(printf 'row\tcol\tvalue\tfeature_id\tfeature_name\tfeature_type\tbarcode\n0\t0\t5\tG1\tGeneOne\tGene Expression\tCELL_A\n2\t0\t2\tG3\tGeneThree\tAntibody Capture\tCELL_A\n1\t1\t7\tG2\tGeneTwo\tGene Expression\tCELL_B')"
assert_eq_file_inline "tenx_dir_filter_by_label" \
    "$("$VV" --tsv --no-header --select value --filter 'barcode == "CELL_A" AND feature_type == "Gene Expression"' "$TX/v3")" "5"
assert_contains "tenx_dir_footer" "$("$VV" -n 1 --color=never "$TX/v3")" "10x matrix, features × barcodes"
assert_eq_file_inline "tenx_dir_barcodes_tab" "$("$VV" --tab barcodes --count "$TX/v3")" "2"
# v2 (genes.tsv, plain text) and a barcodes × features matrix label the same.
printf '%%%%MatrixMarket matrix coordinate integer general\n3 2 3\n1 1 5\n3 1 2\n2 2 7\n' > "$TX/v2/matrix.mtx"
printf 'CELL_A\nCELL_B\n' > "$TX/v2/barcodes.tsv"
printf 'G1\tGeneOne\nG2\tGeneTwo\nG3\tGeneThree\n' > "$TX/v2/genes.tsv"
assert_eq_file_inline "tenx_dir_v2_genes" \
    "$("$VV" --tsv --no-header --select feature_name,barcode,value "$TX/v2" | tr '\n' ' ')" \
    "$(printf 'GeneOne\tCELL_A\t5 GeneThree\tCELL_A\t2 GeneTwo\tCELL_B\t7 ')"
printf '%%%%MatrixMarket matrix coordinate integer general\n2 3 3\n1 1 5\n1 3 2\n2 2 7\n' > "$TX/tr/matrix.mtx"
cp "$TX/v2/barcodes.tsv" "$TX/tr/"; cp "$TX/v2/genes.tsv" "$TX/tr/"
assert_eq_file_inline "tenx_dir_transposed" \
    "$("$VV" --tsv --no-header --select feature_name,barcode,value "$TX/tr" | tr '\n' ' ')" \
    "$(printf 'GeneOne\tCELL_A\t5 GeneThree\tCELL_A\t2 GeneTwo\tCELL_B\t7 ')"
# A shape that fits neither orientation is refused, not mislabelled.
cp "$TX/v2/matrix.mtx" "$TX/bad/"; cp "$TX/v2/genes.tsv" "$TX/bad/"; printf 'CELL_A\n' > "$TX/bad/barcodes.tsv"
assert_exit_code "tenx_dir_shape_mismatch" 1 "$VV" --count "$TX/bad"
assert_contains "tenx_dir_shape_message" "$("$VV" --count "$TX/bad" 2>&1)" "does not fit together"
rm -rf "$TX"
# Missing values in string columns: R and pandas write a missing value as an
# *unquoted* null token and quote a genuine string. vv honours that — an
# unquoted NA/NULL/empty in a string column becomes null, while a quoted "NA"
# stays the literal string (so e.g. Namibia's country code "NA" survives).
RSN="$TMP/strnull.csv"
printf 'country,code,miss\n"Namibia","NA","x"\n"Canada","CA",NA\n"Mexico","MX","z"\n' > "$RSN"
# quoted "NA" is kept as literal text (Namibia row: code field = NA)
assert_eq_file_inline "string_null_quoted_literal_kept" \
    "$("$VV" --tsv "$RSN" 2>&1 | sed -n '2p')" "$(printf 'Namibia\tNA\tx')"
# unquoted NA is missing → empty field (Canada row: miss field blank)
assert_eq_file_inline "string_null_unquoted_is_missing" \
    "$("$VV" --tsv "$RSN" 2>&1 | sed -n '3p')" "$(printf 'Canada\tCA\t')"
rm -f "$RSN"
# R's write.table(sep="\t") / write.csv() emit an index (row-names) column with
# no matching header field, so the header row is one field short. Arrow's CSV
# reader would reject the wider data rows ("Expected N columns, got N+1"); vv
# names the leading column "index" and reads the file. write.csv() writes the
# same column with an empty header field ("","x",…), relabelled the same way.
RTBL="$TMP/rtable.tsv"
printf 'x\ty\tz\nrow1\t1\t2\t3\nrow2\t4\t5\t6\n' > "$RTBL"
assert_eq_file_inline "rstyle_write_table_index_header" \
    "$("$VV" --tsv "$RTBL" 2>&1 | head -n 1)" "$(printf 'index\tx\ty\tz')"
assert_eq_file_inline "rstyle_write_table_first_row" \
    "$("$VV" --tsv "$RTBL" 2>&1 | sed -n '2p')" "$(printf 'row1\t1\t2\t3')"
RCSV="$TMP/rwrite.csv"
printf '"","x","y","z"\n"row1",1,2,3\n"row2",4,5,6\n' > "$RCSV"
assert_eq_file_inline "rstyle_write_csv_index_header" \
    "$("$VV" --csv "$RCSV" 2>&1 | head -n 1)" "index,x,y,z"
# A normal delimited file whose header matches the data width is untouched: no
# injected "index" column.
RNORM="$TMP/rnormal.tsv"
printf 'a\tb\tc\n1\t2\t3\n' > "$RNORM"
assert_eq_file_inline "rstyle_normal_header_untouched" \
    "$("$VV" --tsv "$RNORM" 2>&1 | head -n 1)" "$(printf 'a\tb\tc')"
rm -f "$RTBL" "$RCSV" "$RNORM"

# Streaming delimited error handling: a malformed row BEYOND the first 16 MiB
# CSV block must surface as a non-zero exit, not be swallowed into a silently
# truncated result with status 0. Build the fixture in $TMP (too big to commit:
# the first block must be full of good rows so the bad one lands in a later
# block).
BIGTSV="$TMP/truncate.tsv"
{ printf 'a\tb\tc\n'; yes "$(printf 'row\t123\t4.5')" | head -n 2000000; \
  printf 'BADROW_ONLY_ONE_COL\n'; } > "$BIGTSV"
"$VV" --tsv --no-header "$BIGTSV" >/dev/null 2>/dev/null
TRUNC_RC=$?
if [ "$TRUNC_RC" -ne 0 ]; then
    PASS=$((PASS+1)); echo "  ok    delimited_midstream_error_exits_nonzero"
else
    FAIL=$((FAIL+1)); echo "  FAIL  delimited_midstream_error_exits_nonzero (silent truncation, exit 0)"
fi
rm -f "$BIGTSV"

# Streaming retention window: a forward-only stream keeps only a bounded window
# of decoded batches (so deep scroll / G on a huge file doesn't grow RAM
# without bound). Forcing the window to a single batch (VV_STREAM_BATCH_CAP=1)
# over a >16 MiB input (several CSV blocks → several batches) must STILL export
# every row: eviction frees old batches, but a sequential read consumes each
# one once, as it's produced, so nothing is dropped. (2M rows ≈ 24 MiB.)
WINTSV="$TMP/window.tsv"
{ printf 'a\tb\tc\n'; yes "$(printf 'row\t123\t4.5')" | head -n 2000000; } > "$WINTSV"
WIN_OUT=$(VV_STREAM_BATCH_CAP=1 "$VV" --tsv --no-header "$WINTSV" | wc -l | tr -d ' ')
assert_eq_file_inline "stream_window_export_complete_under_eviction" "$WIN_OUT" "2000000"
# --unique drives ensure() sequentially too: the distinct count must be exact
# (one repeated row → 2,000,000 occurrences of a single value) under eviction.
WIN_UNIQ=$(VV_STREAM_BATCH_CAP=1 "$VV" --unique a "$WINTSV" 2>&1)
assert_contains "stream_window_unique_count_exact" "$WIN_UNIQ" "2_000_000"
rm -f "$WINTSV"

# Streaming FASTX error handling: a malformed record BEYOND the first batch
# (BATCH_SIZE=4096) must surface as a non-zero exit and must not spin forever
# in ensure(). Build a FASTQ with >4096 good records then a truncated one
# (quality shorter than the sequence, at EOF) in $TMP.
BADFQ="$TMP/bigbad.fq"
awk 'BEGIN{for(i=1;i<=4200;i++)printf "@r%d\nACGT\n+\nIIII\n",i;
          printf "@bad\nACGTACGT\n+\nII\n"}' > "$BADFQ"
run_with_timeout 30 "$VV" --tsv --no-header "$BADFQ" >/dev/null 2>/dev/null
FQ_RC=$?
if [ "$FQ_RC" -eq 124 ]; then
    FAIL=$((FAIL+1)); echo "  FAIL  fastx_midstream_error_no_hang (timed out / hung)"
elif [ "$FQ_RC" -ne 0 ]; then
    PASS=$((PASS+1)); echo "  ok    fastx_midstream_error_no_hang"
else
    FAIL=$((FAIL+1)); echo "  FAIL  fastx_midstream_error_no_hang (silent truncation, exit 0)"
fi
# The modes that read the whole file before printing (--describe, --sort,
# --tail, --sample) report the malformed record too, instead of summarising
# the 4200 good records as the whole file.
for m in --describe "--sort seq" "--tail 3" "--sample 3"; do
    # shellcheck disable=SC2086
    assert_exit_code "fastx_midstream_error_${m%% *}" 1 "$VV" $m "$BADFQ"
done
rm -f "$BADFQ"
# FASTQ and SQLite read only the rows an -n preview shows: with record 5
# malformed, -n 3 prints records 1-3 and exits 0 (as head -n 12 would), while
# reading the whole file still fails.
EARLYBAD="$TMP/earlybad.fq"
awk 'BEGIN{for(i=1;i<=4;i++)printf "@r%d\nACGT\n+\nIIII\n",i; printf "@bad\nACGT\n+\nII\n"}' > "$EARLYBAD"
assert_eq_file_inline "fastx_head_reads_only_shown_rows" \
    "$("$VV" -n 3 --tsv --no-header --select name "$EARLYBAD" 2>&1 | tr '\n' ,)" "r1,r2,r3,"
assert_exit_code "fastx_head_whole_file_still_fails" 1 "$VV" --tsv "$EARLYBAD"
rm -f "$EARLYBAD"

# Streaming retention window on a second source family (FastxSource): a FASTQ
# with >BATCH_SIZE (4096) records spans multiple batches. With the window
# forced to 1 batch, a sequential export must still emit every record — the
# same bounded-window helper as DelimitedSource, exercised here on FASTQ.
WINFQ="$TMP/window.fq"
awk 'BEGIN{for(i=1;i<=10000;i++)printf "@r%d\nACGTACGT\n+\nIIIIIIII\n",i}' > "$WINFQ"
WINFQ_OUT=$(VV_STREAM_BATCH_CAP=1 "$VV" --tsv --no-header "$WINFQ" | wc -l | tr -d ' ')
assert_eq_file_inline "stream_window_fastq_export_complete_under_eviction" \
    "$WINFQ_OUT" "10000"
rm -f "$WINFQ"

if [ -f "$DATA/tiny.bcf" ]; then
    run_case bcf_tsv  --tsv --no-header "$DATA/tiny.bcf"
fi
run_case lociss_tsv             --tsv --no-header "$DATA/tiny.lociss"
run_case lociss_table_hides     --no-interactive --no-index --color=never "$DATA/tiny.lociss"
run_case lociss_region_basic    --tsv --no-header -r chr1:600-1100 "$DATA/tiny.lociss"
run_case lociss_region_multi    --tsv --no-header -r 'chr1:600-1100,chr2:0-1000' "$DATA/tiny.lociss"
run_case lociss_region_open     --tsv --no-header --window chr2: "$DATA/tiny.lociss"
EMPTY=$("$VV" --tsv --no-header -r chr3:0-100 "$DATA/tiny.lociss" 2>/dev/null)
assert_contains "region_absent_contig_noted" "$("$VV" --count -r chr3:0-100 "$DATA/tiny.lociss" 2>&1)" "no contig 'chr3' in the file"
if [ -z "$EMPTY" ]; then
    PASS=$((PASS + 1)); echo "  ok    lociss_region_empty"
else
    FAIL=$((FAIL + 1)); echo "  FAIL  lociss_region_empty (expected empty output, got: $EMPTY)"
fi
# LociSSD format 3 (no MaxEndSoFar; `chromosomes`) and 5 (`chromosome_table`):
# a window late in chr1 skips the row groups that end before it and keeps the
# first, whose (150, 5000) interval reaches it. A format_version vv does not
# know is read as plain Parquet, with a note; --validate rejects it.
V3_WANT="chr1	150	5000	p1
chr1	2000	2100	p4
chr1	3000	3300	p5"
for LV in v3 v5 v9; do
    assert_eq_file_inline "lociss_${LV}_region_late" \
        "$("$VV" --tsv --no-header -r chr1:2050-3100 "$DATA/tiny.$LV.lociss" 2>/dev/null)" "$V3_WANT"
    assert_eq_file_inline "lociss_${LV}_region_multi" \
        "$("$VV" --tsv --no-header -r 'chr1:2050-3100,chr2:0-300' "$DATA/tiny.$LV.lociss" 2>/dev/null)" \
        "$V3_WANT
chr2	200	400	p6"
    assert_eq_file_inline "lociss_${LV}_region_open" \
        "$("$VV" --count -r chr2: "$DATA/tiny.$LV.lociss" 2>/dev/null)" "3"
    assert_eq_file_inline "lociss_${LV}_region_none" \
        "$("$VV" --count -r chr1:5000-6000 "$DATA/tiny.$LV.lociss" 2>/dev/null)" "0"
done
for LV in v3 v5; do
    assert_eq_file_inline "lociss_${LV}_region_no_note" \
        "$("$VV" --count -r chr1:2050-3100 "$DATA/tiny.$LV.lociss" 2>&1)" "3"
    LV_VALID=$("$VV" --validate "$DATA/tiny.$LV.lociss" 2>&1)
    assert_contains "lociss_${LV}_validates" "$LV_VALID" "9 check(s) passed, 0 failed"
    assert_contains "lociss_${LV}_validate_no_maxend" "$LV_VALID" "no MaxEndSoFar column"
done
assert_contains "lociss_v9_region_note" "$("$VV" --count -r chr1:2050-3100 "$DATA/tiny.v9.lociss" 2>&1)" \
    "format_version 9 is not known to this vv"
assert_exit_code "lociss_v9_validate_fails" 1 "$VV" --validate "$DATA/tiny.v9.lociss"
assert_contains "lociss_v9_validate_msg" "$("$VV" --validate "$DATA/tiny.v9.lociss" 2>&1)" \
    "format_version 9 is not one this vv reads"
# A file with a page index and many pages per row group: a narrow window is
# decoded from the pages that hold its rows (VV_REGION_PAGES=trace reports
# each such read and fails where one cannot be done), with the output of a
# whole-row-group read (VV_REGION_PAGES=0). chr1 row 5 is (50, 20000).
PG="$DATA/tiny.paged.lociss"
PG_TRACE=$(VV_REGION_PAGES=trace "$VV" --tsv --no-header -r chr1:10000-10030 "$PG" 2>&1 >/dev/null)
assert_contains "lociss_paged_reads_pages" "$PG_TRACE" "rows from pages"
assert_eq_file_inline "lociss_paged_narrow" \
    "$(VV_REGION_PAGES=trace "$VV" --tsv --no-header -r chr1:10000-10030 "$PG" 2>/dev/null)" \
    "chr1	50	20000	n5	0.595
chr1	9990	10005	n999	0.081
chr1	10000	10015	n1000	0
chr1	10010	10025	n1001	0.919
chr1	10020	10035	n1002	0.838"
for PG_R in chr1:10000-10030 chr1:25000-25100,chr2:100-200,chr1:19990-20010 chr2:24000- chr1:-120 \
            chr1: chr1:29999-40000 chr2:500-501 chr3:1-2; do
    for PG_ARGS in "--tsv" "--select Name,End --tsv" "--count"; do
        # shellcheck disable=SC2086
        assert_eq_file_inline "lociss_paged_${PG_R}_${PG_ARGS// /}" \
            "$(VV_REGION_PAGES=trace "$VV" $PG_ARGS -r "$PG_R" "$PG" 2>/dev/null | cksum)" \
            "$(VV_REGION_PAGES=0 "$VV" $PG_ARGS -r "$PG_R" "$PG" 2>/dev/null | cksum)"
    done
done
assert_eq_file_inline "lociss_paged_count_long_interval" "$("$VV" --count -r chr1:19990-20010 "$PG")" "4"
# LociSSD top banner: genome assembly (+ species, derived when the manifest omits
# it) and the total element count, shown above the table. Plain Parquet has none.
LOC_BANNER=$("$VV" --no-interactive --color=never "$DATA/tiny.lociss" 2>&1 | head -1)
assert_contains "lociss_banner_assembly" "$LOC_BANNER" "hg38"
assert_contains "lociss_banner_species"  "$LOC_BANNER" "Homo sapiens"
assert_contains "lociss_banner_count"    "$LOC_BANNER" "5 elements"
refute_contains "parquet_no_banner" \
    "$("$VV" --no-interactive --color=never "$DATA/tiny.parquet" 2>&1)" "LociSSD"
# The banner is a table-view header only — it must NOT leak into --tsv export.
refute_contains "lociss_banner_not_in_tsv" \
    "$("$VV" --tsv "$DATA/tiny.lociss" 2>&1)" "elements"

# LociSSD v4 "colblock" — a custom binary format (magic LSB1, sidecar .idx),
# read via the zone-map index + per-block zstd column chunks. tiny.v4.lociss
# exercises codecs DELTA(Start)/LENGTH(End)/DICT(Strand)/FRONTCODE(ID)/RAW(Count)
# /BOOL(Flag) + a null Count + an empty-string ID (distinct from null).
if [ -f "$DATA/tiny.v4.lociss" ]; then
    V4=$("$VV" --no-interactive --color=never "$DATA/tiny.v4.lociss" 2>&1)
    V4HDR=$(printf '%s\n' "$V4" | head -1)
    assert_contains "lociss_v4_banner_assembly" "$V4HDR" "hg38 (Homo sapiens)"
    assert_contains "lociss_v4_banner_count"    "$V4HDR" "5 elements"
    assert_contains "lociss_v4_schema_cols" "$("$VV" --schema "$DATA/tiny.v4.lociss" 2>&1)" "Strand"
    # Null Count renders as ∅ in the table view (distinct from the empty ID).
    assert_contains "lociss_v4_null_symbol" "$V4" "$(printf '\xe2\x88\x85')"
    V4T=$("$VV" --tsv --no-header "$DATA/tiny.v4.lociss" 2>/dev/null)
    assert_eq_file_inline "lociss_v4_rowcount" "$(printf '%s\n' "$V4T" | grep -c .)" "5"
    # Row 0: DELTA/LENGTH/DICT/FRONTCODE/RAW/BOOL all decode; Chromosome synthesized.
    assert_contains "lociss_v4_row0" "$(printf '%s\n' "$V4T" | sed -n 1p)" \
        "$(printf 'chr1\t100\t101\t+\trs1\t10\ttrue')"
    # Row 1: empty ID (FRONTCODE "") and null Count both empty in TSV.
    assert_contains "lociss_v4_null_empty_tsv" "$(printf '%s\n' "$V4T" | sed -n 2p)" \
        "$(printf 'chr1\t150\t152\t-\t\t\tfalse')"
    # Region: zone-map block prune + per-row Start<hi & End>lo, across 2 chroms.
    V4R=$("$VV" --tsv --no-header -r chr2:340-370 "$DATA/tiny.v4.lociss" 2>/dev/null)
    assert_eq_file_inline "lociss_v4_region_rows" "$(printf '%s\n' "$V4R" | grep -c .)" "1"
    assert_contains "lociss_v4_region_value" "$V4R" "rs101"
    V4R2=$("$VV" --tsv --no-header -r chr1:0-160 "$DATA/tiny.v4.lociss" 2>/dev/null)
    assert_eq_file_inline "lociss_v4_region_rows2" "$(printf '%s\n' "$V4R2" | grep -c .)" "2"
fi

# LociSSD v4.1 — single self-contained file: the LSI1 index is stored inline
# (no sidecar .idx), located by a 24-byte LSIX trailer at EOF. tiny.v41.lociss
# holds the same content as tiny.v4.lociss; it must decode identically with no
# sidecar present.
if [ -f "$DATA/tiny.v41.lociss" ]; then
    # Sanity: the fixture is genuinely single-file (no sidecar committed).
    if [ -e "$DATA/tiny.v41.lociss.idx" ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL  lociss_v41_no_sidecar (unexpected .idx)"
    else
        PASS=$((PASS + 1)); echo "  ok    lociss_v41_no_sidecar"
    fi
    V41=$("$VV" --no-interactive --color=never "$DATA/tiny.v41.lociss" 2>&1)
    assert_contains "lociss_v41_banner" "$(printf '%s\n' "$V41" | head -1)" \
        "hg38 (Homo sapiens)  $(printf '\xe2\x80\xa2')  5 elements"
    V41T=$("$VV" --tsv --no-header "$DATA/tiny.v41.lociss" 2>/dev/null)
    assert_eq_file_inline "lociss_v41_rowcount" "$(printf '%s\n' "$V41T" | grep -c .)" "5"
    # Same decoded content as the sidecar fixture (all codecs + null vs empty).
    assert_contains "lociss_v41_row0" "$(printf '%s\n' "$V41T" | sed -n 1p)" \
        "$(printf 'chr1\t100\t101\t+\trs1\t10\ttrue')"
    assert_contains "lociss_v41_null_empty" "$(printf '%s\n' "$V41T" | sed -n 2p)" \
        "$(printf 'chr1\t150\t152\t-\t\t\tfalse')"
    # Region query works against the inline file (absolute chunk offsets).
    V41R=$("$VV" --tsv --no-header -r chr2:340-370 "$DATA/tiny.v41.lociss" 2>/dev/null)
    assert_eq_file_inline "lociss_v41_region_rows" "$(printf '%s\n' "$V41R" | grep -c .)" "1"
    assert_contains "lociss_v41_region_value" "$V41R" "rs101"
fi

# LociSSD v4 memory-safety: crafted-malformed colblock chunks must be rejected
# cleanly (exit 1) — never crash (>=128) or hang. Covers the DICT/ARENA offset
# bounds checks, the region-without-Start/End guard, and the zstd
# decompression-bomb cap. (The systemic follow-up is an ASan/UBSan CI job.)
for hf in baddict badarena zbomb; do
    [ -f "$DATA/tiny.v4.$hf.lociss" ] && \
        assert_exit_code "lociss_v4_reject_$hf" 1 "$VV" --tsv "$DATA/tiny.v4.$hf.lociss"
done
if [ -f "$DATA/tiny.v4.nocoord.lociss" ]; then
    # A file lacking Start/End: -r must error cleanly, but a plain read still works.
    assert_exit_code "lociss_v4_region_needs_coords" 1 \
        "$VV" --tsv -r chr1:1-100 "$DATA/tiny.v4.nocoord.lociss"
    assert_contains "lociss_v4_nocoord_reads" \
        "$("$VV" --tsv --no-header "$DATA/tiny.v4.nocoord.lociss" 2>/dev/null | head -1)" "chr1"
fi
# Start / End declared as a non-integer type (int8). decode_colblock honours the
# declared schema, but the region-overlap path cast the decoded array to
# Int32Array, reading 4 bytes per 1-byte element — a heap over-read (ASan:
# heap-buffer-overflow in array_to_int64). Must be rejected at open, in both the
# whole-file and region paths.
if [ -f "$DATA/tiny.v4.badcoordtype.lociss" ]; then
    assert_exit_code "lociss_v4_reject_badcoordtype" 1 \
        "$VV" --tsv "$DATA/tiny.v4.badcoordtype.lociss"
    assert_exit_code "lociss_v4_reject_badcoordtype_region" 1 \
        "$VV" --tsv -r chr1:0-200 "$DATA/tiny.v4.badcoordtype.lociss"
    assert_contains "lociss_v4_badcoordtype_message" \
        "$("$VV" --tsv "$DATA/tiny.v4.badcoordtype.lociss" 2>&1 || true)" "must be int32 or int64"
fi

# Generic Parquet range queries: auto-detected chrom/start/end columns,
# plus the --region-cols override path.
PQ_REG=$("$VV" --tsv --no-header -r chr1:1000-2500 "$DATA/tiny.parquet" | wc -l | tr -d ' ')
assert_eq_file_inline "parquet_region_autodetect_two_rows" "$PQ_REG" "2"
PQ_REG_OV=$("$VV" --tsv --no-header -r chr1:1000-2500 --region-cols Chr,Start,End "$DATA/tiny.parquet" | wc -l | tr -d ' ')
assert_eq_file_inline "parquet_region_cols_override_two_rows" "$PQ_REG_OV" "2"
# Two windows overlapping the same row group: the second reuses the first's
# decoded row group (the region row-group cache) rather than re-decoding it.
# The row at chr1:1100-1200, matched by both windows, comes once: 3 rows in all.
PQ_REG_2W=$("$VV" --tsv --no-header -r 'chr1:1000-2500,chr1:100-1500' \
    --region-cols Chr,Start,End "$DATA/tiny.parquet" | wc -l | tr -d ' ')
assert_eq_file_inline "parquet_region_two_windows_same_rowgroup" "$PQ_REG_2W" "3"
PQ_REG_BAD=$("$VV" -r chr1:0-100 --region-cols NoSuch,Start,End "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "parquet_region_cols_unknown_errors" "$PQ_REG_BAD" "not found"
# Region predicate must handle compact integer coordinate types, not just
# Int32/Int64. tiny.uint32.parquet stores Start/End as UInt32; chr1:1000-2500
# overlaps two rows. Pre-fix the predicate read 0 for UInt32 and returned none.
if [ -f "$DATA/tiny.uint32.parquet" ]; then
    PQ_U32=$("$VV" --tsv --no-header -r chr1:1000-2500 "$DATA/tiny.uint32.parquet" | wc -l | tr -d ' ')
    assert_eq_file_inline "parquet_region_uint32_coords_two_rows" "$PQ_U32" "2"
fi
# Region stats-pruning must index Parquet column statistics by *leaf* column,
# not Arrow field. tiny.nested.parquet puts a 2-leaf struct before Start/End,
# shifting their leaf index; with the bug, pruning read the struct's stats as
# "Start" (set to 100000) and pruned the only — matching — row group, so the
# query returned 0 rows. chr1:150-160 overlaps the row (Start 100, End 200).
if [ -f "$DATA/tiny.nested.parquet" ]; then
    PQ_NEST=$("$VV" --tsv --no-header -r chr1:150-160 "$DATA/tiny.nested.parquet" | wc -l | tr -d ' ')
    assert_eq_file_inline "parquet_region_leaf_index_nested_schema" "$PQ_NEST" "1"
fi
# Region row count must be exact (post-filter), not the pre-filter slice size:
# the table-mode "[N rows]" must match the streamed (--tsv) row count. Generic
# Parquet is the worst case — a slice spans a whole row group — where pre-fix
# this reported the row-group size with phantom trailing rows.
for f in tiny.parquet tiny.lociss; do
    REG_TSV=$("$VV" --tsv --no-header -r chr1:0-3000 "$DATA/$f" 2>/dev/null | wc -l | tr -d ' ')
    REG_TBL=$("$VV" -r chr1:0-3000 --no-interactive --color=never "$DATA/$f" 2>/dev/null \
        | grep -oE '\[[0-9]+ rows' | grep -oE '[0-9]+')
    assert_eq_file_inline "region_count_exact_${f#tiny.}" "$REG_TBL" "$REG_TSV"
done

# --slop on tabix BED.
SLOP_OUT=$("$VV" --tsv --no-header -r chr1:1500-1500 --slop 4000 "$DATA/tiny.bed.gz" | wc -l | tr -d ' ')
if [ "$SLOP_OUT" -gt 0 ]; then
    PASS=$((PASS+1)); echo "  ok    slop_tabix_bed"
else
    FAIL=$((FAIL+1)); echo "  FAIL  slop_tabix_bed (expected non-empty output)"
fi
# --regions-file (TSV-formatted BED).
printf 'chr1\t100\t900\nchr2\t1400\t1900\n' > "$TMP/multi.bed"
RF_OUT=$("$VV" --tsv --no-header --regions-file "$TMP/multi.bed" "$DATA/tiny.lociss" | wc -l | tr -d ' ')
assert_eq_file_inline "regions_file_collected_three_rows" "$RF_OUT" "3"

# UCSC<->Ensembl chromosome-name aliasing for -r (human/mouse only; chrM<->MT).
# The tiny.* fixtures are UCSC-named (chr1/chr2), so an Ensembl `1` query must
# alias to `chr1` and return the same rows.
assert_eq_file_inline "alias_lociss_v4_1_eq_chr1" \
    "$("$VV" --count -r 1:0-160 "$DATA/tiny.v4.lociss" 2>/dev/null)" \
    "$("$VV" --count -r chr1:0-160 "$DATA/tiny.v4.lociss" 2>/dev/null)"
assert_eq_file_inline "alias_vcf_gz_1_eq_chr1" \
    "$("$VV" --tsv --no-header -r 1 "$DATA/tiny.vcf.gz" 2>/dev/null | wc -l | tr -d ' ')" \
    "$("$VV" --tsv --no-header -r chr1 "$DATA/tiny.vcf.gz" 2>/dev/null | wc -l | tr -d ' ')"
if [ -f "$DATA/tiny.bcf" ]; then
    assert_eq_file_inline "alias_bcf_1_eq_chr1" \
        "$("$VV" --tsv --no-header -r 1 "$DATA/tiny.bcf" 2>/dev/null | wc -l | tr -d ' ')" \
        "$("$VV" --tsv --no-header -r chr1 "$DATA/tiny.bcf" 2>/dev/null | wc -l | tr -d ' ')"
fi
# A non-human/mouse contig name is NEVER remapped (chr99 → no alias → empty).
assert_eq_file_inline "alias_no_remap_nonstandard" \
    "$("$VV" --count -r chr99:0-100 "$DATA/tiny.v4.lociss" 2>/dev/null)" "0"
# Reverse direction + the chrM<->MT special case: tiny.ens.bed.gz is Ensembl-named
# (1, MT), so a UCSC `chr1` / `chrM` query must alias to `1` / `MT` (never `M`).
if [ -f "$DATA/tiny.ens.bed.gz" ]; then
    assert_eq_file_inline "alias_ens_chr1_finds_1" \
        "$("$VV" --tsv --no-header -r chr1 "$DATA/tiny.ens.bed.gz" 2>/dev/null | wc -l | tr -d ' ')" "2"
    assert_eq_file_inline "alias_ens_chrM_finds_MT" \
        "$("$VV" --tsv --no-header -r chrM "$DATA/tiny.ens.bed.gz" 2>/dev/null | grep -c '^MT')" "1"
fi
# BCF range queries (skip if bcftools wasn't available during fixture build).
if [ -f "$DATA/tiny.bcf.csi" ]; then
    BCF_REGION=$("$VV" --tsv --no-header -r chr1:200-1600 "$DATA/tiny.bcf" | wc -l | tr -d ' ')
    assert_eq_file_inline "bcf_region_returns_two_rows" "$BCF_REGION" "2"
fi

# Coordinate-convention regression: -r windows are UCSC 0-based half-open for
# EVERY format. The htslib-backed paths (tabix BED/VCF/GFF, BAM pileup, BCF)
# used to forward the 0-based string straight to htslib's 1-based-inclusive
# region parsers, shifting every query one base and disagreeing with the
# Parquet interval path. These cases sit exactly on a feature boundary, where
# the old off-by-one flipped the result.
#
# tiny.bed.gz / tiny.parquet share peak_0 = chr1 [100, 200) (0-based half-open).
# The half-open window [200, 250) starts where the peak ends, so it must match
# NOTHING — and tabix BED must agree with Parquet. (An empty tabix region also
# exits non-zero with "Empty CSV file"; we assert on stdout row count only.)
BED_BOUNDARY=$("$VV" --tsv --no-header -r chr1:200-250 "$DATA/tiny.bed.gz" 2>/dev/null | grep -c . || true)
PQ_BOUNDARY=$("$VV"  --tsv --no-header -r chr1:200-250 "$DATA/tiny.parquet" 2>/dev/null | grep -c . || true)
assert_eq_file_inline "region_tabix_bed_boundary_excludes_peak" "$BED_BOUNDARY" "0"
assert_eq_file_inline "region_tabix_parquet_agree_at_boundary"  "$BED_BOUNDARY" "$PQ_BOUNDARY"
# Interior window [150, 160) lies strictly inside peak_0 → exactly one row.
BED_INTERIOR=$("$VV" --tsv --no-header -r chr1:150-160 "$DATA/tiny.bed.gz" 2>/dev/null | grep -c . || true)
assert_eq_file_inline "region_tabix_bed_interior_matches_peak" "$BED_INTERIOR" "1"
# BCF: variant at POS 500 is 0-based base 499, so the half-open window
# [500, 1600) must EXCLUDE it and return only POS 1500 (one row). The old
# off-by-one (htslib read "500-1600" as 1-based inclusive) returned two.
if [ -f "$DATA/tiny.bcf.csi" ]; then
    BCF_BOUNDARY=$("$VV" --tsv --no-header -r chr1:500-1600 "$DATA/tiny.bcf" | wc -l | tr -d ' ')
    assert_eq_file_inline "bcf_region_boundary_excludes_start_variant" "$BCF_BOUNDARY" "1"
fi

# BCF with genotype samples. --samples text: FORMAT and one packed column per
# sample, named from the header — the columns the text VCF reader gives (they
# were one tab-joined FORMAT_SAMPLES column).
if [ -f "$DATA/tiny.samples.bcf" ]; then
    SB="$DATA/tiny.samples.bcf"
    SMP_OUT=$("$VV" --samples text --tsv --no-header "$SB" 2>&1)
    assert_contains "bcf_format_spec_preserved" "$SMP_OUT" "GT:AD:DP"
    assert_contains "bcf_sample_values_present" "$SMP_OUT" "0/1:5,6:11"
    assert_eq_file_inline "bcf_sample_columns" "$("$VV" --samples text --list-columns "$SB" | tr '\n' ' ')" \
        "CHROM POS ID REF ALT QUAL FILTER INFO FORMAT S1 S2 "
    assert_eq_file_inline "bcf_sample_column_values" \
        "$("$VV" --samples text --tsv --no-header --select S2 "$SB" | tr '\n' ';')" "1/1:0,9:9;0/1:4,4:8;"
    # Default (--samples struct): one struct per sample, typed from ##FORMAT
    # (GT text, AD Number=R Integer -> list<int64>, DP int64); FORMAT dropped.
    assert_eq_file_inline "samples_struct_columns" "$("$VV" --list-columns "$SB" | tr '\n' ' ')" \
        "CHROM POS ID REF ALT QUAL FILTER INFO S1 S2 "
    assert_eq_file_inline "samples_struct_values" \
        "$("$VV" --tsv --no-header --select S2 "$SB" | tr '\n' ';')" \
        "{GT: 1/1, AD: [0, 9], DP: 9};{GT: 0/1, AD: [4, 4], DP: 8};"
    assert_contains "samples_struct_type" "$("$VV" --schema --json "$SB")" '"type": "struct<GT: string, AD: list<item: int64>, DP: int64>"'
    # --flatten turns the structs into one typed column per sample and key.
    assert_eq_file_inline "samples_flatten" \
        "$("$VV" --flatten --tsv --select S1.DP,S2.DP,S2.AD "$SB" | tr '\t\n' ',;')" \
        "S1.DP,S2.DP,S2.AD;11,9,[0, 9];10,8,[4, 4];"
    # --samples long: one row per record x sample; the FORMAT keys are typed
    # columns, so --filter reaches every sample.
    assert_eq_file_inline "samples_long_rows" \
        "$("$VV" --samples long --tsv --select POS,sample,GT,AD,DP "$SB" | tr '\t\n' ',;')" \
        "POS,sample,GT,AD,DP;100,S1,0/1,[5, 6],11;100,S2,1/1,[0, 9],9;500,S1,0/0,[10, 0],10;500,S2,0/1,[4, 4],8;"
    assert_eq_file_inline "samples_long_filter" \
        "$("$VV" --samples long --filter 'DP < 10' --tsv --no-header --select POS,sample "$SB" | tr '\t\n' ',;')" \
        "100,S2;500,S2;"
    assert_eq_file_inline "samples_long_count" "$("$VV" --samples long --count "$SB")" "4"
    # --gt-stats counts the samples only, not columns --expand appends after
    # them (the INFO AF was taken for a third sample: n_called 3, AN 5).
    assert_eq_file_inline "gt_stats_ignores_expanded_columns" \
        "$("$VV" --expand INFO --gt-stats --tsv --no-header --select AF,n_called,AN,AF_gt "$SB" | head -1 | tr '\t' ,)" \
        "[0.5],2,4,0.75"
fi
# Missing values: "./." stays a genotype, "." a null key, a lone "." a null
# sample, a record's undeclared key (XX) is dropped, trailing keys may be
# omitted, and a list keeps its "." element as null.
SMV="$TMP/samples_missing.vcf"
printf '##fileformat=VCFv4.2\n##FORMAT=<ID=GT,Number=1,Type=String,Description="g">\n##FORMAT=<ID=AD,Number=R,Type=Integer,Description="a">\n##FORMAT=<ID=DP,Number=1,Type=Integer,Description="d">\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tA\tB\tC\nchr1\t10\t.\tA\tG\t50\tPASS\t.\tGT:AD:DP\t0/1:3,4:7\t./.:.:.\t1/1:0,.:9\nchr1\t20\t.\tC\tT\t.\t.\t.\tGT:XX:DP\t0|1:foo:12\t.\t0/0\n' > "$SMV"
assert_eq_file_inline "samples_struct_missing" \
    "$("$VV" --tsv --no-header --select A,B,C "$SMV" | tr '\t\n' '|;')" \
    "{GT: 0/1, AD: [3, 4], DP: 7}|{GT: ./.}|{GT: 1/1, AD: [0, ∅], DP: 9};{GT: 0|1, DP: 12}||{GT: 0/0};"

# Empty tabix region: a window over a known chromosome that overlaps no records
# must return an empty result with exit 0 — matching the Parquet/BCF/BAM paths —
# rather than aborting with "Empty CSV file" (the tabix stream is empty, which
# Arrow's CSV reader rejects). The column layout is still recovered from the
# file so headers/schema render normally.
assert_exit_zero "tabix_empty_region_bed_exit0" \
    "$VV" --tsv --no-header -r chr1:9000000-9000001 "$DATA/tiny.bed.gz"
EMPTY_BED=$("$VV" --tsv --no-header -r chr1:9000000-9000001 "$DATA/tiny.bed.gz" 2>/dev/null | grep -c . || true)
assert_eq_file_inline "tabix_empty_region_bed_no_rows" "$EMPTY_BED" "0"
EMPTY_SCH=$("$VV" --schema -r chr1:9000000-9000001 "$DATA/tiny.bed.gz" 2>&1)
assert_contains "tabix_empty_region_schema_recovered" "$EMPTY_SCH" "BED5"
if [ -f "$DATA/tiny.vcf.gz.tbi" ]; then
    assert_exit_zero "tabix_empty_region_vcf_exit0" \
        "$VV" --tsv --no-header -r chr1:9000000-9000001 "$DATA/tiny.vcf.gz"
fi

# -r on a text file with no tabix index reads the whole file and keeps the
# lines a tabix query would return (it failed with "No tabix index", after
# htslib's own "[E::idx_find_and_load]" line). The same data bgzipped and
# indexed gives the same rows.
for pair in "tiny.bed|chr1:1150-4150" "tiny.bed|chr2:" "tiny.vcf|chr1:99-1500" "tiny.vcf|chr2:0-199"; do
    f=${pair%%|*}; w=${pair#*|}
    assert_eq_file_inline "region_scan_matches_tabix [$f $w]" \
        "$("$VV" --tsv --no-header -r "$w" "$DATA/$f" 2>/dev/null)" \
        "$("$VV" --tsv --no-header -r "$w" "$DATA/$f.gz" 2>/dev/null)"
done
RS_ERR=$("$VV" --count -r chr1:0-500 "$DATA/tiny.bed" 2>&1 >/dev/null)
assert_contains "region_scan_note" "$RS_ERR" "no tabix index; -r reads the whole file"
assert_eq_file_inline "region_scan_no_htslib_line" "$(printf '%s\n' "$RS_ERR" | grep -cF '[E::')" "0"
# Each format's span, 0-based half-open as tabix computes it. `ids` lists the
# 4th BED field / VCF POS / GFF ID / SAM QNAME / PAF qname / pileup pos kept.
RS="$TMP/rscan"; mkdir -p "$RS"
printf 'chr1\t100\t100\tzero\nchr1\t99\t100\tleft\nchr1\t101\t150\tright\n' > "$RS/a.bed"
printf '##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\nchr1\t90\t.\tACGTACGTACGT\tA\t1\tPASS\t.\nchr1\t50\t.\tN\t<DEL>\t1\tPASS\tEND=120\nchr1\t80\t.\tA\tG\t1\tPASS\t.\n' > "$RS/a.vcf"
printf '##gff-version 3\nchr1\ts\tgene\t101\t101\t.\t+\t.\tID=in\nchr1\ts\tgene\t1\t100\t.\t+\t.\tID=out\n' > "$RS/a.gff3"
printf '@SQ\tSN:chr1\tLN:1000\nspliced\t0\tchr1\t1\t60\t10M200N10M\t*\t0\t0\t*\t*\nshort\t0\tchr1\t1\t60\t10M\t*\t0\t0\t*\t*\nunmapped\t4\t*\t0\t0\t*\t*\t0\t0\tA\tI\n' > "$RS/a.sam"
printf 'q1\t10\t0\t10\t+\tchr1\t1000\t100\t110\t10\t10\t60\nq2\t10\t0\t10\t+\tchr1\t1000\t0\t100\t10\t10\t60\n' > "$RS/a.paf"
printf 'chr1\t100\tA\t1\t.\tI\nchr1\t101\tA\t1\t.\tI\n' > "$RS/a.pileup"
for c in "a.bed|chr1:100-101|4|zero" "a.vcf|chr1:100-101|2|90 50" \
         "a.gff3|chr1:100-101|9|ID=in" "a.sam|chr1:150-160|1|spliced" \
         "a.paf|chr1:100-101|1|q1" "a.pileup|chr1:100-101|2|101" \
         "a.bed|1:100-101|4|zero"; do
    IFS='|' read -r f w col want <<<"$c"
    assert_eq_file_inline "region_scan_span [$f $w]" \
        "$("$VV" --tsv --no-header -r "$w" "$RS/$f" 2>/dev/null | cut -f"$col" | tr '\n' ' ' | sed 's/ $//')" "$want"
done
# CSV / TSV name their coordinate columns only in the header, so -r there
# still needs an index; the error says how to get one or to use --filter.
assert_exit_code "region_scan_tsv_exit1" 1 "$VV" --count -r chr1:0-10 "$DATA/tiny.tsv"
assert_contains "region_scan_tsv_hint" "$("$VV" --count -r chr1:0-10 "$DATA/tiny.tsv" 2>&1)" "--filter"

# -r on a tabix-indexed TSV: the header and the names come from the file's
# first line, which the query never yields (the whole file came back, or the
# first matching row became the header).
for c in "tiny.header.tsv.gz|auto|chrom,pos,val,id chr1,400,800,r003" \
         "tiny.header.tsv.gz|on|chrom,pos,val,id chr1,400,800,r003" \
         "tiny.header.tsv.gz|off|f0,f1,f2,f3 chr1,400,800,r003" \
         "tiny.noheader.tsv.gz|auto|f0,f1,f2,f3 chr1,400,800,r003"; do
    IFS='|' read -r f mode want <<<"$c"
    assert_eq_file_inline "region_tabix_tsv [$f --header $mode]" \
        "$("$VV" --csv --header "$mode" -r chr1:300-400 "$DATA/$f" 2>&1 | tr '\n' ' ' | sed 's/ $//')" "$want"
done
assert_eq_file_inline "region_tabix_tsv_leading_zero" \
    "$("$VV" --tsv --no-header -r chr2 --select id,pos "$DATA/tiny.header.tsv.gz" 2>&1)" "$(printf '007\t5')"
assert_eq_file_inline "region_tabix_tsv_filter" \
    "$("$VV" --count -r chr1:300-600 --filter 'val > 900' "$DATA/tiny.header.tsv.gz" 2>&1)" "2"
assert_eq_file_inline "region_tabix_tsv_empty" \
    "$("$VV" --csv -r chr1:7-8 "$DATA/tiny.header.tsv.gz" 2>&1)" "chrom,pos,val,id"

# A structural variant without END covers its SVLEN, for <DEL>, <DUP>, <INV>
# and <CNV>; END before POS is ignored. The names are those tabix returns from
# an index of the same file.
{
    printf '##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n'
    while read -r pos id ref alt info; do
        printf 'chr1\t%s\t%s\t%s\t%s\t.\t.\t%s\n' "$pos" "$id" "$ref" "$alt" "$info"
    done <<'SV'
100 del A <DEL> SVLEN=-500
101 dup A <DUP:TANDEM> SVTYPE=DUP;SVLEN=500
102 ins A <INS> SVLEN=500
103 inv A <INV> SVLEN=500
104 cnv A <CNV> SVLEN=500
105 seq A AT SVLEN=500
107 both A <DEL> END=200;SVLEN=-500
108 neg ACGT A END=50
109 multi A <DEL>,<DEL:ME> SVLEN=-5,-500
110 mix A <INS>,<DEL> SVLEN=500,-3
SV
} > "$RS/sv.vcf"
for c in "550-560|del dup inv cnv both multi" "108-110|del dup inv cnv both neg multi mix" \
         "599-600|del dup inv cnv both multi" "600-601|dup inv cnv both multi" "112-113|del dup inv cnv both multi mix"; do
    IFS='|' read -r w want <<<"$c"
    assert_eq_file_inline "region_scan_svlen [$w]" \
        "$("$VV" --tsv --no-header -r "chr1:$w" "$RS/sv.vcf" 2>/dev/null | cut -f3 | tr '\n' ' ' | sed 's/ $//')" "$want"
done

# Compression is told from the first bytes, not from the name.
for f in tiny.vcf tiny.bed; do
    cp "$DATA/$f.gz" "$RS/packed.${f##*.}"
    assert_eq_file_inline "compressed_without_suffix [$f]" \
        "$("$VV" --tsv "$RS/packed.${f##*.}" 2>&1)" "$("$VV" --tsv "$DATA/$f")"
done

# ENCODE names under every compression suffix.
printf 'chr1\t10\t20\tp1\t5\t.\t1.5\t2.5\t3.5\t4\n' > "$RS/p.narrowPeak"
bzip2 -kc "$RS/p.narrowPeak" > "$RS/p.narrowPeak.bz2" 2>/dev/null
gzip -c "$RS/p.narrowPeak" > "$RS/p.narrowPeak.bgz"
for f in p.narrowPeak p.narrowPeak.bgz p.narrowPeak.bz2; do
    [ -s "$RS/$f" ] || continue
    assert_contains "narrowpeak_names [$f]" "$("$VV" --list-columns "$RS/$f" 2>&1)" "signalValue"
done

# Column types that the first 16 MiB do not show: a chromosome X after 1 ... 22
# in a .bim, a real number after whole ones in a .wig (not int64), and a BED
# score, which prints as it is written (300000 came out as 3e+05).
awk 'BEGIN { for (i = 0; i < 700000; i++) printf "%d\trs%d\t0\t%d\tA\tG\n", i / 32000 + 1, i, i + 1
             printf "X\trsX\t0.5\t9\tA\tG\n" }' > "$RS/late.bim"
assert_eq_file_inline "plink_late_x" "$("$VV" --csv --no-header --filter 'CHROM == "X"' "$RS/late.bim" 2>&1)" "X,rsX,0.5,9,A,G"
awk 'BEGIN { print "fixedStep chrom=chr1 start=1 step=1"
             for (i = 0; i < 900000; i++) print 12
             print 1.5 }' > "$RS/late.wig"
assert_eq_file_inline "wig_late_real" "$("$VV" --count --filter 'value == 1.5' "$RS/late.wig" 2>&1)" "1"
awk 'BEGIN { for (i = 0; i < 700000; i++) printf "chr1\t%d\t%d\tn%d\t300000\t+\n", i, i + 1, i }' > "$RS/late.bed"
assert_eq_file_inline "bed_large_score_text" "$("$VV" --tsv --no-header -n 1 "$RS/late.bed" 2>&1 | cut -f5)" "300000"
rm -f "$RS"/late.*

# bigBed / bigWig — autoSql expansion + range queries.
if [ -f "$DATA/tiny.bb" ]; then
    BB_TSV=$("$VV" --tsv --no-header "$DATA/tiny.bb" | wc -l | tr -d ' ')
    assert_eq_file_inline "bigbed_tsv_returns_five_rows" "$BB_TSV" "5"
    BB_SCHEMA=$("$VV" --schema "$DATA/tiny.bb")
    assert_contains "bigbed_autosql_expanded_signalValue" "$BB_SCHEMA" "signalValue"
    assert_contains "bigbed_autosql_expanded_pValue"      "$BB_SCHEMA" "pValue"
    BB_REGION=$("$VV" --tsv --no-header -r chr1:300-1100 "$DATA/tiny.bb" | wc -l | tr -d ' ')
    assert_eq_file_inline "bigbed_region_returns_two_rows" "$BB_REGION" "2"
    BB_FILTER=$("$VV" --tsv --no-header --filter 'signalValue > 10' "$DATA/tiny.bb" | wc -l | tr -d ' ')
    assert_eq_file_inline "bigbed_filter_by_signalValue" "$BB_FILTER" "2"
fi
if [ -f "$DATA/tiny.bw" ]; then
    BW_TSV=$("$VV" --tsv --no-header "$DATA/tiny.bw" | wc -l | tr -d ' ')
    assert_eq_file_inline "bigwig_tsv_returns_five_rows" "$BW_TSV" "5"
    BW_REGION=$("$VV" --tsv --no-header -r chr1:300-1100 "$DATA/tiny.bw" | wc -l | tr -d ' ')
    assert_eq_file_inline "bigwig_region_returns_two_rows" "$BW_REGION" "2"
    # --bins N: mean / min / max / coverage per bin (bwStats), N bins per
    # -r window or per chromosome; min / max stay float32 as stored.
    assert_eq_file_inline "bigwig_bins_window" "$("$VV" --bins 2 -r chr1:0-1000 --tsv "$DATA/tiny.bw" 2>&1)" \
        "$(printf 'chrom\tstart\tend\tmean\tmin\tmax\tcoverage\nchr1\t0\t500\t0.5\t0.5\t0.5\t0.2\nchr1\t500\t1000\t0.699999988079071\t0.7\t0.7\t0.6')"
    assert_eq_file_inline "bigwig_bins_per_chrom" "$("$VV" --bins 4 --count "$DATA/tiny.bw")" "8"
    assert_eq_file_inline "bigwig_bins_empty_is_null" \
        "$("$VV" --bins 4 --tsv --no-header "$DATA/tiny.bw" | sed -n 2p)" "$(printf 'chr1\t12500\t25000\t\t\t\t')"
    assert_eq_file_inline "bigwig_bins_filter" "$("$VV" --bins 4 --filter 'coverage > 0' --count "$DATA/tiny.bw")" "2"
    assert_exit_code "bigwig_bins_not_bigwig" 1 "$VV" --bins 3 "$DATA/tiny.bed"
    assert_exit_code "bigwig_bins_bad_count" 2 "$VV" --bins 0 "$DATA/tiny.bw"
fi

# Batch-boundary resume: a single chromosome holding more than BATCH_SIZE
# (32768) intervals must be read in full. BigSource advanced its window cursor
# before copying and capped each window at 32768, so every interval past the
# batch boundary was silently discarded — a 40000-interval file reported 32768
# rows, exit 0. A per-window resume cursor now drains the whole window across
# batches. pyBigWig writes the fixture on the fly (too large to commit).
if require "bigwig batch resume" python3 && python3 -c "import pyBigWig" 2>/dev/null; then
    BW_BIG="$TMP/manyint.bw"
    python3 - "$BW_BIG" <<'PY'
import sys, pyBigWig
n = 40000  # > BATCH_SIZE (32768), one chromosome, one query window
bw = pyBigWig.open(sys.argv[1], "w")
bw.addHeader([("chr1", n * 10 + 10)])
bw.addEntries(["chr1"] * n, list(range(0, n * 10, 10)),
              ends=list(range(10, n * 10 + 10, 10)),
              values=[float(i) for i in range(n)])
bw.close()
PY
    BW_BIG_N=$("$VV" --count "$BW_BIG")
    assert_eq_file_inline "bigwig_batch_resume_full_count" "$BW_BIG_N" "40000"
    # The final interval (value 39999) lives past the batch boundary, so this
    # proves the resumed rows carry the right payload, not just the right count.
    BW_BIG_LAST=$("$VV" --tsv --no-header "$BW_BIG" | tail -1 | awk -F'\t' '{print $4}')
    assert_eq_file_inline "bigwig_batch_resume_last_value" "$BW_BIG_LAST" "39999"
    # One data block per iterator step: the window is read in many steps,
    # and steps and batches end at different rows.
    assert_eq_file_inline "bigwig_iterator_steps_big" \
        "$(VV_BIG_BLOCKS=1 "$VV" --tsv "$BW_BIG" | md5sum)" "$("$VV" --tsv "$BW_BIG" | md5sum)"
fi
# The same records whatever the number of blocks per iterator step.
# A value below the smallest float is 0 (it used to crash), and UCSC's
# `uint reserved` colour is text.
if [ -f "$DATA/tiny.color.bb" ]; then
    assert_eq_file_inline "bigbed_underflow_and_colour" \
        "$("$VV" --tsv --no-header --select reserved,pValue,qValue "$DATA/tiny.color.bb" | tr '\t\n' '|;')" \
        "255,0,0|0.5|0.1;0,0,255|0|0;0|inf|nan;"
fi
for F in tiny.bw tiny.bb; do
    [ -f "$DATA/$F" ] || continue
    for R in "" "-r chr1:300-1100"; do
        # shellcheck disable=SC2086
        assert_eq_file_inline "big_iterator_steps_${F}${R:+_region}" \
            "$(VV_BIG_BLOCKS=1 "$VV" --tsv $R "$DATA/$F")" "$("$VV" --tsv $R "$DATA/$F")"
    done
done

# Hostile bigWig: the chromosome B-tree names a chromId outside the itemCount
# the file itself declares. libBigWig used it directly as the subscript for
# writes into cl->len and cl->chrom, both sized to itemCount, so opening the
# file corrupted the heap — glibc aborted (exit 134) before anything was
# printed. Must be a clean refusal, exit 1, no abort.
if [ -f "$DATA/tiny.oobchrom.bw" ]; then
    assert_exit_code "bigwig_oob_chromid_rejected" 1 \
        "$VV" --tsv --no-header "$DATA/tiny.oobchrom.bw"
    OOB_ERR=$("$VV" --tsv --no-header "$DATA/tiny.oobchrom.bw" 2>&1 || true)
    assert_contains "bigwig_oob_chromid_message" "$OOB_ERR" "as bigWig/bigBed"
fi

# Hostile bigWig: a data block header declares nItems=65535 while the block holds
# only four intervals. The decode loop trusted nItems and read 24 + 65535*12
# bytes past a 72-byte block — an out-of-bounds heap read (glibc/ASan abort). It
# now bounds every record to the decompressed block, reading the four real
# intervals and stopping, so the file reads cleanly with the true count.
if [ -f "$DATA/tiny.badnitems.bw" ]; then
    assert_exit_code "bigwig_bad_nitems_no_overread" 0 \
        "$VV" --count "$DATA/tiny.badnitems.bw"
    BADN=$("$VV" --count "$DATA/tiny.badnitems.bw")
    assert_eq_file_inline "bigwig_bad_nitems_reads_real_count" "$BADN" "4"
fi

# Hostile bigBed: the final entry's name string has no NUL terminator inside the
# data block, so strlen ran off the end (out-of-bounds heap read, ASan abort).
# The reader now bounds the string to the block with memchr and stops at the
# unterminated entry, emitting the two well-formed entries before it.
if [ -f "$DATA/tiny.unterminated.bb" ]; then
    assert_exit_code "bigbed_unterminated_no_overread" 0 \
        "$VV" --count "$DATA/tiny.unterminated.bb"
    UNTERM=$("$VV" --count "$DATA/tiny.unterminated.bb")
    assert_eq_file_inline "bigbed_unterminated_reads_valid_prefix" "$UNTERM" "2"
fi

# Smart list/map truncation: when a column is too narrow for the full
# value, the old code dropped to "[first, …]" after the first comma.
# The new code walks every top-level comma and picks the largest prefix
# that fits. tiny.parquet's Tags column has a row with two 2-letter and
# one 8-letter element; at width 14 the whole "[promoter, TF]" fits.
NARROW=$("$VV" -w 14 --no-interactive --no-index --color=never -n 6 "$DATA/tiny.parquet")
assert_contains "trunc_lists_fit_multiple_elements" "$NARROW" "[promoter, TF]"
# UTF-8-safe truncation: truncate() must cut on a codepoint boundary, not
# mid-byte. "é" is 2 bytes; at a narrow width the byte-based fallback used to
# split the trailing 'é' and emit invalid UTF-8. The truncated cell (and the
# whole table, which is full of multibyte box-drawing) must round-trip iconv.
UTF8TSV="$TMP/utf8trunc.tsv"
printf 'v\nééééééééé\n' > "$UTF8TSV"
UTF8_OUT=$("$VV" --no-interactive --color=never -w 6 "$UTF8TSV" 2>&1)
if require "utf8 truncation" iconv; then
    if printf '%s' "$UTF8_OUT" | iconv -f UTF-8 -t UTF-8 >/dev/null 2>&1; then
        PASS=$((PASS+1)); echo "  ok    truncate_utf8_codepoint_boundary"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  truncate_utf8_codepoint_boundary (invalid UTF-8)"
    fi
fi
# The kept prefix is whole codepoints + ellipsis (5×'é' then '…' at width 6).
assert_contains "truncate_utf8_keeps_whole_codepoints" "$UTF8_OUT" "ééééé…"
rm -f "$UTF8TSV"

# A cell whose data genuinely ends in "…" (well under the max column width) must
# not have that ellipsis dimmed as a truncation marker. With colour on, the
# marker-dim path emits a colour reset + the dim colour right before the "…", so
# a dimmed ellipsis is not contiguous with the text before it — a genuine one
# is. (Goldens run --color=never, so this needs an explicit colour check.)
ELLF="$TMP/ellipsis.csv"
printf 'name,note\nfile1,Loading…\n' > "$ELLF"
assert_contains "trailing_ellipsis_not_dimmed" \
    "$("$VV" -n 2 --color=always "$ELLF" 2>&1)" "Loading…"
# A real truncation still dims its marker: the body and the "…" are separated by
# the reset+dim escape, so the truncated text is not contiguous with the "…".
LONGF="$TMP/longtrunc.csv"
printf 'name,long\nr,%s\n' "$(printf 'x%.0s' $(seq 1 60))" > "$LONGF"
refute_contains "truncation_marker_still_dimmed" \
    "$("$VV" -n 2 --color=always "$LONGF" 2>&1)" "xxx…"
# A wide-character (CJK) truncation lands one column short of the cap, so the
# dim threshold must still catch it: its marker is separated from the text.
CJKF="$TMP/cjktrunc.csv"
python3 -c "print('name,txt'); print('r,' + '中'*40)" > "$CJKF"
refute_contains "truncation_marker_dimmed_wide_char" \
    "$("$VV" -n 2 --color=always "$CJKF" 2>&1)" "中…"
rm -f "$ELLF" "$LONGF" "$CJKF"
# A datum ending in "…" that fills the column width exactly (-w 9) is not a
# truncation either: only a value truncate() shortened has its marker dimmed.
FULLF="$TMP/ellipsis_full.tsv"
printf 'a\tb\nabcdefghij\tabcdefgh…\n' > "$FULLF"
FULL_OUT=$("$VV" -n 2 -w 9 --color=always --no-interactive "$FULLF" 2>&1)
assert_contains "trailing_ellipsis_at_width_not_dimmed" "$FULL_OUT" "abcdefgh… "
# ...while column a, cut to the same text, keeps its dimmed marker: one
# contiguous "abcdefgh…" (column b), not two.
assert_eq_file_inline "truncation_marker_at_width_dimmed" \
    "$(printf '%s\n' "$FULL_OUT" | grep -o 'abcdefgh…' | wc -l | tr -d ' ')" "1"
rm -f "$FULLF"
# display_width must count terminal columns (wide CJK / Hangul = 2 cols), not
# codepoints, so a table mixing wide and narrow cells stays aligned. Render one
# and confirm every box-drawing line has the same display width — computed
# independently via python's unicodedata.east_asian_width. (pysam not needed.)
if command -v python3 >/dev/null 2>&1; then
    CJKTSV="$TMP/cjk.tsv"
    printf 'name\tval\n日本語\t1\nAB\t2\n한국어\t3\n' > "$CJKTSV"
    CJK_OUT=$("$VV" --no-interactive --color=never --no-index "$CJKTSV" 2>&1)
    if printf '%s' "$CJK_OUT" | python3 -c '
import sys, unicodedata
def dw(s):
    w = 0
    for ch in s:
        if unicodedata.combining(ch): continue
        w += 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
    return w
box = set("╭─┬╮│├┼┤╰┴╯")
widths = set(dw(l) for l in sys.stdin.read().splitlines()
             if any(c in box for c in l))
sys.exit(0 if len(widths) == 1 else 1)
'; then
        PASS=$((PASS+1)); echo "  ok    table_aligned_with_wide_chars"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  table_aligned_with_wide_chars (misaligned)"
    fi
    rm -f "$CJKTSV"
fi
# 2bit — UCSC sequence-index reader.
if [ -f "$DATA/tiny.2bit" ]; then
    TBT_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.2bit" | wc -l | tr -d ' ')
    assert_eq_file_inline "twobit_returns_three_sequences" "$TBT_ROWS" "3"
    TBT_LEN=$("$VV" --tsv --no-header --select length "$DATA/tiny.2bit" | paste -sd, -)
    assert_eq_file_inline "twobit_lengths_match"             "$TBT_LEN" "20,27,12"
    TBT_NB=$("$VV" --tsv --no-header --select n_blocks "$DATA/tiny.2bit" | paste -sd, -)
    assert_eq_file_inline "twobit_n_block_counts"            "$TBT_NB"  "0,1,0"
    TBT_FOOTER=$("$VV" --schema "$DATA/tiny.2bit" 2>&1)
    assert_contains      "twobit_footer_shows_format"        "$TBT_FOOTER" "Format: 2bit"
fi
# Malformed 2bit: a header declaring 0xFFFFFFFF sequences over a 16-byte file
# must be rejected before the index reserve (which would request ~170 GB and
# abort on systems without memory overcommit), not after a generic truncation.
if [ -f "$DATA/tiny.malformed.2bit" ]; then
    TBT_BAD=$("$VV" --schema "$DATA/tiny.malformed.2bit" 2>&1 || true)
    assert_contains "twobit_malformed_seqcount_rejected" "$TBT_BAD" "exceeds the size"
fi
# --tsv must keep MaxEndSoFar; table must not show it.
TSV_OUT=$("$VV" --tsv --no-header "$DATA/tiny.lociss")
assert_contains "lociss_tsv_keeps_maxendsofar"  "$TSV_OUT"  "1800"

# --validate on a well-formed LociSSD passes.
"$VV" --validate "$DATA/tiny.lociss" > "$TMP/validate.ok" 2>&1
if [ $? -eq 0 ] && grep -q "0 failed" "$TMP/validate.ok"; then
    PASS=$((PASS + 1)); echo "  ok    validate_passes_on_tiny_lociss"
else
    FAIL=$((FAIL + 1)); echo "  FAIL  validate_passes_on_tiny_lociss"
fi
# --validate on a non-LociSSD Parquet fails with a clear message.
"$VV" --validate "$DATA/tiny.parquet" > "$TMP/validate.bad" 2>&1
if [ $? -ne 0 ] && grep -q "not a LociSSD file" "$TMP/validate.bad"; then
    PASS=$((PASS + 1)); echo "  ok    validate_rejects_non_lociss_parquet"
else
    FAIL=$((FAIL + 1)); echo "  FAIL  validate_rejects_non_lociss_parquet"
fi
# --validate on a LociSSD with a null coordinate must report it, not abort. All
# schema checks pass (columns are the right types), then the per-row scan reads
# the coordinate via std::stoll — a null rendered as the null symbol used to
# throw and abort (exit 134). It must now be a clean failure with a message.
if [ -f "$DATA/tiny.badcoord.lociss" ]; then
    assert_exit_code "validate_null_coord_no_abort" 1 \
        "$VV" --validate "$DATA/tiny.badcoord.lociss"
    BADCOORD=$("$VV" --validate "$DATA/tiny.badcoord.lociss" 2>&1 || true)
    assert_contains "validate_null_coord_reported" "$BADCOORD" "null or non-integer coordinate"
fi
TABLE_OUT=$("$VV" --no-interactive --no-index --color=never "$DATA/tiny.lociss" 2>&1)
if printf '%s' "$TABLE_OUT" | grep -q "^| MaxEndSoFar "; then
    FAIL=$((FAIL + 1))
    echo "  FAIL  lociss_table_omits_maxendsofar (column header leaked into view)"
else
    PASS=$((PASS + 1))
    echo "  ok    lociss_table_omits_maxendsofar"
fi

echo
echo "── Tabix range queries ───────────────────────────────────"
run_case bed_region   --tsv --no-header -r 'chr1:5000-15000' "$DATA/tiny.bed.gz"
run_case bed_region_multi --tsv --no-header -r 'chr1:1000-3000,chr2:6000-9000' "$DATA/tiny.bed.gz"
run_case vcf_region   --tsv --no-header -r 'chr1:200-2000' "$DATA/tiny.vcf.gz"

echo
echo "── ASCII table mode ──────────────────────────────────────"
run_case parquet_table --no-interactive --no-index --color=never -n 5 "$DATA/tiny.parquet"
run_case bed_table     --no-interactive --no-index --color=never "$DATA/tiny.bed"
# Nested cells far wider than the column are formatted only as far as the
# column shows (cell_text_for_width). The goldens were written by vv 1.37.0,
# which formatted every element and then cut, so they pin the same output.
run_case vectors_table       --no-interactive --color=never "$DATA/tiny.vectors.arrow"
run_case vectors_table_w10   --no-interactive --color=never -w 10 "$DATA/tiny.vectors.arrow"
run_case vectors_table_ascii --no-interactive --color=never --box ascii -w 24 "$DATA/tiny.vectors.arrow"
COLUMNS=150 "$VV" --vertical --color=never -w 40 "$DATA/tiny.vectors.arrow" \
    > "$TMP/vectors_vertical.out" 2>&1
if [ -f "$GOLDEN/vectors_vertical.expected" ]; then
    assert_eq_file "vectors_vertical" "$TMP/vectors_vertical.out" "$GOLDEN/vectors_vertical.expected"
else
    missing_golden "vectors_vertical" "$TMP/vectors_vertical.out"
fi
# VV_TRUNCATE_CHECK=1 also truncates the full text and aborts on a difference.
VEC_BAD=""
for w in 2 3 4 5 6 8 11 16 23 32 45 64 128; do
    VV_TRUNCATE_CHECK=1 "$VV" --no-interactive --color=never -w "$w" "$DATA/tiny.vectors.arrow" \
        > /dev/null 2>"$TMP/vec_check.err" || VEC_BAD="$VEC_BAD w=$w:$(head -c 200 "$TMP/vec_check.err")"
done
assert_eq_file_inline "vectors_truncate_check" "$VEC_BAD" ""

echo
echo "── Vertical-head mode ───────────────────────────────────"
COLUMNS=150 "$VV" --vertical --color=never -n 3 "$DATA/tiny.parquet" \
    > "$TMP/parquet_vertical.out" 2>&1
if [ -f "$GOLDEN/parquet_vertical.expected" ]; then
    assert_eq_file "parquet_vertical" "$TMP/parquet_vertical.out" "$GOLDEN/parquet_vertical.expected"
else
    missing_golden "parquet_vertical" "$TMP/parquet_vertical.out"
fi

echo
echo "── Parquet output ──────────────────────────────────────"
"$VV" --parquet "$TMP/out.parquet" "$DATA/tiny.tsv" > /dev/null
"$VV" --tsv --no-header "$TMP/out.parquet" > "$TMP/out.parquet.tsv"
assert_eq_file "parquet_write_roundtrip" "$TMP/out.parquet.tsv" "$GOLDEN/tsv_tsv.expected"
"$VV" --parquet "$TMP/out_snappy.parquet" --compression snappy "$DATA/tiny.tsv" > /dev/null
assert_exit_zero "parquet_write_snappy" test -s "$TMP/out_snappy.parquet"
BAD=$("$VV" --parquet "$TMP/x.parquet" --compression rar "$DATA/tiny.tsv" 2>&1 || true)
assert_contains "parquet_bad_codec" "$BAD" "Unknown --compression"

# --parquet - : write Parquet to stdout via a temp spool.
"$VV" --parquet - "$DATA/tiny.tsv" > "$TMP/parquet_stdout.parquet" 2>/dev/null
"$VV" --tsv --no-header "$TMP/parquet_stdout.parquet" > "$TMP/parquet_stdout.tsv"
assert_eq_file "parquet_stdout_roundtrip" "$TMP/parquet_stdout.tsv" "$GOLDEN/tsv_tsv.expected"
"$VV" --parquet "$TMP/parquet_disk.parquet" "$DATA/tiny.tsv" > /dev/null
cmp -s "$TMP/parquet_stdout.parquet" "$TMP/parquet_disk.parquet"
if [ $? -eq 0 ]; then
    PASS=$((PASS+1)); echo "  ok    parquet_stdout_bit_identical_to_disk"
else
    FAIL=$((FAIL+1)); echo "  FAIL  parquet_stdout_bit_identical_to_disk"
fi

# ── Arrow IPC / Feather output ──────────────────────────────────────────────
# Write an Arrow IPC file (Feather v2), read it back, round-trip via --tsv.
"$VV" --arrow "$TMP/out.arrow" "$DATA/tiny.tsv" > /dev/null
assert_contains "arrow_magic" "$(head -c 6 "$TMP/out.arrow")" "ARROW1"
"$VV" --tsv --no-header "$TMP/out.arrow" > "$TMP/out.arrow.tsv"
assert_eq_file "arrow_write_roundtrip" "$TMP/out.arrow.tsv" "$GOLDEN/tsv_tsv.expected"
# --feather is an alias; --compression lz4/none accepted, snappy rejected.
"$VV" --feather "$TMP/out.feather" --compression none "$DATA/tiny.tsv" > /dev/null
assert_exit_zero "feather_alias_write" test -s "$TMP/out.feather"
"$VV" --arrow "$TMP/lz4.arrow" --compression lz4 "$DATA/tiny.tsv" > /dev/null
assert_exit_zero "arrow_lz4" test -s "$TMP/lz4.arrow"
ABAD=$("$VV" --arrow "$TMP/x.arrow" --compression snappy "$DATA/tiny.tsv" 2>&1 || true)
assert_contains "arrow_bad_codec" "$ABAD" "supports --compression zstd, lz4, or none"
# --arrow - : stdout, and --select projects columns.
"$VV" --arrow - --select Chr,Start "$DATA/tiny.parquet" > "$TMP/sel.arrow" 2>/dev/null
assert_eq_file_inline "arrow_stdout_select_cols" \
    "$("$VV" --schema "$TMP/sel.arrow" 2>&1 | awk 'seen&&!NF{exit} /^---/{seen=1;next} seen{print $1}' | tr '\n' ',')" "Chr,Start,"
# pyarrow reads what vv wrote (cross-tool interop), if available.
if require "feather interop" python3 && python3 -c "import pyarrow.feather" 2>/dev/null; then
    PA=$(python3 -c "import pyarrow.feather as f; t=f.read_table('$TMP/out.arrow'); print(t.num_rows)")
    assert_eq_file_inline "arrow_pyarrow_reads" "$PA" "$("$VV" --count "$DATA/tiny.tsv")"
fi

# Feather: V2 is an Arrow IPC file read lazily, batch by batch; V1 ("FEA1")
# goes through Arrow's feather::Reader. Both hold tiny.parquet's rows (V1
# without the list column), and the footer names the version.
if [ -f "$DATA/tiny.feather" ] && [ -f "$DATA/tiny.v1.feather" ]; then
    assert_eq_file_inline "feather_v2_matches_parquet" "$("$VV" --tsv --no-header "$DATA/tiny.feather")" \
        "$("$VV" --tsv --no-header "$DATA/tiny.parquet")"
    assert_eq_file_inline "feather_v1_matches_parquet" "$("$VV" --tsv --no-header "$DATA/tiny.v1.feather")" \
        "$("$VV" --tsv --no-header --select Chr,Start,End,Score "$DATA/tiny.parquet")"
    assert_contains "feather_v2_footer" "$("$VV" -n 1 --no-interactive "$DATA/tiny.feather")" "Format: Feather v2"
    assert_contains "feather_v1_footer" "$("$VV" -n 1 --no-interactive "$DATA/tiny.v1.feather")" "Format: Feather v1"
fi

# The Arrow IPC stream format (.arrows: no footer, read front to back) was
# refused as a binary file. It streams like the text readers — also from stdin
# or a pipe, with no temporary copy — and a stream saved as .arrow is
# recognised by its 0xFFFFFFFF marker. tiny.arrows holds tiny.parquet's rows.
ARS="$DATA/tiny.arrows"
if [ -f "$ARS" ]; then
    assert_eq_file_inline "arrows_matches_parquet" "$("$VV" --tsv --no-header "$ARS")" \
        "$("$VV" --tsv --no-header "$DATA/tiny.parquet")"
    cp "$ARS" "$TMP/stream.arrow"
    cp "$ARS" "$TMP/stream_noext"
    assert_eq_file_inline "arrows_saved_as_arrow" "$("$VV" --count "$TMP/stream.arrow")" "20"
    assert_eq_file_inline "arrows_no_extension"   "$("$VV" --count "$TMP/stream_noext")" "20"
    # Process substitution hands a native vv.exe a /dev/fd path: not on Windows.
    [ -z "$WINDOWS" ] && assert_eq_file_inline "arrows_procsub" "$("$VV" --count <(cat "$ARS"))" "20"
    assert_eq_file_inline "arrows_stdin"          "$("$VV" --count - < "$ARS" 2>&1)" "20"
    assert_eq_file_inline "arrows_tail"  "$("$VV" --tsv --no-header --tail 1 --select Score "$ARS")" "0.95"
    assert_eq_file_inline "arrows_sort"  "$("$VV" --tsv --no-header -n 1 --sort Score:desc --select Score "$ARS")" "0.95"
    if command -v python3 >/dev/null 2>&1; then
        assert_eq_file_inline "arrows_schema_json" "$("$VV" --schema --json "$ARS" | python3 -c '
import json, sys; d = json.load(sys.stdin); print(d["format"], d["rows"], len(d["columns"]))')" \
            "Arrow IPC stream None 5"
    fi
    head -c 2000 "$ARS" > "$TMP/trunc.arrows"
    assert_exit_code "arrows_truncated_exit1" 1 "$VV" --count "$TMP/trunc.arrows"
    rm -f "$TMP/stream.arrow" "$TMP/stream_noext" "$TMP/trunc.arrows"
fi

echo
echo '── Stdin (-) ──────────────────────────────────────────'
"$VV" --tsv --no-header - < "$DATA/tiny.tsv" > "$TMP/stdin_tsv.out"
assert_eq_file "stdin_tsv_matches_file" "$TMP/stdin_tsv.out" "$GOLDEN/tsv_tsv.expected"
gzip -c "$DATA/tiny.tsv" | "$VV" --tsv --no-header - > "$TMP/stdin_gz.out"
assert_eq_file "stdin_tsv_gz_matches_file" "$TMP/stdin_gz.out" "$GOLDEN/tsv_tsv.expected"
# Genomics text on stdin is read as its file reader would read it — FASTA /
# FASTQ (copied to a temporary file for the sequence reader), SAM, VCF and GFF
# — instead of as TSV (a FASTQ became four-line text rows, a VCF lost its
# header handling). Plain and gzipped.
STX="$TMP/stdin_text"; mkdir -p "$STX"
printf '@HD\tVN:1.6\n@SQ\tSN:chr1\tLN:1000\nr1\t0\tchr1\t10\t60\t4M\t*\t0\t0\tACGT\tIIII\nr2\t16\tchr1\t20\t60\t4M\t*\t0\t0\tTTTT\tIIII\n' > "$STX/a.sam"
printf '##gff-version 3\nchr1\tsrc\tgene\t1\t100\t.\t+\t.\tID=g1\nchr1\tsrc\tgene\t200\t300\t.\t-\t.\tID=g2\n' > "$STX/a.gff3"
for c in "$DATA/tiny.fq|3|name comment seq qual" "$DATA/tiny.fa|3|name comment seq" \
         "$DATA/tiny.vcf|4|CHROM POS ID REF ALT QUAL FILTER INFO" \
         "$STX/a.sam|2|QNAME FLAG RNAME POS" "$STX/a.gff3|2|seqname source feature start"; do
    IFS='|' read -r f n cols <<<"$c"
    b=$(basename "$f")
    assert_eq_file_inline "stdin_text_count [$b]" "$("$VV" --count - < "$f" 2>/dev/null)" "$n"
    assert_eq_file_inline "stdin_text_gz_count [$b]" "$(gzip -c "$f" | "$VV" --count - 2>/dev/null)" "$n"
    assert_contains "stdin_text_columns [$b]" "$("$VV" --list-columns - < "$f" 2>/dev/null | tr '\n' ' ')" "$cols"
done
# --text still shows it as lines.
assert_eq_file_inline "stdin_text_forced_lines" "$("$VV" --text --count - < "$DATA/tiny.fq")" "12"
rm -rf "$STX"

# Binary input on stdin or a pipe (process substitution) is copied to a
# temporary file and opened from there; text streams in. Both failed: stdin
# refused Parquet / Arrow / BAM ("requires a seekable file; ... use process
# substitution"), and process substitution failed for every format
# ("/dev/fd/63: lseek failed"). The counts must equal the file's.
SPOOL="$TMP/spool"; mkdir -p "$SPOOL"
for f in tiny.parquet tiny.arrow tiny.orc tiny.bam tiny.bcf tiny.vcf.gz tiny.bed.gz \
         tiny.sqlite tiny.h5ad tiny.npz tiny.xlsx tiny.ods tiny.bw tiny.2bit tiny.lociss \
         tiny.tsv tiny.csv; do
    [ -f "$DATA/$f" ] && [ -z "$WINDOWS" ] || continue   # no /dev/fd paths on Windows
    want=$("$VV" --count "$DATA/$f" 2>/dev/null)
    assert_eq_file_inline "pipe_count [$f]" \
        "$(TMPDIR="$SPOOL" "$VV" --count <(cat "$DATA/$f") 2>/dev/null)" "$want"
done
assert_eq_file_inline "stdin_parquet_count" \
    "$(TMPDIR="$SPOOL" "$VV" --count - < "$DATA/tiny.parquet" 2>/dev/null)" "20"
assert_contains "pipe_copy_note" \
    "$(TMPDIR="$SPOOL" "$VV" --count - < "$DATA/tiny.parquet" 2>&1 >/dev/null)" \
    "binary input needs random access; copied it to $SPOOL/vv-pipe-"
assert_eq_file_inline "pipe_temp_files_removed" "$(ls "$SPOOL" | wc -l | tr -d ' ')" "0"
# Killed mid-copy (a FIFO that stalls after 100 bytes), the temporary file is
# removed too. (POSIX FIFOs and signals: not on Windows.)
if [ -z "$WINDOWS" ]; then
mkfifo "$TMP/stall.fifo"
( head -c 100 "$DATA/tiny.parquet"; sleep 5 ) > "$TMP/stall.fifo" &
STALL=$!
TMPDIR="$SPOOL" "$VV" --count "$TMP/stall.fifo" >/dev/null 2>&1 &
VVPID=$!
sleep 1.5
assert_eq_file_inline "pipe_temp_file_while_copying" "$(ls "$SPOOL" | wc -l | tr -d ' ')" "1"
kill -TERM "$VVPID" 2>/dev/null; wait "$VVPID" 2>/dev/null
assert_eq_file_inline "pipe_temp_file_removed_on_sigterm" "$(ls "$SPOOL" | wc -l | tr -d ' ')" "0"
kill "$STALL" 2>/dev/null; wait "$STALL" 2>/dev/null
rm -f "$TMP/stall.fifo"
fi

echo
echo '── zstd (.zst) auto-decompression ─────────────────────'
# The delimited-text and plain-text readers accept a zstandard wrapper on top
# of any format they already read, detected by content: from the file suffix
# for DelimitedSource, from the leading magic bytes for text and for stdin.
# Range queries need bgzip + tabix and so stay gzip-only; only whole-file reads
# are exercised here. Each .zst read must reproduce its uncompressed read byte
# for byte.
if require "zstd roundtrip" zstd; then
    for base in tiny.tsv tiny.csv tiny.bed; do
        zstd -qf "$DATA/$base" -o "$TMP/$base.zst"
        "$VV" --tsv --no-header "$DATA/$base"   > "$TMP/${base}.plain.out" 2>&1
        "$VV" --tsv --no-header "$TMP/$base.zst" > "$TMP/${base}.zst.out"   2>&1
        assert_eq_file "zst_matches_plain_${base}" "$TMP/${base}.zst.out" "$TMP/${base}.plain.out"
    done
    # stdin, no extension: the codec is chosen from the leading magic bytes.
    zstd -qc "$DATA/tiny.tsv" | "$VV" --tsv --no-header - > "$TMP/stdin_zst.out"
    assert_eq_file "stdin_tsv_zst_matches_file" "$TMP/stdin_zst.out" "$GOLDEN/tsv_tsv.expected"
fi

echo
echo '── MuData, FAST5, NetCDF-4 (HDF5 underneath) ──────────'
# MuData: a summary naming the modalities, the joint obs / var, then each
# modality's AnnData tabs prefixed "<name>:", its matrices labelled by its own
# obs / var.
assert_eq_file_inline "h5mu_tabs" "$("$VV" --list-tabs "$DATA/tiny.h5mu" | tr '\n' ' ')" \
    "summary obs var prot:summary prot:X prot:obs prot:var rna:summary rna:X rna:obs rna:var "
assert_contains "h5mu_summary_modalities" "$("$VV" --tab summary --tsv "$DATA/tiny.h5mu")" "$(printf 'modalities\tprot, rna')"
assert_eq_file_inline "h5mu_modality_labels" "$("$VV" --tab 'prot:X' --tsv "$DATA/tiny.h5mu" | head -2)" \
    "$(printf 'obs\tCD3\tCD19\nc0\t5\t0')"
assert_eq_file_inline "h5mu_joint_obs" "$("$VV" --tab obs --tsv "$DATA/tiny.h5mu" | head -2)" \
    "$(printf '_index\tsample\nc0\ts1')"
assert_contains "fast5_is_hdf5" "$("$VV" --list-tabs "$DATA/tiny.fast5")" "/read_0001/signal"
assert_contains "nc4_is_hdf5" "$("$VV" --list-tabs "$DATA/tiny.nc4")" "/read_0001/signal"
printf 'CDF\001\000\000\000\000' > "$TMP/classic.nc"
assert_contains "netcdf3_refused" "$("$VV" "$TMP/classic.nc" 2>&1)" "NetCDF-3 (classic) is not supported"

echo
echo '── Zarr (.zarr / .zarr.zip) ───────────────────────────'
# generate.py rewrites AnnData / MuData fixtures with write_zarr (v2): every tab
# must match the .h5ad / .h5mu, zipped and unzipped to a directory (given with
# a trailing slash). The summary's storage rows (chunking, compression, bytes
# on disk) differ by design and are left out.
zarr_no_storage() {
    grep -v -e ' storage	' -e '/data	' -e '/indices	' -e '/indptr	' -e '^file size	' \
            -e ' row slice	' -e ' column slice	'
}
zarr_equiv() {   # zarr_equiv NAME H5 ZIP
    local name=$1 h=$2 z=$3 d="$TMP/$1.dir" ok=1 t
    [ -f "$z" ] || return 0
    rm -rf "$d"; mkdir -p "$d"; python3 -m zipfile -e "$z" "$d"
    [ "$("$VV" --list-tabs "$h")" = "$("$VV" --list-tabs "$z")" ] || ok=0
    [ "$("$VV" --list-tabs "$h")" = "$("$VV" --list-tabs "$d/")" ] || ok=0
    while IFS= read -r t; do
        a=$("$VV" --tab "$t" --tsv "$h" 2>&1 | zarr_no_storage)
        [ "$a" = "$("$VV" --tab "$t" --tsv "$z" 2>&1 | zarr_no_storage)" ] || { ok=0; echo "    differs: [$t] zip"; }
        [ "$a" = "$("$VV" --tab "$t" --tsv "$d/" 2>&1 | zarr_no_storage)" ] || { ok=0; echo "    differs: [$t] dir"; }
    done < <("$VV" --list-tabs "$h")
    assert_eq_file_inline "zarr_equiv_$name" "$ok" "1"
}
for n in tiny tiny.csc tiny.raw tiny.obsp tiny.nullstr tiny.uns tiny.cattypes tiny.sparselayer tiny.obsmdf; do
    zarr_equiv "$n" "$DATA/$n.h5ad" "$DATA/$n.zarr.zip"
done
zarr_equiv "mudata" "$DATA/tiny.h5mu" "$DATA/tiny.mudata.zarr.zip"
# The same as Zarr v3 (zarr.json; c/ chunk keys; bytes + zstd codecs).
for n in tiny tiny.csc tiny.raw tiny.obsp; do
    zarr_equiv "v3_$n" "$DATA/$n.h5ad" "$DATA/$n.v3.zarr.zip"
done
zarr_equiv "v3_mudata" "$DATA/tiny.h5mu" "$DATA/tiny.mudata.v3.zarr.zip"
if [ -d "$TMP/v3_tiny.dir" ]; then
    # A v3 store's zarr.json files are not a JSON dataset: a directory with
    # one at its root opens as the store whatever it is called.
    assert_eq_file_inline "zarr_v3_dir_not_dataset" "$("$VV" --list-tabs "$TMP/v3_tiny.dir" | head -2 | tr '\n' ' ')" "summary X "
fi
if [ -f "$DATA/tiny.csc.zarr.zip" ]; then
    # the whole-matrix paths: --matrix long and the full-matrix export
    assert_eq_file_inline "zarr_matrix_long" \
        "$("$VV" --matrix long --tab 'X (long)' --tsv "$DATA/tiny.csc.zarr.zip")" \
        "$("$VV" --matrix long --tab 'X (long)' --tsv "$DATA/tiny.csc.h5ad")"
    "$VV" --tab X --parquet "$TMP/zx.parquet" "$DATA/tiny.raw.zarr.zip"
    "$VV" --tab X --parquet "$TMP/hx.parquet" "$DATA/tiny.raw.h5ad"
    assert_eq_file_inline "zarr_matrix_export" "$("$VV" --tsv "$TMP/zx.parquet")" "$("$VV" --tsv "$TMP/hx.parquet")"
    assert_eq_file_inline "zarr_stdin" "$("$VV" --tab obs --tsv - < "$DATA/tiny.zarr.zip" 2>/dev/null)" \
        "$("$VV" --tab obs --tsv "$DATA/tiny.zarr.zip")"
    assert_contains "zarr_footer" "$("$VV" -n 3 --color=never "$DATA/tiny.csc.zarr.zip" 2>&1)" "Format: AnnData (summary)"
fi
if [ -f "$DATA/codecs.zarr.zip" ]; then
    # One array per codec / layout (values checked against zarr-python when the
    # golden was recorded): the hierarchy, then every array.
    {
        "$VV" --tsv "$DATA/codecs.zarr.zip"
        "$VV" --list-tabs "$DATA/codecs.zarr.zip" | tail -n +2 | while IFS= read -r t; do
            echo "## $t"; "$VV" --tab "$t" --tsv "$DATA/codecs.zarr.zip" 2>&1
        done
    } > "$TMP/zarr_codecs.out"
    if [ -f "$GOLDEN/zarr_codecs.expected" ]; then
        assert_eq_file "zarr_codecs" "$TMP/zarr_codecs.out" "$GOLDEN/zarr_codecs.expected"
    else
        missing_golden "zarr_codecs" "$TMP/zarr_codecs.out"
    fi
    # A corrupt chunk and an unknown codec: an error naming the array, exit 1.
    ZD="$TMP/codecs.zarr"; rm -rf "$ZD"; mkdir -p "$ZD"; python3 -m zipfile -e "$DATA/codecs.zarr.zip" "$ZD"
    printf 'garbage' > "$ZD/f8_blosc_lz4/0.0"
    assert_exit_code "zarr_corrupt_chunk_exit" 1 "$VV" --tab /f8_blosc_lz4 --tsv "$ZD"
    assert_contains "zarr_corrupt_chunk_msg" "$("$VV" --tab /f8_blosc_lz4 --tsv "$ZD" 2>&1)" "'/f8_blosc_lz4': chunk f8_blosc_lz4/0.0: blosc: corrupt header"
    sed -i.bak 's/"id": *"zstd"/"id": "fancy"/' "$ZD/i4_zstd_F/.zarray"
    assert_contains "zarr_unknown_codec" "$("$VV" --tab /i4_zstd_F --tsv "$ZD" 2>&1)" "unsupported compressor 'fancy'"
fi
if [ -f "$DATA/filters.zarr.zip" ]; then
    # One array per v2 filter (values checked against numcodecs when the golden
    # was made); the last one's is not known, and its name is in the error.
    {
        "$VV" --tsv "$DATA/filters.zarr.zip"
        "$VV" --list-tabs "$DATA/filters.zarr.zip" | tail -n +2 | while IFS= read -r t; do
            echo "## $t"; "$VV" --tab "$t" --tsv "$DATA/filters.zarr.zip" 2>/dev/null
        done
    } > "$TMP/zarr_filters.out"
    if [ -f "$GOLDEN/zarr_filters.expected" ]; then
        assert_eq_file "zarr_filters" "$TMP/zarr_filters.out" "$GOLDEN/zarr_filters.expected"
    else
        missing_golden "zarr_filters" "$TMP/zarr_filters.out"
    fi
    assert_exit_code "zarr_unknown_filter_exit" 1 "$VV" --tab /unknown_base64 --tsv "$DATA/filters.zarr.zip"
    assert_contains "zarr_unknown_filter" "$("$VV" --tab /unknown_base64 --tsv "$DATA/filters.zarr.zip" 2>&1)" \
        "'/unknown_base64': chunk unknown_base64/0: unsupported filter 'base64'"
    # The crc32 filter guards each chunk.
    ZF="$TMP/filters.zarr"; rm -rf "$ZF"; mkdir -p "$ZF"; python3 -m zipfile -e "$DATA/filters.zarr.zip" "$ZF"
    printf '\001' | dd of="$ZF/crc32/0" bs=1 seek=9 conv=notrunc 2>/dev/null
    assert_contains "zarr_filter_checksum" "$("$VV" --tab /crc32 --tsv "$ZF" 2>&1)" "crc32: checksum mismatch"
fi
if [ -f "$DATA/codecs.v3.zarr.zip" ]; then
    {
        "$VV" --tsv "$DATA/codecs.v3.zarr.zip"
        "$VV" --list-tabs "$DATA/codecs.v3.zarr.zip" | tail -n +2 | while IFS= read -r t; do
            echo "## $t"; "$VV" --tab "$t" --tsv "$DATA/codecs.v3.zarr.zip" 2>&1
        done
    } > "$TMP/zarr_codecs_v3.out"
    if [ -f "$GOLDEN/zarr_codecs_v3.expected" ]; then
        assert_eq_file "zarr_codecs_v3" "$TMP/zarr_codecs_v3.out" "$GOLDEN/zarr_codecs_v3.expected"
    else
        missing_golden "zarr_codecs_v3" "$TMP/zarr_codecs_v3.out"
    fi
    # crc32c guards each chunk: one flipped byte is an error, not wrong values.
    ZD3="$TMP/codecs3.zarr"; rm -rf "$ZD3"; mkdir -p "$ZD3"; python3 -m zipfile -e "$DATA/codecs.v3.zarr.zip" "$ZD3"
    python3 -c "import sys; p=sys.argv[1]; b=bytearray(open(p,'rb').read()); b[3]^=1; open(p,'wb').write(b)" "$ZD3/i8_crc32c/c/0"
    assert_contains "zarr_v3_crc32c_mismatch" "$("$VV" --tab /i8_crc32c --tsv "$ZD3" 2>&1)" "crc32c: checksum mismatch"
fi
if [ -f "$DATA/sharded.zarr.zip" ]; then
    # v3 sharding: inner chunks read through each shard's index (crc32c),
    # unstored shards and inner chunks as the fill value, an inner transpose,
    # the index at the start of a zstd-compressed shard.
    {
        "$VV" --tsv "$DATA/sharded.zarr.zip"
        "$VV" --list-tabs "$DATA/sharded.zarr.zip" | tail -n +2 | while IFS= read -r t; do
            echo "## $t"; "$VV" --tab "$t" --tsv "$DATA/sharded.zarr.zip" 2>&1
        done
    } > "$TMP/zarr_sharded.out"
    if [ -f "$GOLDEN/zarr_sharded.expected" ]; then
        assert_eq_file "zarr_sharded" "$TMP/zarr_sharded.out" "$GOLDEN/zarr_sharded.expected"
    else
        missing_golden "zarr_sharded" "$TMP/zarr_sharded.out"
    fi
    ZS="$TMP/sharded.zarr"; rm -rf "$ZS"; mkdir -p "$ZS"; python3 -m zipfile -e "$DATA/sharded.zarr.zip" "$ZS"
    assert_eq_file_inline "zarr_sharded_dir_same" "$("$VV" --tab /f8_shards_2d --tsv "$ZS")" \
        "$("$VV" --tab /f8_shards_2d --tsv "$DATA/sharded.zarr.zip")"
fi

echo '── DuckDB (.duckdb) ───────────────────────────────────'
# The database is made here with the duckdb Python module (a DuckDB file is
# at least a few hundred KB, so it is not committed). Without the module the
# block skips; without libduckdb in vv only the refusal is checked.
DDB="$TMP/t.duckdb"
if python3 - "$DDB" "$TMP" <<'PYEOF' 2>/dev/null
import sys, duckdb
db, tmp = sys.argv[1], sys.argv[2]
c = duckdb.connect(db)
c.execute("CREATE TYPE mood AS ENUM ('sad', 'ok', 'happy')")
c.execute("""CREATE TABLE samples (id INTEGER, name VARCHAR, score DOUBLE, price DECIMAL(10,2),
             day DATE, ok BOOLEAN, tags VARCHAR[], loc STRUCT(chrom VARCHAR, pos BIGINT), m mood)""")
c.execute("""INSERT INTO samples VALUES
  (1, 'alpha', 1.5, 12.34, '2024-01-02', true, ['x', 'y'], {'chrom': 'chr1', 'pos': 100}, 'happy'),
  (2, 'beta', NULL, 0.50, NULL, false, [], {'chrom': 'chr2', 'pos': 200}, 'sad'),
  (3, NULL, -2.25, NULL, '2024-03-04', NULL, NULL, NULL, NULL)""")
c.execute("CREATE TABLE big AS SELECT i AS n, i * 2 AS twice, 'r' || i AS label FROM range(200000) t(i)")
c.execute("CREATE VIEW happy AS SELECT id, name FROM samples WHERE m = 'happy'")
c.execute("CREATE SCHEMA lab; CREATE TABLE lab.runs (run VARCHAR, reads BIGINT)")
c.execute("INSERT INTO lab.runs VALUES ('r1', 1000), ('r2', 2000)")
open(tmp + "/outside.csv", "w").write("a,b\n1,2\n")
c.execute(f"CREATE VIEW leak AS SELECT * FROM read_csv('{tmp}/outside.csv')")
c.close()
PYEOF
then
    if "$VV" --list-tabs "$DDB" >/dev/null 2>&1; then
        assert_eq_file_inline "duckdb_tabs" "$("$VV" --list-tabs "$DDB" | tr '\n' ' ')" "big samples lab.runs happy leak "
        assert_eq_file_inline "duckdb_types" "$("$VV" --tab samples --tsv "$DDB")" \
            "$(printf 'id\tname\tscore\tprice\tday\tok\ttags\tloc\tm\n1\talpha\t1.5\t12.34\t2024-01-02\ttrue\t[x, y]\t{chrom: chr1, pos: 100}\thappy\n2\tbeta\t\t0.50\t\tfalse\t[]\t{chrom: chr2, pos: 200}\tsad\n3\t\t-2.25\t\t2024-03-04\t\t\t\t')"
        assert_contains "duckdb_enum_categorical" "$("$VV" --tab samples --schema --color=never "$DDB")" "category[string]"
        # 200k rows = four 65,536-row pages: count, the page boundary, the tail
        assert_eq_file_inline "duckdb_count" "$("$VV" --tab big --count "$DDB")" "200000"
        assert_eq_file_inline "duckdb_page_boundary" "$("$VV" --tab big --tsv "$DDB" | sed -n '65537,65538p')" \
            "$(printf '65535\t131070\tr65535\n65536\t131072\tr65536')"
        assert_eq_file_inline "duckdb_tail" "$("$VV" --tab big --tail 1 --tsv --no-header "$DDB")" "$(printf '199999\t399998\tr199999')"
        assert_eq_file_inline "duckdb_filter_select" \
            "$("$VV" --tab big --filter 'n >= 199998' --select label --tsv --no-header "$DDB" | tr '\n' ' ')" "r199998 r199999 "
        assert_eq_file_inline "duckdb_view" "$("$VV" --tab happy --tsv --no-header "$DDB")" "$(printf '1\talpha')"
        assert_eq_file_inline "duckdb_schema_table" "$("$VV" --tab lab.runs --count "$DDB")" "2"
        INFO_D=$("$VV" --info --color=never "$DDB")
        assert_contains "duckdb_info_table" "$INFO_D" "  lab.runs: table"
        assert_contains "duckdb_info_view"  "$INFO_D" "  happy: view"
        # Opened with external access off: a view over another file is an
        # error in its own tab (exit 1), the other tabs unaffected.
        assert_exit_code "duckdb_external_access_off" 1 "$VV" --tab leak --tsv "$DDB"
        assert_contains "duckdb_external_access_msg" "$("$VV" --tab leak --tsv "$DDB" 2>&1)" "disabled by configuration"
        # A .db is SQLite unless its header is DuckDB's.
        cp "$DDB" "$TMP/duck.db"
        assert_eq_file_inline "duckdb_db_extension" "$("$VV" --tab lab.runs --count "$TMP/duck.db")" "2"
    else
        assert_contains "duckdb_built_without" "$("$VV" "$DDB" 2>&1)" "built without DuckDB support"
    fi
else
    echo "  skip  DuckDB (python3 duckdb module not installed)"
fi

echo '── Nanopore POD5 ──────────────────────────────────────'
# tests/data/make_pod5.py (the pod5 package) writes tiny.pod5: 3 reads,
# samples (i * (k + 1)) % 200, i < 50 + 10k.
assert_eq_file_inline "pod5_tabs" "$("$VV" --list-tabs "$DATA/tiny.pod5" | tr '\n' ' ')" "reads signal run_info "
assert_eq_file_inline "pod5_reads" \
    "$("$VV" --select read_id,read_number,num_samples,channel,pore_type,end_reason,run_info --tsv "$DATA/tiny.pod5")" \
    "$(printf 'read_id\tread_number\tnum_samples\tchannel\tpore_type\tend_reason\trun_info\n00000000-0000-0000-0000-000000001234\t100\t50\t10\ttoy_pore\tsignal_positive\tacq-0001\n00000000-0000-0000-0000-000000001235\t101\t60\t11\ttoy_pore\tsignal_positive\tacq-0001\n00000000-0000-0000-0000-000000001236\t102\t70\t12\ttoy_pore\tsignal_positive\tacq-0001')"
# VBZ decoded: read 2 (k = 1) is 0, 2, 4, ... and has 60 samples
POD5_SIG=$("$VV" --tab signal --filter 'samples == 60' --json "$DATA/tiny.pod5")
assert_contains "pod5_signal_decoded" "$POD5_SIG" '"signal": [0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20,'
assert_eq_file_inline "pod5_signal_length" "$(python3 -c 'import json,sys; print(len(json.load(sys.stdin)[0]["signal"]))' <<<"$POD5_SIG")" "60"
assert_contains "pod5_run_info" "$("$VV" --tab run_info --tsv "$DATA/tiny.pod5")" "FAX00001"
POD5_BAD="$TMP/trunc.pod5"; head -c 4000 "$DATA/tiny.pod5" > "$POD5_BAD"
assert_exit_code "pod5_truncated_refused" 1 "$VV" "$POD5_BAD"

echo '── GenBank / EMBL ─────────────────────────────────────'
# generate.py writes the same two records with Biopython as GenBank and EMBL.
assert_eq_file_inline "gb_tabs" "$("$VV" --list-tabs "$DATA/tiny.gb" | tr '\n' ' ')" "features records sequences "
assert_eq_file_inline "gb_cds_minus_join" \
    "$("$VV" --filter 'type == "CDS"' --select record,start,end,strand,location,gene,db_xref,translation --tsv "$DATA/tiny.gb")" \
    "$(printf 'record\tstart\tend\tstrand\tlocation\tgene\tdb_xref\ttranslation\nTOY00001.1\t10\t90\t-\tcomplement(join(61..90,11..40))\ttoyX\tGeneID:1; UniProtKB:Q00001\tMASLAKMASLAKMASLAKMASL')"
# a wrapped quoted note: joined with a space, "" unescaped
assert_contains "gb_note_wrapped" "$("$VV" --filter 'type == "CDS"' --select note --json "$DATA/tiny.gb")" \
    'a note long enough to wrap onto a second line of the feature table, with \"quotes\" inside'
# partial ends <1..>20; a flag qualifier is present (empty), not null
assert_eq_file_inline "gb_partial_flag" \
    "$("$VV" --filter 'pseudo is not null' --select type,start,end,location --tsv "$DATA/tiny.gb" | tail -1)" \
    "$(printf 'misc_feature\t0\t20\t<1..>20')"
assert_eq_file_inline "embl_same_features" "$("$VV" --tsv "$DATA/tiny.embl")" "$("$VV" --tsv "$DATA/tiny.gb")"
assert_eq_file_inline "gb_records" "$("$VV" --tab records --select record,locus,length,topology,division,definition,taxonomy,features --tsv "$DATA/tiny.gb" | tail -2)" \
    "$(printf 'TOY00001.1\tTOY00001\t120\tlinear\tSYN\tToy organism gene X, complete cds\tSynthetic; Toys\t4\nTOY00002.3\tTOY00002\t60\tcircular\tSYN\tToy plasmid pTOY, complete sequence\tSynthetic; Toys\t2')"
assert_eq_file_inline "embl_records" "$("$VV" --tab records --select record,length,topology,keywords --tsv "$DATA/tiny.embl" | sed -n 2p)" \
    "$(printf 'TOY00001.1\t120\tlinear\ttoy; test')"
assert_eq_file_inline "gb_sequence" "$("$VV" --tab sequences --tsv "$DATA/tiny.gb" | sed -n 3p)" \
    "$(printf 'TOY00002.3\t60\tgattacagattacagattacagattacagattacagattacagattacagattacagatt')"
# -r by accession.version or by locus; no "not applied" warning
assert_eq_file_inline "gb_region" "$("$VV" -r TOY00002.3:0-10 --select type --tsv "$DATA/tiny.gb" 2>&1 | tr '\n' ' ')" "type source rep_origin "
assert_eq_file_inline "gb_region_locus" "$("$VV" -r TOY00001:95-100 --select type --tsv "$DATA/tiny.gb" 2>&1 | tr '\n' ' ')" "type source "
GB_XZ="$TMP/tiny.gb.xz"; xz -c "$DATA/tiny.gb" > "$GB_XZ" 2>/dev/null && \
    assert_eq_file_inline "gb_compressed" "$("$VV" --count "$GB_XZ")" "6"

echo '── Multiple sequence alignments ───────────────────────'
# The same 4 × 24 protein alignment in every format (tests/data/generate.py):
# each reader gives the same aligned sequences, lengths, gaps and identities.
MSA_SEQS=$(printf 'MKVLAAGIVG-LLAFSQTEAHPKD\nMKVLATGIVG-LLAFSQSEAHPKD\n--MLSAGLVGALL-FSQ-EAN---\nMRVL-AGIIGSLLAFAQTE-HPRD')
MSA_STATS=$(printf '23\t1\t100\n23\t1\t91.3\n17\t7\t75\n22\t2\t81')
for f in tiny.sto tiny.aln tiny.phy tiny.seq.phy tiny.nex tiny.msf tiny.afa tiny.aligned.fa; do
    assert_eq_file_inline "msa_sequences_$f" \
        "$("$VV" --tsv --no-header --filter 'length is not null' --select sequence "$DATA/$f")" "$MSA_SEQS"
    assert_eq_file_inline "msa_stats_$f" \
        "$("$VV" --tsv --no-header --filter 'length is not null' --select length,gaps,identity "$DATA/$f")" "$MSA_STATS"
done
run_case msa_stockholm_tsv --tsv "$DATA/tiny.sto"
# Names: Pfam-style ranges, strict 10-character PHYLIP names, a quoted NEXUS name.
assert_eq_file_inline "msa_sto_ranges" "$("$VV" --tsv --no-header --filter 'start is not null' --select start,end "$DATA/tiny.sto" | tr '\n' ' ')" \
    "$(printf '1\t23 1\t23 5\t21 1\t22 ')"
assert_eq_file_inline "msa_phylip_strict_names" "$("$VV" --tsv --no-header --select name "$DATA/tiny.seq.phy" | tr '\n' '|')" \
    "H sapiens|M musculus|S cerevisi|A thaliana|"
assert_eq_file_inline "msa_nexus_quoted_name" "$("$VV" --tsv --no-header --select name "$DATA/tiny.nex" | head -1)" "H. sapiens"
# Annotations: #=GR under its sequence, #=GC last; #=GF / #=GS in their tab;
# Clustal's conservation line padded over the blank second block.
assert_eq_file_inline "msa_sto_annotation_rows" "$("$VV" --tsv --no-header --filter 'length is null' --select name,sequence "$DATA/tiny.sto")" \
    "$(printf 'yeast/5-21 #=GR SS\t--HHHHHHHHHHH-CCC-CCC---\n#=GC SS_cons\tHHHHHHHHHHHHHHCCCCCCCCCC')"
assert_eq_file_inline "msa_sto_tabs" "$("$VV" --list-tabs "$DATA/tiny.sto" | tr '\n' ' ')" "alignment annotations "
assert_eq_file_inline "msa_sto_annotations" "$("$VV" --tab annotations --tsv --no-header "$DATA/tiny.sto" | sed -n '1p;4p')" \
    "$(printf '\tID\tTINY_DOMAIN\nhuman/1-23\tAC\tP00001.1')"
assert_eq_file_inline "msa_clustal_conservation" \
    "$("$VV" --tsv --no-header --filter 'name == "conservation"' --select sequence "$DATA/tiny.aln" | awk '{print length($0)}')" "24"
# A3M: insert states (lower case) out of the aligned sequence, counted.
assert_eq_file_inline "msa_a3m_inserts" "$("$VV" --tsv --no-header --select name,length,inserts,sequence "$DATA/tiny.a3m" | sed -n '2p;4p')" \
    "$(printf 'mouse\t25\t2\tMKVLATGIVG-LLAFSQSEAHPKD\nplant\t23\t1\tMRVL-AGIIGSLLAFAQTE-HPRD')"
assert_contains "msa_footer" "$("$VV" -n 1 "$DATA/tiny.sto" 2>&1)" "Format: Stockholm  |  4 sequences × 24 columns  |  protein"
# A .fa without gaps is still read as sequences.
assert_eq_file_inline "msa_unaligned_fa_is_fasta" "$("$VV" --list-columns "$DATA/tiny.fa" | tr '\n' ' ')" "name comment seq "
# Compressed, stdin (by the first line), an unknown extension by content,
# and a text file whose first line only looks like a PHYLIP header.
gzip -c "$DATA/tiny.sto" > "$TMP/tiny.sto.gz"
assert_eq_file_inline "msa_sto_gz" "$("$VV" --count "$TMP/tiny.sto.gz")" "6"
if command -v zstd >/dev/null 2>&1; then
    zstd -q -c "$DATA/tiny.aln" > "$TMP/tiny.aln.zst"
    assert_eq_file_inline "msa_aln_zst" "$("$VV" --count "$TMP/tiny.aln.zst")" "5"
fi
assert_eq_file_inline "msa_stdin_stockholm" "$("$VV" --tsv - < "$DATA/tiny.sto")" "$("$VV" --tsv "$DATA/tiny.sto")"
assert_eq_file_inline "msa_stdin_clustal" "$("$VV" --count - < "$DATA/tiny.aln")" "5"
cp "$DATA/tiny.nex" "$TMP/alignment.data"
assert_eq_file_inline "msa_sniff_unknown_ext" "$("$VV" --count "$TMP/alignment.data" 2>/dev/null)" "4"
printf '3 5\nnot an alignment\n' > "$TMP/numbers.data"
assert_eq_file_inline "msa_sniff_falls_back_to_text" "$("$VV" --list-columns "$TMP/numbers.data" 2>/dev/null)" "line"
printf 'hello\n' > "$TMP/bad.phy"
assert_exit_code "msa_bad_phylip" 1 "$VV" "$TMP/bad.phy"
# UCSC MAF: a row per "s" line with its block and score; "i" lines skipped;
# the header above the table; a broken "s" line is a read error.
assert_eq_file_inline "maf_rows" "$("$VV" --count "$DATA/tiny.ucsc.maf")" "10"
assert_eq_file_inline "maf_block2" "$("$VV" --tsv --no-header --filter 'block == 2 and strand == "-"' "$DATA/tiny.ucsc.maf")" \
    "$(printf '2\t5062\tmm10.chr6\t53303881\t6\t-\t151104725\tTAAAGA')"
assert_contains "maf_preamble" "$("$VV" -n 1 --color=never "$DATA/tiny.ucsc.maf" 2>&1)" "##maf version=1 scoring=tba.v8"
assert_eq_file_inline "maf_stdin" "$("$VV" --count - < "$DATA/tiny.ucsc.maf")" "10"
gzip -c "$DATA/tiny.ucsc.maf" > "$TMP/tiny.ucsc.maf.gz"
assert_eq_file_inline "maf_gz" "$("$VV" --count "$TMP/tiny.ucsc.maf.gz")" "10"
printf '##maf version=1\na score=1\ns hg38.chr1 x 10 + 100 ACGT\n' > "$TMP/broken.maf"
assert_exit_code "maf_broken_s_line" 1 "$VV" --count "$TMP/broken.maf"

echo '── Cooler (.cool / .mcool) ────────────────────────────\'
# generate.py: chr1 1000 bp + chr2 500 bp, 100 bp bins, weight 1/(1 + bin % 3)
# with bin 3 NaN; tiny.mcool adds a 250 bp resolution without weights.
assert_eq_file_inline "cool_tabs" "$("$VV" --list-tabs "$DATA/tiny.cool" | tr '\n' ' ')" "summary chroms pixels bins "
assert_eq_file_inline "cool_pixels_joined" "$("$VV" --tab pixels --tsv "$DATA/tiny.cool" | head -5)" \
    "$(printf 'chrom1\tstart1\tend1\tchrom2\tstart2\tend2\tcount\tbalanced\nchr1\t0\t100\tchr1\t0\t100\t1\t1\nchr1\t0\t100\tchr1\t100\t200\t4\t2\nchr1\t0\t100\tchr1\t200\t300\t2\t0.6666666666666666\nchr1\t0\t100\tchr2\t200\t300\t2\t2')"
# bin 3 has no weight: its pixels have a null balanced value
assert_eq_file_inline "cool_balanced_null" \
    "$("$VV" --tab pixels --filter 'start2 == 300 AND end2 == 400' --tsv "$DATA/tiny.cool" | sed -n 2p)" \
    "$(printf 'chr1\t100\t200\tchr1\t300\t400\t2\t')"
assert_eq_file_inline "cool_pixels_count" "$("$VV" --tab pixels --count "$DATA/tiny.cool")" "42"
assert_eq_file_inline "cool_bins" "$("$VV" --tab bins --tsv "$DATA/tiny.cool" | sed -n '1p;11,12p')" \
    "$(printf 'chrom\tstart\tend\tweight\nchr1\t900\t1000\t1\nchr2\t0\t100\t0.5')"
# -r: the region x region submatrix (bins 1-2 of chr1), no "not applied" warning
COOL_R=$("$VV" -r chr1:100-300 --tab pixels --tsv "$DATA/tiny.cool" 2>&1)
assert_eq_file_inline "cool_region_submatrix" "$COOL_R" \
    "$(printf 'chrom1\tstart1\tend1\tchrom2\tstart2\tend2\tcount\tbalanced\nchr1\t100\t200\tchr1\t100\t200\t1\t0.25\nchr1\t100\t200\tchr1\t200\t300\t4\t0.6666666666666666\nchr1\t200\t300\tchr1\t200\t300\t1\t0.1111111111111111')"
assert_eq_file_inline "cool_region_trans" "$("$VV" -r chr1:0-100,chr2:200-300 --tab pixels --count "$DATA/tiny.cool")" "3"
assert_eq_file_inline "cool_region_bins" "$("$VV" -r chr2:150-250 --tab bins --tsv "$DATA/tiny.cool" 2>&1 | cut -f1-3 | tail -n +2 | tr '\n' ' ')" \
    "chr2	100	200 chr2	200	300 "
assert_eq_file_inline "mcool_tabs" "$("$VV" --list-tabs "$DATA/tiny.mcool" | tr '\n' ' ')" \
    "summary chroms pixels@100bp pixels@250bp bins@100bp bins@250bp "
assert_eq_file_inline "mcool_res_unbalanced" "$("$VV" --tab pixels@250bp --tsv "$DATA/tiny.mcool" | head -2)" \
    "$(printf 'chrom1\tstart1\tend1\tchrom2\tstart2\tend2\tcount\nchr1\t0\t250\tchr1\t0\t250\t1')"
assert_contains "cool_summary" "$("$VV" --tsv "$DATA/tiny.mcool")" "resolutions	100bp, 250bp"
# Single-cell .scool: shared bins at the root, one cooler per cell under
# /cells; one pixels tab over all cells with a leading cell column.
SC="$DATA/tiny.scool"
assert_eq_file_inline "scool_tabs" "$("$VV" --list-tabs "$SC" | tr '\n' ' ')" "summary chroms cells pixels bins "
assert_eq_file_inline "scool_cells" "$("$VV" --tab cells --tsv --no-header "$SC" | tr '\t\n' ',;')" \
    "cellA,4,10;cellB,2,;cellC,1,1;"
assert_eq_file_inline "scool_pixels" "$("$VV" --tab pixels --tsv "$SC" | sed -n '1p;5,6p;8p')" \
    "$(printf 'cell\tchrom1\tstart1\tend1\tchrom2\tstart2\tend2\tcount\ncellA\tchr2\t0\t10\tchr2\t20\t30\t4\ncellB\tchr1\t20\t30\tchr1\t40\t50\t5\ncellC\tchr2\t10\t20\tchr2\t20\t30\t1')"
assert_eq_file_inline "scool_count" "$("$VV" --tab pixels --count "$SC")" "7"
assert_eq_file_inline "scool_filter_cell" \
    "$("$VV" --tab pixels --filter 'cell == "cellB"' --select count --tsv --no-header "$SC" | tr '\n' ' ')" "5 6 "
# -r: each cell's region x region submatrix through its own bin1 index
assert_eq_file_inline "scool_region" \
    "$("$VV" --tab pixels -r chr1:0-30 --select cell,count --tsv --no-header "$SC" | tr '\t\n' ',;')" \
    "cellA,3;cellA,1;cellA,2;"
assert_eq_file_inline "scool_bins" "$("$VV" --tab bins --count "$SC")" "8"
assert_contains "scool_summary" "$("$VV" --tsv "$SC")" "$(printf 'cells\t3')"
assert_eq_file_inline "scool_h5_ext" "$(cp "$SC" "$TMP/sc.h5"; "$VV" --list-tabs "$TMP/sc.h5" | head -3 | tr '\n' ' ')" \
    "summary chroms cells "
# A projection reads only the datasets its columns need: the same values as
# those columns of the full rows, with and without -r.
cooler_projection() {   # name, file, tab, columns, field numbers, region
    local r=()
    [ -n "$6" ] && r=(-r "$6")
    assert_eq_file_inline "$1" "$("$VV" --tab "$3" "${r[@]}" --select "$4" --tsv "$2")" \
        "$("$VV" --tab "$3" "${r[@]}" --tsv "$2" | cut -f"$5")"
}
cooler_projection cool_select_count       "$DATA/tiny.cool" pixels count 7 ""
cooler_projection cool_select_balanced    "$DATA/tiny.cool" pixels start2,balanced 5,8 ""
cooler_projection cool_select_bin1_region "$DATA/tiny.cool" pixels chrom1,end1,count 1,3,7 chr1:100-400
cooler_projection cool_select_bin2_region "$DATA/tiny.cool" pixels end2,balanced 6,8 chr1:100-400
cooler_projection cool_bins_select_weight "$DATA/tiny.cool" bins weight 4 ""
cooler_projection cool_bins_select_region "$DATA/tiny.mcool" bins@100bp end,weight 3,4 chr2
cooler_projection scool_select_count      "$SC" pixels cell,count 1,8 ""
cooler_projection scool_select_region     "$SC" pixels start2,count 6,8 chr1:0-30

echo '── R data (.rds / .RData) ─────────────────────────────'
# tests/data/make_rdata.R writes the fixtures. Types: character, double,
# integer, logical, factor (categorical), Date, POSIXct; NA is null.
assert_eq_file_inline "rds_values" "$("$VV" --tsv "$DATA/tiny.rds")" \
    "$(printf 'gene\tlog2fc\tn\tsig\ttissue\tday\tts\nBRCA1\t1.5\t10\ttrue\tliver\t2024-01-02\t2024-01-02 10:00:00.000000Z\nTP53\t-0.25\t\tfalse\tbrain\t2024-03-04\t2024-03-04 12:30:00.000000Z\n\t\t3\t\tliver\t\t')"
RDS_SCHEMA=$("$VV" --schema --color=never "$DATA/tiny.rds")
assert_contains "rds_factor_categorical" "$RDS_SCHEMA" "category[string]"
assert_contains "rds_date_type" "$RDS_SCHEMA" "date32"
assert_eq_file_inline "rds_xz_same" "$("$VV" --tsv "$DATA/tiny.xz.rds")" "$("$VV" --tsv "$DATA/tiny.rds")"
assert_eq_file_inline "rdata_tabs" "$("$VV" --list-tabs "$DATA/tiny.RData" | tr '\n' ' ')" "df named ids counts "
assert_eq_file_inline "rdata_row_names" "$("$VV" --tab named --tsv "$DATA/tiny.RData" | head -2)" "$(printf 'index\tx\na\t1')"
assert_eq_file_inline "rdata_matrix" "$("$VV" --tab counts --tsv "$DATA/tiny.RData")" \
    "$(printf 'index\tA\tB\tC\nr1\t1\t3\t5\nr2\t2\t4\t6')"
# Lists, S4 objects and environments: a structure tab, then a tab per
# table-like part named by its R path.
assert_eq_file_inline "rds_list_structure" "$("$VV" --tsv "$DATA/tiny.list.rds")" \
    "$(printf 'path\tclass\ttype\tsize\tvalue\n.\tlist\tlist\t2\t\n$a\tnumeric\tdouble\t1\t1\n$b\tcharacter\tcharacter\t1\tx')"
for f in ascii native nocomp; do
    assert_eq_file_inline "rds_format_$f" "$("$VV" --tsv "$DATA/tiny.$f.rds" | tr '\t\n' ',;')" "a,b;1,x;2,y;3,;"
done
# A matrix or data-frame column is one column per column of its own, named as
# as.data.frame() does; table() and tapply() results carry their labels.
CL="$DATA/tiny.columns.rds"
assert_eq_file_inline "rds_matrix_columns" "$("$VV" --tab '$frame' --tsv "$CL" | tr '\t\n' ',;')" \
    "g,z.p,z.q,s,m.1,m.2,n.b,n.c;a,1,4,-1,1.5,4,7,x;b,2,5,0,2,5,8,y;c,3,6,1,3,6,9,z;"
assert_eq_file_inline "rds_table_labels" "$("$VV" --tab '$counts' --tsv "$CL" | tr '\t\n' ',;')" "index,value;x,2;y,1;"
assert_eq_file_inline "rds_tapply_labels" "$("$VV" --tab '$means' --tsv "$CL" | tr '\t\n' ',;')" "index,value;u,2;v,2;"
# A list column shows every cell whole, whatever its length and kind.
LC="$DATA/tiny.listcol.rds"
assert_eq_file_inline "rds_list_cell_long" "$("$VV" --select cell --tsv --no-header "$LC" | head -1)" \
    "$(seq 300 | tr '\n' ',' | sed 's/,$//; s/,/, /g')"
assert_eq_file_inline "rds_list_cell_long_string" "$("$VV" --select cell --tsv --no-header "$LC" | sed -n 2p | wc -c | tr -d ' ')" "501"
assert_eq_file_inline "rds_list_cells" "$("$VV" --select cell --tsv --no-header "$LC" | tail -n +3)" \
    "$(printf '2024-02-29, NA\n5\n\nx, y, NA\n[1, x, {a: 1, b: [2, 3], c: NULL}]\n{k: [1, 2], f: [u, v]}\n<function>')"
NE="$DATA/tiny.nested.rds"
assert_eq_file_inline "rds_nested_tabs" "$("$VV" --list-tabs "$NE" | tr '\n' ' ')" \
    'structure $df $inner$m $inner$when $env$counts $ranges $big $z $bytes $seq $chars '
NE_ST=$("$VV" --tab structure --tsv "$NE")
assert_contains "rds_nested_env"      "$NE_ST" "$(printf '$env\tenvironment\tenvironment\t1')"
assert_contains "rds_nested_function" "$NE_ST" "$(printf '$f\tfunction\tclosure')"
assert_contains "rds_nested_tab_ref"  "$NE_ST" '→ tab $df'
assert_eq_file_inline "rds_nested_matrix" "$("$VV" --tab '$inner$m' --tsv "$NE" | tr '\t\n' ',;')" "index,p,q;x,1,3;y,2,4;"
assert_eq_file_inline "rds_granges" "$("$VV" --tab '$ranges' --tsv "$NE" | tr '\t\n' ',;')" \
    "index,seqnames,start,end,width,strand,score;r1,chr1,100,109,10,+,1.5;r2,chr1,200,219,20,-,2;r3,chr2,50,54,5,*,;"
assert_eq_file_inline "rds_integer64" "$("$VV" --tab '$big' --tsv --no-header "$NE" | tr '\n' ';')" "9007199254740993;;"
assert_contains "rds_integer64_type" "$("$VV" --tab '$big' --schema --color=never "$NE")" "int64"
assert_eq_file_inline "rds_complex_raw" "$("$VV" --tab '$z' --tsv --no-header "$NE" | tr '\n' ';')$("$VV" --tab '$bytes' --tsv --no-header "$NE" | tr '\n' ';')" \
    "1+0.5i;-2-1i;0;255;"
assert_eq_file_inline "rds_altrep_compact_seq" "$("$VV" --tab '$seq' --count "$NE")$("$VV" --tab '$seq' --tail 1 --tsv --no-header "$NE")" "100000100000"
assert_eq_file_inline "rds_altrep_deferred_string" "$("$VV" --tab '$chars' --tsv --no-header "$NE" | tr '\n' ' ')" "10 20 30 "
assert_eq_file_inline "rds_env_binding" "$("$VV" --tab '$env$counts' --tsv --no-header "$NE" | tr '\t\n' ',;')" "a,1;b,2;"
# Matrix-package matrices: every layout gives the same table.
SP="$DATA/tiny.sparse.RData"
assert_eq_file_inline "rdata_sparse_tabs" "$("$VV" --list-tabs "$SP" | tr '\n' ' ')" "dgc dgt dgr lgc ngc dge wide lst (structure) lst\$df "
DGC=$("$VV" --tab dgc --tsv "$SP")
assert_eq_file_inline "rds_dgcmatrix" "$(printf '%s' "$DGC" | sed -n '1,3p;7p' | tr '\t\n' ',;')" \
    "index,c1,c2,c3,c4;g1,1,0,0,0;g2,0,0,4,0;g6,0,3,0,0"
assert_eq_file_inline "rds_dgtmatrix" "$("$VV" --tab dgt --tsv "$SP")" "$DGC"
assert_eq_file_inline "rds_dgrmatrix" "$("$VV" --tab dgr --tsv "$SP")" "$DGC"
assert_eq_file_inline "rds_lgcmatrix" "$("$VV" --tab lgc --tsv --no-header "$SP" | sed -n 2p)" "$(printf 'g2\tfalse\tfalse\ttrue\tfalse')"
assert_eq_file_inline "rds_ngcmatrix" "$("$VV" --tab ngc --tsv --no-header "$SP" | sed -n 1p)" "$(printf 'g1\ttrue\tfalse\tfalse\tfalse')"
assert_eq_file_inline "rds_dgematrix" "$("$VV" --tab dge --tsv "$SP" | tr '\t\n' ',;')" "V1,V2;1.5,3;2,4;"
assert_eq_file_inline "rds_sparse_long" "$("$VV" --tab dgc --matrix long --tsv "$SP" | tr '\t\n' ',;')" \
    "row,col,value;g1,c1,1;g3,c1,2;g6,c2,3;g2,c3,4;g4,c4,5;"
# 1200 x 250: the tab holds every row and column (read a block of rows and
# the requested columns at a time); the table view prints 200 of them.
RW="$("$VV" --tab wide -n 1 --color=never "$SP")"
assert_contains "rds_sparse_all_cols" "$RW" "[1200 rows x 251 columns]"
refute_contains "rds_sparse_no_preview" "$RW" "preview"
assert_eq_file_inline "rds_sparse_select_last" \
    "$("$VV" --tab wide --select index,C250 -n 1200 --tsv "$SP" | awk -F'\t' 'NR == 1 || $2 != 0' | tr '\t\n' ',;')" \
    "$("$VV" --tab wide --tsv "$SP" | awk -F'\t' 'NR == 1 || $251 != 0 { print $1 "\t" $251 }' | tr '\t\n' ',;')"
assert_eq_file_inline "rds_sparse_full_export" "$("$VV" --tab wide --tsv "$SP" | wc -l | tr -d ' ')x$("$VV" --tab wide --tsv "$SP" | head -1 | tr '\t' '\n' | wc -l | tr -d ' ')" "1201x251"
assert_eq_file_inline "rds_sparse_long_count" "$("$VV" --tab wide --matrix long --count "$SP")" "3000"
# Matrices stored as one triangle, or without their unit diagonal.
TR="$DATA/tiny.triangles.RData"
for t in dsC_U dsC_L dsR dsT dsy dsp; do
    assert_eq_file_inline "rdata_symmetric_$t" "$("$VV" --tab "$t" --tsv --no-header "$TR" | tr '\t\n' ',;')" \
        "4,1,0,2;1,5,3,0;0,3,6,0;2,0,0,7;"
done
assert_eq_file_inline "rdata_packed_triangle" "$("$VV" --tab dtp --tsv --no-header "$TR" | tr '\t\n' ',;')" \
    "4,1,0,2;0,5,3,0;0,0,6,0;0,0,0,7;"
for t in dtC dtT; do
    assert_eq_file_inline "rdata_unit_diagonal_$t" "$("$VV" --tab "$t" --tsv --no-header "$TR" | tr '\t\n' ',;')" \
        "1,8,0,0;0,1,0,9;0,0,1,0;0,0,0,1;"
done
assert_eq_file_inline "rdata_symmetric_long" "$("$VV" --tab dsC_L --matrix long --tsv --no-header "$TR" | tr '\t\n' ',;')" \
    "1,1,4;2,1,1;4,1,2;1,2,1;2,2,5;3,2,3;2,3,3;3,3,6;1,4,2;4,4,7;"
assert_eq_file_inline "rdata_unit_long_count" "$("$VV" --tab dtC --matrix long --count "$TR")" "6"
assert_eq_file_inline "rdata_list_prefix" "$("$VV" --tab 'lst$df' --tsv --no-header "$SP" | tr '\n' ' ')" "1 2 "
# Seurat v5: layers named from the assay's cell / feature maps; reductions; graphs.
SO="$DATA/tiny.seurat.rds"
assert_eq_file_inline "rds_seurat_tabs" "$("$VV" --list-tabs "$SO" | tr '\n' ' ')" \
    'structure @assays$RNA@layers$counts @assays$RNA@layers$data @meta.data @active.ident @graphs$RNA_snn @reductions$pca@cell.embeddings '
assert_eq_file_inline "rds_seurat_counts" "$("$VV" --tab '@assays$RNA@layers$counts' --tsv "$SO" | sed -n '1,3p' | tr '\t\n' ',;')" \
    "index,cell1,cell2,cell3,cell4,cell5;gene1,3,0,0,0,0;gene2,1,7,0,0,0;"
assert_eq_file_inline "rds_seurat_meta" "$("$VV" --tab '@meta.data' --tsv "$SO" | sed -n '1,2p' | tr '\t\n' ',;')" \
    "index,orig.ident,nCount_RNA,nFeature_RNA,group;cell1,toy,4,2,a;"
assert_eq_file_inline "rds_seurat_pca" "$("$VV" --tab '@reductions$pca@cell.embeddings' --tsv "$SO" | sed -n '1,2p' | tr '\t\n' ',;')" \
    "index,PC_1,PC_2;cell1,0.1,1;"
assert_eq_file_inline "rds_seurat_graph_long" "$("$VV" --tab '@graphs$RNA_snn' --matrix long --tsv --no-header "$SO" | tr '\t\n' ',;')" \
    "cell3,cell1,0.25;cell1,cell2,0.5;cell2,cell3,1;"
assert_contains "rds_seurat_structure" "$("$VV" --tsv "$SO")" "$(printf '@assays$RNA\tAssay5 (SeuratObject)\tS4')"
assert_eq_file_inline "rds_seurat3_counts" "$("$VV" --tab '@assays$RNA@counts' --tsv "$DATA/tiny.seurat3.rds" | sed -n 2p | tr '\t' ',')" \
    "gene1,3,0,0,0,0"
# SingleCellExperiment: assays, colData, rowData (gene names from rowRanges),
# a reducedDim (cell names from colData).
SCE="$DATA/tiny.sce.rds"
assert_eq_file_inline "rds_sce_tabs" "$("$VV" --list-tabs "$SCE" | tr '\n' ' ')" \
    'structure @int_colData$reducedDims$PCA @rowRanges@elementMetadata @colData @assays$counts @assays$logcounts '
assert_eq_file_inline "rds_sce_coldata" "$("$VV" --tab '@colData' --tsv "$SCE" | sed -n '1,2p' | tr '\t\n' ',;')" "index,group,n;cell1,a,1;"
assert_eq_file_inline "rds_sce_rowdata" "$("$VV" --tab '@rowRanges@elementMetadata' --tsv "$SCE" | sed -n '1,2p' | tr '\t\n' ',;')" "index,symbol;gene1,S1;"
assert_eq_file_inline "rds_sce_reduceddim" "$("$VV" --tab '@int_colData$reducedDims$PCA' --tsv "$SCE" | sed -n '1,2p' | tr '\t\n' ',;')" "index,V1,V2;cell1,1,-1;"
assert_eq_file_inline "rds_sce_assay" "$("$VV" --tab '@assays$counts' --tsv "$SCE" | sed -n '1,2p' | tr '\t\n' ',;')" \
    "index,cell1,cell2,cell3,cell4,cell5;gene1,3,0,0,0,0;"
# Damaged input: a clean error, exit 1.
head -c 300 "$DATA/tiny.sparse.RData" > "$TMP/trunc.RData"
assert_exit_code "rds_truncated_exit" 1 "$VV" "$TMP/trunc.RData"
assert_contains "rds_truncated_gzip_msg" "$("$VV" "$TMP/trunc.RData" 2>&1)" "Truncated compressed stream"
gzip -dc "$DATA/tiny.sparse.RData" | head -c 300 > "$TMP/trunc_raw.RData"
assert_contains "rds_truncated_msg" "$("$VV" "$TMP/trunc_raw.RData" 2>&1)" "unexpected end of file"
printf 'X\n\0\0\0\3\0\4\5\0\0\3\5\0\0\0\0\5UTF-8\0\0\0\143' > "$TMP/badtype.rds"
assert_contains "rds_unknown_type" "$("$VV" "$TMP/badtype.rds" 2>&1)" "unknown R object type 99"

echo
echo '── UCSC wiggle (.wig) ─────────────────────────────────'
# fixedStep / variableStep (1-based) and bedGraph-style lines (0-based) become
# bedGraph rows, 0-based half-open; spans and steps applied.
printf 'track type=wiggle_0\nvariableStep chrom=chr1 span=5\n101 1.5\nfixedStep chrom=chr2 start=1001 step=10 span=10\n0.5\n0.75\nchr3\t50\t60\t9.5\n' > "$TMP/t.wig"
assert_eq_file_inline "wig_to_intervals" "$("$VV" --tsv --no-header "$TMP/t.wig")" \
    "$(printf 'chr1\t100\t105\t1.5\nchr2\t1000\t1010\t0.5\nchr2\t1010\t1020\t0.75\nchr3\t50\t60\t9.5')"
assert_contains "wig_footer" "$("$VV" -n 1 --color=never "$TMP/t.wig")" "Format: WIG"
printf 'fixedStep chrom=chr1 step=1\n1\n' > "$TMP/bad.wig"
assert_contains "wig_bad_line_reported" "$("$VV" --tsv "$TMP/bad.wig" 2>&1)" "WIG line 1: fixedStep needs start="

echo
echo '── BLAST / DIAMOND tabular ────────────────────────────'
# -outfmt 6 has no header row: the 12 standard columns are named, and pident /
# evalue / bitscore are real even when the first rows hold whole numbers.
printf 'q1\ts1\t86.620\t142\t19\t0\t1\t142\t1\t142\t2.15e-90\t259\nq1\ts2\t43.357\t143\t76\t3\t3\t142\t4\t146\t1.18e-35\t45.8\n' > "$TMP/hits.m8"
assert_eq_file_inline "blast_columns_named" "$("$VV" --tsv "$TMP/hits.m8" | head -1)" \
    "$(printf 'qseqid\tsseqid\tpident\tlength\tmismatch\tgapopen\tqstart\tqend\tsstart\tsend\tevalue\tbitscore')"
assert_contains "blast_bitscore_double" "$("$VV" --schema --color=never "$TMP/hits.m8")" "bitscore  double"
assert_eq_file_inline "blast_filter" "$("$VV" --count --filter 'evalue < 1e-50' "$TMP/hits.m8")" "1"
printf 'q1\ts1\t1e-5\n' > "$TMP/custom.outfmt6"
assert_contains "blast_custom_layout_generic" "$("$VV" --tsv "$TMP/custom.outfmt6" | head -1)" "f0"

echo
echo '── bzip2 (.bz2) and xz (.xz) input ────────────────────'
# Every text reader decodes bzip2 and xz, chosen by magic bytes: delimited and
# genomics text, FASTA / FASTQ (through kseq, not BGZF), JSON, plain text and
# stdin. Each read must reproduce the uncompressed read byte for byte;
# concatenated streams are read in full; a truncated file is an error.
if command -v python3 >/dev/null 2>&1; then
    compress() {   # compress SRC DST {xz|bz2}
        python3 -c 'import sys, lzma, bz2; d = open(sys.argv[1], "rb").read(); m = lzma if sys.argv[3] == "xz" else bz2; open(sys.argv[2], "wb").write(m.compress(d))' "$1" "$2" "$3"
    }
    for z in xz bz2; do
        for base in tiny.tsv tiny.vcf tiny.gtf tiny.fa tiny.fq tiny.mpileup; do
            compress "$DATA/$base" "$TMP/$base.$z" $z
            "$VV" --tsv --no-header "$DATA/$base"     > "$TMP/${base}.plain.out" 2>&1
            "$VV" --tsv --no-header "$TMP/$base.$z"   > "$TMP/${base}.$z.out"    2>&1
            assert_eq_file "${z}_matches_plain_${base}" "$TMP/${base}.$z.out" "$TMP/${base}.plain.out"
        done
        printf '{"a":[1,2]}' > "$TMP/zdoc.json"; compress "$TMP/zdoc.json" "$TMP/zdoc.json.$z" $z
        assert_eq_file_inline "${z}_json_document" "$("$VV" --json-paths "$TMP/zdoc.json.$z")" '.a[0] = 1
.a[1] = 2'
        printf 'one\ntwo\n' > "$TMP/znotes.log"; compress "$TMP/znotes.log" "$TMP/znotes.log.$z" $z
        assert_eq_file_inline "${z}_plain_text" "$("$VV" "$TMP/znotes.log.$z")" 'one
two'
        assert_contains "${z}_footer_names_codec" "$("$VV" -n 1 --color=never "$TMP/zdoc.json.$z" --no-tree 2>&1)" "($( [ $z = xz ] && echo xz || echo bzip2 ))"
        "$VV" --tsv --no-header - < "$TMP/tiny.tsv.$z" > "$TMP/stdin_$z.out" 2>&1
        assert_eq_file "stdin_tsv_${z}_matches_file" "$TMP/stdin_$z.out" "$GOLDEN/tsv_tsv.expected"
        cat "$TMP/tiny.fq.$z" "$TMP/tiny.fq.$z" > "$TMP/two.fq.$z"
        assert_eq_file_inline "${z}_concatenated_streams" "$("$VV" --count "$TMP/two.fq.$z")" "6"
        head -c 40 "$TMP/tiny.tsv.$z" > "$TMP/trunc.tsv.$z"
        assert_exit_code "${z}_truncated_exits_1" 1 "$VV" --tsv "$TMP/trunc.tsv.$z"
    done
    assert_contains "xz_truncated_message" "$("$VV" --tsv "$TMP/trunc.tsv.xz" 2>&1)" "xz:"
fi

echo
echo '── JSON / NDJSON input ────────────────────────────────'
# NDJSON (one object per line) and a top-level JSON array must read to the same
# table — the array form is unwrapped into records before Arrow parses it.
printf '{"id":1,"name":"alice"}\n{"id":2,"name":"bob"}\n{"id":3,"name":"carol"}\n' > "$TMP/j.ndjson"
printf '[{"id":1,"name":"alice"},{"id":2,"name":"bob"},{"id":3,"name":"carol"}]'   > "$TMP/j.json"
NDJSON_OUT=$("$VV" --tsv --no-header "$TMP/j.ndjson")
JSON_OUT=$("$VV" --tsv --no-header "$TMP/j.json")
assert_eq_file_inline "json_array_equals_ndjson" "$JSON_OUT" "$NDJSON_OUT"
assert_eq_file_inline "json_ndjson_row_count" "$("$VV" --count "$TMP/j.ndjson")" "3"
# Type inference: numeric id sorts numerically, name is text.
assert_contains "json_infers_int_column" "$("$VV" --schema "$TMP/j.ndjson")" "id"
assert_contains "json_id_is_int64" "$("$VV" --schema "$TMP/j.ndjson")" "int64"
# Pretty-printed array with nested list + object → list / struct columns.
cat > "$TMP/j2.json" <<'JEOF'
[
  { "id": 1, "tags": ["x","y"], "meta": { "ok": true } },
  { "id": 2, "tags": ["z"],     "meta": { "ok": false } }
]
JEOF
J2_SCHEMA=$("$VV" --schema "$TMP/j2.json" 2>&1)
assert_contains "json_nested_list_column"   "$J2_SCHEMA" "list"
assert_contains "json_nested_struct_column" "$J2_SCHEMA" "struct"
assert_eq_file_inline "json_pretty_array_count" "$("$VV" --count "$TMP/j2.json")" "2"
# GeoJSON, Jupyter notebooks and HTTP archives are JSON documents: printed
# re-indented on a pipe, a table with a table flag.
printf '{"type":"FeatureCollection","features":[]}' > "$TMP/x.geojson"
printf '{"cells":[],"nbformat":4}' > "$TMP/x.ipynb"
printf '{"log":{"entries":[]}}' > "$TMP/x.har"
assert_eq_file_inline "geojson_is_json_document" "$("$VV" --json-paths "$TMP/x.geojson")" '.type = "FeatureCollection"
.features = []'
assert_eq_file_inline "ipynb_is_json_document" "$("$VV" --json-paths "$TMP/x.ipynb")" '.cells = []
.nbformat = 4'
assert_eq_file_inline "har_is_json_document" "$("$VV" --json-paths "$TMP/x.har")" '.log.entries = []'
printf '[{"a":1},{"a":2}]' > "$TMP/rec.geojson"
assert_eq_file_inline "geojson_records_table" "$("$VV" --count "$TMP/rec.geojson")" "2"
# .jsonl extension.
printf '{"a":1}\n{"a":2}\n' > "$TMP/j.jsonl"
assert_eq_file_inline "jsonl_extension_count" "$("$VV" --count "$TMP/j.jsonl")" "2"
# Heterogeneous records: union of fields, gaps filled with nulls (not an error).
printf '{"a":1}\n{"b":2}\n{"a":3,"b":4}\n' > "$TMP/jhet.ndjson"
assert_eq_file_inline "json_heterogeneous_count" "$("$VV" --count "$TMP/jhet.ndjson")" "3"
assert_contains "json_heterogeneous_union_a" "$("$VV" --schema "$TMP/jhet.ndjson")" "a"
assert_contains "json_heterogeneous_union_b" "$("$VV" --schema "$TMP/jhet.ndjson")" "b"
# Compression: a .json.gz / .ndjson.zst read like the plain file.
gzip -c "$TMP/j.json" > "$TMP/j.json.gz"
JSON_GZ=$("$VV" --tsv --no-header "$TMP/j.json.gz")
assert_eq_file_inline "json_gz_matches_plain" "$JSON_GZ" "$JSON_OUT"
if require "json zstd" zstd; then
    zstd -qf "$TMP/j.ndjson" -o "$TMP/j.ndjson.zst"
    NDJSON_ZST=$("$VV" --tsv --no-header "$TMP/j.ndjson.zst")
    assert_eq_file_inline "ndjson_zst_matches_plain" "$NDJSON_ZST" "$NDJSON_OUT"
fi
# Round-trip: reading a top-level array and re-emitting --ndjson yields the same
# stream as reading the equivalent NDJSON file.
RT_FROM_ARRAY=$("$VV" --ndjson "$TMP/j.json")
RT_FROM_NDJSON=$("$VV" --ndjson "$TMP/j.ndjson")
assert_eq_file_inline "json_array_ndjson_roundtrip" "$RT_FROM_ARRAY" "$RT_FROM_NDJSON"
# An empty array has no records to infer a schema from → clean error, exit 1.
printf '[]' > "$TMP/jempty.json"
assert_exit_code "json_empty_array_exits_1" 1 "$VV" --count "$TMP/jempty.json"
JEMPTY_ERR=$("$VV" -t "$TMP/jempty.json" 2>&1 || true)
assert_contains "json_empty_array_message" "$JEMPTY_ERR" "no JSON records"
# Malformed JSON errors non-zero rather than emitting a partial table.
printf '[{"a":1},{"a":' > "$TMP/jbad.json"
assert_exit_code "json_malformed_exits_1" 1 "$VV" --count "$TMP/jbad.json"
# A JSON file is a document: on a pipe `vv x.json` prints it re-indented
# (2 spaces, scalars exactly as written — big integers and 1e400 included),
# --json-paths prints `path = value` per leaf. Table flags keep the table.
JD="$TMP/jdoc.json"
printf '{"name":"vv","n":123456789012345678901234567890,"e":1e400,"t":true,"z":null,"u":"caf\\u00e9 \\"q\\"","x":[],"y":{},"a b":[{"k":1},2]}' > "$JD"
cat > "$TMP/jdoc.expected" <<'JEOF'
{
  "name": "vv",
  "n": 123456789012345678901234567890,
  "e": 1e400,
  "t": true,
  "z": null,
  "u": "caf\u00e9 \"q\"",
  "x": [],
  "y": {},
  "a b": [
    {
      "k": 1
    },
    2
  ]
}
JEOF
"$VV" "$JD" > "$TMP/jdoc.out"
assert_eq_file "json_pretty_document" "$TMP/jdoc.out" "$TMP/jdoc.expected"
assert_eq_file_inline "json_pretty_idempotent" "$("$VV" "$JD" | "$VV" --pretty - | md5sum)" "$(md5sum < "$TMP/jdoc.expected")"
assert_eq_file_inline "json_pretty_no_color_on_pipe" "$("$VV" "$JD" | tr -dc '\033' | wc -c | tr -d ' ')" "0"
assert_contains "json_pretty_color_always" "$("$VV" --color=always "$JD")" "$(printf '\033[')"
assert_eq_file_inline "json_pretty_color_never" "$("$VV" --pretty --color=never "$JD" | tr -dc '\033' | wc -c | tr -d ' ')" "0"
assert_eq_file_inline "json_paths_document" "$("$VV" --json-paths "$JD" | tr '\n' ';')" \
    '.name = "vv";.n = 123456789012345678901234567890;.e = 1e400;.t = true;.z = null;.u = "caf\u00e9 \"q\"";.x = [];.y = {};.["a b"][0].k = 1;.["a b"][1] = 2;'
assert_eq_file_inline "json_paths_scalar_root" "$(printf '42' > "$TMP/jscalar.json"; "$VV" --json-paths "$TMP/jscalar.json")" ". = 42"
# NDJSON: each record pretty-printed in turn; paths prefixed .[i].
assert_eq_file_inline "json_paths_ndjson" "$("$VV" --json-paths "$TMP/j.ndjson" | head -3 | tr '\n' ';')" \
    '.[0].id = 1;.[0].name = "alice";.[1].id = 2;'
assert_eq_file_inline "json_pretty_ndjson_records" "$("$VV" "$TMP/j.ndjson" | grep -c '^{')" "3"
# Malformed: the valid prefix is printed, the line is ended, the error names
# byte / line / column, exit 1 — never a silent truncation.
JB_OUT=$("$VV" "$TMP/jbad.json" 2>"$TMP/jbad.err"); JB_RC=$?
assert_eq_file_inline "json_pretty_malformed_exit_1" "$JB_RC" "1"
assert_contains "json_pretty_malformed_message" "$(cat "$TMP/jbad.err")" "invalid JSON at byte 14 (line 1, column 15): unexpected end of input"
assert_contains "json_pretty_malformed_prefix" "$JB_OUT" '"a": 1'
assert_contains "json_pretty_trailing_comma" "$(printf '{"a":1,}' | "$VV" - 2>&1)" "expected a string key"
# Compressed files and stdin (plain, gzip) give the same document.
gzip -c "$JD" > "$TMP/jdoc.json.gz"
assert_eq_file_inline "json_pretty_gz" "$("$VV" "$TMP/jdoc.json.gz" | md5sum)" "$(md5sum < "$TMP/jdoc.expected")"
assert_eq_file_inline "json_pretty_stdin" "$(cat "$JD" | "$VV" - | md5sum)" "$(md5sum < "$TMP/jdoc.expected")"
assert_eq_file_inline "json_pretty_stdin_gz" "$(gzip -c "$JD" | "$VV" - | md5sum)" "$(md5sum < "$TMP/jdoc.expected")"
# JSON on stdin is recognised by content: table modes read it as records
# (it used to go to the TSV reader); a TSV whose first cell is "[1]" or
# "[x]" is still a TSV.
assert_eq_file_inline "json_stdin_tsv_matches_file" "$(cat "$TMP/j.ndjson" | "$VV" - --tsv)" "$("$VV" "$TMP/j.ndjson" --tsv)"
assert_eq_file_inline "json_stdin_not_tsv_lookalike" "$(printf '[1]\tfoo\n2\t3\n' | "$VV" - --tsv --no-header)" "$(printf '2\t3')"
assert_eq_file_inline "json_stdin_not_tsv_bracket" "$(printf '[x]\tb\n1\t2\n' | "$VV" - --tsv --no-header)" "$(printf '1\t2')"
# Table flags keep today's table: -t, -n, --no-tree, --count, --schema.
assert_contains "json_table_flag_t" "$("$VV" -t "$TMP/j.ndjson")" "alice"
assert_contains "json_table_flag_n" "$("$VV" -n 2 "$TMP/j.ndjson")" "│"
assert_contains "json_table_flag_no_tree" "$("$VV" --no-tree "$TMP/j.ndjson")" "│"
assert_eq_file_inline "json_table_flag_count" "$("$VV" --count "$TMP/j.ndjson")" "3"
# --pretty / --json-paths: conflicts are errors (exit 1), not ignored flags.
assert_exit_code "json_pretty_with_tsv" 1 "$VV" --pretty --tsv "$JD"
assert_exit_code "json_paths_with_filter" 1 "$VV" --json-paths --filter 'a > 1' "$JD"
assert_exit_code "json_pretty_and_paths" 1 "$VV" --pretty --json-paths "$JD"
assert_exit_code "json_pretty_not_json" 1 "$VV" --pretty "$DATA/tiny.parquet"
assert_exit_code "json_pretty_stdin_not_json" 1 sh -c "printf 'a\tb\n1\t2\n' | '$VV' --pretty -"
# A 300,000-element array streams: the last path is right and memory stays
# far below the input size times a constant (no tree is built).
if command -v python3 >/dev/null 2>&1; then
    python3 -c "
import sys
with open(sys.argv[1], 'w') as f:
    f.write('[' + ','.join('{\"i\":%d,\"s\":\"%s\"}' % (i, 'x' * 40) for i in range(300000)) + ']')" "$TMP/jbig.json"
    assert_eq_file_inline "json_paths_big_array" "$("$VV" --json-paths "$TMP/jbig.json" | tail -1)" \
        ".[299999].s = \"$(printf 'x%.0s' $(seq 1 40))\""
    # GNU time only (BSD / macOS time has no -f).
    # Measured against a two-element array, so a sanitizer build's fixed
    # overhead (~180 MB under ASan) does not count: the 18 MB input may add
    # at most 100 MB (a tree of it would add several hundred).
    if /usr/bin/time -f '%M' true >/dev/null 2>&1; then
        printf '[{"i":0},{"i":1}]' > "$TMP/jsmall.json"
        JSMALL_KB=$( { /usr/bin/time -f '%M' "$VV" "$TMP/jsmall.json" > /dev/null; } 2>&1 | tail -1)
        JBIG_KB=$( { /usr/bin/time -f '%M' "$VV" "$TMP/jbig.json" > /dev/null; } 2>&1 | tail -1)
        if [ $(( ${JBIG_KB:-0} - ${JSMALL_KB:-0} )) -lt 100000 ]; then
            PASS=$((PASS+1)); echo "  ok    json_pretty_big_array_memory"
        else
            FAIL=$((FAIL+1)); echo "  FAIL  json_pretty_big_array_memory (${JBIG_KB} KB, ${JSMALL_KB} KB for 2 elements)"
        fi
        rm -f "$TMP/jsmall.json"
    fi
    rm -f "$TMP/jbig.json"
fi
# --text is the escape hatch: a .json shown as raw source, not parsed.
JTEXT=$("$VV" --text --no-header "$TMP/j.json")
assert_contains "json_text_shows_raw_source" "$JTEXT" '[{"id":1,"name":"alice"}'

echo
echo '── --check / --diff ───────────────────────────────────'
# --check: the first file is the reference; the others are checked for
# naming, sequences the reference lacks, lengths and assembly.
CK="$TMP/check"; mkdir -p "$CK"
printf '@SQ\tSN:chr1\tLN:248956422\n@SQ\tSN:chr2\tLN:242193529\n' > "$CK/hg38.sam"
printf '@SQ\tSN:chr1\tLN:249250621\n@SQ\tSN:chr2\tLN:243199373\n' > "$CK/hg19.sam"
printf 'chr1\t10\t20\nchr2\t5\t9\n' > "$CK/ok.bed"
printf '1\t10\t20\n2\t5\t9\n' > "$CK/plain.bed"
printf 'chr1\t10\t20\nchrUn_x\t5\t9\n' > "$CK/extra.bed"
printf 'chr1\t248956422\t6\t60\t61\nchr2\t242193529\t0\t60\t61\n' > "$CK/ref.fa.fai"; : > "$CK/ref.fa"
assert_exit_code "check_compatible_exit" 0 "$VV" --check "$CK/hg38.sam" "$CK/ok.bed" "$CK/ref.fa"
CHECK_OUT=$("$VV" --check "$CK/hg38.sam" "$CK/ok.bed" "$CK/ref.fa")
assert_contains "check_reference_line" "$CHECK_OUT" \
    "hg38.sam  2 sequences from the header, chr1 naming, GRCh38 / hg38 (Homo sapiens)  (the reference)"
assert_contains "check_bed_from_data" "$CHECK_OUT" "ok.bed    2 sequences from the data (column 'Chr'), chr1 naming  ok"
assert_contains "check_fai" "$CHECK_OUT" "ref.fa    2 sequences from the index (.fai), chr1 naming, GRCh38 / hg38 (Homo sapiens)  ok"
assert_exit_code "check_mismatch_exit" 1 "$VV" --check "$CK/hg38.sam" "$CK/hg19.sam" "$CK/plain.bed" "$CK/extra.bed"
CHECK_BAD=$("$VV" --check "$CK/hg38.sam" "$CK/hg19.sam" "$CK/plain.bed" "$CK/extra.bed")
assert_contains "check_lengths" "$CHECK_BAD" "2 of another length: chr1 249250621 vs 248956422, chr2 243199373 vs 242193529"
assert_contains "check_assembly" "$CHECK_BAD" "assembly: GRCh37 / hg19 (Homo sapiens), hg38.sam GRCh38 / hg38 (Homo sapiens)"
assert_contains "check_naming" "$CHECK_BAD" "naming: plain.bed writes 1, hg38.sam chr1"
assert_contains "check_missing" "$CHECK_BAD" "1 not in hg38.sam: chrUn_x"
refute_contains "check_alias_not_missing" "$CHECK_BAD" "not in hg38.sam: 1"
CHECK_FMT=$("$VV" --check "$DATA/tiny.bam" "$DATA/tiny.vcf.gz" "$DATA/tiny.bed" "$DATA/tiny.bw" "$DATA/tiny.2bit" 2>&1)
assert_contains "check_vcf_header" "$CHECK_FMT" "tiny.vcf.gz  2 sequences from the header, chr1 naming  ok"
assert_contains "check_bigwig" "$CHECK_FMT" "tiny.bw      2 sequences from the header, chr1 naming  MISMATCH"
assert_contains "check_2bit" "$CHECK_FMT" "tiny.2bit    "
assert_contains "check_tabix_names" "$("$VV" --check "$DATA/tiny.bam" "$DATA/tiny.ens.bed.gz" 2>&1)" \
    "tiny.ens.bed.gz  2 sequences from the index (tabix), 1 naming  MISMATCH"
assert_contains "check_json" "$("$VV" --check --json "$CK/hg38.sam" "$CK/plain.bed")" \
    "\"compatible\": false, \"files\": [{\"path\": \"$CK/hg38.sam\", \"source\": \"header\", \"contigs\": 2, \"naming\": \"chr\""
assert_exit_code "check_one_file" 2 "$VV" --check "$CK/hg38.sam"
assert_exit_code "check_no_chrom" 1 "$VV" --check "$CK/hg38.sam" "$DATA/tiny.csv"

# --diff: two tables by value, in any formats.
DF="$TMP/diff"; mkdir -p "$DF"
"$VV" --csv "$DATA/tiny.parquet" > "$DF/a.csv"
sed 's/^chr1,1100,/chr1,1101,/' "$DF/a.csv" > "$DF/b.csv"
head -n 15 "$DF/a.csv" > "$DF/short.csv"
assert_eq_file_inline "diff_conversion_same" "$("$VV" --diff "$DATA/tiny.parquet" "$DF/a.csv" | head -n 1)" "same: 20 rows, 5 columns"
assert_exit_code "diff_conversion_same_exit" 0 "$VV" --diff "$DATA/tiny.parquet" "$DF/a.csv"
assert_contains "diff_type_noted" "$("$VV" --diff "$DATA/tiny.parquet" "$DF/a.csv")" \
    "note: type of Score: float in tiny.parquet, double in a.csv"
assert_eq_file_inline "diff_cell" "$("$VV" --diff "$DF/a.csv" "$DF/b.csv")" \
    "$(printf 'rows that differ: 1 of 20 compared (1 cells)\nrow\tcolumn\ta.csv\tb.csv\n2\tStart\t1100\t1101')"
assert_exit_code "diff_cell_exit" 1 "$VV" --diff "$DF/a.csv" "$DF/b.csv"
assert_contains "diff_rows" "$("$VV" --diff "$DF/a.csv" "$DF/short.csv")" "rows: 20 in a.csv, 14 in short.csv"
assert_contains "diff_columns" "$("$VV" --select Chr,Start --diff "$DF/a.csv" "$DATA/tiny.parquet"; "$VV" --diff "$DATA/tiny.parquet" "$DF/a.csv" --select Chr,Start,Tags)" "same: 20 rows, 2 columns"
"$VV" --select Chr,Start,End --parquet "$DF/three.parquet" "$DATA/tiny.parquet" 2>/dev/null
assert_contains "diff_only_in" "$("$VV" --diff "$DATA/tiny.parquet" "$DF/three.parquet")" "columns only in tiny.parquet: Score, Tags"
assert_eq_file_inline "diff_filter_both" "$("$VV" --diff --filter 'Chr == "chr1"' "$DF/a.csv" "$DF/b.csv" | head -n 1)" "rows that differ: 1 of 12 compared (1 cells)"
assert_eq_file_inline "diff_filter_hides" "$("$VV" --diff --filter 'Chr == "chr2"' "$DF/a.csv" "$DF/b.csv" | head -n 1)" "same: 8 rows, 5 columns"
assert_contains "diff_json" "$("$VV" --diff --json "$DF/a.csv" "$DF/b.csv")" \
    "\"rows_differing\": 1, \"cells_differing\": 1, \"first_differences\": [{\"row\": 2, \"column\": \"Start\", \"a\": \"1100\", \"b\": \"1101\"}]"
assert_exit_code "diff_one_file" 2 "$VV" --diff "$DF/a.csv"

echo '── Directory / partitioned-dataset input ──────────────'
# A directory concatenates its data files (recursively, filename order), skipping
# Spark noise (_SUCCESS, .crc) and hidden files.
DS="$TMP/ds_plain"
rm -rf "$DS"; mkdir -p "$DS"
printf 'id,name\n1,alice\n2,bob\n'  > "$DS/part-00.csv"
printf 'id,name\n3,carol\n4,dave\n' > "$DS/part-01.csv"
: > "$DS/_SUCCESS"; : > "$DS/.part-00.csv.crc"
assert_eq_file_inline "dataset_plain_count" "$("$VV" --count "$DS")" "4"
DS_OUT=$("$VV" --tsv --no-header "$DS")
assert_eq_file_inline "dataset_plain_concat" "$DS_OUT" \
    "$(printf '1\talice\n2\tbob\n3\tcarol\n4\tdave')"
# Directories named _… or .… are skipped whole: a Spark job's _temporary/
# parts (unfinished, or duplicates of the committed ones) are not rows, and
# a JSON log in them no longer makes the directory "mix" formats.
mkdir -p "$DS/_temporary/0" "$DS/.ipynb_checkpoints"
printf 'id,name\n9,zed\n' > "$DS/_temporary/0/part-00.csv"
printf '{"a": 1}\n' > "$DS/_temporary/0/log.json"
printf 'id,name\n8,yan\n' > "$DS/.ipynb_checkpoints/part-02.csv"
assert_eq_file_inline "dataset_skips_hidden_dirs" "$("$VV" --count "$DS")" "4"
# A Delta Lake table is named as one, not concatenated (its log says which
# Parquet files are live) nor refused as a json / parquet mix.
DDL="$TMP/ds_delta"; rm -rf "$DDL"; mkdir -p "$DDL/_delta_log"
cp "$DATA/tiny.parquet" "$DDL/part-00000.snappy.parquet"
printf '{"add": {"path": "part-00000.snappy.parquet"}}\n' > "$DDL/_delta_log/00000000000000000000.json"
assert_exit_code "dataset_delta_refused" 1 "$VV" --count "$DDL"
assert_contains "dataset_delta_message" "$("$VV" --count "$DDL" 2>&1)" \
    "a Delta Lake table: which of its Parquet files hold the current rows is in _delta_log/"

# Hive key=value directories become columns, constant within each file. An
# all-integer key (year) is an int64 column — so it filters numerically; a value
# with a leading zero (month=01) stays a string, preserving the zero.
DH="$TMP/ds_hive"
rm -rf "$DH"
mkdir -p "$DH/year=2020/month=01" "$DH/year=2020/month=02" "$DH/year=2021/month=01"
printf 'id,val\n1,10\n' > "$DH/year=2020/month=01/p.csv"
printf 'id,val\n2,20\n' > "$DH/year=2020/month=02/p.csv"
printf 'id,val\n3,30\n' > "$DH/year=2021/month=01/p.csv"
assert_eq_file_inline "dataset_hive_count" "$("$VV" --count "$DH")" "3"
DH_SCH=$("$VV" --schema "$DH" 2>&1)
assert_contains "dataset_partition_int_type"    "$DH_SCH" "$(printf 'year    int64')"
assert_contains "dataset_partition_string_type" "$DH_SCH" "$(printf 'month   string')"
# Leading zero preserved (string), and numeric filter on the int partition.
DH_MONTH=$("$VV" --tsv --no-header --select month "$DH" | sort -u | tr '\n' ' ')
assert_eq_file_inline "dataset_partition_leading_zero" "$DH_MONTH" "01 02 "
DH_YEAR=$("$VV" --tsv --no-header --select id --filter 'year == 2020' "$DH" | tr '\n' ' ')
assert_eq_file_inline "dataset_partition_numeric_filter" "$DH_YEAR" "1 2 "
# Footer names the format group and partition keys.
DH_FOOT=$("$VV" --color=never "$DH" 2>&1)
assert_contains "dataset_footer" "$DH_FOOT" "dataset (csv)"
assert_contains "dataset_footer_partitions" "$DH_FOOT" "Partitions: year, month"
# An integer partition key is a label: the table / TUI show 2020, not 2_020.
assert_contains "dataset_partition_no_grouping" "$DH_FOOT" "2020"
refute_contains "dataset_partition_no_grouping_2" "$DH_FOOT" "2_020"

# A Parquet dataset — same concatenation, string partition (non-integer values).
DP="$TMP/ds_pq"
rm -rf "$DP"; mkdir -p "$DP/g=a" "$DP/g=b"
"$VV" --parquet "$DP/g=a/p.parquet" "$DS/part-00.csv" >/dev/null 2>&1
"$VV" --parquet "$DP/g=b/p.parquet" "$DS/part-01.csv" >/dev/null 2>&1
if [ -f "$DP/g=a/p.parquet" ]; then
    assert_eq_file_inline "dataset_parquet_count" "$("$VV" --count "$DP")" "4"
    DP_G=$("$VV" --tsv --no-header --select g "$DP" | sort -u | tr '\n' ' ')
    assert_eq_file_inline "dataset_parquet_partition" "$DP_G" "a b "
fi

# Streaming: eviction to a one-batch window must not change the row count.
if python3 -c 'import pyarrow' 2>/dev/null; then
    LAZY_TUI=()
    [ -n "$TUI_PTY" ] && LAZY_TUI=(--tui)
    bg_check lazy_reader_paging python3 "$HERE/lazy_reader_check.py" "$VV" "$DATA" "$(bg_dir lazy_reader_paging)" "${LAZY_TUI[@]}"
fi
assert_eq_file_inline "dataset_eviction_count" \
    "$(VV_STREAM_BATCH_CAP=1 "$VV" --count "$DH")" "3"

# Error paths, each a clean non-zero exit.
DE="$TMP/ds_empty"; rm -rf "$DE"; mkdir -p "$DE"
assert_exit_code "dataset_empty_exits_1" 1 "$VV" --count "$DE"
DNODATA="$TMP/ds_nodata"; rm -rf "$DNODATA"; mkdir -p "$DNODATA"; : > "$DNODATA/_SUCCESS"
assert_exit_code "dataset_no_data_exits_1" 1 "$VV" --count "$DNODATA"
DMIX="$TMP/ds_mixed"; rm -rf "$DMIX"; mkdir -p "$DMIX"
printf 'a\n1\n' > "$DMIX/x.csv"; cp "$DH/year=2020/month=01/p.csv" "$DMIX/keep.csv"
cp "$DP/g=a/p.parquet" "$DMIX/y.parquet" 2>/dev/null || : > "$DMIX/y.parquet"
DMIX_ERR=$("$VV" --count "$DMIX" 2>&1 || true)
assert_contains "dataset_mixed_formats_message" "$DMIX_ERR" "single format"
DINC="$TMP/ds_incons"; rm -rf "$DINC"; mkdir -p "$DINC/year=2020" "$DINC/plain"
printf 'a\n1\n' > "$DINC/year=2020/p.csv"; printf 'a\n2\n' > "$DINC/plain/p.csv"
assert_exit_code "dataset_inconsistent_partitions_exits_1" 1 "$VV" --count "$DINC"
# -r is not supported on a directory dataset.
DR_ERR=$("$VV" -r chr1:1-2 "$DH" 2>&1 || true)
assert_contains "dataset_region_rejected" "$DR_ERR" "not supported on a directory"
# A partition key that also names a data column must not desync the schema from
# the batches (it appears twice rather than crashing).
DCOL="$TMP/ds_collide"; rm -rf "$DCOL"; mkdir -p "$DCOL/g=x"
printf 'g,v\ndata,1\n' > "$DCOL/g=x/p.csv"
assert_exit_zero "dataset_partition_name_collision" "$VV" --count "$DCOL"

echo
echo "── --schema / --describe / --select / --filter / --json ─"
SCHEMA_OUT=$("$VV" --schema "$DATA/tiny.lociss")
assert_contains "schema_has_chromosome" "$SCHEMA_OUT" "Chromosome"
assert_contains "schema_has_maxendsofar" "$SCHEMA_OUT" "MaxEndSoFar"
# Header detection: a header row of word-like float tokens (nan / inf / hex)
# must be kept as column NAMES, not mistaken for headerless numeric data.
# strtod() accepts those, so the real header used to be dropped.
WORDHDR="$TMP/wordhdr.csv"
printf 'nan,inf\n1,2\n3,4\n' > "$WORDHDR"
WORDHDR_SCHEMA=$("$VV" --schema "$WORDHDR" 2>&1)
assert_contains "header_nan_kept_as_column_name" "$WORDHDR_SCHEMA" "nan"
assert_contains "header_inf_kept_as_column_name" "$WORDHDR_SCHEMA" "inf"
# A genuinely headerless numeric CSV is still detected (auto-named f0/f1), so
# the first data row isn't consumed as a header.
NUMDATA="$TMP/numdata.csv"
printf '1,2\n3,4\n5,6\n' > "$NUMDATA"
NUMDATA_SCHEMA=$("$VV" --schema "$NUMDATA" 2>&1)
assert_contains "headerless_numeric_autogen_f0" "$NUMDATA_SCHEMA" "f0"
rm -f "$WORDHDR" "$NUMDATA"
# Type inference must not drop leading zeros: a column of values like 007 is a
# code/ID, not the integer 7. Such columns are read as utf8 (string); ordinary
# numeric columns and scientific notation are left numeric.
IDZ="$TMP/idzeros.csv"
printf 'id,sample,score\n007,100,0.5\n012,250,0.75\n003,9999,0.1\n' > "$IDZ"
IDZ_ID=$("$VV" --schema "$IDZ" 2>&1 | awk '/^id[[:space:]]/{print $2; exit}')
assert_eq_file_inline "leading_zero_id_is_string"  "$IDZ_ID" "string"
IDZ_SAMPLE=$("$VV" --schema "$IDZ" 2>&1 | awk '/^sample[[:space:]]/{print $2; exit}')
assert_eq_file_inline "normal_int_col_unchanged"   "$IDZ_SAMPLE" "int64"
IDZ_TSV=$("$VV" --tsv --no-header "$IDZ" 2>&1)
assert_contains "leading_zero_value_preserved"     "$IDZ_TSV" "007"
rm -f "$IDZ"
# Headerless + leading-zero: no header, first column is a leading-zero ID. The
# headerless retry autogenerates f0/f1, so the forced-string set is recomputed
# under that naming — otherwise the retry dropped the zeros (007 -> 7) while the
# header path preserved them.
HLZ="$TMP/headerless_lz.csv"
printf '007,1.5\n042,2.5\n003,9.1\n' > "$HLZ"
HLZ_F0=$("$VV" --schema "$HLZ" 2>&1 | awk '/^f0[[:space:]]/{print $2; exit}')
assert_eq_file_inline "headerless_leading_zero_is_string" "$HLZ_F0" "string"
HLZ_TSV=$("$VV" --tsv --no-header "$HLZ" 2>&1)
assert_contains "headerless_leading_zero_preserved" "$HLZ_TSV" "007"
# The plain-numeric second column must stay numeric (no over-forcing).
HLZ_F1=$("$VV" --schema "$HLZ" 2>&1 | awk '/^f1[[:space:]]/{print $2; exit}')
assert_eq_file_inline "headerless_lz_other_col_numeric" "$HLZ_F1" "double"
rm -f "$HLZ"
# Scientific notation must stay numeric (forcing it to string would corrupt
# legitimate numeric data — explicitly out of scope).
SCI="$TMP/sci.csv"
printf 'p\n1e5\n2e5\n' > "$SCI"
SCI_TYPE=$("$VV" --schema "$SCI" 2>&1 | awk '/^p[[:space:]]/{print $2; exit}')
assert_eq_file_inline "scientific_notation_stays_numeric" "$SCI_TYPE" "double"
rm -f "$SCI"
# csv_buffer_to_table path (markdown / xlsx / ods / html tables): same fix.
IDZMD="$TMP/idzeros.md"
printf '| id | n |\n|----|---|\n| 007 | 1 |\n| 012 | 2 |\n' > "$IDZMD"
IDZMD_OUT=$("$VV" --color=never "$IDZMD" 2>&1)
assert_contains "leading_zero_preserved_markdown"  "$IDZMD_OUT" "007"
rm -f "$IDZMD"
DESCRIBE_OUT=$("$VV" --describe "$DATA/tiny.lociss")
assert_contains "describe_has_columns_header" "$DESCRIBE_OUT" "Column"
assert_contains "describe_has_distinct_for_string" "$DESCRIBE_OUT" "Chromosome"
# --describe must summarise the WHOLE table, not just the first head_rows (10)
# preview rows. tiny.parquet has 20 rows → the per-column Count must read 20.
DESC_COUNT=$("$VV" --describe "$DATA/tiny.parquet" 2>&1 \
             | awk '/^Chr[[:space:]]/{print $3; exit}')
assert_eq_file_inline "describe_scans_all_rows" "$DESC_COUNT" "20"
# An explicit -n still caps the describe scan.
DESC_N=$("$VV" --describe -n 5 "$DATA/tiny.parquet" 2>&1 \
         | awk '/^Chr[[:space:]]/{print $3; exit}')
assert_eq_file_inline "describe_honors_explicit_head_rows" "$DESC_N" "5"

# --count: row count and exit (metadata-fast; honours -r region and --filter).
assert_eq_file_inline "count_parquet"        "$("$VV" --count "$DATA/tiny.parquet")" "20"
assert_eq_file_inline "count_filter"         "$("$VV" --count --filter 'Start >= 1100' "$DATA/tiny.parquet")" "18"
if [ -f "$DATA/tiny.v4.lociss" ]; then
    assert_eq_file_inline "count_region"     "$("$VV" --count -r chr1:0-160 "$DATA/tiny.v4.lociss")" "2"
fi

# --describe --tsv / --csv / --md: a row per column.
assert_eq_file_inline "describe_tsv" "$("$VV" --describe --tsv --select Chr,Start --percentiles 50 "$DATA/tiny.parquet" | tr '\t\n' ',;')" \
    "column,type,count,nulls,min,max,mean,sum,std,50%,percentiles_sampled,distinct;Chr,string,20,0,chr1,chr2,,,,,,2;Start,int64,20,0,100,11100,4800,96000,3278.317925560703,4600,false,;"
assert_eq_file_inline "describe_csv_no_header" \
    "$("$VV" --describe --csv --no-header --percentiles '' --select Tags "$DATA/tiny.parquet")" \
    'Tags,list<element: string>,20,0,[TF],[promoter],,,,5'
assert_eq_file_inline "describe_csv_dates" "$(printf 'd\n2024-01-01\n2024-01-03\n\n' > "$TMP/dd.csv"; "$VV" --describe --csv --no-header --percentiles 50 "$TMP/dd.csv")" \
    "d,date32[day],2,0,2024-01-01,2024-01-03,2024-01-02,,,2024-01-02,false,"
assert_eq_file_inline "describe_md" "$("$VV" --describe --md --percentiles '' --select Chr "$DATA/tiny.parquet" | tail -1)" \
    "| Chr | string | 20 | 0 | chr1 | chr2 |  | 2 |"

# --describe --json / --ndjson: machine-readable per-column stats. Validate with
# python's json parser + spot-check exact numeric min/max (not %.6g-rounded).
if command -v python3 >/dev/null 2>&1; then
    DJ=$("$VV" --describe --json "$DATA/tiny.parquet")
    assert_exit_zero "describe_json_parses" python3 -c "import sys,json; json.loads(sys.argv[1])" "$DJ"
    # Start is int64 100..11100; JSON must carry exact integers, not 1.11e+04.
    START_MINMAX=$(printf '%s' "$DJ" | python3 -c "import sys,json; d={c['column']:c for c in json.load(sys.stdin)}; s=d['Start']; print(s['min'],s['max'],s['numeric'])")
    assert_eq_file_inline "describe_json_exact_ints" "$START_MINMAX" "100 11100 True"
    # ndjson: every line is its own object; string column reports distinct count.
    NDJ=$("$VV" --describe --ndjson "$DATA/tiny.parquet")
    assert_exit_zero "describe_ndjson_parses" python3 -c "import sys; import json; [json.loads(l) for l in sys.stdin if l.strip()]" <<<"$NDJ"
    CHR_DISTINCT=$(printf '%s' "$NDJ" | python3 -c "import sys,json; rows=[json.loads(l) for l in sys.stdin if l.strip()]; d={c['column']:c for c in rows}; print(d['Chr']['distinct'], d['Chr']['numeric'])")
    assert_eq_file_inline "describe_ndjson_distinct" "$CHR_DISTINCT" "2 False"
    # Std (n - 1) and percentiles (linear interpolation, R type 7 / NumPy's
    # default): Score is 0, 0.05, ..., 0.95; numpy.percentile gives 0.2375 /
    # 0.475 / 0.7125 and std(ddof=1) 0.29580. Score is float32, hence %.4f.
    SCORE_PCT=$(printf '%s' "$DJ" | python3 -c "import sys,json; d={c['column']:c for c in json.load(sys.stdin)}['Score']; p=d['percentiles']; print('%.4f %.4f %.4f %.5f %s' % (p['25%'], p['50%'], p['75%'], d['std'], d['percentiles_sampled']))")
    assert_eq_file_inline "describe_json_percentiles" "$SCORE_PCT" "0.2375 0.4750 0.7125 0.29580 False"
    # The sum of a numeric column; an integer column's is an exact integer.
    SUMS=$(printf '%s' "$DJ" | python3 -c "import sys,json; d={c['column']:c for c in json.load(sys.stdin)}; print(d['Start']['sum'], '%.4f' % d['Score']['sum'], 'sum' in d['Chr'])")
    assert_eq_file_inline "describe_json_sum" "$SUMS" "96000 9.5000 False"
    # --percentiles picks the columns: 0 and 100 are min and max; 99.5% sits
    # between the two largest values.
    CUSTOM_PCT=$("$VV" --describe --select Start --percentiles 0,99.5,100 --ndjson "$DATA/tiny.parquet" \
        | python3 -c "import sys,json; d=json.loads(sys.stdin.read()); print(sorted(d['percentiles'].items()) == sorted({'0%': d['min'], '99.5%': d['percentiles']['99.5%'], '100%': d['max']}.items()), list(d['percentiles']))")
    assert_eq_file_inline "describe_custom_percentiles" "$CUSTOM_PCT" "True ['0%', '99.5%', '100%']"
    # Past the value budget the percentiles come from a uniform sample and say
    # so: "~" in the table, percentiles_sampled in JSON.
    SAMPLED=$(VV_DESCRIBE_SAMPLE_CAP=4 "$VV" --describe --select Start --ndjson "$DATA/tiny.parquet" \
        | python3 -c "import sys,json; print(json.loads(sys.stdin.read())['percentiles_sampled'])")
    assert_eq_file_inline "describe_percentiles_sampled_json" "$SAMPLED" "True"
fi
DPCT_TXT=$("$VV" --describe --color=never "$DATA/tiny.parquet")
assert_contains "describe_has_std_column" "$DPCT_TXT" "Std"
assert_contains "describe_has_median_column" "$DPCT_TXT" "50%"
assert_contains "describe_percentiles_sampled_text" \
    "$(VV_DESCRIBE_SAMPLE_CAP=4 "$VV" --describe --select Start --color=never "$DATA/tiny.parquet")" "~"
# No numeric column shown: no Std / percentile columns. An empty list drops
# the percentiles but keeps Std.
refute_contains "describe_no_numeric_no_std" \
    "$("$VV" --describe --select Chr --color=never "$DATA/tiny.parquet")" "Std"
DNOPCT=$("$VV" --describe --percentiles '' --color=never "$DATA/tiny.parquet")
refute_contains "describe_empty_percentiles" "$DNOPCT" "%"
assert_contains "describe_empty_percentiles_keeps_std" "$DNOPCT" "Std"
assert_exit_code "percentiles_out_of_range" 2 "$VV" --describe --percentiles 101 "$DATA/tiny.parquet"
assert_exit_code "percentiles_not_a_number" 2 "$VV" --describe --percentiles 25,x "$DATA/tiny.parquet"
assert_exit_code "percentiles_needs_describe" 2 "$VV" --percentiles 50 "$DATA/tiny.parquet"
# A null is not a value: 1.5 / 2.5 / 3.5 and a null have median 2.5. One
# value has no standard deviation ("-").
DNULL="$TMP/dnull.csv"
printf 'v,w\n1.5,7\nnan,\n2.5,\n3.5,\n' > "$DNULL"
assert_eq_file_inline "describe_median_skips_null" \
    "$("$VV" --describe --select v --percentiles 50 --color=never "$DNULL" | awk 'NR==3 {print $9}')" "2.5"
assert_eq_file_inline "describe_std_needs_two" \
    "$("$VV" --describe --select w --color=never "$DNULL" | awk 'NR==3 {print $8}')" "-"
rm -f "$DNULL"
# Temporal/decimal columns are numeric: the value extractor must read date /
# timestamp / decimal (previously skipped → blank stats, blank heatmap).
if [ -f "$DATA/tiny.temporal.parquet" ]; then
    TEMP_DESC=$("$VV" --describe "$DATA/tiny.temporal.parquet" 2>&1)
    # decimal128(10,2) min/max with scale honoured.
    assert_contains "describe_decimal_min_scaled" "$TEMP_DESC" "0.01"
    assert_contains "describe_decimal_max_scaled" "$TEMP_DESC" "99.99"
    # date32(2024-01-01) (19723 days since the epoch): the date column yields
    # a min/max, shown as the date rather than the day count.
    assert_contains "describe_date_extracts" "$TEMP_DESC" "2024-01-01"
    # --heatmap must treat date/timestamp/decimal as plottable numeric columns.
    TEMP_HM=$("$VV" --heatmap --image-mode ascii "$DATA/tiny.temporal.parquet" 2>&1)
    refute_contains "heatmap_accepts_temporal_cols" "$TEMP_HM" "no numeric columns"
fi
# --heatmap draws --filter's rows and --select's columns.
HM_OUT=$("$VV" --heatmap --image-mode ascii --select Start,End --filter 'Start >= 1000' "$DATA/tiny.parquet" 2>&1 | head -1)
assert_contains "heatmap_filter_select" "$HM_OUT" "18 rows × 2 cols  range [1100, 11200]"
SELECT_OUT=$("$VV" --tsv --no-header --select Chromosome,Score "$DATA/tiny.lociss" \
             | head -1)
assert_eq_file_inline "select_two_cols" "$SELECT_OUT" "chr1	0.5"
FILTER_OUT=$("$VV" --tsv --no-header --filter 'Score > 0.4' "$DATA/tiny.lociss" \
             | wc -l | tr -d ' ')
assert_eq_file_inline "filter_keeps_3_rows" "$FILTER_OUT" "3"
JSON_OUT=$("$VV" --ndjson --select Chromosome,Start "$DATA/tiny.lociss" \
           | head -1)
assert_eq_file_inline "ndjson_one_object_per_line" "$JSON_OUT" '{"Chromosome": "chr1", "Start": 100}'
BAD_COL=$("$VV" --select Bogus "$DATA/tiny.lociss" 2>&1 || true)
assert_contains "select_unknown_column_errors" "$BAD_COL" "unknown"
BAD_FILTER=$("$VV" --tsv --filter 'BogusCol > 0' "$DATA/tiny.lociss" 2>&1 || true)
assert_contains "filter_unknown_column_errors" "$BAD_FILTER" "unknown"

# ── --expand: packed key=value columns become real columns ───────────────────
# VCF INFO and GFF/GTF attributes carry the actual payload of those formats as
# one opaque string. The TUI had a display-only expansion; every export path,
# libvvcore and the Qt GUI saw only the blob.
#
# VCF: keys and types come from the ##INFO=<...> declarations, which is
# authoritative and needs no data scan.
EXP_HDR=$("$VV" --tsv --expand INFO "$DATA/tiny.vcf" 2>/dev/null | head -1)
assert_contains "expand_vcf_adds_key_column" "$EXP_HDR" "AF"
# The raw blob is KEPT and column indices are unchanged, so anything that
# worked before still works.
assert_contains "expand_vcf_keeps_raw_column" "$EXP_HDR" "INFO"
assert_eq_file_inline "expand_vcf_select_key" \
    "$("$VV" --tsv --no-header --expand INFO --select AF "$DATA/tiny.vcf" 2>/dev/null | paste -sd, -)" \
    "0.5,0.1,0.3,0.2"
# The point of the whole feature: the key reaches --filter.
assert_eq_file_inline "expand_vcf_filter_on_key" \
    "$("$VV" --count --expand INFO --filter 'AF > 0.2' "$DATA/tiny.vcf" 2>/dev/null)" "2"
# Typing comes from the header: Type=Float -> double, not string.
"$VV" --schema --json --expand INFO "$DATA/tiny.vcf" 2>/dev/null | python3 -c "
import json,sys
cols = {c['name']: c['type'] for c in json.load(sys.stdin)['columns']}
assert cols['AF'] == 'double', cols['AF']
" 2>/dev/null && { PASS=$((PASS+1)); echo "  ok    expand_vcf_types_from_header"; } \
   || { FAIL=$((FAIL+1)); echo "  FAIL  expand_vcf_types_from_header"; }

# Chromosome names numeric in the first block (Ensembl: 1 … 22) and text
# later (X, GL000008.2) stay text: the column used to be inferred int64 and
# the read failed at the first other name. GFF3's `###` / `#` lines between
# records are skipped, and `##FASTA` ends the records. 1 MiB blocks put only
# numeric names in the first.
awk 'BEGIN { print "##fileformat=VCFv4.2"; print "#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO"
             for (i = 0; i < 60000; i++) printf "%d\t%d\t.\tA\tG\t50\tPASS\tDP=10\n", 1 + int(i * 22 / 60000), i * 10 + 1
             print "X\t5\t.\tA\tG\t50\tPASS\tDP=10" }' > "$TMP/ens.vcf"
assert_eq_file_inline "vcf_numeric_then_text_chrom" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --tsv --no-header "$TMP/ens.vcf" 2>&1 | tail -1 | cut -f1,2)" "$(printf 'X\t5')"
# QUAL is a number with "." for missing, and the sample columns are text,
# whatever the first block holds: whole-number QUALs and a haploid GT of
# 0 / 1 were inferred int64, and the later "." / "30.5" / "./." failed the
# read ("CSV conversion error to int64"). A "." QUAL in the first block made
# the column text, so `QUAL > 48` matched nothing and sorted as text.
{ printf '##fileformat=VCFv4.2\n##FORMAT=<ID=GT,Number=1,Type=String,Description="g">\n'
  printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\n'
  awk 'BEGIN { for (i = 1; i <= 60000; i++) printf "chr1\t%d\t.\tA\tC\t%d\tPASS\t.\tGT\t%d\n", i, 30 + i % 20, i % 2
               printf "chr1\t60001\t.\tA\tC\t.\tPASS\t.\tGT\t./.\nchr1\t60002\t.\tA\tC\t30.5\tPASS\t.\tGT\t1\n" }'
} > "$TMP/qualtypes.vcf"
assert_eq_file_inline "vcf_qual_and_samples_typed_later_values" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --samples text --tail 2 --select POS,QUAL,S1 --tsv --no-header "$TMP/qualtypes.vcf" 2>&1)" \
    "$(printf '60001\t\t./.\n60002\t30.5\t1')"
assert_eq_file_inline "vcf_qual_numeric_filter" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --count --filter 'QUAL > 48' "$TMP/qualtypes.vcf" 2>&1)" "3000"
printf '##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\nchr1\t10\t.\tA\tC\t.\tPASS\t.\nchr1\t20\t.\tA\tC\t50.5\tPASS\t.\nchr1\t30\t.\tA\tC\t9\tPASS\t.\n' > "$TMP/qualdot.vcf"
assert_eq_file_inline "vcf_qual_dot_first_sorts_as_number" \
    "$("$VV" --sort QUAL:desc --select POS,QUAL --tsv --no-header "$TMP/qualdot.vcf" | tr '\n\t' ' :')" "20:50.5 30:9 10: "
# A run that reads no sample column cuts each VCF line after INFO before it
# is parsed (on the 2,504-sample 1000 Genomes chr22 VCF, sites to TSV 29.6 s
# / 3.2 GB -> 6.1 s / 0.35 GB); the output equals the full parse's
# (VV_NO_PROJECTION=1). A run that names a sample column, or a filter on
# one, keeps the samples.
{ printf '##fileformat=VCFv4.2\n##FORMAT=<ID=GT,Number=1,Type=String,Description="g">\n##FORMAT=<ID=DP,Number=1,Type=Integer,Description="d">\n'
  printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\tS3\n'
  awk 'BEGIN { for (i = 1; i <= 200; i++) printf "chr1\t%d\trs%d\tA\tG\t%d\tPASS\tDP=%d\tGT:DP\t0/1:%d\t1/1:%d\t./.:.\n", i * 10, i, 20 + i % 40, i, i % 7, i % 9 }'
} > "$TMP/sites.vcf"
for args in "--select CHROM,POS,REF,ALT --tsv" "--count --filter 'QUAL > 40'" "--select POS,QUAL --sort QUAL:desc -n 5 --tsv" \
            "--select POS,S2 --samples text --tsv" "--select POS --filter 'S1 == \"0/1:3\"' --samples text --tsv"; do
    name=$(printf '%s' "$args" | tr -c 'A-Za-z0-9' '_' | tr -s '_')
    assert_eq_file_inline "vcf_sites_projection_same_$name" \
        "$(eval "\"\$VV\" $args \"\$TMP/sites.vcf\"" 2>&1)" \
        "$(eval "VV_NO_PROJECTION=1 \"\$VV\" $args \"\$TMP/sites.vcf\"" 2>&1)"
done
# Long form is derived in slices of records whose output stays under a
# budget (a chunk of 32 768 BCF records × 2,504 samples passed Arrow's 2 GB
# per string array, and the chunk was dropped with a warning and exit 0).
# One record per slice (VV_SAMPLES_SLICE_BYTES=1) gives the same output.
for f in "$DATA/tiny.samples.bcf" "$TMP/sites.vcf"; do
    for lay in struct long; do
        for args in "--tsv" "--count" "-n 4 --tsv" "--select POS,sample,GT --tsv"; do
            assert_eq_file_inline "vcf_samples_slices_same_$(basename "$f" | tr -c 'a-z0-9' _)_${lay}_$(printf '%s' "$args" | tr -c 'A-Za-z0-9' _)" \
                "$(VV_SAMPLES_SLICE_BYTES=1 "$VV" $args --samples "$lay" "$f" 2>&1)" \
                "$("$VV" $args --samples "$lay" "$f" 2>&1)"
        done
    done
done
# Long form splits each inner chunk into chunks of about 1 M rows
# (VV_SAMPLES_CHUNK_ROWS; one record each at 1), so a pass holds one of them,
# not a whole BCF batch × every sample. BCF batches end at a byte budget
# (VV_FASTX_BATCH_BYTES; one record each at 1). Same output either way.
for f in "$DATA/tiny.samples.bcf" "$TMP/sites.vcf"; do
    for env in "VV_SAMPLES_CHUNK_ROWS=1" "VV_SAMPLES_CHUNK_ROWS=7" "VV_SAMPLES_CHUNK_ROWS=1 VV_FASTX_BATCH_BYTES=1"; do
        for args in "--tsv" "--count" "-n 4 --tsv" "--select POS,sample,GT --tsv" "--tail 5 --tsv" \
                    "--sort POS:desc --select POS,sample,GT --tsv" "--describe --select POS,GT"; do
            assert_eq_file_inline "vcf_samples_chunks_same_$(basename "$f" | tr -c 'a-z0-9' _)_$(printf '%s_%s' "$env" "$args" | tr -c 'A-Za-z0-9' _)" \
                "$(env $env "$VV" $args --samples long "$f" 2>&1)" \
                "$("$VV" $args --samples long "$f" 2>&1)"
        done
    done
done
# The split is real: chunk 1 exists only when a record is a chunk.
assert_exit_code "vcf_samples_one_chunk_default" 0 sh -c 'VV_TEST_FAIL_CHUNK=1 "$0" --tsv --samples long "$1" >/dev/null' "$VV" "$DATA/tiny.samples.bcf"
assert_contains "vcf_samples_chunk_per_record" \
    "$(VV_SAMPLES_CHUNK_ROWS=1 VV_TEST_FAIL_CHUNK=1 "$VV" --tsv --samples long "$DATA/tiny.samples.bcf" 2>&1 >/dev/null)" \
    "chunk 1 failed (VV_TEST_FAIL_CHUNK)"
# The trailing window of a forward stream is bounded in bytes as well as in
# batches (VV_STREAM_BYTE_CAP; the newest two batches stay). A forward pass
# and a pass that pins retention (--sort) read the same rows.
for f in "$DATA/tiny.samples.bcf" "$TMP/sites.vcf" "$DATA/tiny.bam"; do
    for args in "--tsv" "--sort POS:desc --tsv" "--count"; do
        assert_eq_file_inline "stream_byte_cap_same_$(basename "$f" | tr -c 'a-z0-9' _)_$(printf '%s' "$args" | tr -c 'A-Za-z0-9' _)" \
            "$(VV_STREAM_BYTE_CAP=1 VV_FASTX_BATCH_BYTES=1 "$VV" $args "$f" 2>&1)" \
            "$("$VV" $args "$f" 2>&1)"
    done
done
# A chunk that cannot be read is no longer skipped silently: the run ends
# with its error and exit 1 (VV_TEST_FAIL_CHUNK fails chunk N of the samples
# source); a count that reads no chunk is unaffected.
for args in "--tsv" "--json" "--md" "--describe --select POS" "--unique POS" "--sort POS --tsv" \
            "--distinct --select POS --tsv" "--count --filter 'POS > 0'"; do
    name=$(printf '%s' "$args" | tr -c 'A-Za-z0-9' '_' | tr -s '_')
    assert_contains "chunk_error_fails_run_$name" \
        "$(eval "VV_TEST_FAIL_CHUNK=0 \"\$VV\" $args --samples long \"\$DATA/tiny.samples.bcf\"" 2>&1 >/dev/null; echo "rc=$?")" \
        "chunk 0 failed (VV_TEST_FAIL_CHUNK)"
    assert_exit_code "chunk_error_exit1_$name" 1 sh -c "VV_TEST_FAIL_CHUNK=0 \"\$0\" $args --samples long \"\$1\"" "$VV" "$DATA/tiny.samples.bcf"
done
assert_eq_file_inline "chunk_error_count_unaffected" \
    "$(VV_TEST_FAIL_CHUNK=0 "$VV" --count --samples long "$DATA/tiny.samples.bcf" 2>&1)" "$("$VV" --count --samples long "$DATA/tiny.samples.bcf")"
# A samples preview (-n) derives only the records it shows (in long form a
# record is one row per sample); its rows equal the full output's first.
for f in "$DATA/tiny.samples.bcf" "$TMP/sites.vcf"; do
    for lay in struct long text; do
        for k in 1 2 5; do
            assert_eq_file_inline "vcf_samples_head_$(basename "$f" | tr -c 'a-z0-9' _)_${lay}_$k" \
                "$("$VV" -n "$k" --tsv --samples "$lay" "$f" 2>&1)" \
                "$("$VV" --tsv --samples "$lay" "$f" 2>&1 | head -n $((k + 1)))"
        done
    done
done
# CSV / TSV: a scripted run that names its columns exactly converts only
# those (ConvertOptions::include_columns; GENCODE CSV, 28 columns, --select
# two of them to TSV 0.33 s / 520 MB -> 0.21 s / 166 MB). The output equals
# the full conversion's (VV_NO_PROJECTION=1), parallel (a full scan) and
# serial (-n), with a header and without (f0, f1, … after the re-read); a
# pattern, a range or an unknown name converts every column.
awk 'BEGIN { srand(7); printf "id,name,score"; for (k = 0; k < 20; k++) printf ",c%d", k; printf "\n";
             for (i = 0; i < 3000; i++) { printf "%d,g%d,%.3f", i, i % 37, (i * 7919 % 1000) / 1000;
               for (k = 0; k < 20; k++) printf (k % 3 ? ",%d" : ",x%d"), (i * (k + 3)) % 997; printf "\n" } }' > "$TMP/wide.csv"
awk 'BEGIN { for (i = 0; i < 3000; i++) { for (k = 0; k < 8; k++) printf (k ? "\t%d" : "%d"), (i * (k + 5)) % 991; printf "\n" } }' > "$TMP/nohdr.tsv"
for case in "wide.csv|--count" "wide.csv|--count --filter 'score > 0.5'" "wide.csv|--select name,score --tsv" \
            "wide.csv|--select name --filter 'c4 > 500' --tsv" "wide.csv|--select name --sort score:desc --sort id --tsv" \
            "wide.csv|--describe --select score" "wide.csv|--unique name" "wide.csv|-n 5 --select score,name --tsv" \
            "wide.csv|--distinct --select name --tsv" "wide.csv|--distinct --select name --count" \
            "wide.csv|--distinct --count" "wide.csv|--select name,score --json" \
            "wide.csv|--select 'c*' --tsv" "wide.csv|--select 2-3 --tsv" "wide.csv|--select nosuch --tsv" \
            "nohdr.tsv|--select f2,f5 --tsv" "nohdr.tsv|--count --filter 'f3 > 500'"; do
    f=${case%%|*}; args=${case#*|}
    name=$(printf '%s_%s' "$f" "$args" | tr -c 'A-Za-z0-9' '_' | tr -s '_')
    assert_eq_file_inline "csv_projection_same_$name" \
        "$(eval "\"\$VV\" $args \"\$TMP/$f\"" 2>&1)" \
        "$(eval "VV_NO_PROJECTION=1 \"\$VV\" $args \"\$TMP/$f\"" 2>&1)"
done
# An export of --distinct writes rows as it reads them; the other outputs, and
# delimited input, collect them first. Both keep the same rows, in order, over
# several chunks, with a filter, with -n and with nulls beside empty text.
"$VV" "$TMP/wide.csv" --parquet "$TMP/wide_d.parquet" 2>/dev/null
"$VV" "$TMP/wide.csv" --arrow "$TMP/wide_d.arrow" 2>/dev/null
for args in "--select name" "--select name,c2 --filter 'c4 > 500'" "--select c3,name -n 7" "--select 'c1*'" ""; do
    for f in wide_d.parquet wide_d.arrow; do
        assert_eq_file_inline "distinct_streamed_${f}_$(printf '%s' "$args" | tr -c 'A-Za-z0-9' '_')" \
            "$(eval "\"\$VV\" --distinct $args --tsv \"\$TMP/$f\"" 2>&1)" \
            "$(eval "\"\$VV\" --distinct $args --tsv \"\$TMP/wide.csv\"" 2>&1)"
    done
done
assert_eq_file_inline "distinct_streamed_md" "$("$VV" --distinct --select name --md "$TMP/wide_d.parquet")" \
    "$("$VV" --distinct --select name --md "$TMP/wide.csv")"
if python3 -c "import pyarrow.parquet" 2>/dev/null; then
    # Chunks of 100 rows, repeated rows within and across them; ("ab", "c")
    # and ("a", "bc"), null and "" and "null" are different rows.
    python3 - "$TMP/dis.arrow" "$TMP/dis.want" <<'PYEOF'
import json, sys
import pyarrow as pa
rows = []
base = [("ab", "c"), ("a", "bc"), (None, ""), ("", None), ("null", ""), ("", ""), (None, None)]
for i in range(5000):
    rows.append(base[i * 7919 % 7] if i % 3 else (f"k{i * i % 401}", str(i % 5)))
sch = pa.schema([("a", pa.string()), ("b", pa.string())])
t = pa.table([[r[0] for r in rows], [r[1] for r in rows]], schema=sch)
with pa.ipc.new_file(sys.argv[1], sch) as w: w.write_table(t, max_chunksize=100)
with open(sys.argv[2], "w", newline="\n") as f:
    for a, b in dict.fromkeys(rows): f.write(json.dumps({"a": a, "b": b}, separators=(",", ":")) + "\n")
PYEOF
    assert_eq_file_inline "distinct_streamed_exact" \
        "$("$VV" --distinct --ndjson "$TMP/dis.arrow" | python3 -c 'import json,sys
sys.stdout.reconfigure(newline="\n")
for l in sys.stdin: print(json.dumps(json.loads(l), separators=(",", ":")))')" "$(cat "$TMP/dis.want")"
    assert_eq_file_inline "distinct_streamed_count" "$("$VV" --distinct --count "$TMP/dis.arrow")" \
        "$(wc -l < "$TMP/dis.want" | tr -d ' ')"
fi
assert_contains "csv_projection_select" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" --select name --filter 'c4 > 500' --tsv "$TMP/wide.csv" 2>&1 >/dev/null)" \
    "converting 2 of 23 columns: name,c4"
assert_contains "csv_projection_count" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" --count "$TMP/wide.csv" 2>&1 >/dev/null)" "converting 1 of 23 columns: id"
assert_contains "csv_projection_headerless" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" --select f2,f5 --tsv "$TMP/nohdr.tsv" 2>&1 >/dev/null)" "converting 2 of 8 columns: f2,f5"
assert_eq_file_inline "csv_projection_none_for_pattern" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" --select 'c*' --tsv "$TMP/wide.csv" 2>&1 >/dev/null)" ""
assert_eq_file_inline "csv_projection_none_for_table_view" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" -n 3 --select name "$TMP/wide.csv" 2>&1 >/dev/null)" ""
# --filter skips a Parquet row group whose statistics rule out every row,
# without changing a result: each case equals the run that reads every group
# (VV_NO_PUSHDOWN=1), in an export, a count and the table view, also through
# --compute and a dataset directory. tiny.pushdown.parquet holds the types
# whose statistics must not be over-trusted (float32, NaN, uint64 past int64,
# decimal, dictionary strings, an all-null group).
PD="$DATA/tiny.pushdown.parquet"
for pf in 'i > 7' 'i == 4' 'i in (1, 10)' 'i < 0' 'i >= 11' 'f32 == 0.05' 'f32 > 0.45' 'f32 >= 0.5' \
          'f64 > 3' 'f64 < 1.5' 'f64 == 2' 's == "e"' 's > "h"' 's in ("a", "l")' 'cat == "w"' \
          'cat in ("x")' 'u64 > 5' 'u64 < 3' 'u64 == 9' 'dec > 5.5' 'dec == 3.5' 'd > "2024-06-01"' \
          'ts < "2024-01-01 02:00"' 'nul is null' 'nul is not null' 'nul > 4' 'nul == 1' \
          'i > 7 OR s == "a"' 'i > 7 AND f32 < 0.1' 'i != 4' 's ~ "^[ab]"' 'cat not in ("z")' \
          'd in ("2024-01-01", "2024-07-29")' 'ts in ("2024-01-01 05:00")' 'f32 in (0.05, 0.5)' \
          'u64 in (2, 9)' 'i in (3, 99)'; do
    assert_eq_file_inline "pushdown_same: $pf" \
        "$("$VV" --tsv --filter "$pf" "$PD" 2>&1; "$VV" --count --filter "$pf" "$PD" 2>&1; "$VV" -n 0 --filter "$pf" "$PD" 2>&1)" \
        "$(export VV_NO_PUSHDOWN=1; "$VV" --tsv --filter "$pf" "$PD" 2>&1; "$VV" --count --filter "$pf" "$PD" 2>&1; "$VV" -n 0 --filter "$pf" "$PD" 2>&1)"
done
for pf in 'Start > 7000' 'Chr == "chr2"' 'Score < 0.1' 'Score == 0.05' 'Start in (100, 9100)' 'Chr ~ "2"'; do
    assert_eq_file_inline "pushdown_same_tiny: $pf" \
        "$("$VV" --tsv --filter "$pf" --compute 'w=End-Start' "$DATA/tiny.parquet" 2>&1)" \
        "$(VV_NO_PUSHDOWN=1 "$VV" --tsv --filter "$pf" --compute 'w=End-Start' "$DATA/tiny.parquet" 2>&1)"
    assert_eq_file_inline "pushdown_same_region: $pf" \
        "$("$VV" --tsv --filter "$pf" -r chr1:0-20000 "$DATA/tiny.parquet" 2>&1)" \
        "$(VV_NO_PUSHDOWN=1 "$VV" --tsv --filter "$pf" -r chr1:0-20000 "$DATA/tiny.parquet" 2>&1)"
done
# The writers read a row group's filter columns first and the rest only when
# rows match, then put the columns back in the order asked for: every writer,
# a filter column before / between / after the shown ones, and one not shown.
for ps in 's,i' 'f32,i,s' 'i' 'd,ts,cat,u64' 's,nul'; do
    for pw in --tsv --json --ndjson --md --csv; do
        assert_eq_file_inline "pushdown_late_same: $ps $pw" \
            "$("$VV" "$pw" --select "$ps" --filter 'i > 2 AND s < "j"' "$PD" 2>&1)" \
            "$(VV_NO_PUSHDOWN=1 "$VV" "$pw" --select "$ps" --filter 'i > 2 AND s < "j"' "$PD" 2>&1)"
    done
    for pw in --parquet --arrow; do
        assert_eq_file_inline "pushdown_late_same: $ps $pw" \
            "$("$VV" "$pw" - --select "$ps" --filter 'nul > 2 OR cat == "x"' "$PD" 2>/dev/null | "$VV" --tsv - 2>/dev/null)" \
            "$(VV_NO_PUSHDOWN=1 "$VV" --tsv --select "$ps" --filter 'nul > 2 OR cat == "x"' "$PD" 2>&1)"
    done
done
assert_eq_file_inline "pushdown_late_sort" \
    "$("$VV" --tsv --sort f32:desc --select s,f32 --filter 'i > 2' "$PD")" \
    "$(VV_NO_PUSHDOWN=1 "$VV" --tsv --sort f32:desc --select s,f32 --filter 'i > 2' "$PD")"
pd_skipped() { VV_DEBUG_PUSHDOWN=1 "$VV" --count --filter "$1" "$2" 2>&1 >/dev/null | grep -c '^pushdown: chunk'; }
for pk in 'i > 7|2' 'nul is not null|1' 'nul is null|1' 'u64 < 3|3' 'cat == "w"|3' 'i != 4|0' \
          's ~ "^[ab]"|0' 'i > 7 OR s == "a"|1' 'f32 > 0.45|3'; do
    assert_eq_file_inline "pushdown_skips: ${pk%|*}" "$(pd_skipped "${pk%|*}" "$PD")" "${pk##*|}"
done
assert_eq_file_inline "pushdown_off_skips_none" \
    "$(VV_NO_PUSHDOWN=1 VV_DEBUG_PUSHDOWN=1 "$VV" --count --filter 'i > 7' "$PD" 2>&1 >/dev/null | grep -c '^pushdown')" "0"
PDD="$TMP/pushdown_ds"; rm -rf "$PDD"; mkdir -p "$PDD/k=1" "$PDD/k=2"
cp "$PD" "$PDD/k=1/a.parquet"; cp "$PD" "$PDD/k=2/b.parquet"
assert_eq_file_inline "pushdown_dataset_same" \
    "$("$VV" --tsv --filter 'k == 2 AND i > 7' "$PDD")" "$(VV_NO_PUSHDOWN=1 "$VV" --tsv --filter 'k == 2 AND i > 7' "$PDD")"
assert_eq_file_inline "pushdown_dataset_skips" "$(pd_skipped 'k == 2 AND i > 7' "$PDD")" "6"
# Parquet dictionary indices are checked against the dictionary: a corrupt
# file (tests/fuzz/regress, found by fuzz_parquet) with index 3 into three
# values ended --sort in a SEGV inside the gather; it is now a read error.
REG="$HERE/fuzz/regress"
# Arrow IPC files fuzz_arrow found. The IPC reader checks buffer sizes only:
# a list whose offsets run backwards reached the formatters, which read out
# of bounds; a stream batch claiming 2^63 rows overflowed the row count; a
# struct whose null child miscounts its nulls; a zero-batch file whose
# empty seed batch was built as text for every column. Each column read is
# now checked in full the first time (not UTF-8), each batch's length before
# it is counted, and the seed batch has each column's own type.
assert_exit_code "ipc_list_offsets_exit" 1 "$VV" --tsv "$REG/arrow-list-offsets.arrow"
assert_contains "ipc_list_offsets_message" "$("$VV" --tsv "$REG/arrow-list-offsets.arrow" 2>&1 >/dev/null)" \
    "column 'Tags': List child array invalid: Invalid: Offset invariant failure: non-monotonic offset at slot 1: -8 < 0 (a corrupt file)"
assert_contains "ipc_stream_rows" "$("$VV" --tsv "$REG/arrow-stream-rows.arrows" 2>&1 >/dev/null)" \
    "a record batch claims 9223372036854775806 rows (a corrupt file)"
assert_exit_code "ipc_stream_null_count" 1 "$VV" --tsv "$REG/arrow-null-count.arrows"
assert_exit_code "ipc_zero_batch_union" 0 "$VV" --tsv "$REG/arrow-union-codes.arrow"
"$VV" --filter 'Start < 0' --arrow "$TMP/zero.arrow" "$DATA/tiny.parquet" 2>/dev/null
"$VV" --parquet "$TMP/zero.parquet" "$TMP/zero.arrow" 2>/dev/null
assert_eq_file_inline "ipc_zero_batch_types" \
    "$("$VV" --schema "$TMP/zero.parquet" | sed -n '/^------/,/^$/p' | awk 'NR>1 && NF {printf "%s:%s ", $1, $2}')" \
    "Chr:string Start:int64 End:int64 Score:float Tags:list<element: "
assert_contains "parquet_dict_index_sort" "$("$VV" --sort dc --tsv "$REG/parquet-dict-index.parquet" 2>&1 >/dev/null)" \
    "column 'dc': dictionary index 3 outside its 3 values (a corrupt file)"
assert_exit_code "parquet_dict_index_sort_exit1" 1 "$VV" --sort dc --tsv "$REG/parquet-dict-index.parquet"
assert_exit_code "parquet_dict_index_select_exit1" 1 "$VV" --select dc --tsv "$REG/parquet-dict-index.parquet"
assert_eq_file_inline "parquet_dict_valid_sort" "$("$VV" --sort dc --select id,dc --tsv "$DATA/tiny.jsonvals.parquet")" \
    "$(printf 'id\tdc\n1\ta\n4\ta\n2\tb\n6\tb\n5\tc\n3\t')"
# A footer whose row group claims more rows than its column chunks hold
# values (2.9e11 rows over 2 values, found by fuzz_parquet) is rejected at
# open: Arrow 26's reader trusted the count and grew past 40 GB. The runs
# are capped so a regression fails instead of exhausting memory: ulimit -v,
# or under ASan (which reserves terabytes of shadow address space at start,
# so ulimit -v stops it before main) its own RSS limit, with allocations
# over 4 GB returning null as they fail under ulimit -v.
if LC_ALL=C grep -qa __asan_init "$VV"; then
    capped_vv() {
        ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}hard_rss_limit_mb=4000:allocator_may_return_null=1:max_allocation_size_mb=4000" \
            "$VV" "$@"
    }
else
    capped_vv() { (ulimit -v 4000000 2>/dev/null; exec "$VV" "$@"); }
fi
assert_contains "parquet_row_count_tsv" "$(capped_vv --tsv "$REG/parquet-row-count.parquet" 2>&1 >/dev/null)" \
    "row group 0 claims 286792808062 rows but column 'id' holds 2 values (a corrupt file)"
assert_exit_code "parquet_row_count_exit1" 1 capped_vv --tsv "$REG/parquet-row-count.parquet"
assert_exit_code "parquet_row_count_count_exit1" 1 capped_vv --count "$REG/parquet-row-count.parquet"
# Column-chunk metadata Arrow cannot decode (a definition-level histogram
# of 2 entries for a column of max level 0) throws ParquetException outside
# the reader: the row-count check at open (first column, found by
# fuzz_parquet), --stats, and -r pruning on the 'end' column aborted with
# an uncaught exception (exit 134); each is now an error, exit 1.
HIST="Definition level histogram size mismatch"
assert_contains "parquet_chunk_meta_open" \
    "$(capped_vv --tsv "$REG/parquet-chunk-meta-first.parquet" 2>&1 >/dev/null)" "Not a valid Parquet file: $HIST"
assert_exit_code "parquet_chunk_meta_open_exit1" 1 capped_vv --tsv "$REG/parquet-chunk-meta-first.parquet"
assert_contains "parquet_chunk_meta_stats" \
    "$(capped_vv --stats "$REG/parquet-chunk-meta-end.parquet" 2>&1 >/dev/null)" "Not a valid Parquet file: $HIST"
assert_exit_code "parquet_chunk_meta_stats_exit1" 1 capped_vv --stats "$REG/parquet-chunk-meta-end.parquet"
assert_contains "parquet_chunk_meta_region" \
    "$(capped_vv -r chr1:1-1000 --tsv "$REG/parquet-chunk-meta-end.parquet" 2>&1 >/dev/null)" "$HIST"
assert_exit_code "parquet_chunk_meta_region_exit1" 1 capped_vv -r chr1:1-1000 --tsv "$REG/parquet-chunk-meta-end.parquet"
# A dictionary page header claiming 1.5e9 INT64 / 1.1e9 DOUBLE values in a
# few bytes (found by fuzz_parquet): Arrow sizes the dictionary buffer from
# the count before decoding, an 8.7-11.8 GB request. Under the 4 GB cap it
# fails as an OutOfMemory read error; without it, the decoder runs out of
# bytes. Neither aborts.
for t in int64 double; do
    rc=0; capped_vv --tsv "$REG/parquet-dict-count-$t.parquet" >/dev/null 2>&1 || rc=$?
    assert_eq_file_inline "parquet_dict_count_$t" "exit $([ "$rc" -le 1 ] && echo '<= 1' || echo "$rc")" "exit <= 1"
done
# --compute 'name=expr': a column per spec, appended in order. int64 when
# every operand is an integer and no / or log takes part, else float64;
# null operands, a division by zero, log of x <= 0 and an int64 overflow
# give null. A later spec may use an earlier one; filter, sort and select
# see the new columns.
B="$DATA/tiny.bed"
assert_eq_file_inline "compute_int_arith" \
    "$("$VV" --compute 'len=`End)`-`[Beg`' --compute 'twice=len*2+1' --select len,twice --tsv -n 2 "$B")" \
    "$(printf 'len\ttwice\n100\t201\n100\t201')"
assert_eq_file_inline "compute_types" \
    "$("$VV" --compute 'i=`[Beg`*2' --compute 'f=`[Beg`/2' --compute 'g=Score*2' --compute 'n=len(Name)' --schema "$B" | awk '$1 ~ /^(i|f|g|n)$/ {print $1, $2}')" \
    "$(printf 'i int64\nf double\ng double\nn int64')"
assert_eq_file_inline "compute_float_and_funcs" \
    "$("$VV" --compute 'h=`[Beg`/400' --compute 'r=round(h, 1)' --compute 'l=log10(`End)`)' --compute 'm=min(Score, 0.07)' --compute 'a=abs(-`[Beg`)' --compute 'k=round(`[Beg`, -3)' --select h,r,l,m,a,k --tsv -n 3 "$B")" \
    "$(printf 'h\tr\tl\tm\ta\tk\n0.25\t0.3\t2.3010299956639813\t0\t100\t0\n2.75\t2.8\t3.0791812460476247\t0.05\t1100\t1000\n5.25\t5.3\t3.342422680822206\t0.07\t2100\t2000')"
assert_eq_file_inline "compute_nulls" \
    "$("$VV" --compute 'z=`[Beg`/(Score-Score)' --compute 'lz=log2(Score)' --compute 'o=9223372036854775807+`[Beg`' --select z,lz,o --json -n 1 "$B")" \
    '[{"z": null, "lz": null, "o": null}]'
assert_eq_file_inline "compute_filter_sort" \
    "$("$VV" --compute 'w=Score*100' --filter 'w >= 90' --sort w:desc --select Name,w --tsv "$B")" \
    "$(printf 'Name\tw\npeak_19\t95\npeak_18\t90')"
assert_eq_file_inline "compute_head_is_full_head" \
    "$("$VV" --compute 'w=(`End)`-`[Beg`)*Score' -n 5 --tsv "$B")" \
    "$("$VV" --compute 'w=(`End)`-`[Beg`)*Score' --tsv "$B" | head -n 6)"
assert_eq_file_inline "compute_list_len" \
    "$("$VV" --compute 'n=len(Tags)' --select n --tsv -n 3 "$DATA/tiny.parquet")" "$(printf 'n\n1\n2\n0')"
assert_eq_file_inline "compute_after_expand" \
    "$("$VV" --expand INFO --compute 'af2=AF*2' --select POS,af2 --tsv -n 2 "$DATA/tiny.vcf")" \
    "$(printf 'POS\taf2\n100\t1\n500\t0.2')"
assert_eq_file_inline "compute_samples_long" \
    "$("$VV" --samples long --compute 'd=DP*2' --select sample,d --tsv -n 2 "$DATA/tiny.samples.bcf")" \
    "$("$VV" --samples long --select sample,DP --tsv -n 2 "$DATA/tiny.samples.bcf" | awk -F'\t' 'NR == 1 {print "sample\td"; next} {print $1 "\t" $2 * 2}')"
assert_eq_file_inline "compute_contigs" \
    "$("$VV" --contigs --compute 'kb=length/1000' --select name,kb --tsv "$DATA/tiny.bam" | head -n 2)" \
    "$(printf 'name\tkb\nchr1\t1')"
"$VV" --compute 'w=End-Start' --parquet "$TMP/compute.parquet" "$DATA/tiny.parquet" 2>/dev/null
assert_eq_file_inline "compute_parquet_export" "$("$VV" --select w --tsv -n 2 "$TMP/compute.parquet")" "$(printf 'w\n100\n100')"
# A CSV run converts the columns a computed column reads, not every one.
assert_contains "compute_csv_projection" \
    "$(VV_DEBUG_PROJECTION=1 "$VV" --compute 'x=c4+c7' --select name,x --tsv "$TMP/wide.csv" 2>&1 >/dev/null)" \
    "converting 3 of 23 columns: name,c4,c7"
assert_eq_file_inline "compute_csv_projection_same" \
    "$("$VV" --compute 'x=c4+c7' --sort x:desc --select name,x --tsv "$TMP/wide.csv")" \
    "$(VV_NO_PROJECTION=1 "$VV" --compute 'x=c4+c7' --sort x:desc --select name,x --tsv "$TMP/wide.csv")"
assert_eq_file_inline "compute_error_unknown" "$("$VV" --compute 'x=Scor*2' --tsv "$B" 2>&1 | sed "s|$DATA/||")" \
    "vv: tiny.bed: --compute x: unknown column 'Scor' (did you mean 'Score'?)"
assert_eq_file_inline "compute_error_text" "$("$VV" --compute 'x=Name+1' --tsv "$B" 2>&1 | sed "s|$DATA/||")" \
    "vv: tiny.bed: --compute x: column 'Name' is string, not a number (len(Name) is its length)"
assert_eq_file_inline "compute_error_syntax" "$("$VV" --compute 'x=(Score+' --tsv "$B" 2>&1 | sed "s|$DATA/||")" \
    "$(printf 'vv: tiny.bed: --compute: expression ends early\n  x=(Score+\n           ^')"
assert_contains "compute_error_exists" "$("$VV" --compute 'Score=1' --tsv "$B" 2>&1)" "a column named 'Score' exists already"
assert_contains "compute_error_function" "$("$VV" --compute 'x=sqrt(Score)' --tsv "$B" 2>&1)" "unknown function 'sqrt'"
assert_exit_code "compute_error_exit1" 1 "$VV" --compute 'x=nope' --tsv "$B"
assert_exit_code "compute_missing_arg" 2 "$VV" --tsv --compute
# --on-bad-row: a text row with the wrong number of fields. stop (the
# default for a scripted run) ends the run with exit 1 and the row's file
# line; skip drops it, null pads a short row with empty fields and cuts a
# long one; --bad-rows lists them as "line<TAB>text". A quoted delimiter is
# one field; SAM / PAF / GFF / VCF accept more fields than their columns.
printf 'a,b,c\n1,2,3\n4,5\n6,"x,y",7\n8,9,10,11\n12,13,14\n' > "$TMP/badrow.csv"
assert_eq_file_inline "bad_row_stop_message" "$("$VV" --tsv "$TMP/badrow.csv" 2>&1 >/dev/null | sed "s|$TMP/||")" \
    "vv: badrow.csv: Invalid: line 3: CSV parse error: Expected 3 columns, got 2: 4,5"
assert_exit_code "bad_row_stop_exit1" 1 "$VV" --tsv "$TMP/badrow.csv"
assert_eq_file_inline "bad_row_skip_stdin" "$(printf 'a,b\n1,2\n3\n4,5\n' | "$VV" --csv --no-header --on-bad-row skip - 2>/dev/null | tr '\n' ' ')" "1,2 4,5 "
assert_eq_file_inline "bad_row_null_stdin" "$(printf 'a,b\n1,2\n3\n4,5\n' | "$VV" --csv --no-header --on-bad-row null - 2>/dev/null | tr '\n' ' ')" "1,2 3, 4,5 "
assert_exit_code "bad_row_stop_explicit_exit1" 1 "$VV" --on-bad-row stop --tsv "$TMP/badrow.csv"
assert_eq_file_inline "bad_row_skip_rows" "$("$VV" --on-bad-row skip --tsv "$TMP/badrow.csv")" \
    "$(printf 'a\tb\tc\n1\t2\t3\n6\tx,y\t7\n12\t13\t14')"
assert_eq_file_inline "bad_row_null_rows" "$("$VV" --on-bad-row null --tsv "$TMP/badrow.csv")" \
    "$(printf 'a\tb\tc\n1\t2\t3\n4\t5\t\n6\tx,y\t7\n8\t9\t10\n12\t13\t14')"
for p in skip null; do
    "$VV" --on-bad-row $p --bad-rows "$TMP/badrow.$p.txt" --count "$TMP/badrow.csv" >/dev/null
    assert_eq_file_inline "bad_row_${p}_log" "$(cat "$TMP/badrow.$p.txt")" "$(printf '3\t4,5\n5\t8,9,10,11')"
done
assert_contains "bad_row_skip_footer" "$("$VV" --on-bad-row skip "$TMP/badrow.csv")" \
    "|  2 malformed rows skipped (first: line 3)"
assert_contains "bad_row_null_footer" "$("$VV" --on-bad-row null "$TMP/badrow.csv")" \
    "|  2 malformed rows padded / cut (first: line 3)"
refute_contains "bad_row_clean_no_footer" "$("$VV" --on-bad-row skip "$DATA/tiny.bed")" "malformed"
assert_exit_code "bad_row_unknown_policy" 2 "$VV" --on-bad-row drop --tsv "$TMP/badrow.csv"
assert_exit_code "bad_row_log_needs_policy" 2 "$VV" --bad-rows "$TMP/x.txt" --tsv "$TMP/badrow.csv"
assert_exit_code "bad_row_missing_arg" 2 "$VV" --tsv --on-bad-row
assert_exit_code "bad_rows_missing_arg" 2 "$VV" --tsv --on-bad-row skip --bad-rows
assert_exit_code "bad_rows_unwritable" 1 "$VV" --on-bad-row skip --bad-rows "$TMP/no/such/dir.txt" --tsv "$TMP/badrow.csv"
# The formats behind preambles count file lines from the file start.
awk 'NR == 5 { print "chr1\tHAVANA\texon"; next } { print }' "$DATA/tiny.gtf" > "$TMP/badrow.gtf"
assert_contains "bad_row_gtf_stop_line" "$("$VV" --tsv "$TMP/badrow.gtf" 2>&1 >/dev/null)" "line 5: CSV parse error"
"$VV" --on-bad-row skip --bad-rows "$TMP/badrow.gtf.txt" --count "$TMP/badrow.gtf" > "$TMP/badrow.gtf.n"
assert_eq_file_inline "bad_row_gtf_skip_count" "$(cat "$TMP/badrow.gtf.n")" "$(( $(grep -vc '^#' "$DATA/tiny.gtf") - 1 ))"
assert_eq_file_inline "bad_row_gtf_log" "$(cat "$TMP/badrow.gtf.txt")" "$(printf '5\tchr1\tHAVANA\texon')"
awk '!/^#/ && ++n == 2 { print "chr1\t5"; next } { print }' "$DATA/tiny.vcf" > "$TMP/badrow.vcf"
"$VV" --on-bad-row skip --bad-rows "$TMP/badrow.vcf.txt" --count "$TMP/badrow.vcf" > "$TMP/badrow.vcf.n"
assert_eq_file_inline "bad_row_vcf_skip_count" "$(cat "$TMP/badrow.vcf.n")" "$(( $(grep -vc '^#' "$DATA/tiny.vcf") - 1 ))"
assert_eq_file_inline "bad_row_vcf_log" "$(cut -f1 "$TMP/badrow.vcf.txt")" "$(( $(grep -c '^#' "$DATA/tiny.vcf") + 2 ))"
awk 'NR == 3 { print "chr1\t5" } { print }' "$DATA/tiny.bed" > "$TMP/badrow.bed"
assert_eq_file_inline "bad_row_bed_skip_same" "$("$VV" --on-bad-row skip --tsv "$TMP/badrow.bed")" "$("$VV" --tsv "$DATA/tiny.bed")"
assert_eq_file_inline "bad_row_paf_extra_fields_ok" "$("$VV" --on-bad-row skip --count "$DATA/tiny.paf")" "$("$VV" --count "$DATA/tiny.paf")"
# A headerless TSV is read twice (header detection): each bad row is logged once.
printf '1\t2\t3\n4\t5\t6\n7\t8\n9\t10\t11\n' > "$TMP/badrow_nohdr.tsv"
"$VV" --on-bad-row skip --bad-rows "$TMP/badrow_nohdr.txt" --tsv "$TMP/badrow_nohdr.tsv" > "$TMP/badrow_nohdr.out"
assert_eq_file_inline "bad_row_headerless_rows" "$(cat "$TMP/badrow_nohdr.out")" "$(printf 'f0\tf1\tf2\n1\t2\t3\n4\t5\t6\n9\t10\t11')"
assert_eq_file_inline "bad_row_headerless_log_once" "$(cat "$TMP/badrow_nohdr.txt")" "$(printf '3\t7\t8')"
# Delimited text: types come from the first 16 MiB as before, the rest is
# parsed in smaller blocks with every column pinned to those types (GENCODE
# CSV.gz --count 1.59 s / 2.5 GB -> 0.92 s / 0.46 GB). Results equal the
# single-block read (VV_CSV_NO_SMALL_BLOCKS=1): a type change inside the
# first 16 MiB keeps the column text; one after them is read again with the
# column widened, the same way in both; a 3 MB line after them still reads.
if command -v python3 >/dev/null 2>&1; then
    python3 - "$TMP" <<'PYBLK'
import sys
d = sys.argv[1]
def w(name, rows, tail="", mid=None, text=False):
    with open(f"{d}/{name}", "w") as f:
        f.write("id\tval\n")
        for i in range(rows):
            if mid is not None and i == mid: f.write("9\tnotanumber\n")
            f.write(f"{i}\tx{i}\n" if text else f"{i}\t{i}\n")
        f.write(tail)
w("blk_typeearly.tsv", 2_000_000, mid=200_000)
w("blk_typelater.tsv", 2_000_000, tail="9\tnotanumber\n")
w("blk_longlater.tsv", 2_000_000, tail="9\t" + "y" * 3_000_000 + "\n", text=True)
PYBLK
    for f in blk_typeearly blk_typelater blk_longlater; do
        assert_eq_file_inline "csv_small_blocks_same_$f" \
            "$(VV_NO_PROJECTION=1 "$VV" --count "$TMP/$f.tsv" 2>&1 | sed "s|$TMP/||")" \
            "$(VV_NO_PROJECTION=1 VV_CSV_NO_SMALL_BLOCKS=1 "$VV" --count "$TMP/$f.tsv" 2>&1 | sed "s|$TMP/||")"
    done
    # --count converts one column: a bad value in another one does not stop
    # it; a run that reads that column still fails.
    assert_eq_file_inline "csv_projection_count_skips_unused_column" "$("$VV" --count "$TMP/blk_typelater.tsv" 2>&1)" "2000001"
    assert_exit_code "csv_projection_used_column_still_fails" 1 "$VV" --select val --tsv "$TMP/blk_typelater.tsv"
    # A value the column's type cannot hold, after the type sample: its file
    # line, the column by name and the --types that reads it (Arrow says only
    # "In CSV column #1: CSV conversion error to int64").
    assert_contains "bad_row_conversion_line" "$("$VV" --select val --tsv "$TMP/blk_typelater.tsv" 2>&1 >/dev/null)" \
        "line 2000002: column 'val' holds 'notanumber', which is not int64; the column types come from the first 16 MiB, and --types val:string reads it"
    assert_contains "conversion_error_parallel_names_column" \
        "$(VV_NO_PROJECTION=1 "$VV" -@ 4 --tsv "$TMP/blk_typelater.tsv" 2>&1 >/dev/null)" "line 2000002: column 'val' holds 'notanumber'"
    assert_contains "conversion_error_stdin_names_column" \
        "$("$VV" --select val --tsv - < "$TMP/blk_typelater.tsv" 2>&1 >/dev/null)" "column 'val' holds 'notanumber', which is not int64"
    # A number where an integer was inferred: --types reads it as float.
    { head -n 2000001 "$TMP/blk_typelater.tsv"; printf '9\t0.5\n'; } > "$TMP/blk_floatlater.tsv"
    assert_contains "conversion_error_widens_to_float" \
        "$("$VV" --select val --tsv "$TMP/blk_floatlater.tsv" 2>&1 >/dev/null)" "--types val:float reads it"
    # --types sets a column's type instead of the one inferred from the first
    # 16 MiB: the late "notanumber" reads as text, through the small-block
    # reader, the parallel one (-@ 4, a full scan) and the projected one.
    assert_eq_file_inline "types_late_value_reads" \
        "$("$VV" --types val:string --select val --tsv "$TMP/blk_typelater.tsv" | tail -n 1)" "notanumber"
    assert_eq_file_inline "types_late_value_parallel" \
        "$(VV_NO_PROJECTION=1 "$VV" -@ 4 --types val:string --tsv "$TMP/blk_typelater.tsv" | tail -n 1 | tr '\t' ,)" "9,notanumber"
    assert_eq_file_inline "types_late_value_count" \
        "$(VV_NO_PROJECTION=1 "$VV" --types val:string --count "$TMP/blk_typelater.tsv")" "2000001"
    assert_eq_file_inline "types_star_late_value" \
        "$("$VV" --types '*:string' --filter 'val == "notanumber"' --count "$TMP/blk_typelater.tsv")" "1"
    # The text columns of the fixed-column formats are text whatever the
    # first 16 MiB hold: chromosomes 1 ... 22 there and an X after them
    # stopped BED, SAM, PAF and mpileup (VCF CHROM and GFF seqname were
    # pinned already). SAM read names and quality strings can be all digits.
    python3 - "$TMP" <<'PYPIN'
import sys
d = sys.argv[1]; N = 1_200_000
with open(f"{d}/pin.bed", "w") as f:
    for i in range(N): f.write(f"{1 + i % 22}\t{i * 10}\t{i * 10 + 5}\n")
    f.write("X\t5\t9\n")
with open(f"{d}/pin.sam", "w") as f:
    f.write("@HD\tVN:1.6\n")
    for i in range(N // 2): f.write(f"{i}\t0\t{1 + i % 22}\t{i + 1}\t60\t4M\t*\t0\t0\tACGT\t5555\n")
    f.write("rX\t0\tX\t5\t60\t4M\t*\t0\t0\tACGT\tIIII\n")
with open(f"{d}/pin.paf", "w") as f:
    for i in range(N // 2): f.write(f"{i}\t100\t0\t100\t+\t{1 + i % 22}\t1000\t0\t100\t90\t100\t60\n")
    f.write("qX\t100\t0\t100\t+\tX\t1000\t0\t100\t90\t100\t60\n")
with open(f"{d}/pin.mpileup", "w") as f:
    for i in range(N): f.write(f"{1 + i % 22}\t{i + 1}\tA\t3\t...\t555\n")
    f.write("X\t1\tA\t3\t...\tIII\n")
PYPIN
    for pin in "pin.bed|X 5 9" "pin.sam|rX 0 X 5 60 4M * 0 0 ACGT IIII" \
               "pin.paf|qX 100 0 100 + X 1000 0 100 90 100 60" "pin.mpileup|X 1 A 3 ... III"; do
        pf=${pin%%|*}
        assert_eq_file_inline "pinned_text_late_x: $pf" \
            "$("$VV" --tail 1 --tsv --no-header "$TMP/$pf" 2>&1 | tr '\t' ' ')" "${pin#*|}"
    done
    assert_eq_file_inline "pinned_text_bed_names" \
        "$("$VV" --schema "$TMP/pin.bed" | awk 'NR>3 && NF==3 {printf "%s:%s ", $1, $2}')" "Chr:string [Beg:int64 End):int64 "
    assert_eq_file_inline "pinned_text_sam_qual" \
        "$("$VV" --schema "$TMP/pin.sam" | awk '$1 == "QNAME" || $1 == "QUAL" {printf "%s:%s ", $1, $2}')" "QNAME:string QUAL:string "
    rm -f "$TMP"/pin.*
    # --distinct replaces the source with its result, so it checks the read
    # itself: a stream that fails part-way is an error, not a shorter count.
    # (On standard input: a file would be read again with the column widened.)
    assert_exit_code "distinct_late_read_error_exit" 1 "$VV" --distinct --count - < "$TMP/blk_typelater.tsv"
    assert_contains "distinct_late_read_error_message" \
        "$("$VV" --distinct --count - < "$TMP/blk_typelater.tsv" 2>&1 >/dev/null)" "column 'val' holds 'notanumber'"
    # A conversion that fails part-way leaves no file: --parquet / --arrow
    # write <file>.part and rename it only once the input was read whole, so
    # no complete-looking file of the rows before the error is left, no
    # "[N rows → file]" line is printed, and an existing file is kept. (On
    # standard input, which cannot be read again with the column widened.)
    for fmt in parquet arrow; do
        rm -f "$TMP/partial.$fmt" "$TMP/partial.$fmt.part"
        PERR=$("$VV" --select val "--$fmt" "$TMP/partial.$fmt" - < "$TMP/blk_typelater.tsv" 2>&1)
        assert_eq_file_inline "partial_${fmt}_exit" "$?" "1"
        refute_contains "partial_${fmt}_no_summary" "$PERR" "rows →"
        assert_eq_file_inline "partial_${fmt}_no_file" \
            "$(ls "$TMP/partial.$fmt" "$TMP/partial.$fmt.part" 2>/dev/null | wc -l | tr -d ' ')" "0"
        "$VV" "--$fmt" "$TMP/partial.$fmt" "$DATA/tiny.parquet" 2>/dev/null
        KEEP=$(md5sum < "$TMP/partial.$fmt")
        "$VV" --select val "--$fmt" "$TMP/partial.$fmt" - < "$TMP/blk_typelater.tsv" 2>/dev/null
        assert_eq_file_inline "partial_${fmt}_keeps_existing" "$(md5sum < "$TMP/partial.$fmt")" "$KEEP"
        assert_eq_file_inline "partial_${fmt}_stdout_empty" \
            "$("$VV" --select val "--$fmt" - - < "$TMP/blk_typelater.tsv" 2>/dev/null | wc -c | tr -d ' ')" "0"
    done
    # A file read to a result that is written only at the end (a file
    # output, --count, --sort, --describe, --value-counts, ...) is read again
    # with the column widened when a value stops it, with a note naming the
    # line; a stream to stdout (--tsv) has written rows and still stops.
    REREAD=$("$VV" --select val --parquet "$TMP/reread.parquet" "$TMP/blk_typelater.tsv" 2>&1)
    assert_eq_file_inline "reread_parquet_exit" "$?" "0"
    assert_contains "reread_parquet_note" "$(sed "s|$TMP/||" <<<"$REREAD")" \
        "blk_typelater.tsv: line 2000002: column 'val' holds 'notanumber'; reading it again with --types val:string"
    assert_eq_file_inline "reread_parquet_rows" "$("$VV" --count "$TMP/reread.parquet")" "2000001"
    assert_eq_file_inline "reread_parquet_type" \
        "$("$VV" --schema "$TMP/reread.parquet" | awk '$1 == "val" {print $2}')" "string"
    assert_eq_file_inline "reread_sort_float" \
        "$("$VV" --sort val:desc -n 1 --tsv --no-header --select val "$TMP/blk_floatlater.tsv" 2>/dev/null)" "1999999"
    assert_contains "reread_sort_float_note" \
        "$("$VV" --sort val:desc -n 1 --tsv --select val "$TMP/blk_floatlater.tsv" 2>&1 >/dev/null)" "reading it again with --types val:float"
    assert_eq_file_inline "reread_value_counts" \
        "$("$VV" --value-counts val --tsv "$TMP/blk_typelater.tsv" 2>/dev/null | grep -c notanumber)" "1"
    assert_exit_code "reread_not_for_stream" 1 "$VV" --select val --tsv "$TMP/blk_typelater.tsv"
    # One column after another, each with its note.
    { printf 'a\tb\n'; awk 'BEGIN { for (i = 0; i < 1500000; i++) print i "\t" i; print "x\t0.5" }'; } > "$TMP/reread_two.tsv"
    REREAD2=$("$VV" --distinct --count "$TMP/reread_two.tsv" 2>&1)
    assert_eq_file_inline "reread_two_columns" "$(tail -n 1 <<<"$REREAD2")" "1500001"
    assert_eq_file_inline "reread_two_columns_notes" "$(grep -o 'with --types [a-z]*:[a-z]*' <<<"$REREAD2" | tr '\n' ' ')" \
        "with --types a:string with --types b:float "
    # A header naming two columns alike: types are pinned by name, so the
    # second `a` (text) took the first one's int64 and the read failed at
    # line 2. Each column keeps its own type.
    printf 'a,a,b\n1,x,3\n2,y,4\n' > "$TMP/dupname.csv"
    assert_eq_file_inline "csv_repeated_header_name_reads" \
        "$("$VV" --tsv --no-header "$TMP/dupname.csv" 2>&1 | tr '\t\n' ', ')" "1,x,3 2,y,4 "
    assert_eq_file_inline "csv_repeated_header_name_types" \
        "$("$VV" --schema "$TMP/dupname.csv" | awk 'NR>3 && NF==3 {printf "%s:%s ", $1, $2}')" "a:int64 a:string b:int64 "
    # The output named as the input is refused before anything is written.
    cp "$DATA/tiny.parquet" "$TMP/self.parquet"
    assert_exit_code "parquet_out_is_input_exit" 1 "$VV" "$TMP/self.parquet" --parquet "$TMP/./self.parquet"
    assert_contains "parquet_out_is_input_message" \
        "$("$VV" "$TMP/self.parquet" --parquet "$TMP/self.parquet" 2>&1)" "is the input file; choose another name"
    assert_eq_file_inline "parquet_out_is_input_kept" "$("$VV" --count "$TMP/self.parquet")" "20"
    # A short row after the first 16 MiB: skip drops it, stop names its line.
    { cat "$TMP/blk_typelater.tsv" | head -n 2000001; printf '5
'; printf '6	6
'; } > "$TMP/blk_shortlater.tsv"
    assert_contains "bad_row_late_stop_line" "$("$VV" --tsv "$TMP/blk_shortlater.tsv" 2>&1 >/dev/null)" "line 2000002: CSV parse error"
    assert_eq_file_inline "bad_row_late_skip_count" "$("$VV" --on-bad-row skip --select val --tsv "$TMP/blk_shortlater.tsv" | awk 'END { print NR }')" "2000002"
    assert_eq_file_inline "csv_small_blocks_type_inside_sample_is_text" \
        "$("$VV" --schema "$TMP/blk_typeearly.tsv" | awk '$1 == "val" {print $2}')" "string"
    assert_eq_file_inline "csv_small_blocks_long_line_reads" "$("$VV" --count "$TMP/blk_longlater.tsv")" "2000001"
    assert_eq_file_inline "csv_small_blocks_tsv_same" \
        "$("$VV" --tsv "$TMP/blk_typeearly.tsv" | md5sum)" "$(VV_CSV_NO_SMALL_BLOCKS=1 "$VV" --tsv "$TMP/blk_typeearly.tsv" | md5sum)"
    # A full scan parses the blocks after the first 16 MiB on -@ threads
    # (ParallelCsvReader); its output equals the serial reader's
    # (VV_CSV_SERIAL=1): a TSV, a CSV with a header and quoted fields holding
    # the delimiter, a VCF with samples, and an export, a count and a filter.
    python3 - "$TMP" <<'PYPAR'
import sys
d = sys.argv[1]
with open(f"{d}/par.csv", "w") as f:
    f.write('id,name,score,note\n')
    for i in range(700_000):
        f.write(f'{i},"n{i % 997}, x",{i * 0.25},"q ""{i % 13}"""\n')
with open(f"{d}/par.vcf", "w") as f:
    f.write("##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\n")
    for i in range(400_000):
        f.write(f"chr{1 + i % 3}\t{i}\trs{i}\tA\tG\t{i % 50}\tPASS\tDP={i % 31}\tGT\t0/1\t1/1\n")
PYPAR
    for spec in "--tsv blk_typeearly.tsv" "--tsv par.csv" "--count --filter 'score > 1000' par.csv" \
                "--describe --select score par.csv" "--samples text --tsv par.vcf" "--select POS,QUAL --tsv par.vcf"; do
        name=$(printf '%s' "$spec" | tr -c 'A-Za-z0-9' '_' | tr -s '_')
        assert_eq_file_inline "csv_parallel_same_$name" \
            "$(cd "$TMP" && eval "\"\$VV\" -@ 4 $spec" 2>&1 | md5sum)" \
            "$(cd "$TMP" && eval "VV_CSV_SERIAL=1 \"\$VV\" $spec" 2>&1 | md5sum)"
    done
    # A bgzip file in a full scan is decoded on the parse threads (htslib
    # bgzf_mt); a sites-only VCF has its lines cut in the parse tasks.
    if command -v bgzip >/dev/null 2>&1; then
        bgzip -c "$TMP/par.vcf" > "$TMP/par.vcf.gz"
        bgzip -c "$TMP/par.csv" > "$TMP/par.csv.gz"
        for spec in "--select POS,QUAL --tsv par.vcf.gz" "--samples text --tsv par.vcf.gz" \
                    "--count --filter 'QUAL > 25' par.vcf.gz" "--tsv par.csv.gz"; do
            name=$(printf '%s' "$spec" | tr -c 'A-Za-z0-9' '_' | tr -s '_')
            assert_eq_file_inline "csv_parallel_bgzf_same_$name" \
                "$(cd "$TMP" && eval "\"\$VV\" -@ 4 $spec" 2>&1 | md5sum)" \
                "$(cd "$TMP" && eval "VV_CSV_SERIAL=1 \"\$VV\" $spec" 2>&1 | md5sum)"
        done
    fi
    assert_eq_file_inline "csv_parallel_files_exceed_sample" \
        "$(for f in par.csv par.vcf blk_typeearly.tsv; do [ "$(wc -c < "$TMP/$f")" -gt 16777216 ] && printf y; done)" "yyy"
fi
# The cut is taken: a record short of a sample field fails the full parse
# ("Expected 11 columns, got 10") but not a sites-only read.
printf '##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\nchr1\t10\t.\tA\tG\t50\tPASS\t.\tGT\t0/1\t1/1\nchr1\t20\t.\tA\tG\t50\tPASS\t.\tGT\t0/1\n' > "$TMP/short_sample.vcf"
assert_eq_file_inline "vcf_sites_projection_skips_samples" \
    "$("$VV" --select CHROM,POS --tsv --no-header "$TMP/short_sample.vcf" 2>&1 | tr '\n\t' ' :')" "chr1:10 chr1:20 "
assert_exit_code "vcf_full_parse_short_sample_exit1" 1 env VV_NO_PROJECTION=1 "$VV" --select CHROM,POS --tsv "$TMP/short_sample.vcf"
if command -v bgzip >/dev/null 2>&1 && command -v tabix >/dev/null 2>&1; then
    bgzip -c "$TMP/sites.vcf" > "$TMP/sites.vcf.gz" && tabix -f -p vcf "$TMP/sites.vcf.gz"
    assert_eq_file_inline "vcf_sites_projection_same_region" \
        "$("$VV" -r chr1:500-900 --select CHROM,POS,ALT --tsv "$TMP/sites.vcf.gz" 2>&1)" \
        "$(VV_NO_PROJECTION=1 "$VV" -r chr1:500-900 --select CHROM,POS,ALT --tsv "$TMP/sites.vcf.gz" 2>&1)"
fi
awk 'BEGIN { print "##gff-version 3"
             for (i = 0; i < 60000; i++) { printf "%d\tens\tCDS\t%d\t%d\t.\t+\t0\tID=c%d\n", 1 + int(i * 22 / 60000), i * 10 + 1, i * 10 + 5, i
                                           if (i % 1000 == 999) print "###" }
             print "# a comment"
             print "GL000008.2\tens\tgene\t1\t9\t.\t-\t.\tID=g1"
             print "##FASTA"; print ">GL000008.2"; print "ACGT" }' > "$TMP/ens.gff3"
assert_eq_file_inline "gff_comments_and_text_seqname" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --count "$TMP/ens.gff3" 2>&1) $(VV_CSV_BLOCK_MB=1 "$VV" --tsv --no-header "$TMP/ens.gff3" 2>&1 | tail -1 | cut -f1,8)" \
    "60001 $(printf 'GL000008.2\t.')"
# GTF: nothing is declared, so keys come from the first chunk in first-seen
# order. gencode repeats `tag`; the first occurrence wins and it yields ONE
# column, not two.
if [ -f "$DATA/tiny.gtf" ]; then
    GTF_COLS=$("$VV" --list-columns --expand attributes "$DATA/tiny.gtf" 2>/dev/null | paste -sd, -)
    assert_contains "expand_gtf_gene_name"     "$GTF_COLS" "gene_name"
    assert_contains "expand_gtf_transcript_id" "$GTF_COLS" "transcript_id"
    assert_eq_file_inline "expand_gtf_repeated_key_once" \
        "$("$VV" --list-columns --expand attributes "$DATA/tiny.gtf" 2>/dev/null | grep -cx tag)" "1"
    assert_eq_file_inline "expand_gtf_values" \
        "$("$VV" --tsv --no-header --expand attributes --select feature,gene_name \
             "$DATA/tiny.gtf" 2>/dev/null | head -1)" \
        "$(printf 'gene\tDDX11L1')"
    # A key absent from a row is null, not the empty string mistaken for data.
    assert_eq_file_inline "expand_gtf_absent_key_is_null" \
        "$("$VV" --count --expand attributes --filter 'transcript_id is null' \
             "$DATA/tiny.gtf" 2>/dev/null)" "1"
fi

# A column that is not a key=value list must be REFUSED. parse_kv_list treats a
# bare token as a flag, so without a shape gate `--expand Name` on a BED would
# manufacture one column per distinct value.
assert_exit_code "expand_refuses_plain_text_column" 1 \
    "$VV" --tsv --expand Name "$DATA/tiny.bed"
EXP_ERR=$("$VV" --tsv --expand Name "$DATA/tiny.bed" 2>&1 >/dev/null || true)
assert_contains "expand_refuses_plain_text_msg" "$EXP_ERR" "does not look"
# Unknown column, and a non-text column, are distinct clean errors.
assert_exit_code "expand_unknown_column"  1 "$VV" --tsv --expand NOPE "$DATA/tiny.vcf"
assert_exit_code "expand_non_text_column" 1 "$VV" --tsv --expand POS  "$DATA/tiny.vcf"
assert_exit_code "expand_missing_arg"     2 "$VV" --tsv --expand

# External oracle: an --expand + --filter predicate on an INFO key must select
# the same records bcftools does. Gated on availability, as the other bcftools
# cases are.
if require "bcf cross-check" bcftools; then
    for T in 'AF>0.2' 'AF>=0.3' 'AF<0.2'; do
        assert_eq_file_inline "expand_matches_bcftools_$T" \
            "$("$VV" --count --expand INFO --filter "AF ${T#AF}" "$DATA/tiny.vcf" 2>/dev/null)" \
            "$(bcftools view -i "$T" "$DATA/tiny.vcf" 2>/dev/null | grep -vc '^#')"
    done
fi

# ── Decorator contract ───────────────────────────────────────────────────────
# ExpandedSource wraps another source and must forward every virtual. These are
# the assertions that catch a forwarding mistake, and they are cheap: re-run
# things that already work and require the SAME answer through the decorator.
if [ -f "$DATA/tiny.vcf.gz" ]; then
    for R in chr1:99-600 chr1:1400-1600 chr2:0-1000; do
        assert_eq_file_inline "expand_preserves_region_$R" \
            "$("$VV" --count -r "$R" --expand INFO "$DATA/tiny.vcf.gz" 2>/dev/null)" \
            "$("$VV" --count -r "$R"                "$DATA/tiny.vcf.gz" 2>/dev/null)"
    done
fi
# Forced eviction through the decorator: chunk boundaries are forwarded, so a
# sequential export is still complete.
EXPVCF="$TMP/expand_evict.vcf"
{ printf '##INFO=<ID=DP,Number=1,Type=Integer,Description="d">\n';
  printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n';
  awk 'BEGIN{for(i=1;i<=20000;i++) printf "chr1\t%d\t.\tA\tG\t30\tPASS\tDP=%d\n", i*10, i}'; } > "$EXPVCF"
assert_eq_file_inline "expand_survives_forced_eviction" \
    "$(VV_STREAM_BATCH_CAP=1 "$VV" --tsv --no-header --expand INFO "$EXPVCF" 2>/dev/null | wc -l | tr -d ' ')" \
    "20000"
# ...and the expanded values are right at the far end of that stream, not just
# the row count.
assert_eq_file_inline "expand_last_row_value" \
    "$(VV_STREAM_BATCH_CAP=1 "$VV" --tsv --no-header --expand INFO --select DP "$EXPVCF" 2>/dev/null | tail -1)" \
    "20000"
rm -f "$EXPVCF"
# Round-trips through the Parquet writer with the type intact.
"$VV" --expand INFO --parquet "$TMP/expand.parquet" "$DATA/tiny.vcf" >/dev/null 2>&1
"$VV" --schema --json "$TMP/expand.parquet" 2>/dev/null | python3 -c "
import json,sys
cols = {c['name']: c['type'] for c in json.load(sys.stdin)['columns']}
assert cols.get('AF') == 'double', cols
" 2>/dev/null && { PASS=$((PASS+1)); echo "  ok    expand_parquet_roundtrip"; } \
   || { FAIL=$((FAIL+1)); echo "  FAIL  expand_parquet_roundtrip"; }
rm -f "$TMP/expand.parquet"

# The TUI must stand down when the source is already expanded, or every key
# appears twice (verified against a build with the stand-down removed: the
# header read "AF AF" instead of "INFO AF").
if require "tui mouse" python3 tmux; then
    tmux kill-session -t vvexp$$ 2>/dev/null
    tmux new-session -d -s vvexp$$ -x 160 -y 8 \
        "TERM=xterm-256color $VV -i --expand INFO $DATA/tiny.vcf"
    sleep 2
    TUI_HDR=$(tmux capture-pane -p -t vvexp$$ | sed -n 1p)
    tmux kill-session -t vvexp$$ 2>/dev/null
    NAF=$(printf '%s' "$TUI_HDR" | grep -o '\bAF\b' | wc -l | tr -d ' ')
    if [ "$NAF" = "1" ]; then
        PASS=$((PASS+1)); echo "  ok    expand_tui_does_not_double_expand"
    else
        FAIL=$((FAIL+1))
        echo "  FAIL  expand_tui_does_not_double_expand (AF x$NAF in: $TUI_HDR)"
    fi
fi

# ── TUI column widths follow the data, not the type ─────────────────────────
# Only integer columns were fitted to the visible rows; every other type kept
# the guess made at setup (string -> 12, float -> 8) forever. A `name` column
# holding 2-character values sat at 12 and a `val` column of `0.5` at 8, which
# on a wide table is most of the screen.
if require "tui interactive" tmux; then
    printf 'id\tname\tval\n1\tab\t0.5\n2\tcd\t0.25\n3\tef\t0.125\n' > "$TMP/narrow.tsv"
    tmux kill-session -t vvwid$$ 2>/dev/null
    tmux new-session -d -s vvwid$$ -x 100 -y 10 \
        "TERM=xterm-256color $VV -i $TMP/narrow.tsv"
    sleep 2
    WID_HDR=$(tmux capture-pane -p -t vvwid$$ | sed -n 1p)
    WID_TYP=$(tmux capture-pane -p -t vvwid$$ | sed -n 2p)
    tmux kill-session -t vvwid$$ 2>/dev/null
    # Header row width is the direct measure: with the old floors the three
    # columns spanned ~12+8 more than their contents need.
    WID_LEN=$(printf '%s' "$WID_HDR" | sed 's/[[:space:]]*$//' | wc -c | tr -d ' ')
    if [ "$WID_LEN" -gt 0 ] && [ "$WID_LEN" -le 36 ]; then
        PASS=$((PASS+1)); echo "  ok    tui_widths_fit_data"
    else
        FAIL=$((FAIL+1))
        echo "  FAIL  tui_widths_fit_data (header spans $WID_LEN cols, want <= 36; unfitted is 40)"
        echo "       got: $WID_HDR"
    fi
    # ...but the type row must stay readable: fitting to data alone rendered
    # `int64` as `i…`.
    assert_contains "tui_widths_keep_type_readable"  "$WID_TYP" "int64"
    assert_contains "tui_widths_keep_type_readable2" "$WID_TYP" "double"
    # And a long string must still truncate at -w rather than widening forever.
    printf 'id\tdesc\n1\t%s\n' "$(printf 'x%.0s' $(seq 1 80))" > "$TMP/wide.tsv"
    tmux kill-session -t vvwid2$$ 2>/dev/null
    tmux new-session -d -s vvwid2$$ -x 100 -y 10 \
        "TERM=xterm-256color $VV -i -w 20 $TMP/wide.tsv"
    sleep 2
    W20=$(tmux capture-pane -p -t vvwid2$$ | sed -n 4p)
    tmux kill-session -t vvwid2$$ 2>/dev/null
    NX=$(printf '%s' "$W20" | grep -o 'x' | wc -l | tr -d ' ')
    if [ "$NX" -gt 0 ] && [ "$NX" -le 20 ]; then
        PASS=$((PASS+1)); echo "  ok    tui_widths_respect_max_col_w"
    else
        FAIL=$((FAIL+1))
        echo "  FAIL  tui_widths_respect_max_col_w (${NX} x's with -w 20)"
    fi

    # The AnnData summary shows its key / value cells whole: in the table view
    # (unless -w is given), in the TUI's value column, and in the Enter detail
    # pane, which wraps a value wider than the pane.
    SUMF="$DATA/tiny.h5ad"
    assert_contains "summary_table_full" "$("$VV" -n 0 --tab summary --color=never "$SUMF")" "(looks like raw counts)"
    refute_contains "summary_table_w_caps" "$("$VV" -n 0 -w 20 --tab summary --color=never "$SUMF")" "(looks like raw counts)"
    tmux kill-session -t vvsum$$ 2>/dev/null
    tmux new-session -d -s vvsum$$ -x 200 -y 16 "TERM=xterm-256color $VV $SUMF"
    sleep 2
    assert_contains "summary_tui_full" "$(tmux capture-pane -p -t vvsum$$)" "(looks like raw counts)"
    tmux kill-session -t vvsum$$ 2>/dev/null
    tmux new-session -d -s vvsum$$ -x 80 -y 20 "TERM=xterm-256color $VV $SUMF"
    sleep 2
    tmux send-keys -t vvsum$$ Down Down Down Enter
    sleep 1
    SUMP=$(tmux capture-pane -p -t vvsum$$)
    tmux kill-session -t vvsum$$ 2>/dev/null
    assert_contains "summary_detail_wraps" "$(printf '%s' "$SUMP" | tr -s ' ' | tr -d '\n')" "whole numbers (looks like raw counts)"
    refute_contains "summary_detail_no_ellipsis" "$(printf '%s' "$SUMP" | grep '^│')" "…"

    # Auto-size: a string column is fitted to the 95th percentile of its cells,
    # so a 40-char identifier — wider than the old 32-char default — shows in
    # full while a single 70-char value elides. `-w` still caps.
    {
        printf 'gene_id\tcount\n'
        for i in $(seq 1 39); do printf 'ENSG%036d\t%d\n' "$i" "$i"; done
        printf 'RARE_%s\t99\n' "$(printf 'X%.0s' $(seq 1 65))"
    } > "$TMP/wideid.tsv"
    ID40="ENSG000000000000000000000000000000000001"
    tmux kill-session -t vvauto$$ 2>/dev/null
    tmux new-session -d -s vvauto$$ -x 200 -y 12 \
        "TERM=xterm-256color $VV -i $TMP/wideid.tsv"
    sleep 2
    AUTO=$(tmux capture-pane -p -t vvauto$$)
    tmux kill-session -t vvauto$$ 2>/dev/null
    if printf '%s' "$AUTO" | grep -q "$ID40"; then
        PASS=$((PASS+1)); echo "  ok    tui_autosize_widens_id"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  tui_autosize_widens_id (40-char id not shown in full)"
        printf '%s\n' "$AUTO" | sed -n '4,7p'
    fi
    tmux kill-session -t vvauto2$$ 2>/dev/null
    tmux new-session -d -s vvauto2$$ -x 200 -y 12 \
        "TERM=xterm-256color $VV -i -w 20 $TMP/wideid.tsv"
    sleep 2
    CAP=$(tmux capture-pane -p -t vvauto2$$)
    tmux kill-session -t vvauto2$$ 2>/dev/null
    if printf '%s' "$CAP" | grep -q "$ID40"; then
        FAIL=$((FAIL+1)); echo "  FAIL  tui_autosize_respects_w (-w 20 did not cap the id)"
    else
        PASS=$((PASS+1)); echo "  ok    tui_autosize_respects_w"
    fi
fi

# ── A late terminal reply must not quit the TUI ──────────────────────────────
# vv queries the terminal background (OSC 11) before ncurses starts and waits
# ~80 ms. Over a slow transport (a jupyter-lab web console proxied through
# kubernetes) the reply arrives after the TUI is up, where its leading ESC hit
# the Esc-quits binding: vv exited "by itself" and the reply's tail leaked to
# the shell as `11;rgb:ffff/ffff/ffff`. Deliver exactly that reply into a
# running TUI and assert it survives — then that a real Esc still quits.
if require "tui interactive" tmux; then
    tmux kill-session -t vvosc$$ 2>/dev/null
    tmux new-session -d -s vvosc$$ -x 100 -y 10 \
        "TERM=xterm-256color $VV -i $DATA/tiny.parquet"
    sleep 2
    # Byte-for-byte OSC 11 reply: ESC ] 1 1 ; r g b : ffff/ffff/ffff BEL
    tmux send-keys -t vvosc$$ -H \
        1b 5d 31 31 3b 72 67 62 3a 66 66 66 66 2f 66 66 66 66 2f 66 66 66 66 07
    sleep 1
    OSC_HDR=$(tmux capture-pane -p -t vvosc$$ 2>/dev/null | sed -n 1p)
    assert_contains "tui_survives_late_osc_reply" "$OSC_HDR" "Score"
    # A real, lone Esc must still quit (the session dies with the process).
    tmux send-keys -t vvosc$$ Escape
    sleep 1
    if tmux has-session -t vvosc$$ 2>/dev/null; then
        FAIL=$((FAIL+1)); echo "  FAIL  tui_esc_still_quits (session still alive)"
        tmux kill-session -t vvosc$$ 2>/dev/null
    else
        PASS=$((PASS+1)); echo "  ok    tui_esc_still_quits"
    fi
fi

# ── Config file: preferences beyond `theme` ──────────────────────────────────
# The loader used to run only when --theme was absent, silently discarding
# every other config key whenever a theme was named on the command line; and
# the only keys were theme/scrolloff. Now: background, max_col_width and
# threads, each losing to its CLI flag, with unknown keys ignored so a config
# written for a newer vv doesn't break an older one.
CFG_XDG="$TMP/xdgcfg"
mkdir -p "$CFG_XDG/vv"
printf 'id\tdesc\n1\tabcdefghijklmnopqrstuvwxyz\n' > "$TMP/cfgtest.tsv"
printf 'max_col_width = 8\nthreads = 2\nfrom_the_future = yes\n' > "$CFG_XDG/vv/config"
# Config width applies (the 26-char cell must be truncated at 8)...
CFG_OUT=$(XDG_CONFIG_HOME="$CFG_XDG" "$VV" --no-interactive "$TMP/cfgtest.tsv" 2>&1)
refute_contains "config_max_col_width_applies" "$CFG_OUT" "abcdefghijklmnopqrstuvwxyz"
assert_contains "config_unknown_keys_ignored"  "$CFG_OUT" "abcdefg"
# ...even when --theme is given on the command line (the old loader skipped
# the whole file in that case)...
CFG_OUT=$(XDG_CONFIG_HOME="$CFG_XDG" "$VV" --no-interactive --theme dark "$TMP/cfgtest.tsv" 2>&1)
refute_contains "config_loads_despite_cli_theme" "$CFG_OUT" "abcdefghijklmnopqrstuvwxyz"
# ...and -w on the command line wins over the config.
CFG_OUT=$(XDG_CONFIG_HOME="$CFG_XDG" "$VV" --no-interactive -w 40 "$TMP/cfgtest.tsv" 2>&1)
assert_contains "cli_w_beats_config" "$CFG_OUT" "abcdefghijklmnopqrstuvwxyz"
# Config theme colors non-interactive output: light's bold-header escape.
printf 'theme = light\nbackground = light\n' > "$CFG_XDG/vv/config"
CFG_OUT=$(XDG_CONFIG_HOME="$CFG_XDG" "$VV" --no-interactive --color=always "$TMP/cfgtest.tsv" 2>&1)
assert_contains "config_theme_applies" "$CFG_OUT" "38;5;25m"

# ── Format registry (--formats) and drift ────────────────────────────────────
# kFormats[] is the one authoritative list of what vv reads. Before it, the
# same information was restated in seven places and had already drifted:
# .npz was missing from all three completions, .arrow/.feather from --help
# entirely, .fods and .ffn/.frn from most of them. This check fails CI on the
# next divergence instead of letting it ship.
if command -v python3 >/dev/null 2>&1; then
    "$VV" --formats --json > "$TMP/formats.json" 2>/dev/null
    python3 - "$TMP/formats.json" completions/vv.bash completions/vv.fish \
             completions/_vv <<'PYEOF'
import json, sys, re
formats = json.load(open(sys.argv[1]))
want = {e.lower() for f in formats for e in f['extensions']}
# .gz variants are dispatched for the families that set the gz bit; the
# completions spell each pair out literally, so accept them either way.
for f in formats:
    if f['gz']:
        want |= {e.lower() + '.gz' for e in f['extensions']}
bad = []
for path in sys.argv[2:]:
    text = open(path).read().lower()
    missing = sorted(e for e in want
                     if not re.search(r'(?<![a-z0-9])' + re.escape(e[1:]) + r'(?![a-z0-9])',
                                      text))
    if missing:
        bad.append('%s missing: %s' % (path, ' '.join(missing)))
if bad:
    print('\n'.join(bad)); sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    formats_completions_no_drift"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  formats_completions_no_drift"
    fi
    # The README's formats table is what someone searching for a viewer of
    # their file type reads first: every registered extension must be in it.
    python3 - "$TMP/formats.json" "$HERE/../README.md" <<'PYEOF'
import json, sys
exts = sorted({e for f in json.load(open(sys.argv[1])) for e in f['extensions']})
text = open(sys.argv[2]).read()
missing = [e for e in exts if "`%s`" % e not in text]
if missing:
    print("README.md formats table missing: " + " ".join(missing)); sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    formats_readme_no_drift"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  formats_readme_no_drift"
    fi
    # The MSI's "Open with" registration lists every registered extension:
    # filetypes.wxs is what gen-filetypes.py writes from this binary.
    assert_eq_file_inline "formats_windows_filetypes_no_drift" \
        "$(python3 "$ROOT/packaging/windows/gen-filetypes.py" "$VV" | tr -d '\r')" \
        "$(tr -d '\r' < "$ROOT/packaging/windows/filetypes.wxs")"
    # Relative links, images and #anchors in the Markdown docs resolve.
    if python3 "$HERE/check_doc_links.py" "$HERE/.."; then
        PASS=$((PASS+1)); echo "  ok    doc_links_resolve"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  doc_links_resolve"
    fi

    # Every extension the registry claims must actually be reachable: assert
    # each one appears in the reader sources (the open_source() dispatch
    # ladder in src/core/open.cpp, or a reader's own extension test).
    python3 - "$TMP/formats.json" "$HERE/../src" <<'PYEOF'
import glob, json, sys
formats = json.load(open(sys.argv[1]))
src = "".join(open(f).read() for f in sorted(glob.glob(sys.argv[2] + "/**/*.[ch]pp", recursive=True)))
missing = [e for f in formats for e in f['extensions']
           if ('"%s"' % e) not in src]
if missing:
    print('registry claims extensions with no dispatch branch:', ' '.join(missing))
    sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    formats_all_dispatched"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  formats_all_dispatched"
    fi

    # ...and the converse. formats_all_dispatched above only tests
    # registry -> sources, which a format can satisfy vacuously (.lociss has
    # no ladder branch at all — it dispatches on magic — yet passes because
    # the literal appears in --validate). Assert the other direction too:
    # every extension the ladder tests must be a format the registry knows
    # about. Without this, a format added to the ladder but forgotten in the
    # registry silently falls through to the plain-text fallback.
    python3 - "$TMP/formats.json" "$HERE/../src" <<'PYEOF'
import glob, json, re, sys
formats = json.load(open(sys.argv[1]))
known = {e.lower() for f in formats for e in f['extensions']}
known |= {e.lower() + '.gz' for f in formats if f['gz'] for e in f['extensions']}
src = "".join(open(f).read() for f in sorted(glob.glob(sys.argv[2] + "/**/*.[ch]pp", recursive=True)))
# Extensions the ladder branches on but that are NOT format extensions:
# sidecar index files, output suffixes, and the compression suffix itself.
allow = {'.gz', '.zst', '.zstd', '.bai', '.csi', '.crai', '.tbi', '.fai', '.gzi', '.idx', '.bgz',
         # Recognised ONLY to produce a better error than the generic one.
         # Deliberately absent from the registry: advertising a format vv
         # cannot open is the thing this check exists to prevent.
         # A PLINK 2 genotype file: refused with the plink2 export command.
         '.pgen'}
seen = re.findall(r'fends_ci\([^,]+,\s*"([^"]+)"', src)
bad = sorted({e for e in seen
              if e.lower().startswith('.')
              and e.lower() not in known and e.lower() not in allow})
if bad:
    print('ladder tests extensions the registry does not list:', ' '.join(bad))
    print('add them to kFormats[] (or to the allowlist in this check)')
    sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    formats_ladder_in_registry"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  formats_ladder_in_registry"
    fi

    # Every extension the registry lists must also appear in `--help`. The
    # drift checks above compare the registry against the sources and against the
    # completions, but nothing compared it against the help text — which is
    # how `.bg` stayed listed by --formats and missing from --help since
    # ENCODE support was added.
    "$VV" --help > "$TMP/help.txt" 2>&1
    # print_usage hands the whole help text to fprintf as its format, so a
    # bare % is a conversion: glibc prints "%," literally, but macOS read an
    # argument and emitted a garbage byte (the help was then not UTF-8). Only
    # %s (the program name) and %% may appear.
    python3 - "$HERE/../src/cli/args.cpp" <<'PYEOF'
import re, sys
src = open(sys.argv[1]).read()
start = re.search(r"^(static )?void print_usage\(", src, re.M).start()
body = src[start:src.index("\n}\n", start)]
lits = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body))
bad = re.findall(r'%(?!%|s)(.)', lits.replace("%%", ""))
if bad:
    print("print_usage has printf conversions other than %s / %%:", bad)
    sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    help_text_printf_safe"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  help_text_printf_safe"
    fi
    python3 - "$TMP/formats.json" "$TMP/help.txt" <<'PYEOF'
import json, re, sys
formats = json.load(open(sys.argv[1]))
help_txt = open(sys.argv[2]).read().lower()
missing = sorted({e for f in formats for e in f['extensions']
                  if not re.search(re.escape(e.lower()) + r'(?![a-z0-9])', help_txt)})
if missing:
    print('registry extensions absent from --help:', ' '.join(missing))
    sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    formats_in_help_text"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  formats_in_help_text"
    fi

    # ...and every long flag `--help` documents must be offered by all three
    # completions. `--expand`, `--formats`, `--list-columns` and `--list-tabs`
    # were all missing from all three; the extension drift check could not see
    # it because it only ever compared extensions.
    python3 - "$TMP/help.txt" completions/vv.bash completions/vv.fish completions/_vv <<'PYEOF'
import re, sys
help_txt = open(sys.argv[1]).read()
flags = set(re.findall(r'(?m)^\s{2,}(--[a-z][a-z0-9-]+)', help_txt))
# Flags a completion has no business offering, or that are positional-ish.
skip = {'--help', '--version'}
flags -= skip
bad = []
for path in sys.argv[2:]:
    text = open(path).read()
    def present(f):
        # fish spells long options `-l name`; bash/zsh use the literal `--name`.
        if re.search(re.escape(f) + r'(?![a-z0-9-])', text):
            return True
        return bool(re.search(r'-l\s+' + re.escape(f[2:]) + r'(?![a-z0-9-])', text))
    absent = sorted(f for f in flags if not present(f))
    if absent:
        bad.append('%s missing: %s' % (path, ' '.join(absent)))
if bad:
    print('\n'.join(bad)); sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    flags_completions_no_drift"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  flags_completions_no_drift"
    fi
fi

# Dynamic completion: --select must offer the file's real columns and --tab its
# real tabs, introspected by running `vv --list-columns` / `--list-tabs` on the
# file already on the command line. The completion command is the built binary
# (passed as words[0]/$VV), so no PATH lookup or installed shell state is needed.
# bash: drive the helpers directly — no bash-completion package required.
BC_COLS=$(VV="$VV" BASHF=completions/vv.bash FILE="$DATA/tiny.parquet" \
    bash --noprofile --norc -c '
        source "$BASHF"
        words=("$VV" "$FILE" --select ""); cword=3; cur=""; COMPREPLY=()
        [ "$(_vv_input_file)" = "$FILE" ] || exit 3
        _vv_complete_columns ","
        printf "%s\n" "${COMPREPLY[@]}"' 2>/dev/null)
assert_contains "bash_dyn_select_lists_columns" "$BC_COLS" "Score"
BC_TABS=$(VV="$VV" BASHF=completions/vv.bash FILE="$DATA/tiny.dupmember.npz" \
    bash --noprofile --norc -c '
        source "$BASHF"
        words=("$VV" "$FILE" --tab ""); cword=3
        _vv_run --list-tabs "$(_vv_input_file)"' 2>/dev/null)
assert_contains "bash_dyn_tab_lists_tabs" "$BC_TABS" "keep"
# bash: an output path (--parquet out) must not be taken as the input file.
BC_SKIP=$(VV="$VV" BASHF=completions/vv.bash FILE="$DATA/tiny.parquet" \
    bash --noprofile --norc -c '
        source "$BASHF"
        words=("$VV" --parquet /tmp/out.parquet "$FILE" --tab ""); cword=5
        _vv_input_file' 2>/dev/null)
assert_eq_file_inline "bash_dyn_skips_output_path" "$BC_SKIP" "$DATA/tiny.parquet"

# fish: complete -C runs completion non-interactively — the definitive check.
if require "fish completion" fish; then
    FISH_TAB=$(PATH="$(dirname "$VV"):$PATH" VVF="$DATA/tiny.dupmember.npz" \
        fish --no-config -c 'source completions/vv.fish
            complete -C "vv $VVF --tab "' 2>/dev/null)
    assert_contains "fish_dyn_tab_lists_tabs" "$FISH_TAB" "keep"
    FISH_SEL=$(PATH="$(dirname "$VV"):$PATH" VVF="$DATA/tiny.parquet" \
        fish --no-config -c 'source completions/vv.fish
            complete -C "vv $VVF --select "' 2>/dev/null)
    assert_contains "fish_dyn_select_lists_columns" "$FISH_SEL" "Score"
fi

# zsh: stub the completion sinks and confirm the action functions gather the
# file's columns / tabs.
if require "zsh completion" zsh; then
    ZSH_SEL=$(PATH="$(dirname "$VV"):$PATH" VVF="$DATA/tiny.parquet" \
        zsh -f -c 'source completions/_vv
            _values() { shift 2; print -r -- "$@" }
            words=(vv $VVF --select ""); CURRENT=4
            _vv_columns' 2>/dev/null)
    assert_contains "zsh_dyn_select_lists_columns" "$ZSH_SEL" "Score"
    ZSH_TAB=$(PATH="$(dirname "$VV"):$PATH" VVF="$DATA/tiny.dupmember.npz" \
        zsh -f -c 'source completions/_vv
            compadd() { [[ $1 == -a ]] && print -r -- ${(P)2} || print -r -- "$@" }
            words=(vv $VVF --tab ""); CURRENT=4
            _vv_tabs' 2>/dev/null)
    assert_contains "zsh_dyn_tab_lists_tabs" "$ZSH_TAB" "keep"
fi

# --formats needs no input file, and the human form is a table.
assert_exit_code "formats_needs_no_file" 0 "$VV" --formats
FMT_OUT=$("$VV" --formats 2>/dev/null)
assert_contains "formats_lists_parquet" "$FMT_OUT" ".parquet"
assert_contains "formats_lists_npz"     "$FMT_OUT" ".npz"
assert_contains "formats_lists_arrow"   "$FMT_OUT" ".arrow"

# -t / --table are short aliases of --no-interactive (force the printed table).
NI_OUT=$("$VV" --color=never --no-interactive "$DATA/tiny.parquet" 2>&1)
T_OUT=$("$VV" --color=never -t "$DATA/tiny.parquet" 2>&1)
TABLE_OUT=$("$VV" --color=never --table "$DATA/tiny.parquet" 2>&1)
assert_eq_file_inline "table_flag_short_alias"      "$T_OUT"     "$NI_OUT"
assert_eq_file_inline "table_flag_long_alias"       "$TABLE_OUT" "$NI_OUT"
assert_contains       "table_flag_in_help"          "$("$VV" --help 2>&1)" "--table / -t"

# ── Machine-readable metadata ────────────────────────────────────────────────
# --schema --json and --count --json were parsed and then silently ignored:
# --schema printed the human ASCII table and --count a bare number. The only
# structured shape was --describe --json, which scans every row — so automation
# reached for the most expensive mode just to learn the column names.
if command -v python3 >/dev/null 2>&1; then
    SJ=$("$VV" --schema --json "$DATA/tiny.parquet" 2>/dev/null)
    echo "$SJ" | python3 -c "
import json,sys
d = json.load(sys.stdin)
assert d['rows'] == 20, d['rows']
assert [c['name'] for c in d['columns']] == ['Chr','Start','End','Score','Tags'], d
assert all(c['nullable'] for c in d['columns'])
assert not any(c['hidden'] for c in d['columns'])
assert d['region_applied'] is False
" && { PASS=$((PASS+1)); echo "  ok    schema_json_shape"; } \
      || { FAIL=$((FAIL+1)); echo "  FAIL  schema_json_shape"; }

    # Hidden columns are reported, flagged — an exporter needs to know they
    # exist, a UI needs to know not to show them by default.
    "$VV" --schema --json "$DATA/tiny.lociss" 2>/dev/null | python3 -c "
import json,sys
d = json.load(sys.stdin)
h = [c['name'] for c in d['columns'] if c['hidden']]
assert h == ['MaxEndSoFar'], h
" && { PASS=$((PASS+1)); echo "  ok    schema_json_marks_hidden"; } \
      || { FAIL=$((FAIL+1)); echo "  FAIL  schema_json_marks_hidden"; }

    # THE design point: rows is null when the source has not been fully
    # scanned. Draining a streaming source to produce a number would defeat
    # the purpose of a cheap metadata mode — --count is there for the number.
    BIGFQ="$TMP/schemajson.fq"
    awk 'BEGIN{for(i=1;i<=20000;i++)printf "@r%d\nACGTACGT\n+\nIIIIIIII\n",i}' > "$BIGFQ"
    "$VV" --schema --json "$BIGFQ" 2>/dev/null | python3 -c "
import json,sys
d = json.load(sys.stdin)
assert d['rows'] is None, 'streaming source was drained: rows=%r' % d['rows']
assert d['format'] == 'FASTQ', d['format']
" && { PASS=$((PASS+1)); echo "  ok    schema_json_rows_null_when_streaming"; } \
      || { FAIL=$((FAIL+1)); echo "  FAIL  schema_json_rows_null_when_streaming"; }
    # ...and --count on the same file still reports the real number.
    assert_eq_file_inline "count_json_after_null_rows" \
        "$("$VV" --count --json "$BIGFQ" 2>/dev/null)" '{"rows": 20000}'
    rm -f "$BIGFQ"
fi
assert_eq_file_inline "count_json_shape" \
    "$("$VV" --count --json "$DATA/tiny.parquet" 2>/dev/null)" '{"rows": 20}'
# --count without --json is unchanged.
assert_eq_file_inline "count_plain_unchanged" \
    "$("$VV" --count "$DATA/tiny.parquet" 2>/dev/null)" "20"

# --list-columns: one name per line; honours the hidden-column semantics the
# human views use (--schema still shows everything).
assert_eq_file_inline "list_columns_parquet" \
    "$("$VV" --list-columns "$DATA/tiny.parquet" 2>/dev/null | paste -sd, -)" \
    "Chr,Start,End,Score,Tags"
LC_LOC=$("$VV" --list-columns "$DATA/tiny.lociss" 2>/dev/null | paste -sd, -)
refute_contains "list_columns_hides_derived" "$LC_LOC" "MaxEndSoFar"
SCHEMA_LOC=$("$VV" --schema "$DATA/tiny.lociss" 2>/dev/null)
assert_contains "schema_still_shows_derived" "$SCHEMA_LOC" "MaxEndSoFar"

# --list-tabs: the enumerator the --tab error message already printed,
# promoted from an error path to a success path.
if [ -f "$DATA/tiny.h5ad" ]; then
    LT=$("$VV" --list-tabs "$DATA/tiny.h5ad" 2>/dev/null | paste -sd, -)
    assert_contains "list_tabs_h5ad_obs" "$LT" "obs"
    assert_contains "list_tabs_h5ad_var" "$LT" "var"
    # The labels must match what --tab's error offers, or the two drift.
    TABERR=$("$VV" --tab __nope__ "$DATA/tiny.h5ad" 2>&1 || true)
    for L in $("$VV" --list-tabs "$DATA/tiny.h5ad" 2>/dev/null | head -3); do
        assert_contains "list_tabs_matches_tab_error_$L" "$TABERR" "$L"
    done
fi
assert_eq_file_inline "list_tabs_single_tab" \
    "$("$VV" --list-tabs "$DATA/tiny.parquet" 2>/dev/null | wc -l | tr -d ' ')" "1"

# ── --filter grammar: regex, substring, set membership, null tests ───────────
# The grammar was six ordering operators over one literal. --describe already
# reported per-column null counts but no mode could SELECT those rows.
fcount() { "$VV" --count --filter "$1" "$2" 2>/dev/null; }
# tiny.parquet: 20 rows, Chr is chr1 (12) / chr2 (8).
assert_eq_file_inline "filter_contains"    "$(fcount 'Chr contains "hr1"'   "$DATA/tiny.parquet")" "12"
assert_eq_file_inline "filter_startswith"  "$(fcount 'Chr startswith "chr"' "$DATA/tiny.parquet")" "20"
assert_eq_file_inline "filter_endswith"    "$(fcount 'Chr endswith "2"'     "$DATA/tiny.parquet")" "8"
assert_eq_file_inline "filter_in_set"      "$(fcount 'Chr in ("chr1","chr2")' "$DATA/tiny.parquet")" "20"
assert_eq_file_inline "filter_not_in_set"  "$(fcount 'Chr not in ("chr1")'  "$DATA/tiny.parquet")" "8"
assert_eq_file_inline "filter_regex"       "$(fcount 'Chr ~ "^chr[12]$"'    "$DATA/tiny.parquet")" "20"
assert_eq_file_inline "filter_regex_not"   "$(fcount 'Chr !~ "1$"'          "$DATA/tiny.parquet")" "8"
# `in` on a numeric column compares numerically, so the literals need no quotes.
# Two rows share Start=100; cross-checked against the existing `Start == 100`.
assert_eq_file_inline "filter_in_numeric"  "$(fcount 'Start in (100)'       "$DATA/tiny.parquet")" "2"
assert_eq_file_inline "filter_in_numeric_matches_eq" \
    "$(fcount 'Start in (100)' "$DATA/tiny.parquet")" \
    "$(fcount 'Start == 100'   "$DATA/tiny.parquet")"
# Composes with AND / OR and with the existing ordering operators. Score is
# float32 and a literal is compared at the column's precision (0.4 → 0.4f), so
# the row showing 0.4 is not > 0.4: 3, as printed. Pinned against the same
# expression using the pre-existing `==` operator so the two can never drift
# apart.
assert_eq_file_inline "filter_regex_and_cmp" \
    "$(fcount 'Chr ~ "chr1" AND Score > 0.4' "$DATA/tiny.parquet")" "3"
assert_eq_file_inline "filter_regex_matches_eq" \
    "$(fcount 'Chr ~ "^chr1$" AND Score > 0.4' "$DATA/tiny.parquet")" \
    "$(fcount 'Chr == "chr1"  AND Score > 0.4' "$DATA/tiny.parquet")"

# == on float32, decimal and boolean columns. A float32 cell is compared with
# the literal rounded to float32 (Score holds 0.05f, which `== 0.05` never
# equalled); a decimal is read as the double nearest its text (99.99 came out
# 99.99000000000001); a boolean compares with true / false (text never matched
# and a bare `true` was "bad number"). Score is 0, 0.05, …, 0.95 by row.
assert_eq_file_inline "filter_float32_eq"  "$(fcount 'Score == 0.05' "$DATA/tiny.parquet")" "1"
assert_eq_file_inline "filter_float32_gt"  "$(fcount 'Score > 0.05'  "$DATA/tiny.parquet")" "18"
assert_eq_file_inline "filter_float32_in"  "$(fcount 'Score in (0.05, 0.1)' "$DATA/tiny.parquet")" "2"
if [ -f "$DATA/tiny.temporal.parquet" ]; then
    assert_eq_file_inline "filter_decimal_eq" "$(fcount 'dec == 99.99'  "$DATA/tiny.temporal.parquet")" "1"
    assert_eq_file_inline "filter_decimal_eq_trailing_zero" \
        "$(fcount 'dec == 99.990' "$DATA/tiny.temporal.parquet")" "1"
fi
printf 'b,x\ntrue,1\nfalse,2\ntrue,3\n' > "$TMP/bool.csv"
assert_eq_file_inline "filter_bool_bare"   "$(fcount 'b == true'    "$TMP/bool.csv")" "2"
assert_eq_file_inline "filter_bool_quoted" "$(fcount "b == 'FALSE'" "$TMP/bool.csv")" "1"
assert_eq_file_inline "filter_bool_ne"     "$(fcount 'b != true'    "$TMP/bool.csv")" "1"
assert_exit_code "filter_bool_other_literal_exit1" 1 "$VV" --filter 'b == yes' --count "$TMP/bool.csv"

# THE in-tree oracle for the null tests: `is null` must agree with the null
# count --describe already reports for the same column. No external tool.
if [ -f "$DATA/tiny.nullstr.h5ad" ]; then
    DESC_NULLS=$("$VV" --tab obs --describe "$DATA/tiny.nullstr.h5ad" 2>/dev/null \
                 | awk '$1=="label"{print $4}')
    DESC_COUNT=$("$VV" --tab obs --describe "$DATA/tiny.nullstr.h5ad" 2>/dev/null \
                 | awk '$1=="label"{print $3}')
    GOT_NULL=$("$VV" --tab obs --count --filter 'label is null' \
               "$DATA/tiny.nullstr.h5ad" 2>/dev/null)
    GOT_NOTNULL=$("$VV" --tab obs --count --filter 'label is not null' \
                  "$DATA/tiny.nullstr.h5ad" 2>/dev/null)
    assert_eq_file_inline "filter_is_null_matches_describe"     "$GOT_NULL"    "$DESC_NULLS"
    assert_eq_file_inline "filter_is_not_null_matches_describe" "$GOT_NOTNULL" "$DESC_COUNT"
fi

# An HDF5 dataset compressed with a filter this build cannot decode must fail
# loudly. H5Dread's status used to be ignored, so the zero-initialised buffers
# were rendered: numeric obs columns as 0, strings and obs/var names as empty,
# X as all zeros — exit 0. tiny.badfilter.h5ad's pipelines name filter 32099.
if [ -f "$DATA/tiny.badfilter.h5ad" ]; then
    BF="$DATA/tiny.badfilter.h5ad"
    BF_ERR=$("$VV" --tab obs --tsv "$BF" 2>&1 >/dev/null)
    assert_contains "h5_bad_filter_named" "$BF_ERR" \
        "compression filter 'zzz' (HDF5 filter id 32099) is not available"
    assert_eq_file_inline "h5_bad_filter_no_stdout" \
        "$("$VV" --tab obs --tsv "$BF" 2>/dev/null | wc -l | tr -d ' ')" "0"
    # One per reader: DataFrame columns, sparse X, dense 2-D obsm, 1-D index.
    assert_exit_code "h5_bad_filter_obs_exits_1"  1 "$VV" --tab obs  --tsv "$BF"
    assert_exit_code "h5_bad_filter_x_exits_1"    1 "$VV" --tab X    --tsv "$BF"
    assert_exit_code "h5_bad_filter_obsm_exits_1" 1 "$VV" --tab obsm --tsv "$BF"
    assert_exit_code "h5_bad_filter_var_exits_1"  1 "$VV" --tab var  --tsv "$BF"
    # The multi-tab view shows the failure in place of the unreadable tabs;
    # the summary (metadata only) still renders.
    BF_ALL=$("$VV" --no-interactive --color=never "$BF" 2>&1)
    assert_contains "h5_bad_filter_shown_in_view" "$BF_ALL" "cannot read HDF5 dataset"
    assert_contains "h5_bad_filter_summary_intact" "$BF_ALL" "csr_matrix"
fi

# LZF (HDF5 filter 32000, h5py's compression="lzf") is not part of libhdf5; vv
# registers its own decoder. tiny.lzf.h5ad (see generate.py): 64 cells x 8
# genes; n_counts = (i % 5) * 100, cell_type alternates B/T, X row i holds
# (i % 3) + 1 in columns i % 8 and (i + 1) % 8, obsm X_pca = (1.5, -2) per row.
if [ -f "$DATA/tiny.lzf.h5ad" ]; then
    LZ="$DATA/tiny.lzf.h5ad"
    LZ_OBS=$("$VV" --tab obs --tsv --no-header "$LZ")
    assert_eq_file_inline "h5_lzf_obs_row" "$(printf '%s\n' "$LZ_OBS" | sed -n 2p)" \
        "$(printf 'cell001\t100\tT')"
    assert_eq_file_inline "h5_lzf_obs_n_counts_sum" \
        "$(printf '%s\n' "$LZ_OBS" | awk -F'\t' '{s += $2} END {print s}')" "12600"
    assert_eq_file_inline "h5_lzf_obs_categorical" \
        "$(printf '%s\n' "$LZ_OBS" | awk -F'\t' '$3 == "T"' | wc -l | tr -d ' ')" "32"
    assert_eq_file_inline "h5_lzf_var_names" \
        "$("$VV" --tab var --tsv --no-header "$LZ" | tr '\n' ' ')" \
        "gene0 gene1 gene2 gene3 gene4 gene5 gene6 gene7 "
    LZ_X=$("$VV" --tab X --tsv --no-header "$LZ")
    assert_eq_file_inline "h5_lzf_sparse_x_row" "$(printf '%s\n' "$LZ_X" | sed -n 2p)" \
        "$(printf 'cell001\t0\t2\t2\t0\t0\t0\t0\t0')"
    assert_eq_file_inline "h5_lzf_sparse_x_sum" \
        "$(printf '%s\n' "$LZ_X" | awk -F'\t' '{for (i = 2; i <= NF; i++) s += $i} END {print s}')" "254"
    assert_eq_file_inline "h5_lzf_dense_obsm_row" \
        "$("$VV" --tab obsm --tsv --no-header "$LZ" | sed -n 1p)" "$(printf 'cell000\t1.5\t-2')"
fi
# A corrupt LZF chunk (a back reference before the start of the output) is a
# read error, not an out-of-bounds read or garbage values.
if [ -f "$DATA/tiny.badlzf.h5ad" ]; then
    assert_exit_code "h5_lzf_corrupt_chunk_exits_1" 1 \
        "$VV" --tab obs --tsv "$DATA/tiny.badlzf.h5ad"
    assert_contains "h5_lzf_corrupt_chunk_named" \
        "$("$VV" --tab obs --tsv "$DATA/tiny.badlzf.h5ad" 2>&1)" \
        "'/obs/n_counts': cannot read HDF5 dataset"
fi

# A 2-D dataset wider than 32 columns got no tab in a generic HDF5 file; it now
# gets one with every column. The table view prints the first 200 and says
# how to see the rest; --select names any column.
if [ -f "$DATA/tiny.wide2d.h5" ]; then
    W2="$DATA/tiny.wide2d.h5"
    assert_eq_file_inline "h5_wide2d_has_tab" "$("$VV" --list-tabs "$W2" | tr '\n' '|')" "hierarchy|/grp/wide|"
    W2T="$("$VV" --tab /grp/wide -n 1 --color=never "$W2")"
    assert_contains "h5_wide2d_cols_note" "$W2T" \
        "... 50 more column(s) not shown (--select or -c N to choose; -c 0 for all)"
    assert_contains "h5_wide2d_all_cols" "$W2T" "[3 rows x 250 columns]"
    refute_contains "h5_wide2d_no_preview_note" "$W2T" "preview:"
    assert_eq_file_inline "h5_wide2d_select_last" \
        "$("$VV" --tab /grp/wide --select col249 --tsv "$W2" | tr '\n' ',')" "col249,249,1249,2249,"
    # The tab holds the right cells (row 3, column 200 = 2199)...
    assert_contains "h5_wide2d_values" \
        "$("$VV" --tab /grp/wide --vertical -n 3 --color=never "$W2")" "│ col199 │ 199 │ 1_199 │ 2_199 │"
    # ...and an export streams the whole 3 × 250 dataset, not the preview.
    assert_eq_file_inline "h5_wide2d_export_full" \
        "$("$VV" --tab /grp/wide --tsv "$W2" | cut -f1,200,250 | tr '\t\n' ',;')" \
        "col0,col199,col249;0,199,249;1000,1199,1249;2000,2199,2249;"
fi

# Loom: /matrix and /layers/* (genes × cells) shown cells × genes, labelled by
# CellID / Gene (a repeated gene name gets its Accession), plus summary, cells
# (col_attrs) and genes (row_attrs) tabs — instead of raw dataset tabs.
if [ -f "$DATA/tiny.loom" ]; then
    LM="$DATA/tiny.loom"
    assert_eq_file_inline "loom_tabs" "$("$VV" --list-tabs "$LM" | tr '\n' '|')" \
        "summary|matrix|cells|genes|layers[spliced]|layers[unspliced]|"
    assert_eq_file_inline "loom_matrix_transposed_labelled" "$("$VV" --tab matrix --tsv "$LM")" \
        "$(printf 'CellID\tGeneA (ENS1)\tGeneA (ENS2)\tGeneC\nc0\t1\t0\t5\nc1\t0\t3\t0\nc2\t2\t0\t0\nc3\t0\t4\t6')"
    assert_eq_file_inline "loom_layer_values" \
        "$("$VV" --tab 'layers[spliced]' --tsv --no-header "$LM" | sed -n 4p)" "$(printf 'c3\t0\t40\t60')"
    assert_contains "loom_integer_layer_typed" "$("$VV" --tab 'layers[unspliced]' --schema "$LM")" \
        "$(printf 'GeneC         int64')"
    assert_eq_file_inline "loom_cells_tab" "$("$VV" --tab cells --count --filter 'ClusterID == 1' "$LM")" "2"
    assert_eq_file_inline "loom_genes_tab" "$("$VV" --tab genes --list-columns "$LM" | tr '\n' ' ')" "Accession Gene "
    LMS=$("$VV" --tab summary --tsv "$LM")
    assert_contains "loom_summary_version" "$LMS" "$(printf 'spec version\t3.0.0')"
    assert_contains "loom_summary_shape"   "$LMS" "4 cells × 3 genes (stored genes × cells)"
    assert_contains "loom_summary_graphs"  "$LMS" "$(printf 'col_graphs\tknn')"
    assert_contains "loom_summary_about"   "$LMS" "$(printf 'row_attrs\tAccession, Gene\tper-gene annotations')"
fi

# Cell Ranger HDF5 (filtered_feature_bc_matrix.h5): the features × barcodes CSC
# matrix is shown cells × features, labelled by barcode and feature name (a
# repeated name gets its id), with summary / features / barcodes tabs — instead
# of one tab per raw dataset. tiny.10x.h5 is v3 (matrix/features/…); v2 keeps
# one matrix group per genome. See generate.py for the values.
if [ -f "$DATA/tiny.10x.h5" ]; then
    TXH="$DATA/tiny.10x.h5"
    assert_eq_file_inline "tenx_h5_tabs" "$("$VV" --list-tabs "$TXH" | tr '\n' '|')" \
        "summary|matrix|features|barcodes|"
    assert_eq_file_inline "tenx_h5_matrix" "$("$VV" --tab matrix --tsv "$TXH")" \
        "$(printf 'barcode\tGeneA (ENSG0A)\tGeneA (ENSG0B)\tGeneC\tCD3\nAAAC-1\t1\t0\t3\t0\nAAAG-1\t0\t2\t0\t0\nAAAT-1\t4\t0\t0\t5')"
    # _all_tag_keys (the list of optional column names) is not a feature column.
    assert_eq_file_inline "tenx_h5_features_columns" \
        "$("$VV" --tab features --list-columns "$TXH" | tr '\n' ' ')" "id name feature_type genome "
    assert_eq_file_inline "tenx_h5_feature_type_filter" \
        "$("$VV" --tab features --tsv --no-header --select name --filter 'feature_type == "Antibody Capture"' "$TXH")" "CD3"
    assert_eq_file_inline "tenx_h5_barcodes" "$("$VV" --tab barcodes --tsv --no-header "$TXH" | tr '\n' ' ')" \
        "AAAC-1 AAAG-1 AAAT-1 "
    TXS=$("$VV" --tab summary --tsv "$TXH")
    assert_contains "tenx_h5_summary_shape" "$TXS" "3 barcodes × 4 features, 5 stored entries"
    assert_contains "tenx_h5_summary_types" "$TXS" "$(printf 'feature_type: Antibody Capture\t1')"
fi
if [ -f "$DATA/tiny.10x_v2.h5" ]; then
    assert_eq_file_inline "tenx_h5_v2_tabs" "$("$VV" --list-tabs "$DATA/tiny.10x_v2.h5" | tr '\n' '|')" \
        "summary|matrix[GRCh38]|genes[GRCh38]|barcodes[GRCh38]|"
    assert_eq_file_inline "tenx_h5_v2_matrix_matches_v3" \
        "$("$VV" --tab matrix --tsv "$DATA/tiny.10x_v2.h5")" "$("$VV" --tab matrix --tsv "$DATA/tiny.10x.h5")"
fi

# layers/obsm/varm entries stored as CSR/CSC groups (scanpy writes the layers of
# a sparse X this way) were opened as dense datasets, so each such tab showed
# only "Cannot open dataset /layers/<name>". tiny.sparselayer.h5ad: 3 x 4
# M = [[1,0,2,0],[0,3,0,0],[4,0,0,5]]; layers counts (CSR) and counts_csc (CSC)
# hold 10*M, dense holds 100*M; obsm/X_sp is a 3 x 2 CSR.
if [ -f "$DATA/tiny.sparselayer.h5ad" ]; then
    SL="$DATA/tiny.sparselayer.h5ad"
    SL_CSR=$("$VV" --tab 'layers[counts]' --tsv "$SL" 2>&1)
    assert_eq_file_inline "anndata_sparse_layer_csr" "$SL_CSR" \
        "$(printf 'obs\tg0\tg1\tg2\tg3\nc0\t10\t0\t20\t0\nc1\t0\t30\t0\t0\nc2\t40\t0\t0\t50')"
    assert_eq_file_inline "anndata_sparse_layer_csc_matches_csr" \
        "$("$VV" --tab 'layers[counts_csc]' --tsv "$SL" 2>&1)" "$SL_CSR"
    assert_eq_file_inline "anndata_dense_layer_unchanged" \
        "$("$VV" --tab 'layers[dense]' --tsv --no-header "$SL" | sed -n 1p)" \
        "$(printf 'c0\t100\t0\t200\t0')"
    assert_contains "anndata_sparse_layer_footer" \
        "$("$VV" --no-interactive --color=never --tab 'layers[counts_csc]' "$SL")" \
        "csc_matrix  shape: 3 × 4"
    # A sparse obsm entry is labelled per obsm's axes (key-derived dimension
    # columns), not with gene names.
    assert_eq_file_inline "anndata_sparse_obsm_labels" \
        "$("$VV" --tab 'obsm[X_sp]' --tsv "$SL" 2>&1)" \
        "$(printf 'obs\tX_sp1\tX_sp2\nc0\t1\t0\nc1\t0\t2\nc2\t3\t0')"
fi

# Word operators are operators only in OPERATOR position, so a column whose
# name happens to be `in` / `is` / `contains` / `not` stays filterable.
KW="$TMP/kw.tsv"
printf 'in\tis\tcontains\tnot\n5\tx\ty\tz\n7\tp\tq\tr\n' > "$KW"
assert_eq_file_inline "filter_col_named_in"       "$(fcount 'in == 5'          "$KW")" "1"
assert_eq_file_inline "filter_col_named_in_cmp"   "$(fcount 'in > 6'           "$KW")" "1"
assert_eq_file_inline "filter_col_named_is"       "$(fcount 'is contains "x"'  "$KW")" "1"
assert_eq_file_inline "filter_col_named_contains" "$(fcount 'contains == "y"'  "$KW")" "1"
# NOT, parentheses, columns against columns, several --filter options, list
# columns (any value matches; NOT: none does) and null cells, which match
# neither way. tests/oracle_check.py compares random ones with Python.
FL2="$TMP/logic.ndjson"
printf '%s\n' '{"id":1,"a":1,"b":2,"s":"x","t":"x","l":[1,5]}' '{"id":2,"a":3,"b":2.5,"s":"x","t":"y","l":[2]}' \
    '{"id":3,"a":null,"b":1,"s":"y","t":"y","l":[]}' '{"id":4,"a":4,"b":4,"s":"z","t":null,"l":null}' > "$FL2"
for lc in 'a > b|2 ' 'a >= b or s == t|1 2 3 4 ' 'not a > b|1 4 ' 'not (a > b or s == "z")|1 ' \
          '(a == 1 or a == 3) and s == t|1 ' 'a == 1 or a == 3 and s == t|1 ' 's != `t`|2 ' \
          'NOT NOT id < 3|1 2 ' 'l > 4|1 ' 'l != 2|1 ' 'not l == 2|1 ' 'l in (2, 9)|2 ' 'not (l is null)|1 2 3 ' \
          'l == a|1 ' '((id > 1)) and not (id in (2, 3))|4 '; do
    le=${lc%|*}; lw=${lc##*|}
    assert_eq_file_inline "filter_logic: $le" "$("$VV" --tsv --no-header --select id --filter "$le" "$FL2" 2>&1 | tr '\n' ' ')" "$lw"
done
assert_eq_file_inline "filter_repeated" \
    "$("$VV" --count --filter 'id == 1 or id == 2' --filter 'a > 2 or id == 4' "$FL2")" "1"
assert_contains "filter_paren_open" "$("$VV" --count --filter '(id == 1' "$FL2" 2>&1)" "a '(' without its ')'"
assert_contains "filter_paren_close" "$("$VV" --count --filter 'id == 1)' "$FL2" 2>&1)" "a ')' without its '('"
assert_contains "filter_columns_of_two_kinds" "$("$VV" --count --filter 'id == s' "$FL2" 2>&1)" "do not compare"
assert_contains "filter_quote_unterminated" "$("$VV" --count --filter 's == "x' "$FL2" 2>&1)" "unterminated string"

# INFO fields with a value per allele are lists of numbers.
printf '%s\n' '##fileformat=VCFv4.2' '##INFO=<ID=AF,Number=A,Type=Float,Description="f">' \
    '##INFO=<ID=AD,Number=R,Type=Integer,Description="d">' '##INFO=<ID=CLN,Number=.,Type=String,Description="c">' \
    > "$TMP/multi.vcf"
printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n1\t10\t.\tA\tC,G\t.\t.\tAF=0.01,0.2;AD=9,1,4;CLN=x,y\n1\t20\t.\tA\tC\t.\t.\tAF=.,0.01;AD=7,0\n1\t30\t.\tA\tC\t.\t.\tAF=.\n' >> "$TMP/multi.vcf"
assert_eq_file_inline "info_lists_tsv" \
    "$("$VV" --expand INFO --tsv --no-header --select POS,AF,AD,CLN "$TMP/multi.vcf" | tr '\t\n' '|/')" \
    "10|[0.01, 0.2]|[9, 1, 4]|x,y/20|[∅, 0.01]|[7, 0]|/30|||/"
assert_eq_file_inline "info_lists_filter" \
    "$("$VV" --expand INFO --tsv --no-header --select POS --filter 'AF > 0.05 or AD == 0' "$TMP/multi.vcf" | tr '\n' ' ')" "10 20 "
assert_eq_file_inline "info_lists_json" \
    "$("$VV" --expand INFO --ndjson --select AF "$TMP/multi.vcf" | tr -d ' ' | paste -sd' ' -)" \
    '{"AF":[0.01,0.2]} {"AF":[null,0.01]} {"AF":null}'

rm -f "$KW"

# Malformed expressions are parse errors with a specific message — never a
# silent degrade to "matches nothing" (worse in a CLI than in the TUI).
BADRE=$("$VV" --tsv --filter 'Chr ~ "["' "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "filter_bad_regex_errors" "$BADRE" "bad regex"
assert_exit_code "filter_bad_regex_exit" 1 "$VV" --tsv --filter 'Chr ~ "["' "$DATA/tiny.parquet"
BADIN=$("$VV" --tsv --filter 'Chr in ("a"' "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "filter_unterminated_in" "$BADIN" "unterminated"
BADIN2=$("$VV" --tsv --filter 'Chr in ()' "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "filter_empty_in" "$BADIN2" "at least one value"
BADIS=$("$VV" --tsv --filter 'Chr is bogus' "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "filter_bad_is" "$BADIS" "is null"

# The same grammar drives the TUI `&` bar and the Qt filter box, so a parse
# regression would hit three frontends. The existing --filter goldens above
# cover the shared parser; this pins that the OLD grammar is untouched.
assert_eq_file_inline "filter_legacy_grammar_unchanged" \
    "$(fcount 'Score > 0.4' "$DATA/tiny.lociss")" "3"

# Dictionary (categorical) columns: filter/stat accessors read only plain
# String/Int/Double arrays, so a predicate on a dictionary column silently
# matched nothing (== / in) or every row (!= / not in). tiny.dict.arrow keeps
# the encoding through to the reader: cat = b a b c a, dnum = 100 200 100 300 200.
if [ -f "$DATA/tiny.dict.arrow" ]; then
    D=$DATA/tiny.dict.arrow
    assert_eq_file_inline "filter_dict_string_eq"  "$(fcount 'cat == "b"' "$D")"  "2"
    assert_eq_file_inline "filter_dict_string_ne"  "$(fcount 'cat != "b"' "$D")"  "3"
    assert_eq_file_inline "filter_dict_string_in"  "$(fcount 'cat in (a,b)' "$D")" "4"
    assert_eq_file_inline "filter_dict_string_re"  "$(fcount 'cat ~ ^a' "$D")"    "2"
    assert_eq_file_inline "filter_dict_int_gt"     "$(fcount 'dnum > 150' "$D")"  "3"
    assert_eq_file_inline "filter_dict_int_eq"     "$(fcount 'dnum == 100' "$D")" "2"
    # array_value_as_double now decodes dict cells, so --describe sees the values.
    DDESC=$("$VV" --describe "$D" 2>/dev/null | grep -E '^dnum')
    assert_contains "describe_dict_int_min" "$DDESC" "100"
    assert_contains "describe_dict_int_max" "$DDESC" "300"
fi
# eval_atom runs per row, so the compiled regex must be cached — recompiling
# the pattern for every cell would dominate the scan. Guard it, but loosely:
# a shared CI runner is noisy, and the point is to catch the cache DISAPPEARING
# (which costs 10-40x, one compile per row), not to police a few percent.
# Measured locally at ~3.4x, which is just regex matching being slower than
# string compare.
if command -v python3 >/dev/null 2>&1; then
    PERF_TSV="$TMP/filterperf.tsv"
    python3 -c "
import sys
w = open('$PERF_TSV','w').write
w('name\tval\n')
for i in range(200000):
    w('sample_%d\t%d\n' % (i%9973, i))
"
    T0=$(date +%s%N); "$VV" --count --filter 'name == \"sample_42\"'  "$PERF_TSV" >/dev/null 2>&1; T1=$(date +%s%N)
    T2=$(date +%s%N); "$VV" --count --filter 'name ~ \"^sample_42$\"' "$PERF_TSV" >/dev/null 2>&1; T3=$(date +%s%N)
    EQ_MS=$(( (T1-T0)/1000000 )); RE_MS=$(( (T3-T2)/1000000 ))
    [ "$EQ_MS" -lt 1 ] && EQ_MS=1
    if [ "$RE_MS" -lt $(( EQ_MS * 20 )) ]; then
        PASS=$((PASS+1)); echo "  ok    filter_regex_is_cached (${RE_MS}ms vs ${EQ_MS}ms)"
    else
        FAIL=$((FAIL+1))
        echo "  FAIL  filter_regex_is_cached (${RE_MS}ms vs ${EQ_MS}ms — regex recompiled per row?)"
    fi
    rm -f "$PERF_TSV"
fi
unset -f fcount

# ── --select pattern language ────────────────────────────────────────────────
# tiny.parquet: Chr(string) Start(int64) End(int64) Score(float) Tags(list).
hdr() { "$VV" --tsv "$DATA/tiny.parquet" --select "$1" 2>/dev/null | head -1; }
assert_eq_file_inline "select_glob"        "$(hdr 'S*')"        "$(printf 'Start\tScore')"
assert_eq_file_inline "select_range"       "$(hdr '2-4')"       "$(printf 'Start\tEnd\tScore')"
assert_eq_file_inline "select_range_open"  "$(hdr '3-')"        "$(printf 'End\tScore\tTags')"
assert_eq_file_inline "select_exclude"     "$(hdr '!Chr')"      "$(printf 'Start\tEnd\tScore\tTags')"
assert_eq_file_inline "select_type_class"  "$(hdr '@numeric')"  "$(printf 'Start\tEnd\tScore')"
assert_eq_file_inline "select_reorder"     "$(hdr 'End,Start')" "$(printf 'End\tStart')"
assert_eq_file_inline "select_dedupe"      "$(hdr 'Chr,Chr,Start')" "$(printf 'Chr\tStart')"
assert_eq_file_inline "select_glob_then_exclude" "$(hdr '*,!Tags')" \
    "$(printf 'Chr\tStart\tEnd\tScore')"

# THE regression that matters: the set a bare `!exclusion` starts from must
# follow include_hidden. Export paths see every field; human-facing views see
# only the visible ones. Seeding both from the visible set would silently drop
# LociSSD's derived MaxEndSoFar from a --parquet/--tsv conversion — data loss
# in a converter, with no error.
LOC_EXPORT=$("$VV" --tsv "$DATA/tiny.lociss" --select '!Chromosome' 2>/dev/null | head -1)
assert_contains "select_exclude_export_keeps_hidden" "$LOC_EXPORT" "MaxEndSoFar"
# (Scope this to the drawn table: the trailing schema block legitimately lists
# every field in the file, projection or not.)
LOC_VIEW=$("$VV" --no-interactive --color=never -n 1 "$DATA/tiny.lociss" \
    --select '!Chromosome' 2>/dev/null | sed -n '/^│/p')
refute_contains "select_exclude_view_hides_hidden" "$LOC_VIEW" "MaxEndSoFar"
assert_contains "select_exclude_view_keeps_rest" "$LOC_VIEW" "Score"
# ...and the same through the Parquet writer, round-tripped back through vv.
"$VV" "$DATA/tiny.lociss" --select '!Chromosome' --parquet "$TMP/selhidden.parquet" \
    >/dev/null 2>&1
RT=$("$VV" --schema "$TMP/selhidden.parquet" 2>/dev/null)
assert_contains "select_exclude_parquet_keeps_hidden" "$RT" "MaxEndSoFar"
# A Parquet / Arrow file vv writes says what made it: vv.* key-value
# metadata with the version, the source, and the filter / sort / columns
# (the filter as given, though --sort applies it first). --no-provenance
# writes none.
"$VV" "$DATA/tiny.csv" --filter 'count > 100' --sort ratio:desc --select name,ratio \
    --parquet "$TMP/prov.parquet" 2>/dev/null
PROV=$("$VV" --info "$TMP/prov.parquet" | sed -n '/^Metadata/,$p')
assert_eq_file_inline "provenance_parquet" "$(grep -o 'vv\.[a-z_]*: .*' <<<"$PROV" | tr '\n' '|')" \
    "vv.version: $("$VV" --version | awk '{print $2}')|vv.source: tiny.csv|vv.source_bytes: $(wc -c < "$DATA/tiny.csv" | tr -d ' ')|vv.filter: count > 100|vv.select: name,ratio|vv.sort: ratio:desc|"
"$VV" "$DATA/tiny.csv" --arrow "$TMP/prov.arrow" 2>/dev/null
assert_contains "provenance_arrow" "$("$VV" --info "$TMP/prov.arrow")" "vv.source: tiny.csv"
"$VV" "$DATA/tiny.csv" --no-provenance --parquet "$TMP/noprov.parquet" 2>/dev/null
refute_contains "provenance_off" "$("$VV" --info "$TMP/noprov.parquet")" "vv."
# The source's own record of origin goes along as vv.source_header: a VCF's
# ## lines other than the field / contig definitions (kept through --sort,
# which replaces the source with its sorted rows), a SAM's @PG lines, and a
# vv-written file's vv.source_header when it is converted again.
printf '##fileformat=VCFv4.2\n##source=gen\n##INFO=<ID=AF,Number=1,Type=Float,Description="x">\n##contig=<ID=chr1>\n##x_viewCommand=view a.vcf\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\nchr1\t5\t.\tA\tG\t1\tPASS\tAF=1\n' \
    > "$TMP/lineage.vcf"
"$VV" "$TMP/lineage.vcf" --sort POS --parquet "$TMP/lineage.parquet" 2>/dev/null
assert_contains "source_header_vcf" "$("$VV" --info "$TMP/lineage.parquet")" \
    'vv.source_header: ##source=gen\n##x_viewCommand=view a.vcf'
"$VV" "$TMP/lineage.parquet" --arrow "$TMP/lineage.arrow" 2>/dev/null
assert_contains "source_header_chained" "$("$VV" --info "$TMP/lineage.arrow")" \
    'vv.source_header: ##source=gen\n##x_viewCommand=view a.vcf'
printf '@HD\tVN:1.6\n@SQ\tSN:c\tLN:9\n@PG\tID:bwa\tPN:bwa\tCL:bwa mem r.fa\n' > "$TMP/lineage.sam"
printf 'q\t0\tc\t1\t60\t2M\t*\t0\t0\tAC\tII\n' >> "$TMP/lineage.sam"
"$VV" "$TMP/lineage.sam" --parquet "$TMP/lineage_sam.parquet" 2>/dev/null
assert_contains "source_header_sam" "$("$VV" --info "$TMP/lineage_sam.parquet")" \
    'vv.source_header: @PG\tID:bwa\tPN:bwa\tCL:bwa mem r.fa'
"$VV" "$TMP/lineage.vcf" --no-provenance --parquet "$TMP/lineage_off.parquet" 2>/dev/null
refute_contains "source_header_off" "$("$VV" --info "$TMP/lineage_off.parquet")" "vv."

sha256_of() { python3 -c 'import hashlib,sys; print(hashlib.sha256(sys.stdin.buffer.read()).hexdigest())'; }

# --md formats on several threads and writes in order.
awk 'BEGIN { print "id|name|x"; for (i = 0; i < 200000; i++) printf "%d|g*%d|%.3f\n", i, i % 37, i / 7 }' > "$TMP/mdt.txt"
assert_eq_file_inline "md_threads_same" "$("$VV" --md -@ 8 -d '|' "$TMP/mdt.txt" | sha256_of)" \
    "$("$VV" --md -@ 1 -d '|' "$TMP/mdt.txt" | sha256_of)"

if python3 -c "import pyarrow.parquet" 2>/dev/null; then
    # --parquet gathers small chunks into one row group (50 batches here, whose
    # dictionaries differ); the values, nulls and order are the input's.
    assert_eq_file_inline "parquet_groups_gathered" "$(python3 - "$VV" "$TMP" <<'PYEOF'
import subprocess, sys
import pyarrow as pa, pyarrow.parquet as pq
vv, tmp = sys.argv[1:]
sch = pa.schema([("d", pa.dictionary(pa.int32(), pa.string())), ("i", pa.int64()), ("l", pa.list_(pa.int32()))])
batches = []
for b in range(50):
    d = pa.DictionaryArray.from_arrays(pa.array([None if k % 11 == 0 else k % 9 for k in range(200)], pa.int32()),
                                       [f"v{b}_{k}" for k in range(9)])
    batches.append(pa.record_batch([d, pa.array(range(b * 200, b * 200 + 200)),
                                    pa.array([None if k % 7 == 0 else [k] * (k % 4) for k in range(200)], sch.field(2).type)], schema=sch))
with pa.ipc.new_stream(tmp + "/groups.arrows", sch) as w:
    for x in batches: w.write_batch(x)
subprocess.run([vv, tmp + "/groups.arrows", "--parquet", tmp + "/groups.parquet"], check=True, stderr=subprocess.DEVNULL)
f = pq.ParquetFile(tmp + "/groups.parquet")
want = pa.Table.from_batches(batches)
print(f.metadata.num_row_groups, all(f.read().column(n).to_pylist() == want.column(n).to_pylist() for n in sch.names))
PYEOF
)" "1 True"
fi

# --fingerprint prints the SHA-256 of the text --tsv writes with the same
# options: one value for the same table as CSV, TSV and Arrow. With --parquet
# the file records it as vv.fingerprint (seconds and date64 columns hashed as
# Parquet stores them) and `vv --fingerprint FILE` checks the file against it.
"$VV" "$DATA/tiny.csv" --arrow "$TMP/fp.arrow" 2>/dev/null
assert_eq_file_inline "fingerprint_formats" \
    "$("$VV" --fingerprint "$DATA/tiny.csv" "$DATA/tiny.tsv" "$TMP/fp.arrow" | awk '{print $1}' | sort -u)" \
    "$("$VV" "$DATA/tiny.csv" --tsv | sha256_of)"
assert_eq_file_inline "fingerprint_view_options" \
    "$("$VV" --fingerprint --select name,ratio --filter 'count > 100' --sort ratio:desc "$DATA/tiny.csv" | awk '{print $1}')" \
    "$("$VV" --select name,ratio --filter 'count > 100' --sort ratio:desc "$DATA/tiny.csv" --tsv | sha256_of)"
"$VV" "$DATA/tiny.alltypes.arrow" --fingerprint --parquet "$TMP/fp.parquet" 2>/dev/null
FPC=$("$VV" --fingerprint "$TMP/fp.parquet" 2>&1)
assert_contains "fingerprint_recorded_matches" "$FPC" "matches the vv.fingerprint it records"
assert_contains "fingerprint_recorded_info" "$("$VV" --info "$TMP/fp.parquet")" \
    "vv.fingerprint: sha256:$(awk 'NR==1 {print $1}' <<<"$FPC")"
# The processor's SHA-256 instructions and the portable code (VV_SHA256=portable)
# give the digests of an independent one, for texts that end anywhere in a block.
SHA_DIR="$TMP/sha"; mkdir -p "$SHA_DIR"
python3 - "$SHA_DIR" <<'PYEOF'
import hashlib, sys
for n in list(range(1, 131)) + [1000, 300007]:
    text = b"a\n" + b"x" * n + b"\n"
    open(f"{sys.argv[1]}/{n}.tsv", "wb").write(text)
    print(hashlib.sha256(text).hexdigest(), file=open(f"{sys.argv[1]}/want", "a", newline="\n"))
PYEOF
SHA_FILES=(); for n in $(seq 1 130) 1000 300007; do SHA_FILES+=("$SHA_DIR/$n.tsv"); done
assert_eq_file_inline "sha256_blocks" \
    "$("$VV" --fingerprint "${SHA_FILES[@]}" | awk '{print $1}')" "$(cat "$SHA_DIR/want")"
assert_eq_file_inline "sha256_blocks_portable" \
    "$(VV_SHA256=portable "$VV" --fingerprint "${SHA_FILES[@]}" | awk '{print $1}')" "$(cat "$SHA_DIR/want")"
"$VV" --fingerprint --count "$DATA/tiny.csv" >/dev/null 2>&1
assert_eq_file_inline "fingerprint_clash_exit" "$?" "2"
"$VV" --fingerprint "$DATA/tiny.csv" --arrow "$TMP/fp2.arrow" >/dev/null 2>&1
assert_eq_file_inline "fingerprint_arrow_exit" "$?" "2"
FPM=$("$VV" --fingerprint "$DATA/tiny.md" "$DATA/tiny.csv" 2>&1); FPM_RC=$?
assert_contains "fingerprint_markdown_refused" "$FPM" "a Markdown document is not one table"
assert_contains "fingerprint_markdown_others_printed" "$FPM" "  $DATA/tiny.csv"
assert_eq_file_inline "fingerprint_markdown_exit" "$FPM_RC" "1"
if python3 -c "import pyarrow.parquet" 2>/dev/null; then
    # Values changed under the recorded key: the check fails.
    python3 - "$TMP/fp_tiny.parquet" "$DATA/tiny.csv" "$VV" <<'PYEOF'
import subprocess, sys, pyarrow as pa, pyarrow.parquet as pq
out, src, vv = sys.argv[1:]
subprocess.run([vv, src, "--fingerprint", "--parquet", out], check=True, capture_output=True)
f = pq.ParquetFile(out)
meta = {k: v for k, v in f.metadata.metadata.items() if k != b"ARROW:schema"}
t = f.read()
t = t.set_column(1, "count", pa.array([1, 2, 3], type=t.column(1).type))
pq.write_table(t.replace_schema_metadata(meta), out)
PYEOF
    FPT=$("$VV" --fingerprint "$TMP/fp_tiny.parquet" 2>&1); FPT_RC=$?
    assert_contains "fingerprint_recorded_differs" "$FPT" "differs from the vv.fingerprint it records"
    assert_eq_file_inline "fingerprint_recorded_differs_exit" "$FPT_RC" "1"
fi

# A fixed-size list cell of a sliced array: row 4 is the second slot of its
# chunk, so its values start at the slice's offset, not at slot 0.
assert_eq_file_inline "fixed_list_sliced_cell" \
    "$("$VV" --tsv --no-header --filter 'id == 4' --select id,fl "$DATA/tiny.jsonvals.arrow")" \
    "$(printf '4\t(4, 5)')"
# Fixed-size lists with null slots through Parquet: a null slot ahead of a
# valid one (--sort puts row 2's null fifth), read back with the type kept.
FLW=$("$VV" --tsv --select id,fl --sort id:desc "$DATA/tiny.jsonvals.arrow")
"$VV" --select id,fl --sort id:desc --parquet "$TMP/fl.parquet" "$DATA/tiny.jsonvals.arrow" 2>/dev/null
assert_eq_file_inline "fixed_list_parquet_roundtrip" "$("$VV" --tsv "$TMP/fl.parquet" 2>&1)" "$FLW"
assert_contains "fixed_list_parquet_type" "$("$VV" --schema "$TMP/fl.parquet")" \
    "fixed_size_list<element: double>[2]"
FLR=$("$VV" --tsv --select id,fl --filter 'id >= 2' "$DATA/tiny.jsonvals.arrow")
assert_eq_file_inline "fixed_list_parquet_filter" \
    "$("$VV" --tsv --filter 'id >= 2' "$TMP/fl.parquet" | sort -n)" "$(sort -n <<<"$FLR")"
"$VV" "$DATA/tiny.jsonvals.arrow" --fingerprint --parquet "$TMP/fl_all.parquet" 2>/dev/null
assert_contains "fixed_list_parquet_fingerprint" "$("$VV" --fingerprint "$TMP/fl_all.parquet" 2>&1)" \
    "matches the vv.fingerprint it records"
if python3 -c "import pyarrow" 2>/dev/null; then
    # Nested: a null struct over a valid fixed-size list ahead of valid rows,
    # a list of fixed-size lists, a map to them; null slots mid-chunk.
    python3 - "$TMP/fl_nested.arrow" <<'PYEOF'
import sys, pyarrow as pa, pyarrow.ipc as ipc
fx = lambda vals, k, t, mask: pa.FixedSizeListArray.from_arrays(pa.array(vals, t), k, mask=pa.array(mask))
st = pa.StructArray.from_arrays([pa.array([1, 2, 3, 4]), fx([1, 2, 3, 4, 5, 6, 7, 8], 2, pa.int64(), [False, True, False, False])],
                                ["a", "v"], mask=pa.array([False, False, True, False]))
lo = pa.ListArray.from_arrays(pa.array([0, 2, 2, 3, 3], pa.int32()), fx([1, 2, 3, 4, 5, 6], 2, pa.int32(), [False, True, False]),
                              mask=pa.array([False, False, False, True]))
mp = pa.MapArray.from_arrays(pa.array([0, 1, 1, 2, 2], pa.int32()), pa.array(["k", "q"]), fx([7, 8, 0, 0], 2, pa.int64(), [False, True]))
t = pa.table({"id": pa.array([1, 2, 3, 4]), "st": st, "lo": lo, "mp": mp,
              "fl": fx([1.0, 2.0, None, None, 3.5, None, 4.0, 5.0], 2, pa.float64(), [False, True, False, False])})
with ipc.new_file(sys.argv[1], t.schema) as w:
    w.write_table(t)
PYEOF
    "$VV" --parquet "$TMP/fl_nested.parquet" "$TMP/fl_nested.arrow" 2>/dev/null
    assert_eq_file_inline "fixed_list_parquet_nested" "$("$VV" --tsv "$TMP/fl_nested.parquet" 2>&1)" \
        "$("$VV" --tsv "$TMP/fl_nested.arrow")"
    # Lists, large lists and maps whose null slots hold values, ahead of
    # valid slots, and a list under a null struct.
    python3 - "$TMP/null_lists.arrow" <<'PYEOF'
import sys, pyarrow as pa, pyarrow.ipc as ipc
m = pa.array([False, True, False])
st = pa.StructArray.from_arrays([pa.array([1, 2, 3]), pa.ListArray.from_arrays(pa.array([0, 1, 2, 3], pa.int32()), pa.array([7, 8, 9]))],
                                ["a", "l"], mask=m)
t = pa.table({"id": pa.array([1, 2, 3]),
              "lo": pa.ListArray.from_arrays(pa.array([0, 2, 4, 5], pa.int32()), pa.array([1, 2, 3, 4, 5]), mask=m),
              "ll": pa.LargeListArray.from_arrays(pa.array([0, 2, 4, 5], pa.int64()), pa.array(list("abcde")), mask=m),
              "mp": pa.MapArray.from_arrays(pa.array([0, 1, 2, 3], pa.int32()), pa.array(["k", "q", "r"]), pa.array([1, 2, 3]), mask=m),
              "st": st})
with ipc.new_file(sys.argv[1], t.schema) as w:
    w.write_table(t)
PYEOF
    "$VV" --parquet "$TMP/null_lists.parquet" "$TMP/null_lists.arrow" 2>/dev/null
    assert_eq_file_inline "null_list_slots_parquet" "$("$VV" --tsv "$TMP/null_lists.parquet" 2>&1)" \
        "$("$VV" --tsv "$TMP/null_lists.arrow")"
fi
# (column names only: the file's vv.select metadata names it)
refute_contains "select_exclude_parquet_dropped_chrom" "$(awk '{print $1}' <<<"$RT")" "Chromosome"

# An exact field name ALWAYS wins over pattern interpretation, so columns whose
# names collide with the syntax stay addressable. Genomics headers really do
# contain '-' (log2-ratio, p-value).
COLLIDE="$TMP/collide.tsv"
printf 'log2-ratio\tp-value\t2-4\t!flag\t@type\tstar*col\n1\t2\t3\t4\t5\t6\n' > "$COLLIDE"
for NAME in 'log2-ratio' 'p-value' '2-4' '!flag' '@type' 'star*col'; do
    GOT=$("$VV" --tsv "$COLLIDE" --select "$NAME" 2>/dev/null | head -1)
    assert_eq_file_inline "select_exact_name_wins_${NAME}" "$GOT" "$NAME"
done
rm -f "$COLLIDE"

# "no such column" and "pattern matched nothing" are different failures and get
# different wording — a silently-empty `!pct_*` typo is data loss, not a no-op.
# Both exit non-zero.
NOMATCH=$("$VV" --tsv "$DATA/tiny.parquet" --select 'zz*' 2>&1 >/dev/null || true)
assert_contains "select_glob_no_match_msg" "$NOMATCH" "matched no column"
assert_exit_code "select_glob_no_match_exits_1" 1 \
    "$VV" --tsv "$DATA/tiny.parquet" --select 'zz*'
UNKNOWN=$("$VV" --tsv "$DATA/tiny.parquet" --select 'Nope' 2>&1 >/dev/null || true)
assert_contains "select_unknown_name_msg" "$UNKNOWN" "unknown column"
# The internal marker used to tell the two apart must never reach the output.
refute_contains "select_no_marker_byte_leak" "$NOMATCH" "$(printf '\001')"

# Degenerate ranges must fail cleanly — never crash, hang, or read out of range.
for BAD in '0-5' '5-3' '1-0' '--' '99-200' '99999999999999999999-1'; do
    assert_exit_code "select_bad_range_${BAD}" 1 \
        "$VV" --tsv "$DATA/tiny.parquet" --select "$BAD"
done
# A huge upper bound clamps to the real width instead of overflowing.
assert_eq_file_inline "select_range_clamps_high" \
    "$(hdr '1-99999999999999999999')" "$(printf 'Chr\tStart\tEnd\tScore\tTags')"

# -c interacts with --select exactly as before this change: it clamps the
# default (empty-spec) column set and does NOT clip an explicit spec.
assert_eq_file_inline "select_c_clamps_default" \
    "$("$VV" --tsv -c 2 "$DATA/tiny.parquet" 2>/dev/null | head -1)" \
    "$(printf 'Chr\tStart')"
assert_eq_file_inline "select_c_does_not_clip_explicit" \
    "$("$VV" --tsv -c 2 "$DATA/tiny.parquet" --select 'Chr,Start,End' 2>/dev/null | head -1)" \
    "$(printf 'Chr\tStart\tEnd')"

# The table footer's "N more column(s) not shown (-c 0 to see all)" is about
# the -c clamp; with --select the other columns were left out on purpose and
# -c 0 would not bring them back, so the note is not printed.
SEL_TABLE=$("$VV" -n 2 --color=never --select Chr,Start "$DATA/tiny.parquet" 2>&1)
refute_contains "select_no_not_shown_note" "$SEL_TABLE" "not shown"
assert_contains "c_clamp_not_shown_note" \
    "$("$VV" -n 2 --color=never -c 2 "$DATA/tiny.parquet" 2>&1)" "more column(s) not shown"

# A filter that matches nothing still draws the table header, with a note in
# the footer; it used to print nothing at all and exit 0.
NOMATCH=$("$VV" --color=never --filter 'Score > 100' "$DATA/tiny.parquet" 2>&1)
assert_contains "filter_no_match_header" "$NOMATCH" "Score"
assert_contains "filter_no_match_note"   "$NOMATCH" "no rows match --filter"

# AnnData obs / var with -n and --filter / --sort: the filter and the sort
# range over every row, then -n cuts the result. -n used to cap the rows read,
# so `-n 1 --filter 'cluster == "B"'` looked at cell0 only and found nothing.
assert_eq_file_inline "h5ad_n_filter_whole_frame" \
    "$("$VV" -n 1 --tab obs --filter 'cluster == "B"' --tsv "$DATA/tiny.h5ad" 2>/dev/null | tail -n +2 | cut -f1)" \
    "cell1"
assert_eq_file_inline "h5ad_n_sort_whole_frame" \
    "$("$VV" -n 1 --tab obs --sort n_counts:desc --tsv "$DATA/tiny.h5ad" 2>/dev/null | tail -n +2 | cut -f1)" \
    "cell4"

# ── Regressions found by adversarial review of the pattern language ──────────
# 1. `!X` must never be able to ADD X back. Using "the accumulator is empty" as
#    the proxy for "no positive term yet" re-seeded the full set after an
#    exclusion had emptied it, so 'Chr,!Chr,!Score' resurrected Chr — into a
#    --parquet conversion, silently, at exit 0.
assert_exit_code "select_exclusion_never_resurrects" 1 \
    "$VV" --tsv "$DATA/tiny.bed" --select 'Chr,!Chr,!Score'
RESEED=$("$VV" --tsv "$DATA/tiny.bed" --select 'Chr,!Chr' 2>&1 >/dev/null || true)
refute_contains "select_exclusion_no_resurrect_output" "$RESEED" "Beg"
#    The minimal invariant: an exclusion may only ever REMOVE. A two-column
#    file plus three exclusions must yield nothing — the shape that slipped
#    through the first round of tests, which only covered a single exclusion.
TWO="$TMP/two.tsv"
printf 'a\tb\n1\t2\n' > "$TWO"
for SPEC in '!a,!b,!a' '!a,!b,!b' '*,!*,!a' '!*,!Chr'; do
    assert_exit_code "select_exclusion_only_removes_${SPEC}" 1 \
        "$VV" --tsv "$TWO" --select "$SPEC"
    GOT=$("$VV" --tsv "$TWO" --select "$SPEC" 2>/dev/null)
    assert_eq_file_inline "select_exclusion_emits_nothing_${SPEC}" "$GOT" ""
done
rm -f "$TWO"
#    ...and the same through a converter: no file may be written.
rm -f "$TMP/reseed.parquet"
"$VV" "$DATA/tiny.lociss" --parquet "$TMP/reseed.parquet" \
    --select 'Chromosome,!Chromosome,!Name' >/dev/null 2>&1
if [ -e "$TMP/reseed.parquet" ]; then
    FAIL=$((FAIL+1)); echo "  FAIL  select_exclusion_reseed_writes_no_file"
else
    PASS=$((PASS+1)); echo "  ok    select_exclusion_reseed_writes_no_file"
fi

# 2. A spec that resolves cleanly to ZERO columns is an error, not an empty
#    file. --parquet used to announce "[20 rows -> out.parquet]" over a 0x0
#    file and exit 0. (Reachable before this change too, via `--select ','`.)
assert_exit_code "select_empty_result_errors"      1 "$VV" --tsv "$DATA/tiny.bed" --select 'Chr,!C*'
assert_exit_code "select_empty_result_comma_errors" 1 "$VV" --tsv "$DATA/tiny.bed" --select ','
EMPTY_MSG=$("$VV" --tsv "$DATA/tiny.bed" --select '!*' 2>&1 >/dev/null || true)
assert_contains "select_empty_result_msg" "$EMPTY_MSG" "resolved to no columns"
rm -f "$TMP/empty.parquet"
"$VV" "$DATA/tiny.parquet" --parquet "$TMP/empty.parquet" --select 'Chr,!C*' >/dev/null 2>&1
if [ -e "$TMP/empty.parquet" ]; then
    FAIL=$((FAIL+1)); echo "  FAIL  select_empty_result_writes_no_file"
else
    PASS=$((PASS+1)); echo "  ok    select_empty_result_writes_no_file"
fi

# 3. A file whose own headers are range-shaped (binned matrices: Hi-C bins,
#    age/distance bins) must keep its namespace. Otherwise a typo'd bin name
#    silently resolves to three unrelated columns by position.
BINS="$TMP/bins.csv"
printf 'id,0-10,10-20,20-30,30-40,40-50,50-60\ns1,1,2,3,4,5,6\n' > "$BINS"
assert_eq_file_inline "select_range_name_wins_on_binned_file" \
    "$("$VV" --tsv "$BINS" --select '10-20' 2>/dev/null | head -1)" "10-20"
assert_exit_code "select_range_typo_on_binned_file_errors" 1 \
    "$VV" --tsv "$BINS" --select '5-15'
# ...while an ordinary file still gets positional ranges.
assert_eq_file_inline "select_range_still_positional_elsewhere" \
    "$(hdr '2-4')" "$(printf 'Start\tEnd\tScore')"
rm -f "$BINS"

# 4. Duplicate field names: Arrow's GetFieldIndex returns -1 when a name is
#    ambiguous, which dropped the term through to pattern interpretation and
#    selected something else. An exact name must match every field with it.
DUP="$TMP/dup.csv"
printf 'a,2-4,c,2-4,e\n1,2,3,4,5\n' > "$DUP"
assert_eq_file_inline "select_duplicate_names_exact_match" \
    "$("$VV" --tsv "$DUP" --select '2-4' 2>/dev/null | head -1)" "$(printf '2-4\t2-4')"
rm -f "$DUP"
unset -f hdr

# --stats: per-column rollup on a Parquet file.
STATS_OUT=$("$VV" --stats "$DATA/tiny.lociss")
assert_contains "stats_has_row_groups" "$STATS_OUT" "Row groups:"
assert_contains "stats_has_codec_column" "$STATS_OUT" "zstd"

# Key-value metadata (what the writer stored beside the data) is shown by
# --schema, --stats and the table footer, one line per key cut to ~80
# characters; the --json forms carry the full values. --stats --json is the
# footer rollup as JSON (it printed the text table); --schema --json named no
# format for Parquet ("format": "").
KVP="$DATA/tiny.kvmeta.parquet"
if [ -f "$KVP" ]; then
    KV_SCHEMA=$("$VV" --schema --color=never "$KVP")
    assert_contains "kv_schema_short_value" "$KV_SCHEMA" "  genome = GRCh38"
    assert_contains "kv_schema_newline_escaped" "$KV_SCHEMA" '  note = line one\nline two'
    assert_contains "kv_schema_long_value_cut" "$KV_SCHEMA" "x… (200 B)"
    assert_contains "kv_arrow_schema" "$("$VV" --schema --color=never "$DATA/tiny.kvmeta.arrow")" "  genome = GRCh38"
    assert_contains "kv_stats_text" "$("$VV" --stats --color=never "$KVP")" "  genome = GRCh38"
    if command -v python3 >/dev/null 2>&1; then
        assert_eq_file_inline "stats_json" "$("$VV" --stats --json "$KVP" | python3 -c '
import json, sys
d = json.load(sys.stdin)
cols = d["columns"]
assert d["format"] == "Parquet" and d["rows"] == 4 and d["row_groups"] == 2, d
assert sum(c["compressed_bytes"] for c in cols) == d["compressed_bytes"], d
assert sum(c["uncompressed_bytes"] for c in cols) == d["uncompressed_bytes"], d
print([(c["name"], c["type"], c["codecs"], c["nulls"]) for c in cols],
      d["metadata"]["note"] == "line one\nline two", len(d["metadata"]["long"]))')" \
            "[('id', 'int64', ['snappy'], 0), ('name', 'string', ['zstd'], 1)] True 200"
        assert_eq_file_inline "schema_json_metadata" "$("$VV" --schema --json "$KVP" | python3 -c '
import json, sys; d = json.load(sys.stdin); print(d["format"], sorted(d["metadata"]))')" \
            "Parquet ['genome', 'long', 'note']"
        assert_eq_file_inline "schema_json_no_metadata" "$("$VV" --schema --json "$DATA/tiny.parquet" | python3 -c '
import json, sys; d = json.load(sys.stdin); print(d["format"], d["metadata"])')" "Parquet {}"
    fi
fi
# Per row group (--stats): rows, first row and sizes for each row group; with
# --select, the selected columns' min / max from the row-group statistics.
# --stats --json carries every row group's per-column nulls / min / max under
# row_group_stats. tiny.parquet: 4 row groups of 5 rows, Start 100..11100.
RGT=$("$VV" --stats --color=never "$DATA/tiny.parquet")
assert_contains "stats_row_group_table" "$RGT" "Group  Rows  First row  Compressed  Uncompressed"
assert_eq_file_inline "stats_row_group_minmax" \
    "$("$VV" --stats --color=never --select Start "$DATA/tiny.parquet" | awk '/^Group/{s=1;next} s&&/^ *[0-9]/{print $1, $(NF-1), $NF}' | tr '\n' ';')" \
    "0 100 4100;1 5100 9100;2 100 11100;3 3100 7100;"
assert_eq_file_inline "stats_select_narrows_columns" \
    "$("$VV" --stats --color=never --select Chr,Score "$DATA/tiny.parquet" | awk '/^Column/{s=1;next} /^-/{next} s&&!NF{exit} s{print $1}' | tr '\n' ' ')" "Chr Score "
assert_exit_code "stats_select_unknown_exit1" 1 "$VV" --stats --select Nope "$DATA/tiny.parquet"
if command -v python3 >/dev/null 2>&1; then
    assert_eq_file_inline "stats_json_row_group_stats" "$("$VV" --stats --json --select Chr,Score "$DATA/tiny.parquet" | python3 -c '
import json, sys
d = json.load(sys.stdin)
g = d["row_group_stats"]
print(d["row_groups"], len(g), [(r["rows"], r["first_row"]) for r in g][:2], g[2]["columns"][0], g[0]["columns"][1]["min"])')" \
        "4 4 [(5, 0), (5, 5)] {'name': 'Chr', 'nulls': 0, 'min': 'chr1', 'max': 'chr2'} 0"
fi

# --info: how a file is stored, for any format, from footers, headers and the
# file system. Sizes depend on the pyarrow that wrote the fixture (CI writes
# them anew), so the goldens hold N for each size, and the path starts at
# tests/data/ (a Windows checkout's is D:/…); parquet_info_check.py
# compares the exact sizes, types, codecs and encodings with pyarrow.
info_case() {
    local name="$1"; shift
    "$VV" --info --color=never "$@" 2>&1 |
        sed -E 's@^(  Path: ).*tests/data/@\1tests/data/@; s/[0-9][0-9_.]* (bytes|KiB|MiB|GiB|B)/N \1/g; s/\(N (B|KiB|MiB|GiB)\)/(N)/g; s/[0-9.]+×/R×/g' \
        > "$TMP/$name.out"
    if [ -f "$GOLDEN/$name.expected" ]; then
        assert_eq_file "$name" "$TMP/$name.out" "$GOLDEN/$name.expected"
    else
        missing_golden "$name" "$TMP/$name.out"
    fi
}
info_case info_parquet "$DATA/tiny.parquet"
info_case info_lociss  "$DATA/tiny.lociss"
info_case info_vcf_gz  "$DATA/tiny.vcf.gz"
info_case info_tsv     "$DATA/tiny.tsv"
[ -f "$DATA/tiny.kvmeta.parquet" ] && info_case info_kvmeta "$DATA/tiny.kvmeta.parquet"
assert_exit_code "info_markdown_rejected" 1 "$VV" --info "$DATA/tiny.md"
# Arrow IPC: its footer's version and batches, rows from the batch headers
# (tiny.feather: written in chunks of 7, so 3 batches for 20 rows); ORC: the
# file's codec and stripes; the file's own key-value metadata.
INFO_F=$("$VV" --info --color=never "$DATA/tiny.feather")
assert_contains "info_ipc_version" "$INFO_F" "  Metadata version: V5"
assert_contains "info_ipc_batches" "$INFO_F" "  Record batches: 3"
assert_contains "info_ipc_rows"    "$INFO_F" "  Rows: 20"
if [ -f "$DATA/tiny.orc" ] && "$VV" --schema "$DATA/tiny.orc" >/dev/null 2>&1; then
    INFO_O=$("$VV" --info --color=never "$DATA/tiny.orc")
    assert_contains "info_orc_codec"   "$INFO_O" "  Codec: zstd"
    assert_contains "info_orc_version" "$INFO_O" "  File version: 0.12"
fi
# Headers: a BAM's @HD and reference sequences, a BCF's INFO / FILTER
# definitions, a FASTA's .fai totals (tiny.fa: 3 sequences, 63 bases).
INFO_B=$("$VV" --info --color=never "$DATA/tiny.bam")
assert_contains "info_bam_sorted" "$INFO_B" "  Sorted: coordinate"
assert_contains "info_bam_refs"   "$INFO_B" "  Reference sequences: 2"
assert_contains "info_bam_index"  "$INFO_B" "  Index: tiny.bam.bai"
INFO_V=$("$VV" --info --color=never "$DATA/tiny.bcf" 2>&1)
assert_contains "info_bcf_info_def" "$INFO_V" "  AF: Number=A · Float · Allele frequency"
assert_contains "info_bcf_filter"   "$INFO_V" "  PASS: All filters passed"
refute_contains "info_bcf_no_htslib_warning" "$INFO_V" "[W::"
# SQLite: its pages and tables by name; bigWig / bigBed: the header and the
# summary a bigWig stores (tiny.bw: 1_100 bases covered, values 0.1 .. 0.9).
INFO_SQ=$("$VV" --info --color=never "$DATA/tiny.sqlite")
assert_contains "info_sqlite_encoding" "$INFO_SQ" "  Encoding: UTF-8"
assert_contains "info_sqlite_tables"   "$INFO_SQ" "  samples: table"
INFO_BW=$("$VV" --info --color=never "$DATA/tiny.bw")
assert_contains "info_bigwig_covered" "$INFO_BW" "  Bases covered: 1_100"
assert_contains "info_bigwig_max"     "$INFO_BW" "  Max: 0.9"
assert_contains "info_bigbed_fields"  "$("$VV" --info --color=never "$DATA/tiny.bb")" "  Fields: 9 (BED6 + 3)"
INFO_FA=$("$VV" --info --color=never "$DATA/tiny.fa")
assert_contains "info_fasta_fai_sequences" "$INFO_FA" "  Sequences: 3"
assert_contains "info_fasta_fai_length"    "$INFO_FA" "  Total length: 63"
if command -v python3 >/dev/null 2>&1; then
    assert_eq_file_inline "info_json_sections" "$("$VV" --info --json "$DATA/tiny.parquet" | python3 -c '
import json, sys
d = json.load(sys.stdin)
c = d["Columns"]["Chr"]
print(list(d), c["Physical type"], c["Logical type"], c["Encoding"], c["value"].split(" · ")[:3])')" \
        "['File', 'Parquet', 'Columns'] BYTE_ARRAY String dictionary in all 4 row groups ['string', 'dictionary', 'snappy']"
fi
if python3 -c 'import pyarrow.parquet' 2>/dev/null; then
    mkdir -p "$TMP/pqinfo"
    bg_check parquet_info_matches_pyarrow python3 "$HERE/parquet_info_check.py" "$VV" "$TMP/pqinfo"
else
    echo "  skip  parquet_info_matches_pyarrow (needs: python3 pyarrow)"
fi

# --stats on a file without a Parquet footer: the text form notes it (naming
# the format, not pasting the whole footer); --json is an error.
assert_contains "stats_nonparquet_note" "$("$VV" --stats --color=never "$DATA/tiny.bam")" \
    "Parquet-only; this file is a BAM source."
assert_exit_code "stats_json_nonparquet_exit" 1 "$VV" --stats --json "$DATA/tiny.bam"

# --unique: distinct value counts.
UNIQ_OUT=$("$VV" --unique Chromosome "$DATA/tiny.lociss")
assert_contains "unique_lists_chr1" "$UNIQ_OUT" "chr1"
assert_contains "unique_counts_2_distinct" "$UNIQ_OUT" "2 distinct"
BAD_UNIQ=$("$VV" --unique BogusCol "$DATA/tiny.lociss" 2>&1 || true)
assert_contains "unique_unknown_column_errors" "$BAD_UNIQ" "unknown"
# --unique counts through a hash map (O(1) inserts); iteration order is then
# unspecified, so the output sort breaks equal-count ties by value ascending to
# stay deterministic. a and b both occur twice (a before b), c once.
UDET="$TMP/udet.tsv"
printf 'x\nb\na\nb\na\nc\n' > "$UDET"
UDET_ORDER=$("$VV" --unique x "$UDET" 2>/dev/null | grep -E '^  [a-z]' | awk '{print $1}' | tr '\n' ' ')
assert_eq_file_inline "unique_tie_order_deterministic" "$UDET_ORDER" "a b c "
rm -f "$UDET"
# --value-counts is the same report; each value also gets its share of rows.
assert_eq_file_inline "value_counts_alias_of_unique" \
    "$("$VV" --value-counts Chromosome "$DATA/tiny.lociss")" "$UNIQ_OUT"
VC="$TMP/vc.csv"
printf 'g,n\na,10\nb,9\na,\nb,10\na,9\n,3\n' > "$VC"
VC_TXT=$("$VV" --value-counts g --color=never "$VC")
assert_contains "value_counts_percent" "$VC_TXT" "a           3  50.0%"
assert_contains "value_counts_null_entry" "$VC_TXT" "(null)      1  16.7%"
# Equal counts of a numeric column order by number: 9 before 10 (as text,
# "10" < "9").
assert_eq_file_inline "value_counts_numeric_ties" \
    "$("$VV" --value-counts n --tsv --no-header "$VC" | cut -f2 | tr '\n' ' ')" "9 10 3  "
# --tsv / --csv: long form (column, value, count, fraction), null as an empty
# field, every value.
assert_eq_file_inline "value_counts_csv" "$("$VV" --value-counts g --csv "$VC")" \
    "column,value,count,fraction
g,a,3,0.5
g,b,2,0.333333
g,,1,0.166667"
if command -v python3 >/dev/null 2>&1; then
    # --json: numbers stay numbers, null is null.
    assert_eq_file_inline "value_counts_json" \
        "$("$VV" --value-counts g,n --json "$VC" | python3 -c 'import json,sys; print([(c["column"], c["rows"], c["distinct"], [v["value"] for v in c["values"]]) for c in json.load(sys.stdin)])')" \
        "[('g', 6, 3, ['a', 'b', None]), ('n', 6, 4, [9, 10, 3, None])]"
fi
# Honours --filter: the counts and the total are over the matching rows.
assert_contains "value_counts_filter" "$("$VV" --value-counts g --filter 'n >= 10' --color=never "$VC")" \
    "2 distinct value(s) (of 2)"
# The text report stops at 50 values; --tsv lists all of them.
VC60="$TMP/vc60.tsv"
{ echo k; seq 1 60; } > "$VC60"
assert_contains "value_counts_text_top50" "$("$VV" --value-counts k --color=never "$VC60")" \
    "10 more distinct value(s); --tsv lists all"
assert_eq_file_inline "value_counts_tsv_all" \
    "$("$VV" --value-counts k --tsv --no-header "$VC60" | wc -l | tr -d ' ')" "60"
rm -f "$VC" "$VC60"

# --sample: pulls a subset and preserves the hidden-column convention.
SAMPLE_OUT=$("$VV" --tsv --no-header --sample 2 "$DATA/tiny.lociss" | wc -l | tr -d ' ')
assert_eq_file_inline "sample_returns_two_rows" "$SAMPLE_OUT" "2"
SAMPLE_BIG=$("$VV" --tsv --no-header --sample 100 "$DATA/tiny.lociss" | wc -l | tr -d ' ')
assert_eq_file_inline "sample_more_than_total_returns_all" "$SAMPLE_BIG" "5"


# --md: GitHub-flavored markdown table.
MD_OUT=$("$VV" --md -n 2 "$DATA/tiny.lociss")
assert_contains "md_has_header_pipes"     "$MD_OUT" "| Chromosome |"
assert_contains "md_has_separator_row"    "$MD_OUT" "| --- |"
assert_contains "md_has_data_row_chr1"    "$MD_OUT" "| chr1 |"

# --tail: last-N rows. tiny.parquet has 20 rows.
TAIL_OUT=$("$VV" --tail 3 --tsv --no-header "$DATA/tiny.parquet" | wc -l | tr -d ' ')
assert_eq_file_inline "tail_returns_three_rows" "$TAIL_OUT" "3"
TAIL_LAST=$("$VV" --tail 1 --tsv --no-header "$DATA/tiny.parquet")
assert_contains "tail_picks_last_row" "$TAIL_LAST" "7100"  # last row Start
TAIL_BIG=$("$VV" --tail 100 --tsv --no-header "$DATA/tiny.parquet" | wc -l | tr -d ' ')
assert_eq_file_inline "tail_larger_than_total_returns_all" "$TAIL_BIG" "20"
# Parquet reads only its trailing row groups (tiny.parquet: 4 of 5 rows) and
# counts the rest: the rows and the total match a full pass, across row
# groups and with a filter.
assert_eq_file_inline "tail_spans_row_groups" \
    "$("$VV" --tail 7 --tsv --no-header "$DATA/tiny.parquet")" \
    "$("$VV" --tsv --no-header "$DATA/tiny.parquet" | tail -7)"
assert_eq_file_inline "tail_filtered_row_groups" \
    "$("$VV" --tail 4 --tsv --no-header --filter 'Score < 0.5' "$DATA/tiny.parquet")" \
    "$("$VV" --tsv --no-header --filter 'Score < 0.5' "$DATA/tiny.parquet" | tail -4)"
assert_contains "tail_filtered_total" \
    "$("$VV" --tail 4 -t --color=never --filter 'Score < 0.5' "$DATA/tiny.parquet" 2>&1)" \
    "Tail rows: 4 / $("$VV" --count --filter 'Score < 0.5' "$DATA/tiny.parquet")"
# A stream keeps only the trailing chunks; with 1 MiB CSV blocks the last
# 70,000 rows span several (PAR: the 300,000-row file above).
assert_eq_file_inline "tail_stream_spans_chunks" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --tail 70000 --tsv --no-header "$PAR" | cksum)" \
    "$("$VV" --tsv --no-header "$PAR" | tail -70000 | cksum)"
assert_eq_file_inline "tail_stream_filtered" \
    "$(VV_CSV_BLOCK_MB=1 "$VV" --tail 5000 --tsv --no-header --filter 'q == "a,b"' "$PAR" | cksum)" \
    "$("$VV" --tsv --no-header --filter 'q == "a,b"' "$PAR" | tail -5000 | cksum)"
# --sample keeps a copy of the sampled rows only: the result is N distinct
# rows of the source, in source order, each identical to its source row,
# also when the copies are compacted (many replacements: N = 20,000 of
# 300,000 rows read in 1 MiB blocks).
VV_CSV_BLOCK_MB=1 "$VV" --sample 20000 --tsv --no-header "$PAR" > "$TMP/sample.out"
"$VV" --tsv --no-header "$PAR" > "$TMP/sample.full"
assert_eq_file_inline "sample_rows_are_source_rows" \
    "$(awk -F'\t' 'NR == FNR { full[$1] = $0; next }
                   { if (full[$1] != $0 || (FNR > 1 && $1 + 0 <= prev)) bad++; prev = $1 + 0; n++ }
                   END { print n, bad + 0 }' "$TMP/sample.full" "$TMP/sample.out")" "20000 0"
assert_eq_file_inline "sample_larger_than_total_keeps_all" \
    "$("$VV" --sample 100 --tsv --no-header "$DATA/tiny.parquet")" \
    "$("$VV" --tsv --no-header "$DATA/tiny.parquet")"

# --sort: order rows by a column before output. A numeric column sorts
# numerically (9 < 20 < 100, not the lexical 100 < 20 < 9); :desc reverses it.
SORTNUM="$TMP/sortnum.csv"
printf 'n\n100\n9\n20\n' > "$SORTNUM"
assert_eq_file_inline "sort_numeric_ascending" \
    "$("$VV" --tsv --no-header --sort n "$SORTNUM" | tr '\n' ' ')" "9 20 100 "
assert_eq_file_inline "sort_numeric_descending" \
    "$("$VV" --tsv --no-header --sort n:desc "$SORTNUM" | tr '\n' ' ')" "100 20 9 "
rm -f "$SORTNUM"
# A non-numeric column sorts by text.
SORTSTR="$TMP/sortstr.csv"
printf 'name,n\nbob,1\nalice,2\ncarol,3\n' > "$SORTSTR"
assert_eq_file_inline "sort_string_alpha" \
    "$("$VV" --tsv --no-header --select name --sort name "$SORTSTR" | tr '\n' ' ')" \
    "alice bob carol "
rm -f "$SORTSTR"
# Nulls sort last, and equal keys keep input order (stable): k = 2 1 2 (null),
# ids a d c (b) -> 1(d), then the two 2s in input order a,c, then the null b.
SORTNULL="$TMP/sortnull.csv"
printf 'k,id\n2,a\n,b\n2,c\n1,d\n' > "$SORTNULL"
assert_eq_file_inline "sort_nulls_last_stable" \
    "$("$VV" --tsv --no-header --select id --sort k "$SORTNULL" | tr '\n' ' ')" "d a c b "
rm -f "$SORTNULL"
# An unknown sort column is a clean error, exit 1.
assert_exit_code "sort_unknown_column_exit1" 1 "$VV" --sort nope "$DATA/tiny.parquet"
# A repeated --sort adds keys: the second orders the ties of the first, a
# null key sorts last within its group, equal pairs keep input order.
SORTTWO="$TMP/sorttwo.csv"
printf 'g,v,id\nb,1,p\na,2,q\nb,3,r\na,,s\na,1,t\nb,3,u\n' > "$SORTTWO"
assert_eq_file_inline "sort_two_keys" \
    "$("$VV" --tsv --no-header --select id --sort g --sort v:desc "$SORTTWO" | tr '\n' ' ')" "q t s r u p "
assert_eq_file_inline "sort_two_keys_desc_first" \
    "$("$VV" --tsv --no-header --select id --sort g:desc --sort v "$SORTTWO" | tr '\n' ' ')" "p r u t q s "
assert_contains "sort_two_keys_footer" "$("$VV" -n 1 --sort g --sort v:desc "$SORTTWO")" "Sorted by g, v (desc)"
assert_exit_code "sort_second_unknown_exit1" 1 "$VV" --sort g --sort nope "$SORTTWO"
rm -f "$SORTTWO"
# An export with --select keeps only the selected columns (and the sort
# column) through the sort; the rows match a full sort cut to the selection,
# also when the sort column is not selected.
assert_eq_file_inline "sort_select_without_key" \
    "$("$VV" --sort Score:desc --select End,Chr --tsv "$DATA/tiny.parquet")" \
    "$("$VV" --sort Score:desc --tsv "$DATA/tiny.parquet" | awk -F'\t' -v OFS='\t' '{ print $3, $1 }')"
assert_eq_file_inline "sort_select_filtered" \
    "$("$VV" --sort Start:desc --select Chr --filter 'Score > 0.4' --tsv --no-header "$DATA/tiny.parquet")" \
    "$("$VV" --sort Start:desc --filter 'Score > 0.4' --tsv --no-header "$DATA/tiny.parquet" | cut -f1)"

# ── --distinct: drop duplicate rows (SQL SELECT DISTINCT) ──────────────────────
DISTF="$TMP/dup.csv"
printf 'chrom,strand,val\nchr1,+,10\nchr1,+,20\nchr2,-,30\nchr1,+,10\nchr2,-,40\n' > "$DISTF"
# Full-row distinct keeps the first occurrence and drops the exact duplicate.
DIST_ALL=$("$VV" --distinct --tsv --no-header "$DISTF")
assert_eq_file_inline "distinct_full_row" "$DIST_ALL" \
    "$(printf 'chr1\t+\t10\nchr1\t+\t20\nchr2\t-\t30\nchr2\t-\t40')"
assert_eq_file_inline "distinct_full_row_count" "$("$VV" --distinct --count "$DISTF")" "4"
# Over the selected columns: distinct chromosomes, distinct (chrom,strand) pairs.
DIST_CHR=$("$VV" --distinct --select chrom --tsv --no-header "$DISTF" | tr '\n' ' ')
assert_eq_file_inline "distinct_select_one" "$DIST_CHR" "chr1 chr2 "
assert_eq_file_inline "distinct_select_one_count" \
    "$("$VV" --distinct --select chrom --count "$DISTF")" "2"
DIST_PAIR=$("$VV" --distinct --select chrom,strand --tsv --no-header "$DISTF" | tr '\n' ' ')
assert_eq_file_inline "distinct_select_pair" "$DIST_PAIR" "$(printf 'chr1\t+ chr2\t- ')"
# Honours --filter (filter first, then dedup) and composes with --sort.
DIST_FILT=$("$VV" --distinct --filter 'val > 15' --count "$DISTF")
assert_eq_file_inline "distinct_after_filter" "$DIST_FILT" "3"
DIST_SORT=$("$VV" --distinct --select chrom --sort chrom:desc --tsv --no-header "$DISTF" | tr '\n' ' ')
assert_eq_file_inline "distinct_then_sort" "$DIST_SORT" "chr2 chr1 "
# A null cell is a value like any other, so two all-null rows collapse to one.
DNULL="$TMP/dnull.csv"
printf 'a,b\n1,\n1,\n2,x\n' > "$DNULL"
assert_eq_file_inline "distinct_nulls" "$("$VV" --distinct --count "$DNULL")" "2"
# Footer reports kept / total.
DIST_FOOT=$("$VV" --distinct --color=never "$DISTF" 2>&1)
assert_contains "distinct_footer" "$DIST_FOOT" "Distinct rows: 4 / 5"
# List columns whose rows are all empty (values with no data buffer) gather
# like any other: sorted, deduplicated and tailed, clean under UBSan.
EMPTYL="$DATA/tiny.emptylists.arrow"
assert_eq_file_inline "sort_empty_lists" "$("$VV" --sort k --tsv "$EMPTYL")" \
    "$(printf 'k\tv\tw\n1\t[]\t[]\n2\t[]\t[]\n3\t[]\t[]')"
assert_eq_file_inline "distinct_empty_lists" \
    "$("$VV" --distinct --select v,w --tsv --no-header "$EMPTYL")" "$(printf '[]\t[]')"
assert_eq_file_inline "tail_empty_lists" "$("$VV" --tail 1 --tsv --no-header "$EMPTYL")" \
    "$(printf '1\t[]\t[]')"
# An unknown --select column is a clean error.
assert_exit_code "distinct_unknown_column_exit1" 1 "$VV" --distinct --select nope "$DISTF"

# ── --box: ASCII vs Unicode table frame ───────────────────────────────────────
# --box ascii draws the frame with + - | (a C locale, an ASCII-only pipe, or a
# plain-text paste); the default (a UTF-8 locale) keeps the box-drawing glyphs.
BOX_ASCII=$(LANG=en_US.UTF-8 "$VV" -n 1 --box ascii --color=never "$DATA/tiny.parquet" 2>&1)
assert_contains "box_ascii_uses_plus"  "$BOX_ASCII" "+---"
assert_contains "box_ascii_uses_pipe"  "$BOX_ASCII" "|"
refute_contains "box_ascii_no_unicode" "$BOX_ASCII" "$(printf '\342\225\255')"   # ╭
BOX_UNI=$(LANG=en_US.UTF-8 "$VV" -n 1 --box unicode --color=never "$DATA/tiny.parquet" 2>&1)
assert_contains "box_unicode_uses_glyph" "$BOX_UNI" "$(printf '\342\225\255')"   # ╭
# Auto: a non-UTF-8 locale falls back to the ASCII frame without the flag.
BOX_CLOCALE=$(env -u LANG -u LC_CTYPE LC_ALL=C "$VV" -n 1 --color=never "$DATA/tiny.parquet" 2>&1)
assert_contains "box_c_locale_auto_ascii"    "$BOX_CLOCALE" "+---"
refute_contains "box_c_locale_no_unicode"    "$BOX_CLOCALE" "$(printf '\342\225\255')"
# ...and --box unicode overrides the locale default.
BOX_C_FORCE=$(env -u LANG -u LC_CTYPE LC_ALL=C "$VV" -n 1 --box unicode --color=never "$DATA/tiny.parquet" 2>&1)
assert_contains "box_unicode_overrides_locale" "$BOX_C_FORCE" "$(printf '\342\225\255')"
# The ASCII truncation marker is "..." and the cell stays inside its width.
BOXW="$TMP/boxwide.csv"
printf 'id,description\n1,this_is_a_very_long_value_that_truncates\n' > "$BOXW"
BOX_TRUNC=$("$VV" -n 1 -w 20 --box ascii --color=never "$BOXW" 2>&1)
assert_contains "box_ascii_ellipsis_dots" "$BOX_TRUNC" "..."
refute_contains "box_ascii_ellipsis_no_unicode" "$BOX_TRUNC" "$(printf '\342\200\246')"  # …
# An unknown style is a clean error.
assert_exit_code "box_unknown_style_exits_2" 2 "$VV" --box sideways "$DATA/tiny.parquet"

# --coords: NCBI (1-based inclusive) input converts to UCSC (0-based
# half-open). "chr1:101-200" NCBI == "chr1:100-200" UCSC (default).
COORDS_UCSC=$("$VV" -r 'chr1:100-200' --tsv --no-header "$DATA/tiny.parquet")
COORDS_NCBI=$("$VV" -r 'chr1:101-200' --coords NCBI --tsv --no-header "$DATA/tiny.parquet")
if [ "$COORDS_UCSC" = "$COORDS_NCBI" ] && [ -n "$COORDS_UCSC" ]; then
    PASS=$((PASS+1)); echo "  ok    coords_ncbi_matches_ucsc_window"
else
    FAIL=$((FAIL+1)); echo "  FAIL  coords_ncbi_matches_ucsc_window"
fi
# Legacy aliases still work.
COORDS_TBX=$("$VV" -r 'chr1:101-200' --coords tabix --tsv --no-header "$DATA/tiny.parquet")
COORDS_GENBANK=$("$VV" -r 'chr1:101-200' --coords GenBank --tsv --no-header "$DATA/tiny.parquet")
if [ "$COORDS_TBX" = "$COORDS_UCSC" ] && [ "$COORDS_GENBANK" = "$COORDS_UCSC" ]; then
    PASS=$((PASS+1)); echo "  ok    coords_aliases_tabix_and_genbank"
else
    FAIL=$((FAIL+1)); echo "  FAIL  coords_aliases_tabix_and_genbank"
fi
COORDS_BAD=$("$VV" -r chr1:1-2 --coords nonsense "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "coords_unknown_value_errors" "$COORDS_BAD" "UCSC"
# A malformed region (trailing garbage after the coordinate) is rejected with a
# clear error, not silently dropped into a whole-file query.
REGION_BAD=$("$VV" -r chr1:5x --no-interactive "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "region_trailing_garbage_rejected" "$REGION_BAD" "Invalid region"
REGION_BAD2=$("$VV" -r chr1:-5-10 --no-interactive "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "region_double_dash_rejected" "$REGION_BAD2" "Invalid region"
# A known flag missing its argument gives a targeted error, not "Unknown option".
MISSING_ARG=$("$VV" --tab 2>&1 || true)
assert_contains "missing_arg_targeted_error"   "$MISSING_ARG" "requires an argument"
refute_contains "missing_arg_not_unknown_option" "$MISSING_ARG" "Unknown option"
# A genuinely unknown flag still reports "Unknown option".
UNKNOWN_OPT=$("$VV" --bogus-flag "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "unknown_option_still_reported" "$UNKNOWN_OPT" "Unknown option"

# --color accepts the space-separated form ("--color always"), not just
# "--color=always"; the space form used to be misread as a filename.
CLR_SPACE=$("$VV" --color always --no-interactive --no-index "$DATA/tiny.parquet" 2>&1)
assert_contains "color_space_separated_renders" "$CLR_SPACE" "$(printf '\033[')"
refute_contains "color_space_not_file_error"    "$CLR_SPACE" "Cannot open"
# NO_COLOR (https://no-color.org): disables colour when the mode is auto…
NOCOLOR_OUT=$(NO_COLOR=1 "$VV" --no-interactive --no-index "$DATA/tiny.parquet" 2>&1)
refute_contains "no_color_env_disables_color"   "$NOCOLOR_OUT" "$(printf '\033[')"
# …but an explicit --color=always still wins over NO_COLOR.
NOCOLOR_FORCE=$(NO_COLOR=1 "$VV" --color=always --no-interactive --no-index "$DATA/tiny.parquet" 2>&1)
assert_contains "no_color_overridden_by_always"  "$NOCOLOR_FORCE" "$(printf '\033[')"
# --image-mode validates its value at parse time (a typo is an error, exit 2).
IMG_BAD=$("$VV" --image-mode bogus --no-interactive "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "image_mode_typo_rejected" "$IMG_BAD" "unknown mode"

echo
# --theme: every built-in name parses cleanly; unknown names get a
# clear error and exit 2. Color output is exercised via --color=always
# so the ANSI escape strings show up in the captured output.
for theme in default dark light solarized-dark solarized-light solarized colorblind mono; do
    OUT=$("$VV" --theme "$theme" --color=always -n 1 --no-interactive "$DATA/tiny.parquet" 2>&1)
    RC=$?
    if [ $RC -eq 0 ] && printf '%s' "$OUT" | grep -q $'\033\['; then
        PASS=$((PASS+1)); echo "  ok    theme_${theme}_renders_ansi"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  theme_${theme}_renders_ansi"
    fi
done
BAD_THEME=$("$VV" --theme bogus "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "theme_unknown_lists_choices" "$BAD_THEME" "default, dark, light"
assert_contains "theme_unknown_lists_new" "$BAD_THEME" "solarized-light, colorblind, mono."
# colorblind: Okabe–Ito orange headers, vermillion false (no red / green pair);
# mono: attributes only, no colour escape at all.
assert_contains "theme_colorblind_header" \
    "$("$VV" --theme colorblind --color=always -n 1 "$DATA/tiny.parquet")" $'\033[1;38;5;214mChr'
assert_eq_file_inline "theme_mono_no_colour" \
    "$("$VV" --theme mono --color=always -n 3 "$DATA/tiny.parquet" | grep -c $'\033\[[0-9;]*3[0-8][;m]')" "0"
assert_contains "theme_mono_bold_header" "$("$VV" --theme mono --color=always -n 1 "$DATA/tiny.parquet")" $'\033[1mChr'
# theme.ROLE lines in the config file adjust one role of the theme chosen.
TOV=$(mktemp -d); mkdir -p "$TOV/vv"
[ -n "$WINDOWS" ] && TOV=$(cygpath -m "$TOV")
printf 'theme = mono\ntheme.header = 1;35\ntheme.tui.zebra = -1\n' > "$TOV/vv/config"
assert_contains "theme_override_applied" \
    "$(XDG_CONFIG_HOME="$TOV" "$VV" --color=always -n 1 "$DATA/tiny.parquet")" $'\033[1;35mChr'
assert_contains "theme_override_other_theme" \
    "$(XDG_CONFIG_HOME="$TOV" "$VV" --theme dark --color=always -n 1 "$DATA/tiny.parquet")" $'\033[1;35mChr'
printf 'theme.bogus = 3\ntheme.number = red\ntheme.tui.zebra = 300\n' > "$TOV/vv/config"
TOV_ERR=$(XDG_CONFIG_HOME="$TOV" "$VV" -n 1 "$DATA/tiny.parquet" 2>&1 >/dev/null)
assert_contains "theme_override_unknown_field" "$TOV_ERR" "unknown theme field 'bogus' (fields: border, header"
assert_contains "theme_override_bad_sgr" "$TOV_ERR" "theme.number: 'red' is not an SGR code"
assert_contains "theme_override_bad_index" "$TOV_ERR" "theme.tui.zebra: '300' is not a colour index"
rm -rf "$TOV"

# Config-file persistence: a theme set in ~/.config/vv/config (XDG) is
# picked up when --theme isn't passed; explicit --theme overrides.
TMP_XDG=$(mktemp -d)
[ -n "$WINDOWS" ] && TMP_XDG=$(cygpath -m "$TMP_XDG")
mkdir -p "$TMP_XDG/vv"
printf 'theme = solarized-dark\n' > "$TMP_XDG/vv/config"
# solarized-dark uses 256-color "38;5;240" for borders, the default
# theme uses "90". Greping for the solarized escape proves the
# config was honoured (no --theme flag).
CFG_OUT=$(XDG_CONFIG_HOME="$TMP_XDG" "$VV" --schema --color=always "$DATA/tiny.parquet")
if printf '%s' "$CFG_OUT" | grep -q $'\033\[38;5;240m'; then
    PASS=$((PASS+1)); echo "  ok    theme_config_file_honoured"
else
    FAIL=$((FAIL+1)); echo "  FAIL  theme_config_file_honoured"
fi
# Explicit --theme wins over the config-file value.
OVR_OUT=$(XDG_CONFIG_HOME="$TMP_XDG" "$VV" --theme default --schema --color=always "$DATA/tiny.parquet")
if printf '%s' "$OVR_OUT" | grep -q $'\033\[90m' && \
   ! printf '%s' "$OVR_OUT" | grep -q $'\033\[38;5;240m'; then
    PASS=$((PASS+1)); echo "  ok    theme_cli_overrides_config"
else
    FAIL=$((FAIL+1)); echo "  FAIL  theme_cli_overrides_config"
fi
rm -rf "$TMP_XDG"

echo
# Multi-file CLI: extra positionals become TUI tabs. Every non-interactive
# mode reads only the first file, so it must say so and exit non-zero rather
# than silently answering about one file when several were named.
MULTI=$("$VV" --no-interactive --no-index --color=never -n 1 "$DATA/tiny.parquet" "$DATA/tiny.bed" 2>&1 || true)
assert_contains "multifile_cli_rejects_extra_paths" "$MULTI" "only supported in the interactive viewer"
assert_exit_code "multifile_cli_extra_paths_exit" 1 \
    "$VV" --no-interactive --no-index --color=never -n 1 "$DATA/tiny.parquet" "$DATA/tiny.bed"
# --count is the case that silently reported the first file's row count.
assert_exit_code "multifile_count_exit" 1 "$VV" --count "$DATA/tiny.bed" "$DATA/tiny.csv"
# An unopenable second positional must still error out cleanly.
if [ -n "$HAVE_TUI" ]; then
    MULTI_BAD=$("$VV" -i "$DATA/tiny.parquet" /no/such/file 2>&1 || true)
    assert_contains "multifile_bad_second_path_errors" "$MULTI_BAD" "not found"
fi

# ENCODE peak / signal family — extension dispatch + typed-column naming.
if [ -f "$DATA/tiny.narrowPeak" ]; then
    NP_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.narrowPeak" | wc -l | tr -d ' ')
    assert_eq_file_inline "narrowPeak_returns_three_rows" "$NP_ROWS" "3"
    NP_SCH=$("$VV" --schema "$DATA/tiny.narrowPeak" 2>&1)
    assert_contains "narrowPeak_has_signalValue"    "$NP_SCH" "signalValue"
    assert_contains "narrowPeak_has_pValue"         "$NP_SCH" "pValue"
    assert_contains "narrowPeak_has_qValue"         "$NP_SCH" "qValue"
    assert_contains "narrowPeak_has_peak"           "$NP_SCH" "peak"
    assert_contains "narrowPeak_footer"             "$NP_SCH" "narrowPeak (BED6+4)"
fi
if [ -f "$DATA/tiny.broadPeak" ]; then
    BP_SCH=$("$VV" --schema "$DATA/tiny.broadPeak" 2>&1)
    assert_contains "broadPeak_has_signalValue"     "$BP_SCH" "signalValue"
    assert_contains "broadPeak_footer"              "$BP_SCH" "broadPeak (BED6+3)"
    if printf '%s' "$BP_SCH" | grep -q "^peak"; then
        FAIL=$((FAIL+1)); echo "  FAIL  broadPeak_no_peak_column"
    else
        PASS=$((PASS+1)); echo "  ok    broadPeak_no_peak_column"
    fi
fi
if [ -f "$DATA/tiny.bedGraph" ]; then
    BG_SCH=$("$VV" --schema "$DATA/tiny.bedGraph" 2>&1)
    assert_contains "bedGraph_has_value_column"     "$BG_SCH" "value"
    assert_contains "bedGraph_footer"               "$BG_SCH" "Format: bedGraph"
fi

# SQLite: each table becomes a tab; --tsv on the file dumps the first table.
if [ -f "$DATA/tiny.sqlite" ]; then
    SQL_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.sqlite" | wc -l | tr -d ' ')
    assert_eq_file_inline "sqlite_first_table_rows" "$SQL_ROWS" "3"
    SQL_SCH=$("$VV" --schema "$DATA/tiny.sqlite" 2>&1)
    assert_contains "sqlite_footer_format"          "$SQL_SCH" "Format: SQLite"
    assert_contains "sqlite_footer_first_table"     "$SQL_SCH" "Table: peaks"
    assert_contains "sqlite_footer_sibling_count"   "$SQL_SCH" "+1 more"
    # Column types follow SQLite affinity (TEXT → string, INTEGER → int64,
    # REAL → double, declared NOT NULL preserved).
    assert_contains "sqlite_type_text"              "$SQL_SCH" "string"
    assert_contains "sqlite_type_int"               "$SQL_SCH" "int64"
    assert_contains "sqlite_type_real"              "$SQL_SCH" "double"
    # --filter works on declared-typed columns (SQLite REAL → Arrow double).
    SQL_FLT=$("$VV" --tsv --no-header --filter 'score > 5.0' "$DATA/tiny.sqlite" | wc -l | tr -d ' ')
    assert_eq_file_inline "sqlite_filter_by_real"   "$SQL_FLT" "2"
fi

# SQLite NUMERIC-affinity columns (DATE / DATETIME / NUMERIC / BOOLEAN) must be
# preserved verbatim, not coerced through double. Pre-fix, dates rendered as
# their leading year (2026) and the two distinct 2^53-exceeding integers both
# collapsed to 9.0072e+15.
if [ -f "$DATA/tiny.types.sqlite" ]; then
    TYPES_OUT=$("$VV" --tsv --no-header "$DATA/tiny.types.sqlite" 2>&1)
    assert_contains "sqlite_date_preserved"      "$TYPES_OUT" "2026-06-10"
    assert_contains "sqlite_datetime_preserved"  "$TYPES_OUT" "2026-06-10 12:34:56"
    assert_contains "sqlite_bigint_exact"        "$TYPES_OUT" "9007199254740993"
    assert_contains "sqlite_bigint_distinct"     "$TYPES_OUT" "9007199254740995"
fi

# SQLite views are tabs after the tables. One that cannot run is passed over,
# and the look at a slow one's values ends early.
if command -v python3 >/dev/null 2>&1; then
    SQV="$TMP/views.sqlite"
    python3 - "$SQV" <<'PYEOF'
import sqlite3, sys
c = sqlite3.connect(sys.argv[1])
c.executescript("""
create table t(a integer, b text); insert into t values (1, 'x'), (2, 'y'), (3, null);
create table gone(x); create view broken as select * from gone; drop table gone;
create view "a view" as select b, a * 2 as twice, a + 0.5 as half from t;
create view slow as with recursive r(n) as (select 1 union all select n + 1 from r where n < 3000000)
  select count(*) as n, 'z' as k from r;""")
c.commit()
PYEOF
    assert_eq_file_inline "sqlite_views_tabs" "$("$VV" --list-tabs "$SQV" 2>/dev/null | tr '\n' ';')" "t;a view;slow;"
    assert_eq_file_inline "sqlite_view_rows" "$("$VV" --tab 'a view' --csv "$SQV" 2>/dev/null | tr '\n' ';')" \
        "b,twice,half;x,2,1.5;y,4,2.5;,6,3.5;"
    assert_eq_file_inline "sqlite_view_count" "$("$VV" --tab 'a view' --count --filter 'twice > 2' "$SQV" 2>/dev/null)" "2"
    assert_eq_file_inline "sqlite_view_slow" "$("$VV" --tab slow --csv --no-header "$SQV" 2>/dev/null)" "3000000,z"
    assert_contains "sqlite_view_footer" "$("$VV" --tab 'a view' --schema "$SQV" 2>/dev/null)" "View: a view"
    assert_contains "sqlite_view_broken_note" "$("$VV" --list-tabs "$SQV" 2>&1 >/dev/null)" "SQLite view 'broken'"
fi

# Picard interval lists: 1-based closed, told from SAM by their columns.
assert_eq_file_inline "interval_list_rows" "$("$VV" --csv "$DATA/tiny.interval_list" | tr '\n' ';')" \
    "chrom,start,end,strand,name;chr1,101,200,+,target_1;chr1,301,400,-,007;chrX,1,50,+,target_3;"
for t in chr1:99-100=0 chr1:100-101=1 chr1:200-300=0 chr1:399-400=1 X=1 chr1:150-310=2; do
    assert_eq_file_inline "interval_list_region_${t%=*}" "$("$VV" --count -r "${t%=*}" "$DATA/tiny.interval_list" 2>/dev/null)" "${t#*=}"
done
cp "$DATA/tiny.interval_list" "$TMP/ivl.sam"; cp "$DATA/tiny.interval_list" "$TMP/ivl_no_name"
for f in ivl.sam ivl_no_name; do
    assert_eq_file_inline "interval_list_by_content_$f" "$("$VV" --count --filter 'name == "007"' "$TMP/$f")" "1"
done
assert_eq_file_inline "interval_list_stdin" "$("$VV" --count - < "$DATA/tiny.interval_list")" "3"
assert_eq_file_inline "interval_list_contigs" "$("$VV" --contigs --csv --no-header "$DATA/tiny.interval_list" | tr '\n' ';')" "chr1,1000;chrX,500;"
head -4 "$DATA/tiny.interval_list" > "$TMP/none.interval_list"
assert_eq_file_inline "interval_list_empty" "$("$VV" --csv "$TMP/none.interval_list")" "chrom,start,end,strand,name"
printf 'chr1\t1\t2\t+\n' >> "$TMP/none.interval_list"
assert_exit_code "interval_list_short_row" 1 "$VV" --csv "$TMP/none.interval_list"

# Picard metrics, by content: a tab per table, "?" and empty cells null.
MET="$DATA/tiny.picard_metrics.txt"
assert_eq_file_inline "metrics_tabs" "$("$VV" --list-tabs "$MET" | tr '\n' ';')" "metrics;histogram;"
assert_eq_file_inline "metrics_rows" "$("$VV" --csv --no-header "$MET" | tr '\n' ';')" "310,318.401532,75.1,52007,FR,;187,201,,12,RF,;"
assert_eq_file_inline "metrics_histogram" "$("$VV" --tab histogram --csv "$MET" | tr '\n' ';')" \
    "insert_size,All_Reads.fr_count;308,401;309,398;310,417;"
assert_contains "metrics_typed" "$("$VV" --schema "$MET")" "STANDARD_DEVIATION  double"
gzip -c "$MET" > "$TMP/a.insert_size_metrics.gz"; cp "$MET" "$TMP/a.insert_size_metrics"
for f in a.insert_size_metrics a.insert_size_metrics.gz; do
    assert_eq_file_inline "metrics_any_name_$f" "$("$VV" --count "$TMP/$f")" "2"
done
assert_eq_file_inline "metrics_stdin" "$("$VV" --count - < "$MET")" "2"
assert_eq_file_inline "metrics_text" "$("$VV" --text "$MET" | head -1)" "## htsjdk.samtools.metrics.StringHeader"
printf '## htsjdk.samtools.metrics.StringHeader\n# X\n' > "$TMP/none_metrics.txt"
assert_exit_code "metrics_none" 1 "$VV" --count "$TMP/none_metrics.txt"

# Chains: the fields as in the file; blocks on the forward strand, as
# chainToPslBasic places them.
CH="$DATA/tiny.chain"
assert_eq_file_inline "chain_tabs" "$("$VV" --list-tabs "$CH" | tr '\n' ';')" "chains;blocks;"
assert_eq_file_inline "chain_rows" "$("$VV" --csv "$CH" | tr '\n' ';')" \
    "score,tName,tSize,tStrand,tStart,tEnd,qName,qSize,qStrand,qStart,qEnd,id,blocks,aligned;4900,chr1,1000,+,100,200,chr2,900,+,50,145,1,2,90;1200,chrX,500,+,10,60,chr3,300,-,20,80,2,3,45;"
assert_eq_file_inline "chain_blocks" "$("$VV" --tab blocks --csv --no-header "$CH" | tr '\n' ';')" \
    "chr1,100,140,chr2,50,90,+,40,1,1;chr1,150,200,chr2,95,145,+,50,1,2;chrX,10,20,chr3,270,280,-,10,2,1;chrX,20,40,chr3,240,260,-,20,2,2;chrX,45,60,chr3,220,235,-,15,2,3;"
assert_eq_file_inline "chain_gz" "$("$VV" --count "$CH.gz")" "2"
assert_eq_file_inline "chain_stdin" "$("$VV" --count - < "$CH")" "2"
assert_eq_file_inline "chain_region" "$("$VV" --count -r chr1:140-150 "$CH"; "$VV" --tab blocks --count -r chr1:140-150 "$CH"; "$VV" --tab blocks --count -r X:19-21 "$CH" 2>/dev/null)" "$(printf '1\n0\n2')"
head -3 "$CH" > "$TMP/cut.chain"
assert_exit_code "chain_truncated" 1 "$VV" --count "$TMP/cut.chain"
printf 'chain 1 a 10 + 0 5 b 10 + 0 5 1\n6\n' > "$TMP/long.chain"
assert_contains "chain_past_end" "$("$VV" --count "$TMP/long.chain" 2>&1)" "line 2: the blocks go past the end of the chain at line 1"
# PSL: with its header, without, with a bin column, as pslx.
PSL="$DATA/tiny.psl"
tail -2 "$PSL" > "$TMP/bare.psl"
sed 's/^/585	/' "$TMP/bare.psl" > "$TMP/bin.psl"
sed 's/$/	ac,gt,	ac,gt,/' "$TMP/bare.psl" > "$TMP/seq.pslx"
for f in "$PSL" "$TMP/bare.psl" "$TMP/bin.psl" "$TMP/seq.pslx"; do
    assert_eq_file_inline "psl_$(basename "$f")" "$("$VV" --csv --no-header --select tName,tStart,qStart,strand,qStarts "$f" | tr '\n' ';')" \
        'chr1,100,50,+,"50,95,";chrX,10,220,-,"20,40,65,";'
    assert_eq_file_inline "psl_region_$(basename "$f")" "$("$VV" --count -r chrX:59-70 "$f" 2>/dev/null)" "1"
done
assert_eq_file_inline "psl_stdin" "$("$VV" --count - < "$PSL")" "2"
cp "$PSL" "$TMP/psl_out.txt"
assert_eq_file_inline "psl_by_content" "$("$VV" --count "$TMP/psl_out.txt")" "2"

# PLINK 1 genotypes: the .bed with its .bim and .fam, as plink2 exports them to
# VCF (allele 1 is ALT, an allele 0 is ".").
GE="$DATA/tiny.geno.bed"
assert_eq_file_inline "plink_geno_rows" "$("$VV" --csv --no-header --samples text "$GE" | tr '\n' ';')" \
    "1,100,rs1,A,G,,.,.,GT,0/0,0/1,1/1,./.,0/0,0/1;1,250,rs2,C,T,,.,.,GT,0/1,0/1,0/0,0/0,1/1,1/1;1,900,rs3,C,.,,.,.,GT,0/0,0/0,0/0,./.,0/0,0/0;2,100,rs4,ACGT,A,,.,.,GT,./.,0/0,0/0,0/1,0/0,1/1;X,70,rs5,G,C,,.,.,GT,1/1,1/1,1/1,0/1,0/0,./.;"
assert_eq_file_inline "plink_geno_samples" "$("$VV" --list-columns "$GE" | tail -6 | tr '\n' ' ')" "F1_s1 F2_s1 F2_s2 F3_s3 F3_s4 F3_s5 "
assert_eq_file_inline "plink_geno_long" "$("$VV" --count --samples long --filter 'GT == "1/1" and CHROM == "X"' "$GE")" "3"
assert_eq_file_inline "plink_geno_stats" "$("$VV" --csv --no-header --gt-stats --select ID,n_het,n_hom_alt,n_missing "$GE" | tr '\n' ';')" \
    "rs1,2,1,1;rs2,2,2,0;rs3,0,0,1;rs4,1,1,1;rs5,1,3,1;"
assert_eq_file_inline "plink_geno_region" "$("$VV" --count -r 1:249-900 "$GE"; "$VV" --csv --no-header --select ID -r chr2:102-103 "$GE" 2>/dev/null; "$VV" --count -r 2:104-200 "$GE")" "$(printf '2\nrs4\n0')"
assert_eq_file_inline "plink_geno_tail" "$("$VV" --csv --no-header --tail 1 --select ID,F1_s1 --samples text "$GE")" "rs5,1/1"
[ -x "$(dirname "$VV")/features_check" ] &&
    assert_contains "plink_geno_format" "$("$(dirname "$VV")/features_check" "$GE")" "format PLINK 1 genotypes family=Variants (VCF, BCF, PLINK)"
PG="$TMP/plinkgeno"; mkdir -p "$PG"
for f in lone short cut old; do cp "$GE" "$PG/$f.bed"; cp "$DATA/tiny.geno.fam" "$PG/$f.fam"; cp "$DATA/tiny.geno.bim" "$PG/$f.bim"; done
rm "$PG/lone.bim"
head -4 "$DATA/tiny.geno.bim" > "$PG/short.bim"
printf 'x' >> "$PG/cut.bed"
printf '\x6c\x1b\x00\x00\x00' > "$PG/old.bed"
for c in "lone|cannot open $PG/lone.bim" "short|holds 5 variants of 6 samples and $PG/short.bim only 4" "cut|whole number of variants" "old|a genotype row per sample"; do
    assert_exit_code "plink_geno_${c%%|*}_exit" 1 "$VV" --count "$PG/${c%%|*}.bed"
    assert_contains  "plink_geno_${c%%|*}_says" "$("$VV" --count "$PG/${c%%|*}.bed" 2>&1)" "${c#*|}"
done
gzip "$PG/cut.bim"; cp "$GE" "$PG/cut.bed"
assert_eq_file_inline "plink_geno_bim_gz" "$("$VV" --count --filter 'POS == 100' "$PG/cut.bed")" "2"
rm -rf "$PG"

# Flow cytometry: two data sets, the second of big-endian integers whose high
# bits $PnR masks; a doubled delimiter in a keyword's value.
FC="$DATA/tiny.fcs"
assert_eq_file_inline "fcs_tabs" "$("$VV" --list-tabs "$FC" | tr '\n' ';')" "events;parameters;keywords;events 2;parameters 2;keywords 2;"
assert_eq_file_inline "fcs_events" "$("$VV" --csv "$FC" | tr '\n' ';')" "FSC-A,SSC-A,CD3,Time;521.25,12.5,-3.75,0;1033.5,48,812.125,0.25;77,9.5,15234,0.5;"
assert_eq_file_inline "fcs_integers" "$("$VV" --csv --tab "events 2" "$FC" | tr '\n' ';')" "FS,FS_2;1023,200000;5,1;"
assert_eq_file_inline "fcs_keyword" "$("$VV" --csv --no-header --tab keywords --filter 'keyword == "$CYT"' --select value "$FC")" "vv/test"
assert_eq_file_inline "fcs_parameters" "$("$VV" --csv --no-header --tab parameters --select column,name,stain,type,bits "$FC" | tail -2 | tr '\n' ';')" "CD3,FL1-A,CD3,float,32;Time,Time,,float,32;"
cp "$FC" "$TMP/fcs_no_name"
assert_eq_file_inline "fcs_by_content" "$("$VV" --count "$TMP/fcs_no_name"; "$VV" --count - < "$FC")" "$(printf '3\n3')"
python3 - "$FC" "$TMP" <<'PYEOF'
import sys
b = open(sys.argv[1], "rb").read()
n = int(b[34:42])                                # the last byte of the first events
open(sys.argv[2] + "/cut.fcs", "wb").write(b[:n - 10])
open(sys.argv[2] + "/hist.fcs", "wb").write(b[:n + 1].replace(b"$MODE/L", b"$MODE/C"))
PYEOF
assert_exit_code "fcs_truncated_exit" 1 "$VV" --csv "$TMP/cut.fcs"
assert_contains  "fcs_truncated_says" "$("$VV" --csv "$TMP/cut.fcs" 2>&1)" "ends after 2 of its 3 events"
assert_exit_code "fcs_histogram_exit" 1 "$VV" --csv "$TMP/hist.fcs"
assert_eq_file_inline "fcs_histogram_keywords" "$("$VV" --csv --no-header --tab keywords --filter 'keyword == "$MODE"' "$TMP/hist.fcs")" '$MODE,C'

# An autoSql array column of a bigBed is text, also for the writers.
if [ -f "$DATA/tiny.array.bb" ]; then
    "$VV" --parquet "$TMP/array.parquet" "$DATA/tiny.array.bb" >/dev/null 2>&1
    assert_eq_file_inline "bigbed_array_parquet" "$("$VV" --csv --no-header --select name,blockSizes,names "$TMP/array.parquet")" 'tx1,"10,20,","a,b,"'
fi

# An EMBL ID line without a name, a chromosome list that names one twice: both
# ended vv with a signal.
printf 'ID   ; SV 1; linear; DNA; ; SYN; 4 BP.\nSQ   Sequence 4 BP;\n     acgt        4\n//\n' > "$TMP/noname.embl"
assert_exit_code "embl_id_without_name" 0 "$VV" --count "$TMP/noname.embl"
if [ -f "$DATA/tiny.bw" ]; then
    python3 - "$DATA/tiny.bw" "$TMP/twice.bw" <<'PYEOF'
import struct, sys
b = bytearray(open(sys.argv[1], "rb").read())
tree = struct.unpack_from("<Q", b, 8)[0]
key = struct.unpack_from("<I", b, tree + 8)[0]
first = tree + 32 + 4 + key                      # the first item's chromId
b[first + key + 8:first + key + 12] = b[first:first + 4]
open(sys.argv[2], "wb").write(b)
PYEOF
    assert_exit_code "bigwig_chrom_twice" 1 "$VV" --count "$TMP/twice.bw"
fi

# SQLite identifier quoting: a table named a"b (embedded double quote) must be
# read, not produce the malformed/injectable SQL `"a"b"`. Exercises the PRAGMA,
# the SELECT * and the lazy COUNT(*) — all of which quote the table name.
if [ -f "$DATA/tiny.quoteid.sqlite" ]; then
    QID_OUT=$("$VV" --no-interactive --color=never "$DATA/tiny.quoteid.sqlite" 2>&1)
    assert_contains "sqlite_quoted_ident_reads"   "$QID_OUT" "hello"
    assert_contains "sqlite_quoted_ident_table"   "$QID_OUT" 'Table: a"b'
    assert_contains "sqlite_quoted_ident_count"   "$QID_OUT" "Rows: 2"
fi

# Apache ORC: columnar; one stripe → one chunk. The fixture is small so it
# lands in a single stripe even at stripe_size=2. The AlmaLinux 8 static
# build currently has ARROW_ORC=OFF, so probe for ORC support at runtime
# and skip these tests if vv was built without it.
if [ -f "$DATA/tiny.orc" ] && \
   ! "$VV" --schema "$DATA/tiny.orc" 2>&1 | grep -q "without Apache ORC"; then
    ORC_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.orc" | wc -l | tr -d ' ')
    assert_eq_file_inline "orc_rows"                "$ORC_ROWS" "3"
    ORC_SCH=$("$VV" --schema "$DATA/tiny.orc" 2>&1)
    assert_contains "orc_footer_format"             "$ORC_SCH" "Format: ORC"
    assert_contains "orc_footer_stripes"            "$ORC_SCH" "Stripes:"
    assert_contains "orc_footer_codec_zstd"         "$ORC_SCH" "Codec: zstd"
    assert_contains "orc_type_int"                  "$ORC_SCH" "int64"
    assert_contains "orc_type_real"                 "$ORC_SCH" "double"
    # --filter on the typed double column works as expected.
    ORC_FLT=$("$VV" --tsv --no-header --filter 'score > 5.0' "$DATA/tiny.orc" | wc -l | tr -d ' ')
    assert_eq_file_inline "orc_filter_by_real"      "$ORC_FLT" "2"
    # Malformed sections liborc would parse with protobuf, and a decimal
    # precision Arrow's decimal128() aborts on, are refused by vv first, with
    # exit 1 (tiny.badfooter.orc aborted with exit 134 against Arch's
    # apache-orc, whose protobuf keeps its debug checks; tiny.baddecimal.orc
    # with any Arrow).
    for b in badfooter:"Not a valid ORC file: footer chunk 0 runs past the section" \
             badstripe:"ORC stripe 0 footer chunk 0 runs past the section" \
             badproto:"Not a valid ORC file: footer is not a well-formed protobuf message" \
             baddecimal:"footer type 1 is a decimal of precision 64 (at most 38)"; do
        f="$DATA/tiny.${b%%:*}.orc"
        assert_exit_code "orc_${b%%:*}_exit1" 1 "$VV" --tsv "$f"
        assert_contains "orc_${b%%:*}_message" "$("$VV" --tsv "$f" 2>&1 >/dev/null)" "${b#*:}"
    done
    # Many stripes: each is located from the footer and decodes only the
    # requested columns (a struct with its children), in the requested order.
    if python3 -c "import pyarrow.orc" 2>/dev/null; then
        python3 -c "
import pyarrow as pa, pyarrow.orc as orc, sys
n = 60000
orc.write_table(pa.table({'a': list(range(n)), 's': [{'x': i} for i in range(n)],
                          'name': ['n%d' % i for i in range(n)]}),
                sys.argv[1], stripe_size=1 << 16)
print(orc.ORCFile(sys.argv[1]).nstripes > 1)" "$TMP/multi.orc" > "$TMP/multi.orc.ok"
        assert_eq_file_inline "orc_multi_stripe_fixture" "$(cat "$TMP/multi.orc.ok")" "True"
        assert_eq_file_inline "orc_multi_stripe_select_order" \
            "$("$VV" --tsv --no-header --select name,s,a "$TMP/multi.orc" | sed -n '1p;30001p;60000p' | tr '\t\n' ',;')" \
            'n0,{x: 0},0;n30000,{x: 30000},30000;n59999,{x: 59999},59999;'
        assert_eq_file_inline "orc_multi_stripe_count" "$("$VV" --count "$TMP/multi.orc")" "60000"
        rm -f "$TMP/multi.orc" "$TMP/multi.orc.ok"
    else
        echo "  skip  orc_multi_stripe_* (needs: python3 pyarrow.orc)"
    fi
fi

# Excel (.xlsx): two sheets; first ("peaks") dumps via --tsv, schema shows
# sibling count, type inference catches the int / double / string mix from
# the cell contents.
if [ -f "$DATA/tiny.xlsx" ]; then
    XL_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.xlsx" | wc -l | tr -d ' ')
    assert_eq_file_inline "xlsx_first_sheet_rows"   "$XL_ROWS" "3"
    XL_SCH=$("$VV" --schema "$DATA/tiny.xlsx" 2>&1)
    assert_contains "xlsx_footer_format"            "$XL_SCH" "Format: Excel"
    assert_contains "xlsx_footer_first_sheet"       "$XL_SCH" "Sheet: peaks"
    assert_contains "xlsx_footer_sibling_count"     "$XL_SCH" "+1 more sheet"
    # Type inference from Arrow CSV reader on the cell-text stream.
    assert_contains "xlsx_type_text"                "$XL_SCH" "string"
    assert_contains "xlsx_type_int"                 "$XL_SCH" "int64"
    assert_contains "xlsx_type_real"                "$XL_SCH" "double"
    # --filter against the inferred double column.
    XL_FLT=$("$VV" --tsv --no-header --filter 'score > 5.0' "$DATA/tiny.xlsx" | wc -l | tr -d ' ')
    assert_eq_file_inline "xlsx_filter_by_real"     "$XL_FLT" "2"
fi

# OpenDocument Spreadsheet (.ods): two sheets; first ("peaks") dumps via
# --tsv, schema shows sibling count, types inferred from cell contents.
if [ -f "$DATA/tiny.ods" ]; then
    OD_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.ods" | wc -l | tr -d ' ')
    assert_eq_file_inline "ods_first_sheet_rows"    "$OD_ROWS" "3"
    OD_SCH=$("$VV" --schema "$DATA/tiny.ods" 2>&1)
    assert_contains "ods_footer_format"             "$OD_SCH" "Format: ODS"
    assert_contains "ods_footer_first_sheet"        "$OD_SCH" "Sheet: peaks"
    assert_contains "ods_footer_sibling_count"      "$OD_SCH" "+1 more sheet"
    assert_contains "ods_type_text"                 "$OD_SCH" "string"
    assert_contains "ods_type_int"                  "$OD_SCH" "int64"
    assert_contains "ods_type_real"                 "$OD_SCH" "double"
    OD_FLT=$("$VV" --tsv --no-header --filter 'score > 5.0' "$DATA/tiny.ods" | wc -l | tr -d ' ')
    assert_eq_file_inline "ods_filter_by_real"      "$OD_FLT" "2"
fi
# Flat OpenDocument (.fods): the same workbook as one XML document (no zip)
# reads the same sheets and cells as the .ods.
if [ -f "$DATA/tiny.fods" ] && [ -f "$DATA/tiny.ods" ]; then
    assert_eq_file_inline "fods_matches_ods" \
        "$("$VV" --tsv "$DATA/tiny.fods" | md5sum)" "$("$VV" --tsv "$DATA/tiny.ods" | md5sum)"
    assert_eq_file_inline "fods_second_sheet" \
        "$("$VV" --tab samples --tsv --no-header "$DATA/tiny.fods" | tr '\t\n' ',;')" \
        "1,sampleA,12.5;2,sampleB,8.7;3,sampleC,15.1;"
    assert_contains "fods_footer" "$("$VV" --schema "$DATA/tiny.fods" 2>&1)" "Format: ODS  |  Sheet: peaks"
fi

# Ragged workbooks: a data row wider than the 3-column header. The sheet must
# parse in full (a wider row used to make Arrow reject the whole sheet) with the
# overflow column named "col4" and the extra value preserved.
if [ -f "$DATA/tiny.ragged.xlsx" ]; then
    RG_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.ragged.xlsx" | wc -l | tr -d ' ')
    assert_eq_file_inline "xlsx_ragged_rows"        "$RG_ROWS" "3"
    RG_OUT=$("$VV" --schema "$DATA/tiny.ragged.xlsx" 2>&1)
    assert_contains "xlsx_ragged_overflow_col"      "$RG_OUT" "col4"
    RG_TSV=$("$VV" --tsv "$DATA/tiny.ragged.xlsx" 2>&1)
    assert_contains "xlsx_ragged_wide_value"        "$RG_TSV" "EXTRA"
fi
if [ -f "$DATA/tiny.ragged.ods" ]; then
    RGO_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.ragged.ods" | wc -l | tr -d ' ')
    assert_eq_file_inline "ods_ragged_rows"         "$RGO_ROWS" "3"
    RGO_OUT=$("$VV" --schema "$DATA/tiny.ragged.ods" 2>&1)
    assert_contains "ods_ragged_overflow_col"       "$RGO_OUT" "col4"
    RGO_TSV=$("$VV" --tsv "$DATA/tiny.ragged.ods" 2>&1)
    assert_contains "ods_ragged_wide_value"         "$RGO_TSV" "EXTRA"
fi

# ODS table:number-rows-repeated on a non-empty row: the "dup" row (repeat=3)
# must expand to 3 rows, so the sheet has 5 data rows (a + dup×3 + z) instead of
# the 3 it dropped to before the fix.
if [ -f "$DATA/tiny.rowrep.ods" ]; then
    RR_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.rowrep.ods" | wc -l | tr -d ' ')
    assert_eq_file_inline "ods_rowrep_expands"      "$RR_ROWS" "5"
    RR_DUP=$("$VV" --tsv --no-header "$DATA/tiny.rowrep.ods" | grep -c '^dup')
    assert_eq_file_inline "ods_rowrep_dup_count"    "$RR_DUP" "3"
fi
# Merged (column-spanned) cell: the value lives in the merge's top-left cell and
# the spanned columns are filled by table:covered-table-cell elements. The reader
# dropped those, so columns after a merge shifted left. The data row is
# [M spans a,b], x under c, y under d — the aligned row must be "M<tab><tab>x<tab>y",
# not "M<tab>x<tab>y" with a trailing empty.
if [ -f "$DATA/tiny.merged.ods" ]; then
    # a/b/c/d is the header; the one data row is the only --no-header line.
    MRG_ROW=$("$VV" --tsv --no-header "$DATA/tiny.merged.ods" | sed -n '1p')
    assert_eq_file_inline "ods_merged_cell_alignment" "$MRG_ROW" "$(printf 'M\t\tx\ty')"
fi
# Each sheet is read on its own: the first non-empty one at open, another
# from its own bytes of content.xml when its tab is read. Empty sheets
# between them get no tab; a table:table inside a cell is that cell's text.
python3 - "$TMP/sheets" <<'PYEOF'
import sys, zipfile
NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0"')
cell = lambda v: f'<table:table-cell office:value-type="string"><text:p>{v}</text:p></table:table-cell>'
row = lambda *vs: '<table:table-row>' + ''.join(cell(v) for v in vs) + '</table:table-row>'
sheet = lambda n, *rows: f'<table:table table:name="{n}">' + ''.join(rows) + '</table:table>'
empty = lambda n: sheet(n, '<table:table-row><table:table-cell/></table:table-row>')
inner = ('<table:table-row><table:table-cell><text:p>x</text:p>' + sheet('inner', row('n')) +
         '</table:table-cell><table:table-cell><text:p>y</text:p></table:table-cell></table:table-row>')
body = (empty('e1') + sheet('a', row('h1', 'h2'), row('1', '2')) + empty('e2') +
        sheet('b', row('k'), row('&lt;x&gt; &amp; &#233;')) + sheet('c', row('p', 'q'), inner, row('3', '4')) + empty('e3'))
xml = (f'<?xml version="1.0" encoding="UTF-8"?><office:document-content {NS}><office:body>'
       f'<office:spreadsheet>{body}</office:spreadsheet></office:body></office:document-content>')
with zipfile.ZipFile(sys.argv[1] + '.ods', 'w') as z:
    z.writestr(zipfile.ZipInfo('mimetype'), 'application/vnd.oasis.opendocument.spreadsheet')
    z.writestr('content.xml', xml, compress_type=zipfile.ZIP_DEFLATED)
open(sys.argv[1] + '.fods', 'w').write(xml.replace('office:document-content', 'office:document'))
PYEOF
for EXT in ods fods; do
    assert_eq_file_inline "${EXT}_sheet_tabs" "$("$VV" --list-tabs "$TMP/sheets.$EXT" | tr '\n' ' ')" "a b c "
    assert_eq_file_inline "${EXT}_sheet_first" "$("$VV" --tsv "$TMP/sheets.$EXT" | tr '\t\n' ',;')" "h1,h2;1,2;"
    assert_eq_file_inline "${EXT}_sheet_entities" "$("$VV" --tab b --tsv "$TMP/sheets.$EXT" | tr '\t\n' ',;')" \
        "k;<x> & é;"
    assert_eq_file_inline "${EXT}_sheet_table_in_cell" "$("$VV" --tab c --tsv "$TMP/sheets.$EXT" | tr '\t\n' ',;')" \
        "p,q;xn,y;3,4;"
done

# ODS text: text:s is spaces, text:line-break and a new text:p are line breaks,
# white space in the XML collapses, and a comment is no part of the cell. A
# column with a text code stays text.
python3 - "$TMP/text.fods" <<'PYEOF'
import sys
NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0"')
cell = lambda v: f'<table:table-cell office:value-type="string">{v}</table:table-cell>'
rows = [["<text:p>a</text:p>", "<text:p>id</text:p>", "<text:p>n</text:p>"],
        ['<office:annotation><text:p>note</text:p></office:annotation><text:p>x<text:s text:c="3"/>y\n    z</text:p>',
         "<text:p>1.10</text:p>", "<text:p>5</text:p>"],
        ["<text:p>l1</text:p><text:p>l2<text:line-break/>l3</text:p>", "<text:p>8</text:p>", "<text:p>6</text:p>"]]
open(sys.argv[1], "w").write(
    f'<?xml version="1.0"?><office:document {NS}><office:body><office:spreadsheet><table:table table:name="s">' +
    "".join("<table:table-row>" + "".join(map(cell, r)) + "</table:table-row>" for r in rows) +
    "</table:table></office:spreadsheet></office:body></office:document>")
PYEOF
assert_eq_file_inline "ods_cell_text" "$("$VV" --json "$TMP/text.fods" | tr -d '\n')" \
    '[{"a": "x   y z", "id": "1.10", "n": 5},{"a": "l1\nl2\nl3", "id": "8", "n": 6}]'

# AnnData (.h5ad) — first tab is the summary; siblings are obs / var /
# X-preview / obsm[X_umap]. Footer reports sibling count.
if [ -f "$DATA/tiny.h5ad" ]; then
    H5AD_SCH=$("$VV" --schema "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_footer_format"     "$H5AD_SCH" "Format: AnnData"
    assert_contains "h5ad_footer_siblings"   "$H5AD_SCH" "+6 more tab(s)"
    H5AD_OUT=$("$VV" --color=never --no-interactive "$DATA/tiny.h5ad" 2>&1)
    # Summary table has rows for format / X / obs / var / obsm.
    assert_contains "h5ad_summary_root"      "$H5AD_OUT" "AnnData"
    assert_contains "h5ad_summary_X"         "$H5AD_OUT" "csr_matrix"
    assert_contains "h5ad_summary_obs"       "$H5AD_OUT" "5 rows, 3 columns"
    assert_contains "h5ad_summary_var"       "$H5AD_OUT" "4 rows, 3 columns"
    assert_contains "h5ad_summary_obsm"      "$H5AD_OUT" "obsm"
    # Multi-tab overview: --schema (no --tab) now dumps every tab's schema and
    # names them all, instead of only the summary tab's key/value schema.
    assert_contains "h5ad_schema_lists_all_tabs" "$H5AD_SCH" "Tabs (7):"
    assert_contains "h5ad_schema_names_layers"   "$H5AD_SCH" "layers[counts]"
    # A var-only column proves var's schema is dumped (the old --schema showed
    # only the summary's key/value pair).
    assert_contains "h5ad_schema_shows_var_col"  "$H5AD_SCH" "gene_name"
    # --no-interactive previews each real data tab, not just the summary.
    assert_contains "h5ad_preview_obs_column"    "$H5AD_OUT" "cluster"
    assert_contains "h5ad_preview_names_tabs"    "$H5AD_OUT" "Tabs (7):"
    # A single-tab file must NOT get the multi-tab treatment.
    P_SCH=$("$VV" --schema "$DATA/tiny.parquet" 2>&1)
    refute_contains "parquet_schema_not_multitab" "$P_SCH" "Tabs ("
fi

# Dense-X AnnData (.h5ad) — a 3 × 250 dense X. The summary reports the true
# shape; the X tab (a sibling, only materialised by the GUI / TUI) is capped to
# the 200-column dense preview so a wide dense matrix can't OOM the reader (the
# cap itself is asserted by the GUI CI job via VVG_TABDIMS).
if [ -f "$DATA/tiny.dense.h5ad" ]; then
    TIMES=$(printf '\xc3\x97')
    DENSE_OUT=$("$VV" --color=never --no-interactive "$DATA/tiny.dense.h5ad" 2>&1)
    assert_contains "h5ad_dense_summary_shape" "$DENSE_OUT" "3 $TIMES 250"
    # The wide X tab is previewed with a column cap, not a 250-wide row.
    assert_contains "h5ad_dense_X_col_capped"  "$DENSE_OUT" "more column(s) not shown"
    assert_exit_zero "h5ad_dense_no_crash" \
        "$VV" --no-interactive --color=never "$DATA/tiny.dense.h5ad"
fi

# --tab: view a named AnnData component (obs/var/X) from the CLI — the data
# tabs are otherwise only reachable in the interactive TUI.
if [ -f "$DATA/tiny.h5ad" ]; then
    TAB_OBS=$("$VV" --tab obs --no-interactive --color=never "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_tab_obs_col"     "$TAB_OBS" "cluster"
    assert_contains "h5ad_tab_obs_data"    "$TAB_OBS" "cell0"
    TAB_VAR=$("$VV" --tab var --schema "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_tab_var"         "$TAB_VAR" "gene_name"
    # A CSR X holds every row and column: its tab is "X", not a preview.
    TAB_X=$("$VV" --tab X --schema "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_tab_x_label"     "$TAB_X" "Format: AnnData X  |  Rows: 5  |  Cols: 4"
    # X is (obs x var) = cells x genes: the preview names its value columns by
    # the var index (gene names) and prepends the obs index (cell barcodes) as
    # a row-label column, instead of generic col0/col1 and bare row numbers.
    X_VIEW=$("$VV" --no-interactive --color=never --tab X "$DATA/tiny.h5ad" 2>&1)
    assert_contains "anndata_x_var_column_names" "$X_VIEW" "gene0"
    assert_contains "anndata_x_obs_row_labels"   "$X_VIEW" "cell0"
    TAB_BAD=$("$VV" --tab nope "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_tab_unknown"     "$TAB_BAD" "no tab named"
    assert_contains "h5ad_tab_unknown_avail" "$TAB_BAD" "available:"
    # An AnnData with no populated uns (anndata writes an empty uns group) must
    # NOT get a uns tab.
    refute_contains "anndata_empty_uns_no_tab" \
        "$("$VV" --tab uns "$DATA/tiny.h5ad" 2>&1)" "AnnData (uns)"
fi

# uns (unstructured) decoding: tiny.uns.h5ad has scalars (string/int/float), a
# string array, and a nested dict. The uns tab must surface each as a key/value
# row (nested dicts flattened with dotted keys), and the summary must count it.
if [ -f "$DATA/tiny.uns.h5ad" ]; then
    UNS=$("$VV" --no-interactive --color=never --tab uns "$DATA/tiny.uns.h5ad" 2>&1)
    assert_contains "anndata_uns_string_scalar"  "$UNS" "demo dataset"
    assert_contains "anndata_uns_int_scalar"     "$UNS" "n_pcs"
    assert_contains "anndata_uns_float_scalar"   "$UNS" "0.05"
    assert_contains "anndata_uns_string_array"   "$UNS" "#FF0000, #00FF00, #0000FF"
    assert_contains "anndata_uns_nested_dotkey"  "$UNS" "pca.variance_ratio"
    assert_contains "anndata_uns_nested_values"  "$UNS" "0.5, 0.3, 0.2"
    assert_contains "anndata_uns_footer"         "$UNS" "AnnData (uns)"
    UNS_SUM=$("$VV" --no-interactive --color=never "$DATA/tiny.uns.h5ad" 2>&1)
    assert_contains "anndata_uns_in_summary"     "$UNS_SUM" "6 entries"
fi

# CSC-sparse X: the preview must densify identically to CSR by walking each
# column's indptr range (here the indices are row indices). tiny.csc.h5ad's X is
# the fixed 3×4 matrix [[1,0,0,2],[0,3,0,0],[0,0,4,5]]; the summary must now
# offer a preview tab (no "not implemented" note) and the X-labels still apply.
if [ -f "$DATA/tiny.csc.h5ad" ]; then
    CSC_SUM=$("$VV" --no-interactive --color=never "$DATA/tiny.csc.h5ad" 2>&1)
    refute_contains "anndata_csc_no_unimpl_note" "$CSC_SUM" "not implemented"
    assert_contains "anndata_csc_summary_enc"    "$CSC_SUM" "csc_matrix"
    CSC_X=$("$VV" --no-interactive --color=never --tab X "$DATA/tiny.csc.h5ad" 2>&1)
    assert_contains "anndata_csc_x_gene_labels"  "$CSC_X" "gene0"
    assert_contains "anndata_csc_x_cell_labels"  "$CSC_X" "cell2"
    CSC_TSV=$("$VV" --tsv --no-header --tab X "$DATA/tiny.csc.h5ad" 2>/dev/null)
    assert_eq_file_inline "anndata_csc_exit0" "$?" "0"
    assert_contains "anndata_csc_row0_densified" \
        "$(printf '%s\n' "$CSC_TSV" | sed -n 1p)" "$(printf 'cell0\t1\t0\t0\t2')"
    assert_contains "anndata_csc_row2_densified" \
        "$(printf '%s\n' "$CSC_TSV" | sed -n 3p)" "$(printf 'cell2\t0\t0\t4\t5')"
fi

# Hostile AnnData: the CSR `X` group's shape attribute claims 100 rows but
# indptr holds only 2, and the obs DataFrame has unequal-length columns. vv
# must clamp to the real dataset extents (no OOB read) and normalise the
# columns (no invalid table), rendering a bounded preview instead of crashing.
if [ -f "$DATA/tiny.badsparse.h5ad" ]; then
    BADX=$("$VV" --tsv --no-header --tab X "$DATA/tiny.badsparse.h5ad" 2>/dev/null)
    assert_eq_file_inline "anndata_bad_sparse_exit0" "$?" "0"
    # Clamped to the 2 rows indptr actually describes, not the claimed 100.
    assert_eq_file_inline "anndata_bad_sparse_clamped_rows" \
        "$(printf '%s\n' "$BADX" | grep -c .)" "2"
    BADOBS=$("$VV" --tsv --no-header --tab obs "$DATA/tiny.badsparse.h5ad" 2>/dev/null)
    assert_eq_file_inline "anndata_bad_obs_exit0" "$?" "0"
    # 3 rows: the short column is null-padded to match the index column.
    assert_eq_file_inline "anndata_bad_obs_normalised_rows" \
        "$(printf '%s\n' "$BADOBS" | grep -c .)" "3"
fi

# AnnData obs/var use metadata-backed row blocks; viewing and exporting can
# reach every row without materialising a fixed preview at tab activation.
if [ -f "$DATA/tiny.bigobs.h5ad" ]; then
    # The source reports its full row count even for a short table view.
    BIG_OBS=$("$VV" --tab obs --no-interactive --color=never "$DATA/tiny.bigobs.h5ad" 2>&1)
    assert_contains "h5ad_obs_full_row_count" "$BIG_OBS" "Rows: 1500"
    # Delimited export: all 1500 rows (the preview cap no longer truncates the dump).
    BIG_ROWS=$("$VV" --tab obs --tsv --no-header "$DATA/tiny.bigobs.h5ad" | wc -l | tr -d ' ')
    assert_eq_file_inline "h5ad_obs_export_full_rows" "$(echo $BIG_ROWS)" "1500"
    # -n still limits the export.
    BIG_N=$("$VV" --tab obs --tsv --no-header -n 100 "$DATA/tiny.bigobs.h5ad" | wc -l | tr -d ' ')
    assert_eq_file_inline "h5ad_obs_export_head_limit" "$(echo $BIG_N)" "100"
    # .raw (scanpy keeps the raw counts over all genes beside a normalised,
    # gene-subset X): a raw.X tab labelled by obs × raw/var — not var — and a
    # raw.var table, for a CSR and a dense raw/X; X keeps its 2-gene subset.
    for RF in tiny.raw.h5ad tiny.rawdense.h5ad; do
        [ -f "$DATA/$RF" ] || continue
        RN=${RF%.h5ad}; RN=${RN#tiny.}
        assert_eq_file_inline "h5ad_${RN}_tabs" "$("$VV" --list-tabs "$DATA/$RF" | tr '\n' '|')" \
            "summary|X|obs|var|raw.X|raw.var|"
        assert_eq_file_inline "h5ad_${RN}_x" "$("$VV" --tab raw.X --tsv "$DATA/$RF" | tr '\t\n' ',;')" \
            "obs,g0,g1,g2,g3,g4;c0,1,0,3,0,5;c1,0,2,0,4,0;c2,6,0,0,0,7;"
        assert_eq_file_inline "h5ad_${RN}_var" "$("$VV" --tab raw.var --tsv "$DATA/$RF" | tr '\t\n' ',;')" \
            "_index,gene_ids;g0,ENSG0000;g1,ENSG0001;g2,ENSG0002;g3,ENSG0003;g4,ENSG0004;"
        assert_eq_file_inline "h5ad_${RN}_x_subset" "$("$VV" --tab X --tsv "$DATA/$RF" | head -1 | tr '\t' ',')" \
            "obs,g1,g3"
        assert_contains "h5ad_${RN}_summary" "$("$VV" --tab summary --tsv "$DATA/$RF")" \
            "$(printf 'raw.var\t5 rows, 2 columns')"
    done
    # Matrix profile rows in the summary: dtype, stored fraction (sparse) and a
    # labelled sample (max; whole numbers or not), so raw counts can be told
    # from log-normalised values without opening the matrix.
    if [ -f "$DATA/tiny.raw.h5ad" ]; then
        PSUM=$("$VV" --tab summary --tsv "$DATA/tiny.raw.h5ad")
        assert_contains "h5ad_profile_x_lognorm" "$PSUM" \
            "$(printf 'X profile\tfloat32  |  dense 3 × 2  |  all 6 values: max 1.60944, 66.7%% zero, not whole numbers (e.g. 1.09861)')"
        assert_contains "h5ad_profile_raw_counts" "$PSUM" \
            "$(printf 'raw.X profile\tfloat32  |  7 stored of 3 × 5 (46.7%%)  |  all 7 values: max 7, all non-negative whole numbers (looks like raw counts)')"
    fi
    if [ -f "$DATA/tiny.sparselayer.h5ad" ]; then
        LSUM=$("$VV" --tab summary --tsv "$DATA/tiny.sparselayer.h5ad")
        assert_contains "h5ad_profile_sparse_layer" "$LSUM" \
            "$(printf 'layers[counts_csc] profile\tfloat32  |  5 stored of 3 × 4 (41.7%%)  |  all 5 values: max 50')"
        assert_contains "h5ad_profile_dense_layer" "$LSUM" \
            "$(printf 'layers[dense] profile\tfloat32  |  dense 3 × 4  |  all 12 values: max 500, 58.3%% zero')"
    fi
    # obsp / varp graphs open as streamed edge lists (i, j, names, weight):
    # CSR row-major, CSC with its axes swapped back, varp labelled by var.
    if [ -f "$DATA/tiny.obsp.h5ad" ]; then
        OP="$DATA/tiny.obsp.h5ad"
        assert_eq_file_inline "h5ad_obsp_tabs" "$("$VV" --list-tabs "$OP" | tr '\n' '|')" \
            "summary|X|obs|var|obsp[connectivities]|obsp[distances]|varp[corr]|"
        assert_eq_file_inline "h5ad_obsp_csr" "$("$VV" --tab 'obsp[connectivities]' --tsv "$OP" | tr '\t\n' ',;')" \
            "i,j,obs_i,obs_j,weight;0,1,cell0,cell1,0.5;0,2,cell0,cell2,0.25;1,0,cell1,cell0,0.5;3,2,cell3,cell2,1;"
        assert_eq_file_inline "h5ad_obsp_csc" "$("$VV" --tab 'obsp[distances]' --tsv --no-header "$OP" | tr '\t\n' ',;')" \
            "0,1,cell0,cell1,2;2,3,cell2,cell3,3;"
        assert_eq_file_inline "h5ad_varp" "$("$VV" --tab 'varp[corr]' --tsv "$OP" | tr '\t\n' ',;')" \
            "i,j,var_i,var_j,weight;2,0,gC,gA,0.9;"
        assert_eq_file_inline "h5ad_obsp_count" "$("$VV" --tab 'obsp[connectivities]' --count "$OP")" "4"
        assert_eq_file_inline "h5ad_obsp_filter_sort" \
            "$("$VV" --tab 'obsp[connectivities]' --filter 'weight >= 0.5' --sort weight:desc --tsv --no-header --select obs_i,obs_j "$OP" | tr '\t\n' ',;')" \
            "cell3,cell2;cell0,cell1;cell1,cell0;"
        assert_contains "h5ad_obsp_summary" "$("$VV" --tab summary --tsv "$OP")" \
            "$(printf 'obsp\tconnectivities, distances')"
        # The summary keeps AnnData's own names as keys and says what each
        # part is in a third column.
        assert_eq_file_inline "h5ad_summary_columns" "$("$VV" --tab summary --tsv "$OP" | head -1)" \
            "$(printf 'key\tvalue\tabout')"
        assert_contains "h5ad_summary_about" "$("$VV" --tab summary --tsv "$OP")" \
            "$(printf 'obsp\tconnectivities, distances\tcell × cell matrices: neighbour graph')"
    fi
    # obsm / varm entries stored as DataFrames open like obs (index first).
    if [ -f "$DATA/tiny.obsmdf.h5ad" ]; then
        OD="$DATA/tiny.obsmdf.h5ad"
        assert_eq_file_inline "h5ad_obsm_dataframe" "$("$VV" --tab 'obsm[HTO]' --tsv "$OD" | tr '\t\n' ',;')" \
            "_index,CMO_301,CMO_302;cell0,1.5,0;cell1,0,3;cell2,-0.25,0.5;cell3,2,0;"
        assert_eq_file_inline "h5ad_varm_dataframe" "$("$VV" --tab 'varm[meta]' --tsv "$OD" | tr '\t\n' ',;')" \
            "_index,biotype,length;gA,coding,1200;gB,lncRNA,800;gC,coding,4500;"
        assert_eq_file_inline "h5ad_obsm_array_beside_df" "$("$VV" --tab 'obsm[X_pca]' --tsv --no-header "$OD" | tr '\t\n' ',;')" \
            "cell0,1,2;cell1,3,4;cell2,5,6;cell3,7,8;"
        assert_contains "h5ad_obsm_dataframe_footer" "$("$VV" --tab 'obsm[HTO]' -n 2 --color=never "$OD")" "Format: AnnData obsm[HTO]"
    fi
    if [ -f "$DATA/tiny.badobsp.h5ad" ]; then
        assert_eq_file_inline "h5ad_badobsp_bounded" \
            "$("$VV" --tab 'obsp[connectivities]' --tsv --no-header "$DATA/tiny.badobsp.h5ad" | tr '\t\n' ',;')" \
            "0,1,cell0,cell1,1;0,99,cell0,,2;0,-3,cell0,,3;"
    fi
    # A matrix tab shows a preview (here 3 cells × the first 200 of 250
    # genes); an export streams the whole matrix in row blocks instead: every
    # gene column, the values as stored. --count needs only the rows; the
    # table view keeps the preview.
    if [ -f "$DATA/tiny.dense.h5ad" ]; then
        DX="$DATA/tiny.dense.h5ad"
        for m in --tsv --csv --json --ndjson --md --describe; do
            assert_exit_code "h5ad_x_export_full_${m#--}" 0 "$VV" --tab X "$m" "$DX"
        done
        assert_eq_file_inline "h5ad_x_export_full_shape" \
            "$("$VV" --tab X --tsv "$DX" | awk -F'\t' '{print NF}' | sort -u | tr '\n' ,)$("$VV" --tab X --tsv "$DX" | wc -l | tr -d ' ')" \
            "251,4"
        assert_eq_file_inline "h5ad_x_export_full_last_gene" \
            "$("$VV" --tab X --tsv "$DX" | head -1 | awk -F'\t' '{print $NF}')" "gene249"
        assert_eq_file_inline "h5ad_x_export_full_n" "$("$VV" --tab X -n 1 --csv "$DX" | wc -l | tr -d ' ')" "2"
        if [ -f "$DATA/tiny.bigobs.h5ad" ]; then
            # CSR X, 1500 cells (preview: 1000): all 1500 rows, densified.
            assert_eq_file_inline "h5ad_x_export_full_csr" \
                "$("$VV" --tab X --csv "$DATA/tiny.bigobs.h5ad" | sed -n '1p;3p;1501p;1502p' | tr '\n' ';')" \
                "obs,gene0,gene1,gene2,gene3;cell1,0.18961396933845598,0,0.8174245085509352,0;cell1499,0,0,0,0.5695691341122411;"
            assert_eq_file_inline "h5ad_x_export_full_csr_rows" \
                "$("$VV" --tab X --tsv "$DATA/tiny.bigobs.h5ad" | wc -l | tr -d ' ')" "1501"
        fi
        assert_eq_file_inline "h5ad_x_count_allowed" "$("$VV" --tab X --count "$DX")" "3"
        assert_contains "h5ad_x_table_view" \
            "$("$VV" --tab X -n 1 --no-interactive --color=never "$DX")" \
            "... 50 more column(s) not shown (--select or -c N to choose; -c 0 for all)"
        assert_eq_file_inline "h5ad_x_select_gene249" \
            "$("$VV" --tab X --select obs,gene249 -n 3 --tsv "$DX" | tr '\t\n' ',;')" \
            "obs,gene249;cell0,249;cell1,499;cell2,749;"
    fi
    # --matrix long: the whole matrix as (obs, var, value) rows — every
    # stored entry of a sparse X (here CSR and CSC), every non-zero cell of a
    # dense one; labels are categorical, an embedding's columns are "dim".
    if [ -f "$DATA/tiny.h5ad" ]; then
        assert_eq_file_inline "matrix_long_tabs" "$("$VV" --matrix long --list-tabs "$DATA/tiny.h5ad" | tr '\n' '|')" \
            "summary|X (long)|obs|var|obsm[X_umap] (long)|varm[PCs] (long)|layers[counts] (long)|"
        assert_eq_file_inline "matrix_long_csr" "$("$VV" --matrix long --tab X --tsv "$DATA/tiny.h5ad" | tr '\t\n' ',;')" \
            "obs,var,value;cell0,gene1,43;cell0,gene3,86;cell1,gene3,84;cell2,gene0,45;cell3,gene0,45;cell3,gene2,23;cell4,gene2,7;"
        assert_eq_file_inline "matrix_long_obsm_dim" \
            "$("$VV" --matrix long --tab 'obsm[X_umap]' --tsv -n 2 "$DATA/tiny.h5ad" | tr '\t\n' ',;')" \
            "obs,dim,value;cell0,X_umap1,0.1;cell0,X_umap2,0.2;"
        assert_contains "matrix_long_categorical" "$("$VV" --matrix long --tab X --schema "$DATA/tiny.h5ad")" "category[string]"
        assert_eq_file_inline "matrix_long_filter" \
            "$("$VV" --matrix long --tab X --filter 'var == "gene3"' --tsv --no-header "$DATA/tiny.h5ad" | tr '\t\n' ',;')" \
            "cell0,gene3,86;cell1,gene3,84;"
    fi
    if [ -f "$DATA/tiny.csc.h5ad" ]; then
        assert_eq_file_inline "matrix_long_csc" "$("$VV" --matrix long --tab X --tsv --no-header "$DATA/tiny.csc.h5ad" | tr '\t\n' ',;')" \
            "cell0,gene0,1;cell0,gene3,2;cell1,gene1,3;cell2,gene2,4;cell2,gene3,5;"
    fi
    if [ -f "$DATA/tiny.dense.h5ad" ]; then
        assert_eq_file_inline "matrix_long_dense_count" \
            "$("$VV" --matrix long --tab X --count "$DATA/tiny.dense.h5ad")" \
            "$("$VV" --tab X --tsv --no-header "$DATA/tiny.dense.h5ad" | cut -f2- | tr '\t' '\n' | grep -cv '^0$')"
    fi
    if [ -f "$DATA/tiny.loom" ]; then
        assert_eq_file_inline "matrix_long_loom" "$("$VV" --matrix long --tab matrix --tsv -n 2 "$DATA/tiny.loom" | tr '\t\n' ',;')" \
            "CellID,Gene,value;c0,GeneA (ENS1),1;c0,GeneC,5;"
    fi
    if [ -f "$DATA/tiny.10x.h5" ]; then
        assert_eq_file_inline "matrix_long_10x" "$("$VV" --matrix long --tab matrix --tsv -n 2 "$DATA/tiny.10x.h5" | tr '\t\n' ',;')" \
            "barcode,feature,value;AAAC-1,GeneA (ENSG0A),1;AAAC-1,GeneC,3;"
    fi
    # Loom (stored genes × cells) and Cell Ranger (CSC by barcode) matrices
    # larger than the preview stream in full too, cells × genes, compared
    # value for value with h5py / scipy by tests/h5_matrix_export_check.py.
    if python3 -c "import h5py, numpy, scipy" 2>/dev/null; then
        bg_check h5_matrix_export_loom_10x python3 "$HERE/h5_matrix_export_check.py" "$VV" "$(bg_dir h5_matrix_export_loom_10x)"
    else
        echo "  skip  h5_matrix_export_loom_10x (needs: python3 h5py numpy scipy)"
    fi
    # libhdf5 is not thread-safe as distributions build it: vvg reads a second
    # copy of a tab on a worker (export, the Column tab) while the table reads
    # the first. Every HDF5-backed source holds one lock around its calls;
    # without it this check crashes (H5FL_fac_free assertion, SIGSEGV).
    H5TC="$(dirname "$VV")/h5_threads_check"
    H5VC="$(dirname "$VV")/h5_viewport_check"
    if [ -x "$H5VC" ]; then
        assert_exit_zero "hdf5_viewport_read_budget" "$H5VC"
    else
        echo "  skip  hdf5_viewport_read_budget (no $H5VC)"
    fi
    if [ -x "$H5TC" ]; then
        H5TF=()
        for f in tiny.h5ad tiny.csc.h5ad tiny.h5mu tiny.loom tiny.10x.h5 tiny.h5 \
                 tiny.cool tiny.mcool tiny.scool tiny.fast5; do
            [ -f "$DATA/$f" ] && H5TF+=("$DATA/$f")
        done
        assert_exit_zero "hdf5_reads_from_threads" "$H5TC" "${H5TF[@]}"
    else
        echo "  skip  hdf5_reads_from_threads (no $H5TC)"
    fi
    # Categorical obs columns decode to their string labels, not integer codes.
    # The dictionary cap (VV_CATEGORY_DICT_CAP, default 1,000,000 — raised from
    # 65536, which wrongly coded real high-cardinality columns like CRISPR
    # perturbation guides/targets) gates this; forcing it below the category
    # count falls back to "(codes)". (grp is a 3-category categorical.)
    CAT_HDR=$("$VV" --tab obs --tsv "$DATA/tiny.bigobs.h5ad" 2>/dev/null | head -1)
    CAT_ROW=$("$VV" --tab obs --tsv "$DATA/tiny.bigobs.h5ad" 2>/dev/null | sed -n '2p')
    refute_contains "h5ad_categorical_decoded"     "$CAT_HDR" "(codes)"
    assert_contains "h5ad_categorical_label_value" "$CAT_ROW" "$(printf '\tA\t')"
    CAT_CAP=$(VV_CATEGORY_DICT_CAP=2 "$VV" --tab obs --tsv "$DATA/tiny.bigobs.h5ad" 2>/dev/null | head -1)
    assert_contains "h5ad_categorical_cap_codes"   "$CAT_CAP" "grp (codes)"
fi

# Boolean matrices, frame lengths without X, MuData's joint matrices, a uint64
# fill value and float16.
if python3 -c "import h5py, numpy" 2>/dev/null; then
    AR="$TMP/arrays"; mkdir -p "$AR"
    python3 "$HERE/make_array_samples.py" "$AR"
    ar() { "$VV" --tsv "$@" 2>&1 | tr '\t\n' ',;'; }
    assert_eq_file_inline "hdf5_bool_matrix" "$(ar --tab /mask "$AR/bool.h5")" \
        "col0,col1,col2;true,false,true;false,false,true;true,true,false;false,true,false;"
    assert_eq_file_inline "h5ad_bool_x" "$(ar --tab X -n 2 "$AR/bool.h5ad")" "obs,g1,g2,g3;w,true,false,true;x,false,false,true;"
    assert_eq_file_inline "h5ad_bool_x_long" "$(ar --matrix long --tab 'X (long)' -n 2 "$AR/bool.h5ad")" "obs,var,value;w,g1,true;w,g3,true;"
    assert_eq_file_inline "h5ad_bool_obsm" "$(ar --tab 'obsm[flags]' -n 1 "$AR/bool.h5ad")" "obs,flags1,flags2;w,true,false;"
    assert_eq_file_inline "h5ad_uns_booleans" "$(ar --tab uns "$AR/bool.h5ad")" "key,value;both,true, false;off,false;on,true;"
    assert_eq_file_inline "h5ad_rows_without_x" \
        "$("$VV" --tsv --select key,value "$AR/nox.h5ad" | grep -E '^(obs|var)[[:space:]]' | tr '\t\n' ' ;')" \
        "obs 4 rows, 2 columns;var 3 rows, 2 columns;"
    assert_eq_file_inline "h5mu_joint_tabs" "$("$VV" --list-tabs "$AR/joint.h5mu" | head -6 | paste -sd' ' -)" \
        "summary obs var obsm[X_wnn] obsp[conn] uns"
    assert_eq_file_inline "h5mu_joint_obsm" "$(ar --tab 'obsm[X_wnn]' -n 1 "$AR/joint.h5mu")" "obs,X_wnn1,X_wnn2;w,0,1;"
    assert_eq_file_inline "h5mu_joint_obsp" "$(ar --tab 'obsp[conn]' -n 1 "$AR/joint.h5mu")" "i,j,obs_i,obs_j,weight;0,0,w,w,1;"
    assert_eq_file_inline "h5mu_matrix_long" "$(ar --matrix long --tab 'rna:X (long)' -n 2 "$AR/joint.h5mu")" "obs,var,value;w,g2,1;w,g3,2;"
    assert_eq_file_inline "zarr_uint64_fill" "$(ar --tab /u "$AR/fill.zarr")" \
        "value;1;9223372036854775813;18446744073709551615;18446744073709551615;"
    assert_eq_file_inline "numpy_float16" "$(ar "$AR/half.npy")" "c0,c1;0.5,1.5;nan,65504;2,-inf;"
    assert_eq_file_inline "numpy_float16_filter" "$(ar --filter 'c0 > 0.5' "$AR/half.npy")" "c0,c1;2,-inf;"
else
    echo "  skip  array samples (needs: python3 h5py numpy)"
fi

# anndata >= 0.13 encodes string columns + the DataFrame _index as
# `nullable-string-array` groups ({values, mask}) rather than plain string
# datasets. tiny.nullstr.h5ad is hand-written with h5py (version-independent) so
# this path is always covered, including the mask -> NA case (label 'beta').
if [ -f "$DATA/tiny.nullstr.h5ad" ]; then
    NS_OBS=$("$VV" --tsv --no-header --tab obs "$DATA/tiny.nullstr.h5ad" 2>/dev/null)
    # _index (nullable-string-array) is read: r0/r1/r2 present.
    assert_contains "nullstr_index_read"   "$NS_OBS" "$(printf 'r0\talpha')"
    # The masked value (label[1]='beta', mask=True) is NA -> empty, not 'beta'.
    assert_contains "nullstr_mask_is_null" "$(printf '%s\n' "$NS_OBS" | sed -n 2p)" "$(printf 'r1\t')"
    refute_contains "nullstr_masked_value_absent" "$NS_OBS" "beta"
    # var index (nullable-string-array) labels the X-preview columns.
    NS_X=$("$VV" --tsv --tab X "$DATA/tiny.nullstr.h5ad" 2>/dev/null | head -1)
    assert_contains "nullstr_var_index_labels_x" "$NS_X" "g0"
fi

# Boolean obs/var columns are stored as HDF5 enums {FALSE, TRUE}; they read
# as a bool column (not the old "?" fallback, nor the text "TRUE").
# tiny.h5ad var.mt = [F,F,T,F].
if [ -f "$DATA/tiny.h5ad" ]; then
    VAR_MT=$("$VV" --tab var --tsv "$DATA/tiny.h5ad" 2>&1)
    assert_contains "h5ad_bool_col_rendered"  "$VAR_MT" "true"
    refute_contains "h5ad_bool_col_not_qmark" "$VAR_MT" "?"
fi

# Generic HDF5 (.h5) — first tab is the hierarchy table; siblings are
# each 1D/2D dataset.
if [ -f "$DATA/tiny.h5" ]; then
    H5_SCH=$("$VV" --schema "$DATA/tiny.h5" 2>&1)
    assert_contains "h5_footer_format"       "$H5_SCH" "Format: HDF5 (hierarchy)"
    assert_contains "h5_footer_siblings"     "$H5_SCH" "+3 more tab(s)"
    H5_OUT=$("$VV" --color=never --no-interactive "$DATA/tiny.h5" 2>&1)
    assert_contains "h5_hierarchy_root"      "$H5_OUT" "/counts"
    TIMES=$(printf '\xc3\x97')   # × — assert_contains uses grep -F; bytes must be literal
    assert_contains "h5_hierarchy_matrix"    "$H5_OUT" "10 $TIMES 2"
    assert_contains "h5_hierarchy_dtype"     "$H5_OUT" "float64"
fi

# Malformed HDF5: a hostile AnnData whose /X "shape" attribute carries 16
# int64s and whose /obs "_index" is a 6-element string array. H5Aread fills
# one element per dataspace point, so the reader used to smash a fixed
# int64[2] / single-string buffer and segfault. Opening it must now exit 0
# (reads only the first two dims; treats the array string attr as absent).
if [ -f "$DATA/tiny.malformed.h5ad" ]; then
    assert_exit_zero "h5_malformed_shape_attr_no_crash" \
        "$VV" --schema "$DATA/tiny.malformed.h5ad"
    assert_exit_zero "h5_malformed_table_no_crash" \
        "$VV" --no-interactive --color=never "$DATA/tiny.malformed.h5ad"
fi

# Generic HDF5 1-D paging: the table view of a 1500-element 1-D
# dataset reads bounded blocks on demand and reports its full row count.
if [ -f "$DATA/tiny.big1d.h5" ]; then
    BIG1D=$("$VV" --no-interactive --color=never --tab /big "$DATA/tiny.big1d.h5" 2>&1)
    assert_contains "hdf5_1d_full_row_count" "$BIG1D" "Rows: 1500"
    BIG1D_ROWS=$("$VV" --tsv --no-header --tab /big "$DATA/tiny.big1d.h5" 2>/dev/null | wc -l | tr -d ' ')
    assert_eq_file_inline "hdf5_1d_export_full_rows" "$(echo $BIG1D_ROWS)" "1500"
    assert_eq_file_inline "hdf5_1d_count_full" "$("$VV" --count --tab /big "$DATA/tiny.big1d.h5")" "1500"
fi

# Enum column whose base integer type is 32 bytes wide. H5Tget_member_value
# writes one value in the base type, so decoding a member into a bare int64
# wrote 24 bytes past it. NOTE: these assertions do NOT discriminate on output
# alone — the member values are 0/1/2, whose low 8 little-endian bytes are
# correct either way, so the unfixed reader prints exactly the same names. The
# fixture earns its keep under the ASan/UBSan CI job, where the unfixed decode
# aborts with stack-buffer-overflow inside H5Tget_member_value. What the
# assertions below do guard is the decode itself: names must still resolve
# through a base type wider than int64, not fall back to raw numbers.
if [ -f "$DATA/tiny.wideenum.h5" ]; then
    WIDEENUM=$("$VV" --tsv --no-header --tab /grade "$DATA/tiny.wideenum.h5" 2>&1)
    assert_contains "hdf5_wide_enum_low"  "$WIDEENUM" "LOW"
    assert_contains "hdf5_wide_enum_mid"  "$WIDEENUM" "MID"
    assert_contains "hdf5_wide_enum_high" "$WIDEENUM" "HIGH"
    assert_exit_code "hdf5_wide_enum_exit" 0 "$VV" --tsv --tab /grade "$DATA/tiny.wideenum.h5"
fi

# NumPy .npz — valid archive (summary lists each array) plus a malformed one.
if [ -f "$DATA/tiny.npz" ]; then
    NPZ_OUT=$("$VV" --no-interactive --color=never "$DATA/tiny.npz" 2>&1)
    assert_contains "npz_summary_vec"    "$NPZ_OUT" "vec"
    assert_contains "npz_summary_mat"    "$NPZ_OUT" "mat"
    assert_contains "npz_summary_cube"   "$NPZ_OUT" "cube"
fi
if [ -f "$DATA/tiny.slices.npz" ] && command -v python3 >/dev/null 2>&1; then
    NPY_TUI=()
    [ -n "$TUI_PTY" ] && NPY_TUI=(--tui)
    bg_check numpy_leading_axis_slices python3 "$HERE/numpy_slice_check.py" "$VV" "$DATA/tiny.slices.npz" \
        "$(bg_dir numpy_leading_axis_slices)" "${NPY_TUI[@]}"
    # The same members deflated: read in order through the zip library (C
    # order) or whole on first use (Fortran order), slices stepped both ways.
    python3 - "$DATA/tiny.slices.npz" "$TMP/slices_deflated.npz" <<'PYEOF'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as src, zipfile.ZipFile(sys.argv[2], "w", zipfile.ZIP_DEFLATED) as dst:
    for info in src.infolist():
        dst.writestr(info.filename, src.read(info.filename))
PYEOF
    bg_check numpy_leading_axis_slices_deflated python3 "$HERE/numpy_slice_check.py" "$VV" "$TMP/slices_deflated.npz" \
        "$(bg_dir numpy_leading_axis_slices_deflated)" "${NPY_TUI[@]}"
fi
# .npz members are read when their tab is: a stored member from the mapped
# archive (its offset from the central directory, ZIP64 included), a deflated
# one inflated in order. Each array reads the same through every path.
if python3 -c "import numpy" 2>/dev/null; then
    python3 - "$TMP/npzpaths" <<'PYEOF'
import sys, io, struct, zipfile, numpy as np
d = sys.argv[1]
r = np.random.default_rng(3)
arrs = dict(c2=r.integers(-9, 9, (40, 7)).astype(np.int32), f2=np.asfortranarray(r.random((30, 5))),
            v=np.arange(3000.0), t3=r.integers(0, 99, (6, 4, 5)).astype(np.int16),
            s=np.array([b"ab", b"\xff", b"ok"] * 5), u=np.array(["é", "xyz", ""] * 4))
np.savez(d + "_stored.npz", **arrs)
np.savez_compressed(d + "_deflated.npz", **arrs)
for k, a in arrs.items():
    np.save(d + "_" + k + ".npy", a)
# The stored archive with every local-header offset moved into a ZIP64 extra
# field of the central directory (its 32-bit field 0xFFFFFFFF).
data = open(d + "_stored.npz", "rb").read()
eocd = data.rfind(b"PK\x05\x06")
cd_size, cd_off = struct.unpack("<II", data[eocd + 12:eocd + 20])
cd, out, p = data[cd_off:cd_off + cd_size], bytearray(), 0
while p < len(cd):
    nl, xl, cl = struct.unpack("<HHH", cd[p + 28:p + 34])
    hdr = bytearray(cd[p:p + 46])
    off = struct.unpack("<I", hdr[42:46])[0]
    hdr[42:46] = b"\xff\xff\xff\xff"
    extra = struct.pack("<HHQ", 1, 8, off) + cd[p + 46 + nl:p + 46 + nl + xl]
    hdr[30:32] = struct.pack("<H", len(extra))
    out += hdr + cd[p + 46:p + 46 + nl] + extra + cd[p + 46 + nl + xl:p + 46 + nl + xl + cl]
    p += 46 + nl + xl + cl
e = bytearray(data[eocd:])
e[12:16] = struct.pack("<I", len(out))
open(d + "_zip64.npz", "wb").write(data[:cd_off] + bytes(out) + data[cd_off + cd_size:eocd] + bytes(e))
PYEOF
    for K in c2 f2 v t3 s u; do
        # A 1-D array's column is named after it: v here, npzpaths_v as a .npy.
        WANT=$("$VV" --tsv --no-header "$TMP/npzpaths_$K.npy" | md5sum)
        for KIND in stored deflated zip64; do
            assert_eq_file_inline "npz_member_${KIND}_$K" \
                "$("$VV" --tab "$K" --tsv --no-header "$TMP/npzpaths_$KIND.npz" | md5sum)" "$WANT"
        done
        assert_eq_file_inline "npz_member_deflated_select_$K" \
            "$("$VV" --tab "$K" --select 1-2 --tail 3 --tsv --no-header "$TMP/npzpaths_deflated.npz" 2>/dev/null)" \
            "$("$VV" --select 1-2 --tail 3 --tsv --no-header "$TMP/npzpaths_$K.npy" 2>/dev/null)"
    done
    assert_contains "npy_export_names_its_slice" "$("$VV" --tsv "$TMP/npzpaths_t3.npy" 2>&1 >/dev/null)" \
        "reads slice 0 of"
    assert_eq_file_inline "npy_export_of_two_axes_is_quiet" "$("$VV" --tsv "$TMP/npzpaths_c2.npy" 2>&1 >/dev/null)" ""
fi
# A deflated member is inflated with checkpoints: a read behind the stream
# (a --tail after the |S type scan, a slice visited out of order) restarts
# from one and must return what the .npy does; a stream that ends early or
# fails inside a block is an error.
if python3 -c "import numpy" 2>/dev/null; then
    NPZ_SEEK_TUI=()
    [ -n "$TUI_PTY" ] && NPZ_SEEK_TUI=(--tui)
    bg_check npz_deflated_checkpoints run_with_timeout 300 python3 "$HERE/npz_seek_check.py" "$VV" "$(bg_dir npz_deflated_checkpoints)" "${NPZ_SEEK_TUI[@]}"
fi
# Duplicate member names: a ZIP can carry two members with the same name.
# numpy's np.load keeps the last (its central-directory dict overwrites earlier
# keys); vv kept the first, so it showed a different array than numpy and the
# second member was an unreachable, shadowed tab. vv now keeps the last (the
# "arr" member is (3,)=[1,2,3] then (5,)=[100..104]) and warns on stderr.
if [ -f "$DATA/tiny.dupmember.npz" ]; then
    DUP_ARR=$("$VV" --tab arr --count "$DATA/tiny.dupmember.npz" 2>/dev/null)
    assert_eq_file_inline "npz_dup_keeps_last_len" "$DUP_ARR" "5"
    DUP_FIRST=$("$VV" --tab arr --tsv --no-header "$DATA/tiny.dupmember.npz" 2>/dev/null | head -1)
    assert_eq_file_inline "npz_dup_keeps_last_value" "$DUP_FIRST" "100"
    DUP_SUMMARY=$("$VV" --schema "$DATA/tiny.dupmember.npz" 2>/dev/null)
    assert_contains "npz_dup_collapsed_to_two_arrays" "$DUP_SUMMARY" "Arrays: 2"
    DUP_WARN=$("$VV" --count "$DATA/tiny.dupmember.npz" 2>&1 1>/dev/null)
    assert_contains "npz_dup_warns" "$DUP_WARN" "appears more than once"
fi
# Wide .npz: a 2-D array with 5000 columns. An array tab reads the columns
# asked for, so every column is in the schema and exports write them all.
if [ -f "$DATA/tiny.wide.npz" ]; then
    # The array is a sibling tab (the summary tab opens first); --tab selects it.
    NPZ_WIDE=$("$VV" --no-interactive --color=never --tab wide \
        "$DATA/tiny.wide.npz" 2>&1)
    refute_contains "npz_wide_no_preview_footer" "$NPZ_WIDE" "showing first"
    assert_eq_file_inline "npz_wide_all_columns" \
        "$("$VV" --tab wide --list-columns "$DATA/tiny.wide.npz" | wc -l | tr -d ' ')" "5000"
    assert_eq_file_inline "npz_wide_export_last_column" \
        "$("$VV" --tab wide --tsv "$DATA/tiny.wide.npz" | cut -f5000 | tr '\n' ' ')" \
        "$("$VV" --tab wide --select c4999 --tsv "$DATA/tiny.wide.npz" | tr '\n' ' ')"
    assert_eq_file_inline "npz_wide_export_fields" \
        "$("$VV" --tab wide --tsv --no-header "$DATA/tiny.wide.npz" | awk -F'\t' '{print NF}' | sort -u)" "5000"
fi
# Past 65,536 columns an array tab is a preview: one Arrow field per column
# bounds the schema. Exports refuse it rather than drop columns.
python3 - "$TMP/wider.npy" <<'PYEOF'
import sys
rows, cols = 2, 70000
hdr = "{'descr': '|u1', 'fortran_order': False, 'shape': (%d, %d), }" % (rows, cols)
hdr += " " * (63 - (10 + len(hdr)) % 64) + "\n"
with open(sys.argv[1], "wb") as f:
    f.write(b"\x93NUMPY\x01\x00" + len(hdr).to_bytes(2, "little") + hdr.encode())
    f.write(bytes(i % 251 for i in range(rows * cols)))
PYEOF
NPY_WIDER=$("$VV" --no-interactive --color=never -c 3 "$TMP/wider.npy" 2>&1)
assert_contains "npy_wider_col_cap_footer" "$NPY_WIDER" "showing first 65536 of 70000 columns"
assert_exit_code "npy_wider_export_refused" 1 "$VV" --tsv "$TMP/wider.npy"
assert_contains "npy_wider_export_refused_msg" "$("$VV" --tsv "$TMP/wider.npy" 2>&1)" \
    "is a 2 × 65536 preview of a 2 × 70000"
# Shape whose sub-products overflow int64 while the array itself is empty.
# A single zero dimension makes the total element count zero, so the
# declared-size check passed for free — but the 3-D+ reader still collapses
# the trailing dimensions into a stride, and `392361265078550784 * 29`
# overflowed int64 doing it. Undefined behaviour, reachable just by opening
# the file (not only through the fuzz harness). Found by the .npy fuzzer.
if [ -f "$DATA/tiny.shapeovf.npz" ]; then
    SOVF=$("$VV" --tab a -n 1 "$DATA/tiny.shapeovf.npz" 2>&1 || true)
    assert_contains "npz_shape_subproduct_rejected" "$SOVF" "shape too large"
    assert_exit_code "npz_shape_subproduct_exit" 1 \
        "$VV" --tab a --count "$DATA/tiny.shapeovf.npz"
fi
# A bare .npy. README has documented it since the NumPy viewer landed, but no
# dispatch branch existed — `vv x.npy` answered "unrecognised file extension".
# Building the format registry surfaced the gap; a .npy is now opened as a
# one-entry archive through the same (fuzz-hardened) parser as .npz members.
if [ -f "$DATA/tiny.npz" ] && command -v python3 >/dev/null 2>&1; then
    python3 -c "
import zipfile, sys
z = zipfile.ZipFile('$DATA/tiny.npz')
n = [m for m in z.namelist() if m.startswith('vec')][0]
open('$TMP/bare.npy','wb').write(z.read(n))
"
    assert_exit_code "npy_bare_opens" 0 "$VV" --no-interactive "$TMP/bare.npy"
    NPY_OUT=$("$VV" --no-interactive --color=never "$TMP/bare.npy" 2>&1)
    assert_contains "npy_bare_footer" "$NPY_OUT" "Format: NumPy NPY"
    # Same values as the member inside the archive it came from.
    assert_eq_file_inline "npy_bare_matches_member" \
        "$("$VV" --tsv --no-header "$TMP/bare.npy" 2>/dev/null | paste -sd, -)" \
        "$("$VV" --tsv --no-header --tab vec "$DATA/tiny.npz" 2>/dev/null | paste -sd, -)"
    rm -f "$TMP/bare.npy"
fi

# Zero-row .npz: the per-column gather sized its scratch buffer to
# rows * item_size, so at zero rows the buffer was empty, its data() null, and
# the Fortran-order branch called memcpy(nullptr, ..., 0) — undefined even at
# zero length. Found by the .npy fuzzer. Both orders must open cleanly and
# report zero rows; under the ASan/UBSan CI job this is the regression test.
if [ -f "$DATA/tiny.zerorow.npz" ]; then
    for ZTAB in empty_f empty_c; do
        assert_exit_code "npz_zerorow_${ZTAB}_opens" 0 \
            "$VV" --no-interactive --color=never --tab "$ZTAB" \
            "$DATA/tiny.zerorow.npz"
        ZROWS=$("$VV" --count --tab "$ZTAB" "$DATA/tiny.zerorow.npz" 2>/dev/null)
        assert_eq_file_inline "npz_zerorow_${ZTAB}_count" "$ZROWS" "0"
    done
fi
# Malformed .npz: the member's .npy header declares shape (1000000000,) <f8
# (8 GB) but stores only 16 bytes. The reader derived element counts / byte
# offsets straight from the shape, driving an out-of-bounds read. vv must now
# reject it at open with a clear error instead of crashing or reading OOB.
if [ -f "$DATA/tiny.malformed.npz" ]; then
    NPZ_BAD=$("$VV" --schema "$DATA/tiny.malformed.npz" 2>&1 || true)
    assert_contains "npz_malformed_shape_rejected" "$NPZ_BAD" "shape"
    # Must fail cleanly (exit non-zero), never crash (signal → 128+).
    "$VV" --schema "$DATA/tiny.malformed.npz" >/dev/null 2>&1
    NPZ_RC=$?
    if [ "$NPZ_RC" -eq 0 ]; then
        FAIL=$((FAIL+1)); echo "  FAIL  npz_malformed_rejected_cleanly (accepted bad file)"
    elif [ "$NPZ_RC" -ge 128 ]; then
        FAIL=$((FAIL+1)); echo "  FAIL  npz_malformed_rejected_cleanly (crashed, signal $((NPZ_RC-128)))"
    else
        PASS=$((PASS+1)); echo "  ok    npz_malformed_rejected_cleanly"
    fi
fi

# NPZ allocation hint: the zip central-directory uncompressed_size is
# attacker-controllable. tiny.badsize.npz claims ~2 GiB for a 5-element array.
# vv must handle it gracefully — never a crash / OOM from reserving the bogus
# size. Whether the zip layer tolerates the size mismatch and reads the array
# (exit 0) or rejects it as malformed (clean non-zero) varies by minizip
# version, so accept either; the point is that it must not die by signal.
if [ -f "$DATA/tiny.badsize.npz" ]; then
    "$VV" --no-interactive --color=never "$DATA/tiny.badsize.npz" >/dev/null 2>&1
    BADSIZE_RC=$?
    if [ "$BADSIZE_RC" -lt 128 ]; then
        PASS=$((PASS+1)); echo "  ok    npz_badsize_no_crash"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  npz_badsize_no_crash (signal $((BADSIZE_RC-128)))"
    fi
fi

# samtools mpileup: 6-col single-sample + 9-col two-sample fixtures; tabix
# range query on the bgzipped variant.
if [ -f "$DATA/tiny.mpileup" ]; then
    MP_ROWS=$("$VV" --tsv --no-header "$DATA/tiny.mpileup" | wc -l | tr -d ' ')
    assert_eq_file_inline "mpileup_rows"           "$MP_ROWS" "4"
    MP_SCH=$("$VV" --schema "$DATA/tiny.mpileup" 2>&1)
    assert_contains "mpileup_footer_format"        "$MP_SCH" "Format: mpileup"
    assert_contains "mpileup_footer_samples_1"     "$MP_SCH" "Samples: 1"
    assert_contains "mpileup_col_chrom"            "$MP_SCH" "chrom"
    assert_contains "mpileup_col_depth"            "$MP_SCH" "depth"
    # --filter on the typed depth column.
    MP_FLT=$("$VV" --tsv --no-header --filter 'depth >= 12' "$DATA/tiny.mpileup" | wc -l | tr -d ' ')
    assert_eq_file_inline "mpileup_filter_by_depth" "$MP_FLT" "3"
fi
if [ -f "$DATA/tiny.multi.mpileup" ]; then
    MM_SCH=$("$VV" --schema "$DATA/tiny.multi.mpileup" 2>&1)
    assert_contains "mpileup_multi_footer_samples" "$MM_SCH" "Samples: 2"
    assert_contains "mpileup_multi_col_depth_1"    "$MM_SCH" "depth_1"
    assert_contains "mpileup_multi_col_depth_2"    "$MM_SCH" "depth_2"
fi
if [ -f "$DATA/tiny.mpileup.gz" ] && [ -f "$DATA/tiny.mpileup.gz.tbi" ]; then
    # -r is UCSC 0-based half-open for every format, so 1-based pileup pos 100
    # is selected by the window [99, 100). (samtools would say chr1:100-100.)
    MP_REG=$("$VV" --tsv --no-header -r chr1:99-100 "$DATA/tiny.mpileup.gz" | wc -l | tr -d ' ')
    assert_eq_file_inline "mpileup_tabix_one_pos"  "$MP_REG" "1"
fi

# --decode-pileup: typed per-allele counts on the same single-sample file.
if [ -f "$DATA/tiny.mpileup" ]; then
    DEC_SCH=$("$VV" --schema --decode-pileup "$DATA/tiny.mpileup" 2>&1)
    assert_contains "decode_footer_format"          "$DEC_SCH" "mpileup (decoded)"
    assert_contains "decode_col_A"                  "$DEC_SCH" "A "
    assert_contains "decode_col_mean_qual"          "$DEC_SCH" "mean_qual"
    assert_contains "decode_type_mean_qual_double"  "$DEC_SCH" "double"
    # First row (chr1:100, ref=A): bases ".+2AC.,,..C,c-1G,..", depth 12.
    # Decoder sees 10 ref-matches (.+,) + 2 mismatch-Cs (C,c) + ins=1 + del=1.
    # fwd events: the 7 forward-strand chars (. and uppercase mismatches).
    DEC=$("$VV" --tsv --no-header --decode-pileup --filter 'pos == 100' \
        --select "A,C,ins,del,fwd,rev" "$DATA/tiny.mpileup")
    assert_eq_file_inline "decode_row_chr1_100"     "$DEC" "10	2	1	1	7	5"
    # --filter on the inferred int columns from the decoded schema.
    DEC_C=$("$VV" --tsv --no-header --decode-pileup --filter 'C >= 2' \
        --select 'chrom,pos' "$DATA/tiny.mpileup" | wc -l | tr -d ' ')
    assert_eq_file_inline "decode_filter_C_2plus"   "$DEC_C" "2"
fi
# The delimited source discovers additional chunks only when ensure() advances
# it. Decoding must reach the last row and report parse errors after good chunks.
if command -v python3 >/dev/null 2>&1; then
    python3 - "$TMP" <<'PY'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
with (root / "multibatch.mpileup").open("w") as output:
    for i in range(80000):
        output.write(f"chr1\t{i + 1}\tA\t1\t.\tI\n")
with (root / "late-error.mpileup").open("w") as output:
    output.write((root / "multibatch.mpileup").read_text())
    output.write("chr1\t80001\tA\tbad-depth\t.\tI\n")
PY
    assert_eq_file_inline "decode_multibatch_count" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" --count --decode-pileup "$TMP/multibatch.mpileup")" "80000"
    assert_eq_file_inline "decode_multibatch_export" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" --tsv --no-header --decode-pileup \
            --select pos "$TMP/multibatch.mpileup" | wc -l | tr -d ' ')" "80000"
    assert_eq_file_inline "decode_multibatch_last_row" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" --tsv --no-header --decode-pileup \
            --filter 'pos == 80000' --select 'pos,A,mean_qual' "$TMP/multibatch.mpileup")" \
        "80000	1	40"
    assert_eq_file_inline "decode_multibatch_head" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" -n 2 --tsv --no-header --decode-pileup \
            --select pos "$TMP/multibatch.mpileup" | paste -sd, -)" "1,2"
    assert_eq_file_inline "decode_head_does_not_read_late_error" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" -n 2 --tsv --no-header --decode-pileup \
            --select pos "$TMP/late-error.mpileup" | paste -sd, -)" "1,2"
    assert_exit_code "decode_late_error_count" 1 env VV_CSV_BLOCK_MB=1 \
        "$VV" --count --decode-pileup "$TMP/late-error.mpileup"
    assert_exit_code "decode_late_error_export" 1 env VV_CSV_BLOCK_MB=1 \
        "$VV" --tsv --decode-pileup "$TMP/late-error.mpileup"
    assert_contains "decode_late_error_message" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" --count --decode-pileup \
            "$TMP/late-error.mpileup" 2>&1)" "decode-pileup:"
fi
# mean_qual alignment: every pileup element — a real base, a '*' deletion
# placeholder, or a '>'/'<' reference skip — carries exactly one quality char.
# The decoder skipped a refskip without advancing the quality index, so a base
# after one read the wrong quality; and it averaged a '*' placeholder's quality
# in as if it were a base. quals I/5/? are Phred 40/20/30, so the mean over the
# two real bases (A, C) must be (40+30)/2 = 35, ignoring the middle element.
PQ_RS="$TMP/pileup_refskip.mpileup"
printf 'chr1\t100\tA\t3\tA>C\tI5?\n' > "$PQ_RS"
PQ_RS_OUT=$("$VV" --tsv --no-header --decode-pileup --select mean_qual "$PQ_RS")
assert_eq_file_inline "decode_mean_qual_skips_refskip"   "$PQ_RS_OUT" "35"
PQ_DS="$TMP/pileup_delstar.mpileup"
printf 'chr1\t100\tA\t3\tA*C\tI5?\n' > "$PQ_DS"
PQ_DS_OUT=$("$VV" --tsv --no-header --decode-pileup --select mean_qual "$PQ_DS")
assert_eq_file_inline "decode_mean_qual_excludes_delstar" "$PQ_DS_OUT" "35"
# Multi-sample: --decode-pileup produces per-sample suffixed columns.
if [ -f "$DATA/tiny.multi.mpileup" ]; then
    DM_SCH=$("$VV" --schema --decode-pileup "$DATA/tiny.multi.mpileup" 2>&1)
    assert_contains "decode_multi_col_A_1"          "$DM_SCH" "A_1"
    assert_contains "decode_multi_col_A_2"          "$DM_SCH" "A_2"
    assert_contains "decode_multi_col_mean_qual_2"  "$DM_SCH" "mean_qual_2"
fi

# --pileup on a BAM file: htslib's bam_plp engine emits the same per-base
# pileup that `samtools mpileup` does (without -f / -B). The fixture has
# three reads spanning chr1:100-119 (20 positions); pos 105 carries a
# uniform G mismatch on all reads.
if [ -f "$DATA/tiny.bam" ]; then
    PL_ROWS=$("$VV" --tsv --no-header --pileup "$DATA/tiny.bam" | wc -l | tr -d ' ')
    assert_eq_file_inline "bam_pileup_rows"        "$PL_ROWS" "20"
    PL_SCH=$("$VV" --schema --pileup "$DATA/tiny.bam" 2>&1)
    assert_contains "bam_pileup_footer_format"     "$PL_SCH" "mpileup (from BAM)"
    assert_contains "bam_pileup_col_bases"         "$PL_SCH" "bases"
    # Range query: only emit positions within the requested span. vv's -r is
    # UCSC 0-based half-open for every format, so 1-based pileup pos 105 is the
    # window [104, 105) (samtools' own -r is 1-based: chr1:105-105).
    PL_REG=$("$VV" --tsv --no-header --pileup -r chr1:104-105 "$DATA/tiny.bam" | wc -l | tr -d ' ')
    assert_eq_file_inline "bam_pileup_region_one"  "$PL_REG" "1"
    # Compare a single row byte-for-byte against samtools mpileup if samtools is
    # in PATH (skip otherwise — CI doesn't always ship it). The pileup *content*
    # must match; only the -r convention differs (vv 0-based [104,105) selects
    # the same base as samtools' 1-based chr1:105-105).
    if require "samtools cross-check" samtools; then
        VV_OUT=$("$VV" --tsv --no-header --pileup -r chr1:104-105 "$DATA/tiny.bam")
        SAM_OUT=$(samtools mpileup -r chr1:105-105 "$DATA/tiny.bam" 2>/dev/null)
        assert_eq_file_inline "bam_pileup_matches_samtools" "$VV_OUT" "$SAM_OUT"
    fi
    # --decode-pileup composes: pos 105 has 3 reads, all G — so G=3,
    # other allele counts zero; fwd=2 (uppercase G), rev=1 (lowercase g).
    DEC_BAM=$("$VV" --tsv --no-header --pileup --decode-pileup \
        --filter 'pos == 105' --select 'A,C,G,T,N,fwd,rev' "$DATA/tiny.bam")
    assert_eq_file_inline "bam_pileup_decoded_chr1_105" "$DEC_BAM" "0	0	3	0	0	2	1"

    # Reference-aware pileup (-f/--fasta): the ref column is filled from the FASTA
    # and bases matching it render as . / , (like `samtools mpileup -f`).
    # tiny.pileup.fa's chr1 is all T over 100-119 except pos 105 (T) where every
    # read's G is a mismatch; pos 110 is lowercase 't' (ref column preserves case).
    if [ -f "$DATA/tiny.pileup.fa" ]; then
        PLF=$("$VV" --tsv --no-header --pileup -f "$DATA/tiny.pileup.fa" "$DATA/tiny.bam")
        assert_contains "bam_pileup_f_match"    "$(printf '%s\n' "$PLF" | sed -n 1p)"  "$(printf 'chr1\t100\tT\t2\t^].^],')"
        assert_contains "bam_pileup_f_mismatch" "$(printf '%s\n' "$PLF" | sed -n 6p)"  "$(printf 'chr1\t105\tT\t3\tGgG')"
        assert_contains "bam_pileup_f_refcase"  "$(printf '%s\n' "$PLF" | sed -n 11p)" "$(printf 'chr1\t110\tt\t3\t.,.')"
        # Byte-for-byte vs samtools mpileup -B -f (vv applies no BAQ), if present.
        if require "samtools cross-check" samtools; then
            assert_eq_file_inline "bam_pileup_f_matches_samtools" \
                "$PLF" "$(samtools mpileup -B -f "$DATA/tiny.pileup.fa" "$DATA/tiny.bam" 2>/dev/null)"
        fi
    fi
    # -f adds nothing to a plain BAM read without --pileup: a clean usage
    # error (exit 2), never a silently ignored flag. (On a CRAM it IS
    # meaningful — reference resolution — and is accepted; see below.)
    assert_exit_code "pileup_f_requires_pileup" 2 "$VV" -f "$DATA/tiny.pileup.fa" "$DATA/tiny.bam"

    # ── -r on BAM/CRAM ───────────────────────────────────────────────────────
    # A region query used to be a silent no-op here: vv ignored -r, returned
    # the whole file, and exited 0 — even for a contig the file doesn't have.
    # tiny.bam holds r1/r2 at 1-based POS 100 (20 bp) and r3 at 102 (17 bp).
    # vv's -r is UCSC 0-based half-open, samtools' is 1-based inclusive.
    BAM_ALL=$("$VV" --count "$DATA/tiny.bam")
    assert_eq_file_inline "bam_region_all_rows" "$BAM_ALL" "3"
    BAM_R=$("$VV" --tsv --no-header -r chr1:99-100 "$DATA/tiny.bam" | cut -f1 | tr '\n' ' ')
    assert_eq_file_inline "bam_region_window" "$BAM_R" "r1 r2 "
    # A window past every read must return nothing — the proof the filter runs.
    BAM_EMPTY=$("$VV" --count -r chr1:500-600 "$DATA/tiny.bam")
    assert_eq_file_inline "bam_region_empty_window" "$BAM_EMPTY" "0"
    # chr1 <-> 1 aliasing comes free from resolve_region_chroms.
    BAM_ALIAS=$("$VV" --count -r 1:99-105 "$DATA/tiny.bam" 2>/dev/null)
    assert_eq_file_inline "bam_region_chrom_alias" "$BAM_ALIAS" "3"
    # An unindexed BAM must fail cleanly, never fall back to a full scan.
    cp "$DATA/tiny.bam" "$TMP/noidx.bam"
    assert_exit_code "bam_region_needs_index" 1 "$VV" --count -r chr1:99-105 "$TMP/noidx.bam"
    rm -f "$TMP/noidx.bam"
    # Boundary parity with samtools: a read starting on the window's last base
    # is IN, one ending before its first base is OUT. This is also the
    # regression test for region_to_htslib's 0-based -> 1-based conversion.
    if require "samtools cross-check" samtools; then
        for W in 99-105 99-100 101-105 100-101; do
            S0=${W%-*}; S1=${W#*-}
            VVW=$("$VV" --tsv --no-header -r "chr1:$W" "$DATA/tiny.bam" | cut -f1)
            SAMW=$(samtools view "$DATA/tiny.bam" "chr1:$((S0+1))-$S1" | cut -f1)
            assert_eq_file_inline "bam_region_matches_samtools_$W" "$VVW" "$SAMW"
        done
        # --coords ncbi takes the samtools convention verbatim.
        VVN=$("$VV" --tsv --no-header --coords ncbi -r chr1:100-105 "$DATA/tiny.bam" | cut -f1)
        SAMN=$(samtools view "$DATA/tiny.bam" chr1:100-105 | cut -f1)
        assert_eq_file_inline "bam_region_coords_ncbi" "$VVN" "$SAMN"
    fi
fi

# CRAM: bases are stored as differences from a reference, so decoding needs
# one. -f/--fasta supplies it (htslib otherwise falls back to $REF_PATH /
# $REF_CACHE, often a network fetch). tiny.cram is the same three reads as
# tiny.bam, encoded against the committed tiny.pileup.fa.
if [ -f "$DATA/tiny.cram" ] && [ -f "$DATA/tiny.pileup.fa" ]; then
    CRAM_N=$("$VV" --count -f "$DATA/tiny.pileup.fa" "$DATA/tiny.cram")
    assert_eq_file_inline "cram_reads_with_reference" "$CRAM_N" "3"
    CRAM_SEQ=$("$VV" --tsv --no-header -f "$DATA/tiny.pileup.fa" \
        --select QNAME,SEQ "$DATA/tiny.cram" | head -1)
    assert_eq_file_inline "cram_seq_decoded" "$CRAM_SEQ" \
        "$(printf 'r1\tTTTTTGTTTTTTTTTTTTTT')"
    CRAM_R=$("$VV" --tsv --no-header -f "$DATA/tiny.pileup.fa" \
        -r chr1:99-100 "$DATA/tiny.cram" | cut -f1 | tr '\n' ' ')
    assert_eq_file_inline "cram_region_window" "$CRAM_R" "r1 r2 "
    if require "samtools cross-check" samtools; then
        CVV=$("$VV" --tsv --no-header -f "$DATA/tiny.pileup.fa" \
            -r chr1:99-105 "$DATA/tiny.cram" | cut -f1)
        CSAM=$(samtools view -T "$DATA/tiny.pileup.fa" "$DATA/tiny.cram" \
            chr1:100-105 | cut -f1)
        assert_eq_file_inline "cram_region_matches_samtools" "$CVV" "$CSAM"
    fi
    # --index: an index kept elsewhere (the file's directory read-only).
    # Without it the copy has no index beside it and -r is refused.
    mkdir -p "$TMP/noidx" "$TMP/idx"
    cp "$DATA/tiny.cram" "$TMP/noidx/tiny.cram"
    cp "$DATA/tiny.cram.crai" "$TMP/idx/elsewhere.crai"
    assert_exit_code "cram_region_without_index" 1 \
        "$VV" -f "$DATA/tiny.pileup.fa" -r chr1:99-100 "$TMP/noidx/tiny.cram"
    CRAM_IX=$("$VV" --tsv --no-header -f "$DATA/tiny.pileup.fa" --index "$TMP/idx/elsewhere.crai" \
        -r chr1:99-100 "$TMP/noidx/tiny.cram" | cut -f1 | tr '\n' ' ')
    assert_eq_file_inline "cram_region_index_elsewhere" "$CRAM_IX" "r1 r2 "
fi
# A CRAM whose recorded reference is missing (tiny.noref.cram: UR points at
# /nonexistent). REF_PATH / REF_CACHE point nowhere, so htslib cannot fetch
# it by MD5. Without a reference: an error that names the recorded path; -f
# decodes; a "reference =" line of the config whose contigs match is used
# (a non-matching one before it is skipped); the reads and pileup decode.
if [ -f "$DATA/tiny.noref.cram" ] && [ -f "$DATA/tiny.pileup.fa" ]; then
    NOREF="REF_PATH=$TMP/noref-none REF_CACHE=$TMP/noref-none"
    NR_ERR=$(env $NOREF "$VV" --count "$DATA/tiny.noref.cram" 2>&1 >/dev/null | grep '^vv:')
    assert_contains "cram_noref_error" "$NR_ERR" \
        "the reads cannot be decoded without the reference FASTA the file was written against (recorded: /nonexistent/tiny.pileup.fa, not found)"
    assert_exit_code "cram_noref_exit" 1 env $NOREF "$VV" --count "$DATA/tiny.noref.cram"
    assert_eq_file_inline "cram_noref_with_f" \
        "$(env $NOREF "$VV" --count -f "$DATA/tiny.pileup.fa" "$DATA/tiny.noref.cram" 2>/dev/null)" "3"
    mkdir -p "$TMP/refcfg/vv"
    printf 'reference = %s\nreference = %s\n' "$DATA/tiny.fa" "$DATA/tiny.pileup.fa" > "$TMP/refcfg/vv/config"
    NR_OUT=$(env $NOREF XDG_CONFIG_HOME="$TMP/refcfg" "$VV" --count "$DATA/tiny.noref.cram" 2>"$TMP/refcfg.err")
    assert_eq_file_inline "cram_config_reference_rows" "$NR_OUT" "3"
    assert_contains "cram_config_reference_note" "$(cat "$TMP/refcfg.err")" "tiny.pileup.fa (its 2 contigs match tiny.noref.cram)"
    assert_eq_file_inline "cram_config_reference_pileup" \
        "$(env $NOREF XDG_CONFIG_HOME="$TMP/refcfg" "$VV" --pileup --tsv --no-header -n 1 "$DATA/tiny.noref.cram" 2>/dev/null)" \
        "$(printf 'chr1\t100\tT\t2\t^].^],\tII')"
    # -f wins over the config.
    assert_eq_file_inline "cram_config_reference_f_wins" \
        "$(env $NOREF XDG_CONFIG_HOME="$TMP/refcfg" "$VV" --count -f "$DATA/tiny.pileup.fa" "$DATA/tiny.noref.cram" 2>&1)" "3"
fi

# ── --tags: BAM/CRAM/SAM aux tags as typed columns ─────────────────────────────
# tiny.bam carries NM:i / AS:i / BC:Z on every read and Xf:f on r1/r3 only.
if [ -f "$DATA/tiny.bam" ]; then
    # Each named tag becomes a column; a read without the tag (r2's Xf) is null.
    TAGS_OUT=$("$VV" --tsv --no-header --tags NM,AS,BC,Xf \
        --select QNAME,NM,AS,BC,Xf "$DATA/tiny.bam")
    assert_eq_file_inline "bam_tags_values" "$TAGS_OUT" \
        "$(printf 'r1\t1\t98\tAAAA\t0.5\nr2\t1\t98\tCCCC\t\nr3\t0\t100\tGGGG\t0.9')"
    # Column type follows the SAM type code, not a blanket string.
    TAGS_SCH=$("$VV" --schema --tags NM,BC,Xf "$DATA/tiny.bam" 2>&1)
    assert_contains "bam_tags_int_type"    "$TAGS_SCH" "$(printf 'NM      int64')"
    assert_contains "bam_tags_string_type" "$TAGS_SCH" "$(printf 'BC      string')"
    # SAM type 'f' is single precision: a float column, so 0.9 exports as 0.9.
    assert_contains "bam_tags_float_type"  "$TAGS_SCH" "$(printf 'Xf      float')"
    # Typed column means a numeric --filter compares numbers, not text.
    TAGS_FILTER=$("$VV" --tsv --no-header --tags NM --select QNAME \
        --filter 'NM <= 0' "$DATA/tiny.bam" | tr '\n' ' ')
    assert_eq_file_inline "bam_tags_numeric_filter" "$TAGS_FILTER" "r3 "
    # A read missing the tag is null, so --describe counts it.
    TAGS_DESC=$("$VV" --describe --tags Xf --select Xf "$DATA/tiny.bam" 2>&1)
    assert_contains "bam_tags_null_for_absent" "$TAGS_DESC" "Xf"
    # A malformed tag name is rejected before any output.
    assert_exit_code "bam_tags_bad_name_exits_1" 1 "$VV" --tags NMX "$DATA/tiny.bam"
    # --tags does not apply to a non-alignment file, and not with --pileup.
    assert_exit_code "bam_tags_non_alignment_exits_1" 1 "$VV" --tags NM "$DATA/tiny.parquet"
    assert_exit_code "bam_tags_with_pileup_exits_1"   1 "$VV" --tags NM --pileup "$DATA/tiny.bam"
    TAGS_NONALN_ERR=$("$VV" --tags NM "$DATA/tiny.parquet" 2>&1 || true)
    assert_contains "bam_tags_non_alignment_message" "$TAGS_NONALN_ERR" "BAM/CRAM/SAM"
fi

# --tags on a plain .sam is routed through htslib so aux fields decode into typed
# columns (rather than the delimited text reader). A B-array tag renders as
# `subtype:v1,v2,…`, exercising the array formatter.
BTAG_SAM="$TMP/btags.sam"
{
    printf '@HD\tVN:1.6\n'
    printf '@SQ\tSN:chr1\tLN:1000\n'
    printf 'r1\t0\tchr1\t100\t60\t5M\t*\t0\t0\tACGTA\tIIIII\tNM:i:2\tZB:B:i,10,20,30\n'
} > "$BTAG_SAM"
SAM_TAGS=$("$VV" --tsv --no-header --tags NM,ZB --select QNAME,NM,ZB "$BTAG_SAM")
assert_eq_file_inline "sam_tags_via_htslib" "$SAM_TAGS" \
    "$(printf 'r1\t2\ti:10,20,30')"

# CRAM inherits tiny.bam's tags (same reads, re-encoded).
if [ -f "$DATA/tiny.cram" ] && [ -f "$DATA/tiny.pileup.fa" ]; then
    CRAM_TAGS=$("$VV" --tsv --no-header -f "$DATA/tiny.pileup.fa" \
        --tags NM,BC --select QNAME,NM,BC "$DATA/tiny.cram")
    assert_eq_file_inline "cram_tags_values" "$CRAM_TAGS" \
        "$(printf 'r1\t1\tAAAA\nr2\t1\tCCCC\nr3\t0\tGGGG')"
fi

# --seq-stats: one pass over a FASTA / FASTQ, one row (count, total / min /
# mean / max length, N50, GC over A/C/G/T/U, Q20 / Q30 share for FASTQ).
# tiny.fq: 3 reads of 16 + 8 + 3 bases; tiny.fa: 3 records of 32 + 19 + 12.
assert_eq_file_inline "seq_stats_fastq" \
    "$("$VV" --seq-stats --tsv --no-header --select num_seqs,sum_len,min_len,avg_len,max_len,n50,q20_pct "$DATA/tiny.fq")" \
    "$(printf '3\t27\t3\t9\t16\t16\t100')"
assert_eq_file_inline "seq_stats_fastq_gz_same" \
    "$("$VV" --seq-stats --tsv --no-header --select 2- "$DATA/tiny.fq.gz")" \
    "$("$VV" --seq-stats --tsv --no-header --select 2- "$DATA/tiny.fq")"
assert_eq_file_inline "seq_stats_fasta" \
    "$("$VV" --seq-stats --tsv --no-header --select format,type,num_seqs,sum_len,n50,q20_pct "$DATA/tiny.fa")" \
    "$(printf 'FASTA\tDNA\t3\t63\t32\t')"
SS="$TMP/seqstats"; mkdir -p "$SS"
printf '>p1\nMKVLAAGIVGLLLAQWE\n>p2\nMSTNPKPQRKTKRNTNRRPQDVK\n' > "$SS/p.faa"
printf '>r1\nACGUACGU\n>r2\nGGCC\n' > "$SS/r.fa"
printf '@a\nACGTN\n+\n!+5?I\n' > "$SS/q.fq"
: > "$SS/empty.fq"
printf '@a\nACGT\n+\nII\n' > "$SS/bad.fq"
assert_eq_file_inline "seq_stats_protein" "$("$VV" --seq-stats --tsv --no-header --select type,gc_pct "$SS/p.faa")" "$(printf 'Protein\t')"
assert_eq_file_inline "seq_stats_rna_gc"  "$("$VV" --seq-stats --tsv --no-header --select type,gc_pct "$SS/r.fa")" "$(printf 'RNA\t66.66666666666667')"
# Quals ! + 5 ? I = Phred 0 10 20 30 40: Q20 3/5, Q30 2/5; GC 2 of ACGT (N out).
assert_eq_file_inline "seq_stats_q20_q30_gc" \
    "$("$VV" --seq-stats --tsv --no-header --select gc_pct,q20_pct,q30_pct "$SS/q.fq")" "$(printf '50\t60\t40')"
assert_eq_file_inline "seq_stats_empty" "$("$VV" --seq-stats --tsv --no-header --select num_seqs,n50 "$SS/empty.fq")" "$(printf '0\t')"
assert_exit_code "seq_stats_malformed_exit1" 1 "$VV" --seq-stats "$SS/bad.fq"
assert_exit_code "seq_stats_non_fastx_exit1" 1 "$VV" --seq-stats "$DATA/tiny.bed"
assert_exit_code "seq_stats_markdown_exit1"  1 "$VV" --seq-stats --no-interactive "$HERE/../README.md"

# ── --contigs: reference sequences + assembly detection ────────────────────────
# The header's @SQ / ##contig records become a (name, length) table without
# reading any records; it composes with --tsv / --json / --sort / --filter.
if [ -f "$DATA/tiny.bam" ]; then
    BAM_CTG=$("$VV" --contigs --tsv "$DATA/tiny.bam")
    assert_eq_file_inline "contigs_bam" "$BAM_CTG" \
        "$(printf 'name\tlength\tmapped\tunmapped\nchr1\t1000\t3\t0\nchr2\t1000\t0\t0')"
    assert_eq_file_inline "contigs_bam_count" "$("$VV" --contigs --count "$DATA/tiny.bam")" "2"
    # JSON form for machine consumers.
    BAM_CTG_JSON=$("$VV" --contigs --ndjson "$DATA/tiny.bam" | head -1)
    assert_eq_file_inline "contigs_ndjson" "$BAM_CTG_JSON" '{"name": "chr1", "length": 1000, "mapped": 3, "unmapped": 0}'
    # Composes with --filter on the numeric length column.
    BAM_CTG_F=$("$VV" --contigs --tsv --no-header --select name --filter 'length >= 1000' "$DATA/tiny.bam" | tr '\n' ' ')
    assert_eq_file_inline "contigs_filter_length" "$BAM_CTG_F" "chr1 chr2 "
fi
if [ -f "$DATA/tiny.cram" ]; then
    # CRAM: the @SQ lines are in the header, so no reference FASTA is needed.
    CRAM_CTG=$("$VV" --contigs --tsv --no-header "$DATA/tiny.cram" | cut -f1 | tr '\n' ' ')
    assert_eq_file_inline "contigs_cram_no_ref" "$CRAM_CTG" "chr1 chr2 "
fi
if [ -f "$DATA/tiny.vcf.gz" ]; then
    VCF_CTG=$("$VV" --contigs --tsv --no-header "$DATA/tiny.vcf.gz" 2>/dev/null | cut -f1 | tr '\n' ' ')
    assert_eq_file_inline "contigs_vcf" "$VCF_CTG" "chr1 chr2 "
fi
# With an index that counts records (.bai / .csi, .tbi), --contigs adds them
# per sequence — mapped / unmapped for alignments (samtools idxstats), records
# for variants (bcftools index --stats) — and --count with nothing narrowing
# the rows takes the index total instead of reading every record. A CRAM
# index holds no counts, so CRAM keeps the two columns. tiny.unmapped.bam has
# 3 + 1 mapped, 2 placed-unmapped and 3 unplaced reads (samtools: 9 records).
UMB="$DATA/tiny.unmapped.bam"
if [ -f "$UMB" ]; then
    assert_eq_file_inline "contigs_index_counts" "$("$VV" --contigs --tsv "$UMB")" \
        "$(printf 'name\tlength\tmapped\tunmapped\nchr1\t1000\t3\t0\nchr2\t1000\t1\t2')"
    assert_contains "contigs_unplaced_unmapped" "$("$VV" --contigs --color=never "$UMB")" \
        "Unmapped without a position: 3"
    assert_eq_file_inline "count_from_index"        "$("$VV" --count "$UMB")" "9"
    assert_eq_file_inline "count_filter_still_reads" "$("$VV" --count --filter 'FLAG has UNMAP' "$UMB")" "5"
    assert_eq_file_inline "count_region_still_reads" "$("$VV" --count -r chr2 "$UMB")" "3"
fi
if [ -f "$DATA/tiny.cram" ]; then
    assert_eq_file_inline "contigs_cram_no_counts" \
        "$("$VV" --contigs --list-columns "$DATA/tiny.cram" | tr '\n' ' ')" "name length "
fi
if [ -f "$DATA/tiny.vcf.gz.tbi" ]; then
    assert_eq_file_inline "contigs_vcf_records" \
        "$("$VV" --contigs --tsv --no-header --select name,records "$DATA/tiny.vcf.gz" 2>/dev/null | tr '\t\n' ':,')" \
        "chr1:3,chr2:1,"
    assert_eq_file_inline "count_vcf_from_index" "$("$VV" --count "$DATA/tiny.vcf.gz" 2>/dev/null)" "4"
fi

# Assembly detection keys on the length of chr1 (a distinctive per-assembly
# value); a synthetic GRCh38-length header is recognised.
CTGSAM="$TMP/grch38.sam"
{
    printf '@HD\tVN:1.6\n'
    printf '@SQ\tSN:chr1\tLN:248956422\n'
    printf '@SQ\tSN:chr2\tLN:242193529\n'
    printf 'r1\t0\tchr1\t100\t60\t5M\t*\t0\t0\tACGTA\tIIIII\n'
} > "$CTGSAM"
CTG_ASM=$("$VV" --contigs --color=never "$CTGSAM" 2>&1)
assert_contains "contigs_assembly_grch38" "$CTG_ASM" "GRCh38"
assert_contains "contigs_assembly_species" "$CTG_ASM" "Homo sapiens"
# The footer also summarises the rest of the header: sort order, read groups,
# their distinct samples, and the distinct @PG programs (PN + VN, else ID).
CTGRICH="$TMP/rich.sam"
{
    printf '@HD\tVN:1.6\tSO:coordinate\n'
    printf '@SQ\tSN:chr1\tLN:248956422\n'
    for i in 1 2 3 4 5; do printf '@RG\tID:rg%s\tSM:S%s\n' "$i" "$i"; done
    printf '@RG\tID:rg6\tSM:S1\n'
    printf '@PG\tID:bwa\tPN:bwa\tVN:0.7.17\n'
    printf '@PG\tID:st\tPN:samtools\tPP:bwa\tVN:1.19\n'
    printf '@PG\tID:st.1\tPN:samtools\tPP:st\tVN:1.19\n'
    printf '@PG\tID:markdup\tPP:st.1\n'
    printf 'r1\t0\tchr1\t100\t60\t5M\t*\t0\t0\tACGTA\tIIIII\n'
} > "$CTGRICH"
CTG_RICH=$("$VV" --contigs --color=never "$CTGRICH" 2>&1 | tail -1)
assert_eq_file_inline "contigs_header_summary" "$CTG_RICH" \
    "Reference sequences: 1  |  Assembly: GRCh38 / hg38 (Homo sapiens)  |  Sorted: coordinate  |  Read groups: 6  |  Samples: S1, S2, S3, … (5)  |  Programs: bwa 0.7.17, samtools 1.19, markdup"
CTG_BCF=$("$VV" --contigs --color=never "$DATA/tiny.samples.bcf" 2>&1 | tail -1)
assert_eq_file_inline "contigs_vcf_samples" "$CTG_BCF" "Reference sequences: 1  |  Samples: S1, S2  |  Counts: from the index"
# Errors: not an alignment/variant file, and combinations that read records.
assert_exit_code "contigs_non_genomic_exits_1" 1 "$VV" --contigs "$DATA/tiny.parquet"
CTG_NG_ERR=$("$VV" --contigs "$DATA/tiny.parquet" 2>&1 || true)
assert_contains "contigs_non_genomic_message" "$CTG_NG_ERR" "BAM/CRAM/SAM and VCF/BCF"
assert_exit_code "contigs_with_region_exits_1"  1 "$VV" --contigs -r chr1 "$CTGSAM"
assert_exit_code "contigs_with_pileup_exits_1"  1 "$VV" --contigs --pileup "$CTGSAM"

# ── --gt-stats: per-variant genotype aggregates ───────────────────────────────
# A VCF-text multi-sample fixture with known genotypes; the counts and allele
# totals are checked by hand below.
GTVCF="$TMP/gt.vcf"
{
    printf '##fileformat=VCFv4.2\n'
    printf '##FORMAT=<ID=GT,Number=1,Type=String,Description="Genotype">\n'
    printf '##FORMAT=<ID=DP,Number=1,Type=Integer,Description="Depth">\n'
    printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\tS3\n'
    # het + hom_alt + missing: n_het=1 n_hom_ref=0 n_hom_alt=1 n_miss=1 AC=3 AN=4 AF=0.75 called=2/3
    printf 'chr1\t100\trs1\tA\tG\t30\tPASS\t.\tGT:DP\t0/1:10\t1/1:8\t./.:0\n'
    # hom_ref + het + hom_alt: n_het=1 n_hom_ref=1 n_hom_alt=1 AC=3 AN=6 AF=0.5 called=3/3
    printf 'chr1\t200\trs2\tC\tT\t40\tPASS\t.\tGT:DP\t0/0:20\t0/1:15\t1/1:12\n'
    # compound het (1/2) + hom_alt(2/2) + hom_ref: het=1 hom_ref=1 hom_alt=1 AC=4 AN=6
    printf 'chr1\t300\t.\tA\tG,T\t.\tPASS\t.\tGT\t1/2\t2/2\t0/0\n'
} > "$GTVCF"
GT_OUT=$("$VV" --tsv --no-header --gt-stats \
    --select POS,n_called,n_het,n_hom_ref,n_hom_alt,n_missing,AC,AN,AF,call_rate "$GTVCF")
assert_eq_file_inline "gt_stats_vcf_rows" "$GT_OUT" "$(printf \
'100\t2\t1\t0\t1\t1\t3\t4\t0.75\t0.6666666666666666\n200\t3\t1\t1\t1\t0\t3\t6\t0.5\t1\n300\t3\t1\t1\t1\t0\t4\t6\t0.6666666666666666\t1')"
# Numeric filter and sort work on the computed columns.
GT_HIAF=$("$VV" --tsv --no-header --gt-stats --select POS --filter 'AF >= 0.75' "$GTVCF" | tr '\n' ' ')
assert_eq_file_inline "gt_stats_filter_af" "$GT_HIAF" "100 "
GT_SORT=$("$VV" --tsv --no-header --gt-stats --select POS --sort n_missing:desc "$GTVCF" | head -1)
assert_eq_file_inline "gt_stats_sort_missing" "$GT_SORT" "100"

# Binary and extension columns: BINARY as its text when printable UTF-8, else
# 0x-hex (never raw bytes: they broke the table and reached the terminal);
# arrow.uuid as 8-4-4-4-12, arrow.json as its text, arrow.bool8 as true /
# false (a JSON boolean in --json). --sort gathered rows with a builder Arrow
# cannot make for an extension type, so any sort of such a table aborted;
# --distinct merged blobs of equal length ("<binary 4B>").
for EXT in "$DATA/tiny.ext.arrow" "$DATA/tiny.ext.parquet"; do
    [ -f "$EXT" ] || continue
    en=$(basename "$EXT")
    assert_eq_file_inline "ext_tsv [$en]" "$("$VV" --tsv --no-header "$EXT" | tr '\t\n' '|;')" \
        '1|0x00016162|0x780079|0x00000000|00000000-0000-0000-0000-000000000000|"{""a"": 1}"|true;2|0xfffe0a09||0x01020304|00000000-0000-0000-0000-000000001111|[1,2]|false;3|plain||abcd|00000000-0000-0000-0000-000000002222||;'
    assert_eq_file_inline "ext_table_no_raw_bytes [$en]" \
        "$("$VV" --no-interactive --color=never -w 40 "$EXT" | LC_ALL=C grep -c "$(printf '[\001-\010\016-\037]')")" "0"
    for sc in bin fsb uuid js b8; do
        assert_exit_code "ext_sort_$sc [$en]" 0 "$VV" --sort "$sc" --count "$EXT"
    done
    assert_eq_file_inline "ext_sort_uuid_desc [$en]" \
        "$("$VV" --sort uuid:desc --tsv --no-header --select id "$EXT" | tr '\n' ' ')" "3 2 1 "
    assert_eq_file_inline "ext_distinct_blobs [$en]" "$("$VV" --distinct --select bin --count "$EXT")" "3"
done
if [ -f "$DATA/tiny.ext.arrow" ] && command -v python3 >/dev/null 2>&1; then
    assert_eq_file_inline "ext_json_bool8" \
        "$("$VV" --json --select b8 "$DATA/tiny.ext.arrow" | python3 -c 'import json,sys; print([r["b8"] for r in json.load(sys.stdin)])')" \
        "[True, False, None]"
    "$VV" --distinct --select uuid,b8 --arrow "$TMP/ext_distinct.arrow" "$DATA/tiny.ext.arrow" 2>/dev/null
    assert_contains "ext_distinct_keeps_type" "$("$VV" --schema "$TMP/ext_distinct.arrow")" "extension<arrow.uuid>"
fi

# --json / --ndjson write nested values as JSON: list / fixed-size list →
# array, struct → object, map → object with the key as text, dictionary →
# its decoded value; nulls at any level → null. They were quoted strings of
# the display form ("[x, y]"), so a consumer had to re-parse them.
JV_ARROW="$DATA/tiny.jsonvals.arrow"
if [ -f "$JV_ARROW" ]; then
    assert_eq_file_inline "json_nested_values" "$("$VV" --ndjson "$JV_ARROW")" \
'{"id": 1, "st": {"a": 1, "b": ["x", "y"]}, "ms": {"k1": 1, "k2": 2}, "mi": {"1": "one"}, "ls": [{"p": 1.5, "q": true}], "fl": [1, 2], "dc": "a", "li": [1, 2, 3]}
{"id": 2, "st": null, "ms": null, "mi": {"2": null}, "ls": [], "fl": null, "dc": "b", "li": [null]}
{"id": 3, "st": {"a": null, "b": null}, "ms": {}, "mi": null, "ls": null, "fl": [3.5, null], "dc": null, "li": null}
{"id": 4, "st": {"a": 4, "b": []}, "ms": {"k": null}, "mi": {"-4": "minus"}, "ls": [null, {"p": null, "q": false}], "fl": [4, 5], "dc": "a", "li": []}
{"id": 5, "st": {"a": 5, "b": [null, "q\"uote"]}, "ms": {"tab\t": 5}, "mi": {}, "ls": [{"p": 0.1, "q": null}], "fl": [6, 7], "dc": "c", "li": [4]}
{"id": 6, "st": {"a": -6, "b": ["z"]}, "ms": {"z": 6}, "mi": {"6": "six", "7": "seven"}, "ls": [{"p": -2, "q": true}, {"p": 1e+300, "q": false}], "fl": [8, 9.25], "dc": "b", "li": [5, 6]}'
    # Rows past the first batch / row group sit at non-zero list offsets.
    for f in "$JV_ARROW" "$DATA/tiny.jsonvals.parquet"; do
        assert_eq_file_inline "json_nested_offsets [$(basename "$f")]" \
            "$("$VV" --ndjson --select id,st,ls,li --filter 'id >= 5' "$f")" \
'{"id": 5, "st": {"a": 5, "b": [null, "q\"uote"]}, "ls": [{"p": 0.1, "q": null}], "li": [4]}
{"id": 6, "st": {"a": -6, "b": ["z"]}, "ls": [{"p": -2, "q": true}, {"p": 1e+300, "q": false}], "li": [5, 6]}'
    done
    if command -v python3 >/dev/null 2>&1; then
        assert_eq_file_inline "json_nested_parses" \
            "$("$VV" --json --sort id:desc "$DATA/tiny.jsonvals.parquet" | python3 -c 'import json,sys; r=json.load(sys.stdin); print(len(r), r[0]["ls"][1]["p"], r[1]["ms"], r[4]["fl"])')" \
            "6 1e+300 {'tab\\t': 5} [None, None]"
    fi
fi

# `in @file`: set members from a file — one per line, first tab field,
# trimmed, blank lines skipped, gzip / zstd by magic. tiny.parquet has 12 chr1
# and 8 chr2 rows; Start 100 and 1100 appear on 4 rows.
printf 'chr1\n\n  chr3 \nchrX\textra\n' > "$TMP/in_ids.txt"
gzip -c "$TMP/in_ids.txt" > "$TMP/in_ids.txt.gz"
printf '100\n1100\n' > "$TMP/in_pos.txt"
cp "$TMP/in_ids.txt" "$TMP/in ids spaced.txt"
for ic in "Chr in @$TMP/in_ids.txt|12" "Chr in @$TMP/in_ids.txt.gz|12" \
          "Chr not in @$TMP/in_ids.txt|8" "Start in @$TMP/in_pos.txt|4" \
          "Chr in @\"$TMP/in ids spaced.txt\" and Start > 1000|11" \
          'Chr in ("chr2")|8' 'Start in (100, 1100)|4'; do
    ie=${ic%|*}; iw=${ic##*|}
    assert_eq_file_inline "filter_in_file: ${ie#*@}" "$("$VV" --count --filter "$ie" "$DATA/tiny.parquet")" "$iw"
done
if command -v zstd >/dev/null 2>&1; then
    zstd -qf "$TMP/in_ids.txt" -o "$TMP/in_ids.txt.zst"
    assert_eq_file_inline "filter_in_file_zst" \
        "$("$VV" --count --filter "Chr in @$TMP/in_ids.txt.zst" "$DATA/tiny.parquet")" "12"
fi
assert_exit_code "filter_in_file_missing" 1 "$VV" --count --filter "Chr in @$TMP/nope.txt" "$DATA/tiny.parquet"
: > "$TMP/in_empty.txt"
assert_contains "filter_in_file_empty" \
    "$("$VV" --count --filter "Chr in @$TMP/in_empty.txt" "$DATA/tiny.parquet" 2>&1)" "lists no values"

# has / lacks: bit tests on an integer column, with SAM FLAG names (any case)
# or numbers. 99 = PAIRED|PROPER_PAIR|MREVERSE|READ1; 147 adds REVERSE|READ2;
# 355 / 1123 / 2147 are 99 + SECONDARY / DUP / SUPPLEMENTARY.
FL="$TMP/flags.csv"
printf 'id,FLAG,name\nprimary_fwd,99,a\nmate_rev,147,b\nunmapped,4,c\nsecondary,355,d\ndup,1123,e\nsuppl,2147,f\nsingle,0,g\n' > "$FL"
for fc in 'FLAG lacks UNMAP,SECONDARY,DUP|primary_fwd mate_rev suppl single ' \
          'FLAG has PAIRED,PROPER_PAIR|primary_fwd mate_rev secondary dup suppl ' \
          'FLAG has REVERSE|mate_rev ' 'FLAG lacks 0x904|primary_fwd mate_rev dup single ' \
          'FLAG has read1 and FLAG lacks secondary|primary_fwd dup suppl ' \
          'FLAG has DUP or FLAG has UNMAP|unmapped dup '; do
    fe=${fc%|*}; fw=${fc##*|}
    assert_eq_file_inline "filter_flags: $fe" \
        "$("$VV" --tsv --no-header --select id --filter "$fe" "$FL" | tr '\n' ' ')" "$fw"
done
assert_eq_file_inline "filter_flags_bam" \
    "$("$VV" --tsv --no-header --select QNAME --filter 'FLAG has REVERSE' "$DATA/tiny.bam")" "r2"
assert_exit_code "filter_flags_unknown_name" 1 "$VV" --count --filter 'FLAG has BOGUS' "$FL"
assert_contains "filter_flags_unknown_msg" \
    "$("$VV" --count --filter 'FLAG has BOGUS' "$FL" 2>&1)" "unknown flag 'BOGUS'"
assert_contains "filter_flags_non_integer" \
    "$("$VV" --count --filter 'name has DUP' "$FL" 2>&1)" "tests bits of an integer column"

# Backtick-quoted column names in --filter: names with spaces or operator
# characters, a column literally named `in`, and a doubled backtick. Errors:
# unterminated backtick, a backticked name in value position, and a hint for
# an unquoted multi-word name.
BT="$TMP/backtick.csv"
printf 'Sample ID,End),in,a`b,v\nS1,5,x,p,1.5\nS2,15,y,q,2.5\nS3,25,z,r,3.5\n' > "$BT"
for bc in '`Sample ID` == "S2"|S2 ' '`End)` > 10 and `Sample ID` != "S3"|S2 ' \
          '`in` == "z"|S3 ' '`a``b` == "q"|S2 ' '`Sample ID` in ("S1","S3")|S1 S3 ' \
          '`Sample ID`=="S1"|S1 '; do
    be=${bc%|*}; bw=${bc##*|}
    assert_eq_file_inline "filter_backtick: $be" \
        "$("$VV" --tsv --no-header --select 'Sample ID' --filter "$be" "$BT" | tr '\n' ' ')" "$bw"
done
assert_exit_code "filter_backtick_unterminated" 1 "$VV" --count --filter '`Sample ID == "S2"' "$BT"
assert_contains "filter_backtick_value_position" \
    "$("$VV" --count --filter 'v == `Sample ID`' "$BT" 2>&1)" "(double) and \`Sample ID\` (string) do not compare"
assert_contains "filter_backtick_hint" \
    "$("$VV" --count --filter 'Sample ID == "S2"' "$BT" 2>&1)" "write \`Sample ID\`"

# Date / timestamp literals in --filter: a quoted literal against a date or
# timestamp column is a point in time in the column's unit (it compared the
# column's raw day / ms count as text and matched nothing). A zone offset is
# converted to UTC; a date alone is midnight. --describe shows temporal
# min / max / mean as dates.
DT="$DATA/tiny.dates.parquet"
if [ -f "$DT" ]; then
    for dc in 'd > "2024-01-01"|1' 'd >= "2024-01-01"|2' 'd == "2024-06-15"|1' \
              'ts >= "2024-01-01"|2' 'ts > "2024-01-01 00:00:00"|1' \
              'ts < "2024-01-01 00:00:00.5"|2' 'tsz < "2024-01-01T00:00:00Z"|1' \
              'tsz < "2024-01-01T01:00:00+01:00"|1' 'tus == "2024-06-15 12:30:00.000000"|1' \
              'd in ("2024-01-01","2024-06-15")|2' 'd > 19723|1'; do
        de=${dc%|*}; dw=${dc##*|}
        assert_eq_file_inline "filter_date: $de" "$("$VV" --count --filter "$de" "$DT")" "$dw"
    done
    assert_exit_code "filter_date_bad_literal" 1 "$VV" --count --filter 'd > "Jan 1"' "$DT"
    DDESC=$("$VV" --describe "$DT")
    assert_contains "describe_date_minmax" "$DDESC" "2023-12-31"
    assert_contains "describe_date_mean" "$DDESC" "2024-02-25"
    assert_contains "describe_timestamp_tz" "$DDESC" "2024-06-15 12:30:00.000Z"
fi

# An integer literal against a float column compares as a number, not after
# truncating the cell: tiny.parquet's Score is 0, 0.05, ..., 0.95, so
# `Score > 0` matched nothing and `Score == 0` matched all 20 rows.
for fc in 'Score > 0|19' 'Score > 0.0|19' 'Score == 0|1' 'Score != 0|19' 'Score <= 0|1' \
          'Score < 1|20' 'Score >= 1|0' 'Start == 100|2' 'Start > 100.5|18'; do
    fe=${fc%|*}; fw=${fc##*|}
    assert_eq_file_inline "filter_int_literal_float_col: $fe" \
        "$("$VV" --count --filter "$fe" "$DATA/tiny.parquet")" "$fw"
done

# A literal's kind follows the column. A bare number against a text column
# (VCF CHROM is always text) compares as the text written for == / !=; it
# matched no row, so `CHROM != 1` matched nothing either. An ordering against
# text asks for quotes. A quoted number against a number column compares as
# the number; other quoted text there is an error, not an empty match.
LK="$TMP/literal_kind.vcf"
printf '##fileformat=VCFv4.2\n#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n1\t5\t.\tA\tG\t.\t.\t.\n10\t7\t.\tA\tG\t.\t.\t.\n2\t9\t.\tA\tG\t.\t.\t.\n' > "$LK"
for lk in 'CHROM == 1|1' 'CHROM != 1|2' 'CHROM == 10 OR CHROM == 2|2' 'CHROM > "1"|2' \
          'POS == "7"|1' 'POS < "8.5"|2' 'POS != "7"|2'; do
    le=${lk%|*}; lw=${lk##*|}
    assert_eq_file_inline "filter_literal_kind: $le" "$("$VV" --count --filter "$le" "$LK")" "$lw"
done
for lk in 'Start == "100"|2' 'Start != "100"|18' 'Score == "0.05"|1'; do
    le=${lk%|*}; lw=${lk##*|}
    assert_eq_file_inline "filter_literal_kind: $le" "$("$VV" --count --filter "$le" "$DATA/tiny.parquet")" "$lw"
done
assert_exit_code "filter_literal_text_order_exit" 1 "$VV" --count --filter 'CHROM > 1' "$LK"
assert_contains "filter_literal_text_order_message" \
    "$("$VV" --count --filter 'CHROM > 1' "$LK" 2>&1)" "cannot compare it as a number (a text comparison, where 9 is above 10, needs quotes: CHROM > \"1\")"
assert_exit_code "filter_literal_not_number_exit" 1 "$VV" --count --filter 'POS == "x"' "$LK"
assert_contains "filter_literal_not_number_message" \
    "$("$VV" --count --filter 'POS == "x"' "$LK" 2>&1)" "'x' is not a number; column 'POS' is int64"

# Floats in exports and identity keys are lossless: the shortest text that
# reads back as the same value, not the 6-digit display form. `%.6g` wrote
# 1234567.891 and .892 both as 1.23457e+06 in --tsv / --csv / --json / --md
# and merged them in --distinct / --unique. JSON writes NaN / ±Inf as null.
# The table view keeps 6 digits.
LF="$TMP/lossless.csv"
printf 'id,v\na,1234567.891\nb,1234567.892\nc,0.1\nd,1e-300\ne,nan\nf,inf\ng,-inf\n' > "$LF"
assert_eq_file_inline "float_export_tsv" "$("$VV" --tsv --no-header --select v "$LF" | tr '\n' ' ')" \
    "1234567.891 1234567.892 0.1 1e-300  inf -inf "
assert_eq_file_inline "float_distinct_keeps_apart" "$("$VV" --distinct --select v --count "$LF")" "7"
assert_contains "float_unique_keeps_apart" "$("$VV" --unique v "$LF")" "7 distinct value(s) (of 7)"
if command -v python3 >/dev/null 2>&1; then
    assert_eq_file_inline "float_json_valid_nonfinite" \
        "$("$VV" --json --select v "$LF" | python3 -c 'import json,sys; print([r["v"] for r in json.load(sys.stdin)])')" \
        "[1234567.891, 1234567.892, 0.1, 1e-300, None, None, None]"
fi
assert_contains "float_table_view_rounds" "$("$VV" --no-interactive --color=never "$LF")" "1.23457e+06"
assert_eq_file_inline "float32_export" \
    "$("$VV" --tsv --no-header --select Score -n 3 "$DATA/tiny.parquet" | tr '\n' ' ')" "0 0.05 0.1 "
# Haploid genotypes (chrY): "1" is hom-alt, "0" hom-ref, "." missing.
GTHAP="$TMP/gthap.vcf"
{
    printf '##fileformat=VCFv4.2\n##FORMAT=<ID=GT,Number=1,Type=String,Description="GT">\n'
    printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tA\tB\tC\n'
    printf 'chrY\t20\t.\tA\tG\t.\tPASS\t.\tGT\t1\t0\t.\n'
} > "$GTHAP"
GT_HAP=$("$VV" --tsv --no-header --gt-stats \
    --select n_het,n_hom_ref,n_hom_alt,n_missing,AC,AN "$GTHAP")
assert_eq_file_inline "gt_stats_haploid" "$GT_HAP" "$(printf '0\t1\t1\t1\t1\t2')"
# BCF: the per-sample columns are read the same way.
if [ -f "$DATA/tiny.samples.bcf" ]; then
    BCF_GT=$("$VV" --tsv --no-header --gt-stats \
        --select POS,n_het,n_hom_ref,n_hom_alt,AC,AN,AF "$DATA/tiny.samples.bcf" 2>/dev/null)
    assert_eq_file_inline "gt_stats_bcf" "$BCF_GT" \
        "$(printf '100\t1\t0\t1\t3\t4\t0.75\n500\t1\t1\t0\t1\t4\t0.25')"
fi
# ── Exact values: decimals, ns timestamps, uint64 ────────────────────────────
EX="$DATA/tiny.exact.parquet"
ex_rows() { "$VV" --tsv --no-header --select n --filter "$1" "$EX" 2>&1 | tr '\n' ' '; }
assert_eq_file_inline "decimal_filter_eq"       "$(ex_rows 'd38 == 12345678901234567891')" "2 "
assert_eq_file_inline "decimal_filter_gt"       "$(ex_rows 'd38 > 12345678901234567891')" "3 "
assert_eq_file_inline "decimal_filter_in"       "$(ex_rows 'd38 in (12345678901234567892, -0.05)')" "3 4 "
assert_eq_file_inline "decimal_filter_not_in"   "$(ex_rows 'd38 not in (12345678901234567892, -0.05)')" "1 2 "
# A literal with more digits than the column, on either side of zero.
assert_eq_file_inline "decimal_filter_between"  "$(ex_rows 'd5 > 99.985')$(ex_rows 'd5 < -1.495')$(ex_rows 'd5 <= -1.505')" "1 5 3 "
assert_eq_file_inline "decimal_filter_exponent" "$(ex_rows 'd5 >= 1e2')$(ex_rows 'd5 == 1e-1')$(ex_rows 'd5 < 1e100')" "5 2 1 2 3 4 5 "

# --describe on them, and on infinities, nan only and times of day.
EX_D=$("$VV" --describe --json --select d38,ts,t64,u,inf,nans "$EX" | python3 -c '
import json, sys
for c in json.loads(sys.stdin.read(), parse_float=str):
    print(c["column"], c["min"], c["max"], c["percentiles"]["25%"], c["percentiles"]["75%"])' | tr -d '\r')
assert_eq_file_inline "describe_exact_extremes_json" "$EX_D" "$(printf '%s\n' \
    'd38 -0.05 12345678901234567892.00 9.2592591759259259e+18 1.2345678901234567e+19' \
    'ts 1700000000123456789 1700000000123456793 1700000000123456768 1700000000123456768' \
    't64 0 86399999999 1000000 7200000000' \
    'u 1 18446744073709551615 2 9.2233720368547758e+18' \
    'inf 1 None 2 None' 'nans None None None None')"
EX_T=$("$VV" --describe --color=never --select ts,t64,inf,nans "$EX")
assert_contains "describe_ns_min" "$EX_T" "2023-11-14 22:13:20.123456789  2023-11-14 22:13:20.123456793"
assert_contains "describe_time64" "$EX_T" "00:00:00.000000                23:59:59.999999"
assert_eq_file_inline "describe_nan_only" "$(grep '^nans' <<<"$EX_T" | awk '{print $5, $6, $7}')" "- - nan"

assert_eq_file_inline "json_float16" "$("$VV" --json --select half "$EX" | tr -d '\n')" \
    '[{"half": 0.5},{"half": 1.5},{"half": null},{"half": 2},{"half": 3}]'

# --compute: uint64 past int64, and a NaN operand of min / max on either side.
assert_eq_file_inline "compute_uint64" \
    "$("$VV" --tsv --no-header --compute 'a=u+0' --compute 'b=u-1' --select a,b "$EX" | tr '\t\n' ',;')" \
    "1,0;2,1;18446744073709551615,;4,3;9223372036854775808,9223372036854775807;"
assert_eq_file_inline "compute_min_nan" \
    "$("$VV" --tsv --no-header -n 1 --compute 'a=min(nans,1)' --compute 'b=min(1,nans)' --compute 'c=max(1,nans,2)' --select a,b,c "$EX" | tr '\t' ',')" \
    "nan,nan,nan"

# -n shows the first rows of what --tail / --sample keep.
{ echo v; seq 1 20; } > "$TMP/seq.csv"
assert_eq_file_inline "tail_then_n" "$("$VV" --tsv --no-header --tail 5 -n 2 "$TMP/seq.csv" | tr '\n' ' ')" "16 17 "
assert_eq_file_inline "tail_n_zero" "$("$VV" --tsv --no-header --tail 3 -n 0 "$TMP/seq.csv" | tr '\n' ' ')" "18 19 20 "
assert_eq_file_inline "sample_then_n" "$("$VV" --tsv --no-header --sample 5 -n 2 "$TMP/seq.csv" | wc -l | tr -d ' ')" "2"
seq 1 20 > "$TMP/seq.log"
assert_eq_file_inline "text_tail_then_n" "$("$VV" --tail 5 -n 2 "$TMP/seq.log" | tr '\n' ' ')" "16 17 "

# Several columns with one name: paired in order, and named by position.
printf 'x,y,x\n1,a,9\n2,b,7\n3,c,8\n' > "$TMP/dup.csv"
printf 'x,y,x\n1,a,9\n2,b,7\n3,c,5\n' > "$TMP/dup2.csv"
assert_contains "diff_duplicate_names_same" "$("$VV" --diff "$TMP/dup.csv" "$TMP/dup.csv" 2>&1)" "same: 3 rows, 3 columns"
assert_contains "diff_duplicate_names_cell" "$("$VV" --diff "$TMP/dup.csv" "$TMP/dup2.csv" 2>&1)" "$(printf '3\tx\t8\t5')"
assert_eq_file_inline "sort_by_position" "$("$VV" --tsv --no-header --sort 3-3:desc "$TMP/dup.csv" | cut -f3 | tr '\n' ' ')" "9 8 7 "
assert_eq_file_inline "sort_by_first_of_name" "$("$VV" --tsv --no-header --sort x:desc "$TMP/dup.csv" | cut -f1 | tr '\n' ' ')" "3 2 1 "
assert_exit_code "sort_position_out_of_range" 1 "$VV" --tsv --sort 9-9 "$TMP/dup.csv"

# --md: what Markdown would read as formatting is escaped.
printf 'gene_id\tv\na_b\t<DEL>\n_x_\t*p* `q`\n2 < 3\tR&D &lt; a\\b\n' > "$TMP/md.tsv"
assert_eq_file_inline "md_escapes" "$("$VV" --md "$TMP/md.tsv" | sed '1,2d')" "$(printf '%s\n' \
    '| a_b | \<DEL> |' '| \_x\_ | \*p\* \`q\` |' '| 2 < 3 | R&D \&lt; a\\b |')"
assert_contains "md_plain_header" "$("$VV" --md "$TMP/md.tsv")" "| gene_id | v |"

# A genotype with one missing allele is missing; its called allele counts.
{
    printf '##fileformat=VCFv4.4\n##FORMAT=<ID=GT,Number=1,Type=String,Description="GT">\n'
    printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tA\tB\tC\tD\n'
    printf 'chr1\t20\t.\tA\tG\t.\tPASS\t.\tGT\t./1\t0|1\t/1/1\t0/.\n'
} > "$TMP/half.vcf"
assert_eq_file_inline "gt_stats_half_calls" "$("$VV" --tsv --no-header --gt-stats \
    --select n_called,n_het,n_hom_ref,n_hom_alt,n_missing,AC,AN "$TMP/half.vcf" | tr '\t' ,)" "2,1,0,1,2,4,6"

# GTF: the values of a key a record repeats are joined, as GFF3 writes them.
printf 'chr1\ts\texon\t1\t9\t.\t+\t.\tgene_id "g"; tag "basic"; tag "CCDS"; tag "MANE";\nchr1\ts\texon\t1\t9\t.\t+\t.\tgene_id "g"; tag "a";\n' > "$TMP/rep.gtf"
assert_eq_file_inline "expand_gtf_repeated_key_joined" \
    "$("$VV" --tsv --no-header --expand attributes --select tag "$TMP/rep.gtf" 2>&1 | paste -sd'|' -)" "basic,CCDS,MANE|a"
assert_eq_file_inline "expand_gtf_repeated_key_filter" \
    "$("$VV" --count --expand attributes --filter 'tag ~ CCDS' "$TMP/rep.gtf" 2>&1)" "1"

# --tags: an aux tag of several SAM types, in the scanned records and later.
python3 - "$TMP" <<'PYEOF'
import sys
d = sys.argv[1]
head = "@SQ\tSN:chr1\tLN:100000\n"
def rec(name, pos, tags):
    return f"{name}\t0\tchr1\t{pos}\t60\t4M\t*\t0\t0\tACGT\tIIII" + "".join("\t" + t for t in tags) + "\n"
with open(f"{d}/mix.sam", "w") as f:
    f.write(head + rec("a", 1, ["XF:i:1", "XS:i:5"]) + rec("b", 2, ["XF:f:0.1", "XS:Z:abc"]) + rec("c", 3, []))
for name, n, tag in (("late_f", 5000, "XF:f:0.5"), ("late_z", 5000, "XF:Z:abc"), ("later", 40000, "XF:f:0.5")):
    with open(f"{d}/{name}.sam", "w") as f:
        f.write(head)
        for i in range(n): f.write(rec(f"r{i}", i + 1, [f"XF:i:{i}"]))
        f.write(rec("last", 90000, [tag]))
with open(f"{d}/mix.paf", "w") as f:
    for i, t in enumerate(("XF:i:1", "XF:f:0.5")):
        f.write(f"q{i}\t100\t0\t100\t+\tchr1\t1000\t0\t100\t90\t100\t60\t{t}\n")
PYEOF
assert_eq_file_inline "tags_mixed_types" \
    "$("$VV" --tsv --no-header --tags XF,XS --select XF,XS "$TMP/mix.sam" 2>&1 | paste -sd'|' -)" \
    "$(printf '1\t5|0.1\tabc|\t')"
assert_eq_file_inline "tags_int_then_float_filter" \
    "$("$VV" --count --tags XF --filter 'XF < 1' "$TMP/mix.sam" 2>&1)" "1"
for T in late_f:0.5 late_z:abc; do
    assert_eq_file_inline "tags_past_the_scan_${T%%:*}" \
        "$("$VV" --tsv --no-header --tags XF --select XF "$TMP/${T%%:*}.sam" 2>&1 | tail -1)" "${T##*:}"
done
assert_contains "tags_misfit_in_a_later_batch" \
    "$("$VV" --tsv --tags XF --select XF "$TMP/later.sam" 2>&1 >/dev/null)" "column 'XF' holds '0.5', which is not int64"
assert_eq_file_inline "tags_misfit_read_again" \
    "$("$VV" --count --tags XF --filter 'XF is not null' "$TMP/later.sam" 2>/dev/null)" "40001"
assert_eq_file_inline "tags_types_option" \
    "$("$VV" --tsv --no-header --tags XF --types XF:float --select XF "$TMP/later.sam" 2>&1 | tail -1)" "0.5"
assert_contains "tags_types_other_column" \
    "$("$VV" --tsv --tags XF --types QNAME:string "$TMP/mix.sam" 2>&1)" "'QNAME' is not one of the --tags columns"
assert_eq_file_inline "paf_tags_mixed_types" \
    "$("$VV" --tsv --no-header --tags XF --select XF "$TMP/mix.paf" 2>&1 | paste -sd'|' -)" "1|0.5"

# --pileup: no qualities, and qualities pileup text cannot write, are '~'.
printf '@SQ\tSN:chr1\tLN:1000\nr1\t0\tchr1\t10\t60\t2M\t*\t0\t0\tAC\tI~\nr2\t16\tchr1\t10\t60\t2M\t*\t0\t0\tAC\t*\n' > "$TMP/q.sam"
assert_eq_file_inline "pileup_missing_quality" \
    "$("$VV" --tsv --no-header --pileup --select quals "$TMP/q.sam" 2>&1 | paste -sd'|' -)" "I~|~~"
printf 'chr1\t5\tA\t4\t.#*,\tI5+?\n' > "$TMP/revdel.mpileup"
assert_eq_file_inline "decode_pileup_reverse_deletion" \
    "$("$VV" --tsv --no-header --decode-pileup --select A,del_placeholder,mean_qual "$TMP/revdel.mpileup" 2>&1)" \
    "$(printf '2\t2\t35')"

# --contigs by content.
cp "$DATA/tiny.bam" "$TMP/reads_no_ext"
assert_eq_file_inline "contigs_by_content" \
    "$("$VV" --contigs --tsv --no-header --select name,length "$TMP/reads_no_ext" 2>&1)" \
    "$("$VV" --contigs --tsv --no-header --select name,length "$DATA/tiny.bam" 2>&1)"
assert_contains "contigs_not_genomic" "$("$VV" --contigs "$TMP/mix.paf" 2>&1)" "--contigs applies to"

# Errors: no genotypes present, and a non-variant file.
assert_exit_code "gt_stats_sites_only_exits_1" 1 "$VV" --gt-stats "$DATA/tiny.vcf"
assert_exit_code "gt_stats_non_vcf_exits_1"    1 "$VV" --gt-stats "$DATA/tiny.parquet"
GT_ERR=$("$VV" --gt-stats "$DATA/tiny.vcf" 2>&1 || true)
assert_contains "gt_stats_error_message" "$GT_ERR" "no per-sample genotypes"

# -r on a format with no region index: warn and show the whole file, rather
# than silently pretending the filter was applied.
NOREG=$("$VV" --color=never --count -r chr1:1-2 "$DATA/tiny.arrow" 2>&1 >/dev/null || true)
assert_contains "region_unsupported_warns" "$NOREG" "no region index"
assert_exit_code "region_unsupported_still_succeeds" 0 \
    "$VV" --count -r chr1:1-2 "$DATA/tiny.arrow"
# ...but a format that DOES support it must not emit the warning.
REGOK=$("$VV" --color=never --count -r chr1:1-2 "$DATA/tiny.bed.gz" 2>&1 >/dev/null || true)
refute_contains "region_supported_no_warn" "$REGOK" "no region index"

# -r on a FASTA: one row per window from the .fai index. Same windows under
# --coords NCBI (1-based inclusive) and the UCSC default; --slop widens; an
# end past the sequence is truncated with a note; a missing index, a plain
# gzip file and an unknown sequence are errors naming the fix.
FA_REG() { "$VV" --tsv --no-header --select seq "$@" 2>&1; }
assert_eq_file_inline "fasta_region_ncbi_coords" "$(FA_REG --coords NCBI -r seq1:6-12 "$DATA/tiny.fa")" \
    "$(FA_REG -r seq1:5-12 "$DATA/tiny.fa")"
assert_eq_file_inline "fasta_region_slop" "$(FA_REG -r seq1:5-12 --slop 2 "$DATA/tiny.fa")" "TACGTACGTAC"
assert_eq_file_inline "fasta_region_whole_contig_length" \
    "$("$VV" --tsv --no-header --select length -r seq1 "$DATA/tiny.fa")" "32"
FA_PAST=$("$VV" --tsv --no-header -r seq1:30-100 "$DATA/tiny.fa" 2>&1)
assert_contains "fasta_region_past_end_truncated" "$FA_PAST" "seq1	30	32	2	GT"
assert_contains "fasta_region_past_end_noted" "$FA_PAST" "ends past the end of the sequence (32 bp)"
cp "$DATA/tiny.fa" "$TMP/noidx.fa"
assert_exit_code "fasta_region_no_fai_exits_1" 1 "$VV" -r seq1:1-4 "$TMP/noidx.fa"
assert_contains "fasta_region_no_fai_message" "$("$VV" -r seq1:1-4 "$TMP/noidx.fa" 2>&1)" "samtools faidx"
assert_exit_code "fasta_region_writes_no_index" 0 test ! -e "$TMP/noidx.fa.fai"
assert_contains "fasta_region_plain_gzip_message" "$("$VV" -r seq1:1-4 "$DATA/tiny.fa.gz" 2>&1)" "bgzip"
assert_contains "fasta_region_unknown_seq" "$("$VV" -r nosuch:1-4 "$DATA/tiny.fa" 2>&1)" "no sequence named 'nosuch'"
refute_contains "fasta_region_no_warning" "$("$VV" --count -r seq1:1-4 "$DATA/tiny.fa" 2>&1)" "no region index"
assert_eq_file_inline "fasta_formats_region" "$("$VV" --formats --json | python3 -c \
    'import json, sys; print([f["region"] for f in json.load(sys.stdin) if f["name"] == "FASTA"])')" "[True]"

# Reads with SEQ='*' (no query bases) but a full CIGAR: legal SAM that reaches
# the pileup. The base is read at a CIGAR-derived query offset, which with no
# bases ran past the packed SEQ array — a heap over-read (garbage base calls,
# and a crash once it left the allocation). The bases must render as 'N' and
# the run must complete cleanly; the ASan/UBSan CI job is what proves the
# over-read is gone (a regression aborts there). The 20000M fixture exercises
# the base-column read, the 1M20000I1M fixture the inserted-base read.
# The memory-safety discriminator is the ASan/UBSan job: on the unfixed reader
# both fixtures over-read inside format_pileup_row, and ASan aborts. In a plain
# release build the over-read reads adjacent heap without faulting for these
# CIGAR sizes, so exit stays 0 — the assertions below check the intended base
# rendering (col 5), which discriminates in practice (the unfixed reader prints
# heap bytes there) but is not guaranteed to. mapq is 60, so the read-start
# marker is "^]"; the missing base renders "N".
if [ -f "$DATA/tiny.noseq.bam" ]; then
    assert_exit_code "bam_pileup_noseq_exit" 0 \
        "$VV" --tsv --no-header --pileup "$DATA/tiny.noseq.bam"
    # --min-bq 0: a read with no SEQ / QUAL has base quality 0, which the
    # default -Q 13 filter drops (as samtools does); keep it to reach the
    # rendering path under test.
    NOSEQ5=$("$VV" --tsv --no-header --pileup --min-bq 0 "$DATA/tiny.noseq.bam" | head -1 | cut -f5)
    assert_eq_file_inline "bam_pileup_noseq_base_n" "$NOSEQ5" '^]N'
fi
if [ -f "$DATA/tiny.noseqins.bam" ]; then
    assert_exit_code "bam_pileup_noseqins_exit" 0 \
        "$VV" --tsv --no-header --pileup "$DATA/tiny.noseqins.bam"
    NOSEQI5=$("$VV" --tsv --no-header --pileup --min-bq 0 "$DATA/tiny.noseqins.bam" | head -1 | cut -f5)
    # inserted bases with no query sequence render as N: "^]N+20000NNN..."
    assert_contains "bam_pileup_noseqins_ins_n" "$NOSEQI5" "+20000N"
fi

# Reference skips (CIGAR N, e.g. RNA-seq introns) and deletions: the whole
# pileup must match samtools mpileup byte-for-byte — refskips render as '>'/'<'
# (strand), deletions as '*', and the quality column always carries the real
# base quality (never '*'). tiny.splice.bam has both, on both strands.
if [ -f "$DATA/tiny.splice.bam" ]; then
    # vv-only checks (no samtools needed — CI has pysam to build the fixture but
    # not samtools): the refskip row (pos 6) shows '>'/'<' with the real base
    # quality, not '*'.
    SP_SKIP=$("$VV" --tsv --no-header --pileup "$DATA/tiny.splice.bam" 2>/dev/null \
        | awk -F'\t' '$2==6')
    assert_contains "bam_pileup_refskip_bases" "$SP_SKIP" "><"
    assert_contains "bam_pileup_refskip_quals" "$SP_SKIP" "II"
    # Whole-pileup byte-for-byte against samtools when it's available (local).
    if require "samtools cross-check" samtools; then
        SP_VV=$("$VV" --tsv --no-header --pileup "$DATA/tiny.splice.bam" 2>/dev/null)
        SP_SAM=$(samtools mpileup "$DATA/tiny.splice.bam" 2>/dev/null)
        assert_eq_file_inline "bam_pileup_splice_matches_samtools" "$SP_VV" "$SP_SAM"
    fi
fi

# ── Markdown is a document, not a table ──────────────────────────────────────
# It returns early in main(), before the TabularSource pipeline, so the tabular
# flags do not apply. They used to be SILENTLY IGNORED: `vv --count foo.md`
# rendered the document and exited 0. PR #86 removed that class of silent
# no-op everywhere else; this path was missed.
MDDOC="$TMP/doc.md"
printf '# Title\n\nsome prose\n' > "$MDDOC"
for F in --count --schema --describe --stats --list-columns --list-tabs \
         --heatmap --pileup --decode-pileup; do
    assert_exit_code "md_rejects_${F#--}" 1 "$VV" "$F" "$MDDOC"
done
# Flags that take a value, named individually so each assertion is distinct.
assert_exit_code "md_rejects_unique" 1 "$VV" --unique X "$MDDOC"
assert_exit_code "md_rejects_tab"    1 "$VV" --tab    X "$MDDOC"
assert_exit_code "md_rejects_expand" 1 "$VV" --expand X "$MDDOC"
assert_exit_code "md_rejects_sample"  1 "$VV" --sample 3 "$MDDOC"
assert_exit_code "md_rejects_tail"    1 "$VV" --tail 3   "$MDDOC"
assert_exit_code "md_rejects_parquet" 1 "$VV" --parquet "$TMP/x.parquet" "$MDDOC"
assert_exit_code "md_rejects_arrow"   1 "$VV" --arrow   "$TMP/x.arrow"   "$MDDOC"
assert_exit_code "md_rejects_json"    1 "$VV" --json "$MDDOC"
MD_ERR=$("$VV" --count "$MDDOC" 2>&1 >/dev/null || true)
assert_contains "md_reject_message" "$MD_ERR" "does not apply to a markdown file"
# ...and rejecting means printing NOTHING, not printing the document first.
MD_OUT=$("$VV" --count "$MDDOC" 2>/dev/null || true)
assert_eq_file_inline "md_reject_stdout_empty" "$MD_OUT" ""

# But --tsv / --csv / --select / --filter must KEEP working: a markdown file can
# embed GFM tables and those flags genuinely drive them.
MDTBL="$TMP/tbl.md"
printf '# T\n\n| a | b |\n|---|---|\n| 1 | 2 |\n' > "$MDTBL"
assert_eq_file_inline "md_still_honours_tsv" \
    "$("$VV" --tsv "$MDTBL" 2>/dev/null | paste -sd, -)" "a	b,1	2"
# The scripted stream must contain ONLY the table — it used to carry the
# rendered prose and the caption ahead of the TSV, so `--tsv > out.tsv` was
# unparseable.
MDTSV=$("$VV" --tsv "$MDTBL" 2>/dev/null)
refute_contains "md_tsv_no_prose"   "$MDTSV" "# T"
refute_contains "md_tsv_no_caption" "$MDTSV" "table 1"
# Rendering without a delimited mode is unchanged.
assert_contains "md_render_still_has_prose" \
    "$("$VV" --no-interactive "$MDTBL" 2>/dev/null)" "# T"

# `vh` sets --vertical from argv[0], so a document must not fail on a flag the
# user never typed — only a TYPED --vertical is an error.
assert_exit_code "md_typed_vertical_rejected" 1 "$VV" --vertical "$MDDOC"
# ...but `vh` implies --vertical from argv[0], and must not fail on a flag the
# user never typed.
cp "$VV" "$TMP/vh"
assert_exit_code "md_vh_argv0_vertical_allowed" 0 "$TMP/vh" "$MDDOC"
rm -f "$TMP/vh"

# Multiple positionals: markdown returns early and renders only cfg.path, so on
# a TTY it silently showed the first file and exited 0.
if [ -n "$TUI_PTY" ]; then
    printf '# B\n\nsecond body\n' > "$TMP/doc2.md"
    MDMULTI=$(run_on_pty "$VV" "$MDDOC" "$TMP/doc2.md" 2>&1 || true)
    assert_contains "md_multifile_rejected" "$MDMULTI" "only supported in the interactive viewer"
    refute_contains "md_multifile_no_silent_render" "$MDMULTI" "some prose"
    rm -f "$TMP/doc2.md"
fi
rm -f "$MDDOC" "$MDTBL"

# Markdown viewer — prose + GFM tables routed through the existing
# table renderer. The fixture tiny.md has two tables (one numeric,
# one string) and one of each block type.
if [ -f "$DATA/tiny.md" ]; then
    MD_OUT=$("$VV" --color=never "$DATA/tiny.md" 2>&1)
    assert_contains "md_heading_lvl1"        "$MD_OUT" "# tiny.md"
    assert_contains "md_heading_lvl2"        "$MD_OUT" "## Lists"
    # Each unordered-list item should carry the `•` bullet glyph — caught
    # a regression where tight-list rendering lost bullets entirely when
    # md4c skipped the MD_BLOCK_P inside MD_BLOCK_LI.
    BULLET=$(printf '\xe2\x80\xa2')
    assert_contains "md_list_bullet"         "$MD_OUT" "$BULLET alpha"
    assert_contains "md_list_bullet_beta"    "$MD_OUT" "$BULLET beta"
    assert_contains "md_list_ordered"        "$MD_OUT" "1. first"
    assert_contains "md_table_caption_1"     "$MD_OUT" "Benchmark table"
    assert_contains "md_table_caption_2"     "$MD_OUT" "Reference table"
    assert_contains "md_table_footer"        "$MD_OUT" "Format: markdown table"
    # First table has typed columns — int64 for rows, double for runtime_ms.
    assert_contains "md_table_col_int64"     "$MD_OUT" "int64"
    assert_contains "md_table_col_double"    "$MD_OUT" "double"
    # Image stub for the missing.png reference (kitty/iTerm protocol off
    # because $TERM_PROGRAM isn't set inside the test harness).
    assert_contains "md_image_stub"          "$MD_OUT" "[placeholder image]"
fi

# Terminal-injection defence: a hostile markdown file must not be able to emit
# raw control bytes (ESC/CSI/OSC/BEL) to the terminal — not from body text, and
# not via a link URL embedded in an OSC 8 escape. Render with colour forced on
# (exercises the escape-emitting paths) and confirm none of the planted control
# sequences survive, while the visible link text still renders.
MDINJ="$TMP/inject.md"
printf 'Heading\n\nNormal \x1b]0;PWNED\x07 text and a [click](http://e\x1b[31mvil.example).\n' \
    > "$MDINJ"
MD_INJ_OUT=$("$VV" --color=always "$MDINJ" 2>&1)
if printf '%s' "$MD_INJ_OUT" | grep -qaF $'\x1b]0;'; then
    FAIL=$((FAIL+1)); echo "  FAIL  md_no_osc_title_injection (raw OSC survived)"
else PASS=$((PASS+1)); echo "  ok    md_no_osc_title_injection"; fi
if printf '%s' "$MD_INJ_OUT" | grep -qaF $'\x07'; then
    FAIL=$((FAIL+1)); echo "  FAIL  md_no_bel_injection (raw BEL survived)"
else PASS=$((PASS+1)); echo "  ok    md_no_bel_injection"; fi
if printf '%s' "$MD_INJ_OUT" | grep -qaF $'\x1b[31mvil'; then
    FAIL=$((FAIL+1)); echo "  FAIL  md_no_url_csi_injection (raw CSI from URL survived)"
else PASS=$((PASS+1)); echo "  ok    md_no_url_csi_injection"; fi
assert_contains "md_injection_link_text_preserved" "$MD_INJ_OUT" "click"
rm -f "$MDINJ"

echo "── Threading parity ──────────────────────────────────────"
"$VV" --tsv --no-header -@ 1 "$DATA/tiny.parquet" > "$TMP/t1.out"
"$VV" --tsv --no-header -@ 4 "$DATA/tiny.parquet" > "$TMP/t4.out"
assert_eq_file "threads_1_vs_4_parquet" "$TMP/t1.out" "$TMP/t4.out"
# Decode-threads override produces identical output (parallelism is an
# implementation detail, results must match the serial run byte-for-byte).
"$VV" --tsv --no-header --decode-threads 8 "$DATA/tiny.parquet" > "$TMP/d8.out"
assert_eq_file "decode_threads_8_matches_t1" "$TMP/d8.out" "$TMP/t1.out"
"$VV" --tsv --no-header -@ 2 --decode-threads 16 "$DATA/tiny.parquet" > "$TMP/d16.out"
assert_eq_file "decode_threads_16_matches_t1" "$TMP/d16.out" "$TMP/t1.out"

echo
echo "── Heatmap (--heatmap) ───────────────────────────────────"
# Deterministic ASCII grid (stdout only — the status line goes to stderr).
"$VV" --heatmap --image-mode ascii "$DATA/tiny.parquet" 2>/dev/null > "$TMP/heatmap_ascii.out"
assert_eq_file "heatmap_ascii" "$TMP/heatmap_ascii.out" "$GOLDEN/heatmap_ascii.expected"
# Not a TTY (piped) + auto mode must fall back to ASCII — no escape sequences.
HM_PIPED=$("$VV" --heatmap "$DATA/tiny.parquet" 2>/dev/null | tr -dc '\033' | wc -c | tr -d ' ')
assert_eq_file_inline "heatmap_no_escapes_when_piped" "$HM_PIPED" "0"
# Unknown backend is rejected.
if "$VV" --heatmap --image-mode bogus "$DATA/tiny.parquet" >/dev/null 2>&1; then
    FAIL=$((FAIL + 1)); echo "  FAIL  heatmap_bad_mode_rejected (exit 0)"
else
    PASS=$((PASS + 1)); echo "  ok    heatmap_bad_mode_rejected"
fi
# The sixel encoder draws the kitty picture pixel for pixel (decoded and
# compared by tests/sixel_check.py).
if command -v python3 >/dev/null 2>&1; then
    bg_check heatmap_sixel_matches_kitty python3 "$HERE/sixel_check.py" "$VV" "$DATA/tiny.parquet"
    # --image-mode iterm (iTerm2 / WezTerm): a valid PNG with kitty's pixels
    # and cell size; auto picks it in those terminals (not inside tmux).
    bg_check heatmap_iterm_matches_kitty python3 "$HERE/sixel_check.py" "$VV" "$DATA/tiny.parquet" iterm
    if [ -z "$HAVE_PTY" ]; then :
    elif run_with_timeout 120 python3 "$HERE/image_auto_check.py" "$VV" "$DATA/tiny.parquet"; then
        PASS=$((PASS + 1)); echo "  ok    heatmap_auto_backend_by_terminal"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL  heatmap_auto_backend_by_terminal"
    fi
fi
# Help documents the flags.
HM_HELP=$("$VV" --help 2>&1 || true)
assert_contains "help_has_heatmap"    "$HM_HELP" "--heatmap"
assert_contains "help_has_image_mode" "$HM_HELP" "--image-mode"

echo
# -i with no terminal falls back to the table at once. ncurses used to start
# on the pipe and read keys from a stdin at EOF: getch() returned ERR forever
# and vv spun at 100% CPU until killed.
if [ -n "$HAVE_TUI" ]; then
    NOTERM=$(run_with_timeout 20 "$VV" -i --color=never "$DATA/tiny.tsv" </dev/null 2>&1)
    assert_eq_file_inline "tui_no_terminal_exits" "$?" "0"
    assert_contains "tui_no_terminal_note" "$NOTERM" "cannot start the interactive viewer"
    assert_contains "tui_no_terminal_table" "$NOTERM" "│ name │"
fi

echo "── TUI signal handling ───────────────────────────────────"
# Ctrl-C (SIGINT) in the interactive TUI must restore the terminal (endwin)
# before the process dies — otherwise the shell is left in raw/alt-screen mode.
# Driven under a pty by tui_sigint_check.py (needs python3; soft-skip otherwise).
if [ -n "$TUI_PTY" ]; then
    bg_check tui_sigint_restores_terminal python3 "$HERE/tui_sigint_check.py" "$VV" "$DATA/tiny.parquet"
else
    echo "  skip  tui_sigint_restores_terminal (python3 not found)"
fi
# The same during a read: the signal is delivered inside the reader call (held
# open here by VV_TUI_READ_DELAY_MS), and the handler leaves the terminal
# without endwin(). SIGINT, SIGTERM and SIGHUP each end vv within 2 s.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_signal_ends_a_read run_with_timeout 120 python3 "$HERE/tui_sigint_read_check.py" "$VV" "$DATA/tiny.parquet"
fi

# A partly-decodable Arrow IPC (footer declares 20 batches, batch 1 corrupt)
# must not crash when the TUI pages to the bottom — chunk_meta() past the failed
# batch used to read out of bounds. Driven under a pty; the harness fails if vv
# dies from a signal.
if [ -n "$TUI_PTY" ] && [ -f "$DATA/tiny.corrupt.arrow" ]; then
    bg_check tui_corrupt_ipc_no_crash run_with_timeout 60 python3 "$HERE/tui_corrupt_chunk_check.py" "$VV" "$DATA/tiny.corrupt.arrow"
else
    echo "  skip  tui_corrupt_ipc_no_crash (python3 or fixture missing)"
fi

# Zebra stripe adapts to the terminal background (VV_BACKGROUND=light → subtle
# light-grey 254 instead of the near-black 235 that swallows text on light
# terminals, e.g. JupyterLab's web terminal).
if [ -n "$TUI_PTY" ]; then
    bg_check tui_zebra_adapts_to_background python3 "$HERE/tui_zebra_check.py" "$VV" "$DATA/tiny.parquet"
else
    echo "  skip  tui_zebra_adapts_to_background (python3 not found)"
fi

# A single column wider than the terminal must still render (clamped), not a
# blank table. Drive the TUI at 20 cols on a 40-char-wide column under a pty.
if [ -n "$TUI_PTY" ]; then
    printf 'this_is_a_very_wide_single_column_name12\nvA\nvB\nvC\n' > "$TMP/wide.csv"
    bg_check tui_wide_column_not_blank python3 "$HERE/tui_wide_column_check.py" "$VV" "$TMP/wide.csv"
else
    echo "  skip  tui_wide_column_not_blank (python3 not found)"
fi

# A narrowed number or text ends in "…", and no window size, down to one
# column, stops the viewers or their overlays.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_small_windows python3 "$HERE/tui_small_window_check.py" "$VV" "$DATA/tiny.parquet" "$(bg_dir tui_small_windows)"
else
    echo "  skip  tui_small_windows (python3 not found)"
fi

# Auto-launched TUI that can't initialise (bad TERM, no -i) must note the
# fallback on stderr instead of silently degrading to a static table.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_fallback_note_on_init_failure python3 "$HERE/tui_fallback_note_check.py" "$VV" "$DATA/tiny.parquet" "Chr"
else
    echo "  skip  tui_fallback_note_on_init_failure (python3 not found)"
fi

# The TUI has a cell cursor: j/k/h/l move a highlighted cell and the per-cell
# actions act on it, rather than every one of them reading the top-left corner.
# The discriminating check is that moving the cursor no longer drags the
# viewport (verified by running this harness against a pre-cursor build, where
# it fails with "moving the cursor scrolled the viewport: Col 4-5/5").
if [ -n "$TUI_PTY" ]; then
    bg_check tui_cell_cursor run_with_timeout 120 python3 "$HERE/tui_cursor_check.py" "$VV" \
            "$DATA/tiny.parquet" "$DATA/tiny.bed"
else
    echo "  skip  tui_cell_cursor (python3 not found)"
fi

# The TUI opens with --filter / --select / --sort as its live filter, column
# layout and sort (so & / Esc / u work on them). On a terminal --filter and
# --select were ignored and --sort was baked in. Verified discriminating: on
# the previous build the filter / select / sort / bad-filter checks fail.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_start_view run_with_timeout 120 python3 "$HERE/tui_start_view_check.py" "$VV" "$DATA/tiny.parquet"
else
    echo "  skip  tui_start_view (python3 not found)"
fi

# Empty mapped views stay empty, and known-count streams are still read through
# their final batch by navigation, search, sorting, filtering and statistics.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_stream_pass run_with_timeout 120 python3 "$HERE/tui_stream_pass_check.py" "$VV" "$(bg_dir tui_stream_pass)"
else
    echo "  skip  tui_stream_pass (python3 not found)"
fi

# F: value counts of the cursor's column over the filtered rows; Enter
# narrows the filter to one value (ANDed into every OR branch). Checks the
# counts, filtered counts, the AND / OR combination, a float32 value and the
# refusal on a list column. On the previous build F does nothing.
# S on a numeric column adds a histogram row (block glyphs over [min, max]);
# a string column has none.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_stats_histogram run_with_timeout 120 python3 "$HERE/tui_stats_hist_check.py" "$VV" "$DATA/tiny.parquet"
else
    echo "  skip  tui_stats_histogram (python3 not found)"
fi
if [ -n "$TUI_PTY" ]; then
    bg_check tui_freq_sheet run_with_timeout 120 python3 "$HERE/tui_freq_check.py" "$VV" "$DATA/tiny.parquet"
else
    echo "  skip  tui_freq_sheet (python3 not found)"
fi

# The / & : input bars edit at a cursor (Left / Right, Home / End, Ctrl-A / E,
# Backspace / Delete, Ctrl-U / K / W) in whole UTF-8 characters; they took
# ASCII only, appended at the end, and Backspace removed one byte. On the
# previous build every check fails.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_line_edit run_with_timeout 300 python3 "$HERE/tui_line_edit_check.py" "$VV" "$DATA/tiny.parquet" "$(bg_dir tui_line_edit)"
else
    echo "  skip  tui_line_edit (python3 not found)"
fi

# The TUI fills its viewport from a stream whose batches are smaller than the
# screen (FASTQ batches close early on a byte budget): it read one batch per
# redraw and left rows blank under a status bar that claimed them. On the
# previous build reads 15-19 of a 24-row screen are missing.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_stream_fill run_with_timeout 120 python3 "$HERE/tui_stream_fill_check.py" "$VV" "$(bg_dir tui_stream_fill)"
else
    echo "  skip  tui_stream_fill (python3 not found)"
fi

# The viewer opens --matrix long / --samples long in their long layouts, and
# multi-sample VCF samples as structs by default.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_long_layouts run_with_timeout 120 python3 "$HERE/tui_layout_check.py" "$VV" "$DATA"
fi
# `w` wraps cells wider than their column: rows of several screen lines, and
# paging / G / the cursor / a search hit scroll by rows of different heights.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_wrapped_rows run_with_timeout 180 python3 "$HERE/tui_wrap_check.py" "$VV" "$(bg_dir tui_wrapped_rows)"
    # A long vector is formatted only as far as its column (or its wrapped
    # lines) show; `y` still copies the whole value.
    bg_check tui_long_vectors run_with_timeout 120 python3 "$HERE/tui_vectors_check.py" "$VV" "$DATA"
fi
assert_exit_code "samples_bad_value" 2 "$VV" --samples wide "$DATA/tiny.samples.bcf"
assert_exit_code "matrix_bad_value" 2 "$VV" --matrix tall "$DATA/tiny.h5ad"

# A preview parses the rows it shows and few more, however wide the table: the
# record 150 with a field missing is past the 20 shown (a block sized by the
# column count reached it, and took twice the time). A full read reports it.
if command -v python3 >/dev/null 2>&1; then
    python3 - "$TMP/wide_preview.vcf" <<'PYEOF'
import sys
n = 2500
with open(sys.argv[1], "w", newline="\n") as f:
    f.write('##fileformat=VCFv4.2\n##INFO=<ID=DP,Number=1,Type=Integer,Description="d">\n'
            '##FORMAT=<ID=GT,Number=1,Type=String,Description="g">\n')
    f.write("#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\t" + "\t".join("S%d" % i for i in range(n)) + "\n")
    for i in range(1, 2001):
        f.write("1\t%d\t.\tA\tC\t9\tPASS\tDP=3\tGT\t" % i + "\t".join(["0|1"] * (n - (i == 150))) + "\n")
PYEOF
    assert_eq_file_inline "preview_wide_vcf_reads_its_rows" \
        "$("$VV" -n 20 --tsv --no-header "$TMP/wide_preview.vcf" 2>&1 | cut -f2 | paste -sd, -)" \
        "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20"
    assert_exit_code "preview_wide_vcf_schema" 0 "$VV" --schema "$TMP/wide_preview.vcf"
    assert_exit_code "wide_vcf_full_read_reports_bad_row" 1 "$VV" --tsv "$TMP/wide_preview.vcf"
    rm -f "$TMP/wide_preview.vcf"
fi

# A skipped row's line number: the checker finds the first record in the file by
# its text. A record longer than the 8 KiB buffer it was taken from, or one that
# ends in CRLF, was never found: the numbers read 0 and the whole file was read
# before the first row was shown (6 s for a VCF of 2,504 samples).
if command -v python3 >/dev/null 2>&1; then
    python3 - "$TMP" <<'PYEOF'
import sys
def write(name, n, eol):
    cols = "#CHROM POS ID REF ALT QUAL FILTER INFO FORMAT".split() + ["S%d" % i for i in range(n)]
    rows = ["\t".join(["1", str(i), ".", "A", "C", "9", "PASS", "DP=3", "GT"] + ["0|1"] * (n - (i == 5)))
            for i in range(1, 11)]
    with open(sys.argv[1] + "/" + name, "w", newline="") as f:
        f.write(eol.join(["##fileformat=VCFv4.2", '##INFO=<ID=DP,Number=1,Type=Integer,Description="d">',
                          '##FORMAT=<ID=GT,Number=1,Type=String,Description="g">', "\t".join(cols)] + rows) + eol)
write("badrow_short.vcf", 3, "\n")
write("badrow_crlf.vcf", 3, "\r\n")
write("badrow_long.vcf", 4000, "\n")
PYEOF
    for f in short crlf long; do
        "$VV" --on-bad-row skip --bad-rows "$TMP/badrow.txt" --tsv "$TMP/badrow_$f.vcf" >/dev/null 2>&1
        assert_eq_file_inline "bad_row_line_number_$f" "$(cut -f1-3 "$TMP/badrow.txt")" "$(printf '9\t1\t5')"
    done
    rm -f "$TMP"/badrow*
fi

# file_features / tab_traits (libvvcore): which format options a file and its
# tabs offer — what vvg shows under the tab bar.
FC="$(dirname "$VV")/features_check"
# RE2 and std::regex agree on 16,000 random patterns (those RE2 runs).
RC="$(dirname "$VV")/regex_check"
if [ -x "$RC" ]; then
    bg_check regex_engines_agree run_with_timeout 120 "$RC"
else
    echo "  skip  regex_engines_agree ($RC not built)"
fi
if [ -x "$FC" ]; then
    FOUT=$("$FC" "$DATA/tiny.bam" "$DATA/tiny.noseq.bam" "$DATA/tiny.samples.bcf" "$DATA/tiny.vcf" \
                 "$DATA/tiny.gtf" "$DATA/tiny.bed.gz" "$DATA/tiny.csv" "$DATA/tiny.parquet" \
                 "$DATA/tiny.h5ad" "$DATA/tiny.slices.npz" "$DATA/tiny.sparse.RData" \
                 "$DATA/tiny.sto" "$DATA/tiny.aligned.fa" "$DATA/tiny.2bit" "$DATA/tiny.bw" \
                 --matrix-long "$DATA/tiny.h5ad" 2>&1)
    assert_contains "features_bam"         "$FOUT" "file tiny.bam region=ready pileup=1 tags=1 contigs=1 variants=0 samples=0 expand=- hint=-"
    assert_contains "features_bam_noindex" "$FOUT" "file tiny.noseq.bam region=needs-index pileup=1 tags=1 contigs=1 variants=0 samples=0 expand=- hint=a region needs an index: samtools index"
    assert_contains "features_bcf_samples" "$FOUT" "file tiny.samples.bcf region=ready pileup=0 tags=0 contigs=1 variants=1 samples=1 expand=INFO hint=-"
    assert_contains "features_vcf_scan"    "$FOUT" "file tiny.vcf region=ready pileup=0 tags=0 contigs=0 variants=1 samples=0 expand=INFO hint=no tabix index: a region reads the whole file"
    assert_contains "features_gtf"         "$FOUT" "file tiny.gtf region=ready pileup=0 tags=0 contigs=0 variants=0 samples=0 expand=attributes"
    assert_contains "features_bed_tabix"   "$FOUT" "file tiny.bed.gz region=ready pileup=0 tags=0 contigs=0 variants=0 samples=0 expand=- hint=-"
    # The 2bit reader lists the sequences and takes no region; bigWig does.
    assert_contains "features_2bit"        "$FOUT" "file tiny.2bit region=none"
    assert_contains "features_bigwig"      "$FOUT" "file tiny.bw region=ready"
    assert_contains "features_csv"         "$FOUT" "file tiny.csv region=none pileup=0"
    # The format_table() row and family each file's extension names.
    assert_contains "features_format_bam"  "$FOUT" "format BAM / CRAM alignments family=Alignments (BAM, CRAM, SAM, PAF, pileup)"
    assert_contains "features_format_bedgz" "$FOUT" "format BED family=Intervals and annotations (BED, GFF, bigBed, bigWig)"
    assert_contains "features_format_h5ad" "$FOUT" "format HDF5 / AnnData / Loom family=HDF5 (AnnData, Loom, MuData, Cooler)"
    assert_contains "features_format_sto"  "$FOUT" "format Stockholm family=Multiple sequence alignments (Stockholm, Clustal, PHYLIP, NEXUS, MSF, A3M, MAF)"
    assert_contains "features_msa_alphabet" "$FOUT" "tab alignment matrix=0 slices=0 coords=0 alphabet=protein"
    assert_contains "features_msa_annotations" "$FOUT" "tab annotations matrix=0 slices=0 coords=0"
    assert_contains "features_parquet"     "$FOUT" "file tiny.parquet region=none by-columns"
    assert_contains "features_parquet_tab" "$FOUT" "tab tiny.parquet matrix=0 slices=0 coords=1"
    assert_contains "features_h5ad_x"      "$FOUT" "tab X matrix=1 slices=0 coords=0"
    assert_contains "features_h5ad_x_long" "$FOUT" "tab X (long) matrix=1 slices=0 coords=0"
    assert_contains "features_h5ad_obs"    "$FOUT" "tab obs matrix=0 slices=0 coords=0"
    assert_contains "features_npz_slices"  "$FOUT" "tab cube_c matrix=0 slices=1 coords=0"
    assert_contains "features_rds_sparse"  "$FOUT" "tab dgc matrix=1 slices=0 coords=0"
    assert_contains "features_rds_frame"   "$FOUT" "tab lst\$df matrix=0 slices=0 coords=0"
    refute_contains "features_quiet"       "$FOUT" "[W::"
    # Filter / Exclude from cells (vvg): the expression narrow_filter_by_values
    # builds, and that vv --filter reads it back with the expected rows.
    NP="$DATA/tiny.parquet"
    assert_eq_file_inline "narrow_keep_one" "$("$FC" --narrow "$NP" Chr keep "" chr1)" 'Chr == "chr1"'
    assert_eq_file_inline "narrow_drop_one" "$("$FC" --narrow "$NP" Chr drop "" chr1)" 'Chr != "chr1"'
    assert_eq_file_inline "narrow_keep_set" "$("$FC" --narrow "$NP" Chr keep "Score > 0.5" chr1 chr2)" \
        'Score > 0.5 AND Chr in ("chr1", "chr2")'
    assert_eq_file_inline "narrow_keep_null_or" "$("$FC" --narrow "$NP" Chr keep "Score > 0.5 OR Start < 300" chr1 '\N')" \
        '(Score > 0.5 OR Start < 300) AND (Chr == "chr1" OR Chr is null)'
    assert_eq_file_inline "narrow_drop_set_null" "$("$FC" --narrow "$NP" Chr drop "" chr1 chr2 '\N')" \
        'Chr not in ("chr1", "chr2") AND Chr is not null'
    assert_eq_file_inline "narrow_number" "$("$FC" --narrow "$NP" Start keep "" 100)" 'Start == 100'
    assert_contains "narrow_list_refused" "$("$FC" --narrow "$NP" Tags keep "" x)" "error: a list<element: string> column cannot be filtered by value"
    assert_eq_file_inline "narrow_keep_rows" "$("$VV" --count --filter "$("$FC" --narrow "$NP" Chr keep "" chr1)" "$NP")" "12"
    assert_eq_file_inline "narrow_drop_rows" "$("$VV" --count --filter "$("$FC" --narrow "$NP" Chr drop "" chr1)" "$NP")" "8"
    # set_digit_separator (libvvcore): the character integers are grouped
    # with — '_' unless a host (vvg's Settings) chooses ',' or none — in
    # digits_with_sep, an integer cell and a text column format_cell groups.
    DOUT=$("$FC" --digit-sep "$DATA/tiny.parquet" Start 2>&1)
    assert_contains "digit_sep_default" "$DOUT" "digit-sep default: -1_234_567 999 100 1_100 2_100"
    assert_contains "digit_sep_comma"   "$DOUT" "digit-sep comma: -1,234,567 999 100 1,100 2,100"
    assert_contains "digit_sep_none"    "$DOUT" "digit-sep none: -1234567 999 100 1100 2100"
    DOUT=$("$FC" --digit-sep "$DATA/tiny.vcf" POS 2>&1)
    assert_contains "digit_sep_format_cell_default" "$DOUT" "digit-sep default: -1_234_567 999 100 500 1_500"
    assert_contains "digit_sep_format_cell_comma"   "$DOUT" "digit-sep comma: -1,234,567 999 100 500 1,500"
else
    echo "  skip  features (no $FC)"
fi

# The JSON tree viewer: navigation, folding, search, copy (OSC 52), the
# table view and back, index pages, a truncated file, stdin via /dev/tty.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_json_tree run_with_timeout 300 python3 "$HERE/tui_json_check.py" "$VV" "$(bg_dir tui_json_tree)"
fi
assert_exit_code "json_tree_with_table_flag" 1 "$VV" --tree --tsv "$TMP/j.ndjson"
assert_exit_code "json_tree_not_json" 1 "$VV" --tree "$DATA/tiny.parquet"

# The first frame of the table viewer shows every column on screen: a source
# that reads nothing at open (JSON) used to stay blank until a key was pressed,
# and a column let in at the right edge once the widths were fitted (the AF
# column of an INFO-split VCF at 110 columns) painted blank the same way.
# first_paint NEEDLE COLS ARGS... prints True when NEEDLE is in the first 1.5 s.
first_paint() {
    python3 - "$VV" "$@" <<'PYFP'
import fcntl, os, pty, select, signal, struct, sys, termios, time
vv, needle, cols, args = sys.argv[1], sys.argv[2].encode(), int(sys.argv[3]), sys.argv[4:]
pid, fd = pty.fork()
if pid == 0:
    os.environ["TERM"] = "xterm-256color"
    os.execv(vv, [vv, "-i"] + args)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 12, cols, 0, 0))
out, end = b"", time.time() + 1.5
while time.time() < end:
    r, _, _ = select.select([fd], [], [], 0.1)
    if r:
        try: out += os.read(fd, 65536)
        except OSError: break
os.kill(pid, signal.SIGKILL); os.waitpid(pid, 0)
print(needle in out)
PYFP
}
if [ -n "$TUI_PTY" ]; then
    printf '{"id":1,"name":"alice"}\n{"id":2,"name":"bob"}\n' > "$TMP/first_paint.ndjson"
    assert_eq_file_inline "tui_json_table_first_paint" \
        "$(first_paint alice 80 --no-tree "$TMP/first_paint.ndjson")" "True"
    {
        printf '##fileformat=VCFv4.2\n'
        printf '##INFO=<ID=AC,Number=A,Type=Integer,Description="c">\n'
        printf '##INFO=<ID=AF,Number=A,Type=Float,Description="f">\n'
        printf '##INFO=<ID=DP,Number=1,Type=Integer,Description="d">\n'
        printf '##INFO=<ID=GENE,Number=1,Type=String,Description="g">\n'
        printf '##FORMAT=<ID=GT,Number=1,Type=String,Description="g">\n'
        printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\tFORMAT\tS1\tS2\n'
        printf 'chr1\t161541876\trs98795868\tA\tC\t528.3\tPASS\tAC=3;AF=0.667;DP=191;GENE=FCGR3A\tGT\t1/1\t0/1\n'
        printf 'chr1\t161542113\trs40360311\tG\tC\t852.1\tPASS\tAC=1;AF=0.250;DP=305;GENE=FCGR3A\tGT\t0/0\t0/1\n'
    } > "$TMP/first_paint.vcf"
    assert_eq_file_inline "tui_vcf_first_paint_right_edge" \
        "$(first_paint 0.667 110 "$TMP/first_paint.vcf")" "True"
    # A column that does not fit at the right edge is drawn cut, ending in
    # "…", instead of leaving blank space that reads as the end of the table;
    # with less than 3 cells left, a "›" in the header marks the rest. Five
    # 17-cell columns after a 5-cell index end at 90.
    { for i in $(seq -w 0 14); do printf 'column_%s\t' "$i"; done; echo
      for r in 0 1 2; do for i in $(seq 0 14); do printf 'value_%s_%s_xxxx\t' "$i" "$r"; done; echo; done
    } | sed 's/\t$//' > "$TMP/wide_edge.tsv"
    assert_eq_file_inline "tui_right_edge_clipped_column" \
        "$(first_paint "column_0$(printf '\xe2\x80\xa6')" 100 "$TMP/wide_edge.tsv")" "True"
    assert_eq_file_inline "tui_right_edge_more_marker" \
        "$(first_paint "$(printf '\xe2\x80\xba')" 92 "$TMP/wide_edge.tsv")" "True"
    # A locale category naming a locale that is not installed fails
    # setlocale(LC_ALL, ""); the TUI still draws its box lines (U+2500) in
    # the character set LC_CTYPE / LANG names, not as C-locale bytes.
    assert_eq_file_inline "tui_box_lines_with_missing_lc_time" \
        "$(LC_TIME=xx_XX.UTF-8 first_paint "$(printf '\xe2\x94\x80\xe2\x94\x80')" 100 "$TMP/wide_edge.tsv")" "True"
fi

# Search in a sorted view whose order cycles through every row group lands on
# the match (and n wraps to it); each chunk is scanned once per search.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_sorted_search run_with_timeout 120 python3 "$HERE/tui_sorted_search_check.py" "$VV" "$(bg_dir tui_sorted_search)"
else
    echo "  skip  tui_sorted_search (python3 not found)"
fi

# A sorted view whose screen draws rows of 20 row groups (more than the four
# chunks the viewer caches) draws every one of them, after G and PgDn too.
if [ -n "$TUI_PTY" ]; then
    bg_check tui_sorted_view run_with_timeout 120 python3 "$HERE/tui_sorted_view_check.py" "$VV" "$(bg_dir tui_sorted_view)"
fi

# `/` search, n / N and :N move the cell cursor to their target. They used to
# move only the viewport, which the next draw scrolled back to the cursor, so
# nothing past the first screen was reachable. Verified discriminating: on the
# previous build every check fails (row 150 / 250 never shown; y copies r0).
if [ -n "$TUI_PTY" ]; then
    bg_check tui_search_goto_cursor run_with_timeout 120 python3 "$HERE/tui_search_goto_check.py" "$VV" "$(bg_dir tui_search_goto_cursor)"
    # `/` on a matrix tab finds a gene (moves to its column) or a row label;
    # the detail pane of a 600-column tab reads and lists the columns from
    # its scroll offset. Verified discriminating: the previous build searched
    # the numeric cells (no match for a gene) and had no column-window pane.
    bg_check tui_wide_search_detail run_with_timeout 120 python3 "$HERE/tui_wide_check.py" "$VV" "$(bg_dir tui_wide_search_detail)" "$DATA/tiny.dense.h5ad"
    bg_check tui_marks run_with_timeout 120 python3 "$HERE/tui_marks_check.py" "$VV" "$(bg_dir tui_marks)"
    bg_check tui_view run_with_timeout 200 python3 "$HERE/tui_view_check.py" "$VV" "$(bg_dir tui_view)"
    mkdir -p "$TMP/tui_commands"
    bg_check tui_commands run_with_timeout 300 python3 "$HERE/tui_commands_check.py" "$VV" "$TMP/tui_commands"
    # Rows built before the viewer opened (two --sort keys, --distinct, --tail),
    # `:N` under a sort or filter, `/` with a hidden column. All fail on 1.40.0.
    bg_check tui_made_view run_with_timeout 200 python3 "$HERE/tui_made_view_check.py" "$VV" "$(bg_dir tui_made_view)"
    bg_check tui_markdown run_with_timeout 120 python3 "$HERE/tui_markdown_check.py" "$VV" "$DATA/tiny.md"
else
    echo "  skip  tui_search_goto_cursor (python3 not found)"
fi

# --pileup applies samtools mpileup's default read / base filters: --ff
# UNMAP,SECONDARY,QCFAIL,DUP, -Q 13, orphans dropped (-A), mate-overlap
# quality merging (-x); overridable with --exclude-flags/--ff,
# --require-flags/--rf, --min-mapq, --min-bq, --count-orphans,
# --ignore-overlaps. tiny.pileupfilters.bam has one read per filter; the
# expected text is samtools 1.24's output.
PF="$DATA/tiny.pileupfilters.bam"
if [ -f "$PF" ]; then
    assert_eq_file_inline "pileup_default_filters" \
        "$("$VV" --pileup --tsv --no-header "$PF" | head -10)" \
        "$(printf 'chr1\t100\tN\t1\t^]A\tI\nchr1\t101\tN\t2\tC^&G\tII\nchr1\t102\tN\t2\tGG\tII\nchr1\t103\tN\t3\tTG^]A\tIII\nchr1\t104\tN\t3\tAGA\tIII\nchr1\t105\tN\t4\tCTGA\tIII]\nchr1\t106\tN\t4\tGTGA\tIII]\nchr1\t107\tN\t4\tT$T$GA\tIII]\nchr1\t108\tN\t2\tG$A$\tI]\nchr1\t109\tN\t1\ta\t5')"
    assert_eq_file_inline "pileup_filters_off" \
        "$("$VV" --pileup --tsv --no-header --ff 0 --min-bq 0 --count-orphans --ignore-overlaps "$PF" | head -1)" \
        "$(printf 'chr1\t100\tN\t5\t^]A^]A^]A^]A^]T\tIIII+')"
    assert_eq_file_inline "pileup_min_mapq" \
        "$("$VV" --pileup --tsv --no-header --min-mapq 20 "$PF" | sed -n 2p)" \
        "$(printf 'chr1\t101\tN\t1\tC\tI')"
    # A position whose every base is filtered: depth 0 and `*`, like samtools.
    assert_contains "pileup_all_filtered_star" \
        "$("$VV" --pileup --tsv --no-header --min-bq 30 "$PF")" "$(printf 'chr1\t199\tN\t0\t*\t*')"
    assert_exit_code "pileup_bad_flag_name" 2 "$VV" --pileup --ff BOGUS "$PF"
    if command -v samtools >/dev/null 2>&1; then
        for pv in '|' '--ff 0 -Q 0 -A -x|--ff 0 --min-bq 0 --count-orphans --ignore-overlaps' \
                  '-Q 30|--min-bq 30' '-q 20|--min-mapq 20' \
                  '--rf PAIRED|--require-flags PAIRED' '--ff UNMAP,DUP|--exclude-flags UNMAP,DUP'; do
            so=${pv%|*}; vo=${pv#*|}
            # shellcheck disable=SC2086
            assert_eq_file_inline "pileup_vs_samtools [$so]" \
                "$("$VV" --pileup --tsv --no-header $vo "$PF")" "$(samtools mpileup $so "$PF" 2>/dev/null)"
        done
    fi
fi

# A full-file pass (sort / filter / search / stats) that runs after a
# forward-only stream has released batches can only see part of the file. It
# used to report that partial answer as if it were complete — evicted_any()
# existed for exactly this and had no callers. FASTQ batches every 4096
# records, so 20k records span several batches without a >16 MiB fixture.
if [ -n "$TUI_PTY" ]; then
    awk 'BEGIN{for(i=1;i<=20000;i++)printf "@r%d\nACGTACGT\n+\nIIIIIIII\n",i}' \
        > "$TMP/partial.fq"
    bg_check tui_marks_partial_full_pass python3 "$HERE/tui_partial_pass_check.py" "$VV" "$TMP/partial.fq"

    # FastxSource batches by record count (4096); a file of a few very long
    # records stays under that cap and, without a byte budget, becomes one giant
    # batch. A small VV_FASTX_BATCH_BYTES must split it (so eviction fires and a
    # full pass flags [PARTIAL]); the default budget must not (few records fit
    # one batch). The harness isolates the byte budget as the only variable.
    awk 'BEGIN{s="A"; while(length(s)<300000) s=s s; s=substr(s,1,300000);
               for(r=0;r<4;r++) printf "@rec%d\n%s\n+\n%s\n", r, s, s}' \
        > "$TMP/fewbig.fq"
    bg_check fastx_byte_budget_splits_batches python3 "$HERE/tui_fastx_byte_budget_check.py" "$VV" "$TMP/fewbig.fq"
    # Correctness: a small byte budget must not lose or corrupt any record.
    FB_FULL=$("$VV" --tsv --no-header "$TMP/fewbig.fq" | md5sum)
    FB_CAP=$(VV_FASTX_BATCH_BYTES=131072 "$VV" --tsv --no-header "$TMP/fewbig.fq" | md5sum)
    assert_eq_file_inline "fastx_byte_budget_output_identical" "$FB_CAP" "$FB_FULL"
else
    echo "  skip  tui_marks_partial_full_pass (python3 not found)"
fi

echo
echo "── Truthful exits ────────────────────────────────────────"
# A bad --select used to print an error and exit 0 in every mode except
# --json, so a pipeline could not tell a typo from a successful run. All the
# output modes must now agree: message on stderr, exit 1, nothing on stdout.
for MODE_NAME in tsv csv md json ndjson table vertical parquet arrow; do
    case "$MODE_NAME" in
        tsv)      set -- --tsv ;;
        csv)      set -- --csv ;;
        md)       set -- --md ;;
        json)     set -- --json ;;
        ndjson)   set -- --ndjson ;;
        table)    set -- --no-interactive -n 2 ;;
        vertical) set -- --vertical ;;
        parquet)  set -- --parquet "$TMP/sel.parquet" ;;
        arrow)    set -- --arrow "$TMP/sel.arrow" ;;
    esac
    assert_exit_code "bad_select_exits_1_$MODE_NAME" 1 \
        "$VV" --color=never "$DATA/tiny.parquet" --select Chr,Scoree "$@"
done
# The typo message suggests the real column rather than only naming the typo.
SEL_ERR=$("$VV" --color=never "$DATA/tiny.parquet" --select Chr,Scoree --tsv 2>&1 >/dev/null || true)
assert_contains "bad_select_suggests_column" "$SEL_ERR" "did you mean 'Score'"
# A bad --filter must be an error in the delimited/markdown/table paths too.
assert_exit_code "bad_filter_exits_1_tsv"   1 "$VV" "$DATA/tiny.parquet" --filter 'Nope > 1' --tsv
assert_exit_code "bad_filter_exits_1_md"    1 "$VV" "$DATA/tiny.parquet" --filter 'Nope > 1' --md
assert_exit_code "bad_filter_exits_1_table" 1 \
    "$VV" --no-interactive "$DATA/tiny.parquet" --filter 'Nope > 1' -n 2
# A valid --select still succeeds everywhere (the exit-code change must not
# leak into the happy path).
assert_exit_code "good_select_exits_0_tsv"  0 "$VV" "$DATA/tiny.parquet" --select Chr,Score --tsv
assert_exit_code "good_select_exits_0_md"   0 "$VV" "$DATA/tiny.parquet" --select Chr,Score --md
# --validate is a LociSSD-v3 check; it used to run its Parquet reader against
# any path, so a BED reported "Not a valid Parquet file" and exited 0, and a
# v4 "colblock" .lociss (not Parquet at all) reported the same.
assert_exit_code "validate_rejects_bed" 1 "$VV" "$DATA/tiny.bed" --validate
VAL_BED=$("$VV" --color=never "$DATA/tiny.bed" --validate 2>&1 || true)
refute_contains "validate_bed_no_parquet_noise" "$VAL_BED" "Not a valid Parquet file"
if [ -f "$DATA/tiny.v4.lociss" ]; then
    VAL_V4=$("$VV" --color=never "$DATA/tiny.v4.lociss" --validate 2>&1 || true)
    assert_contains "validate_v4_says_colblock" "$VAL_V4" "colblock"
    assert_exit_code "validate_v4_exits_1" 1 "$VV" "$DATA/tiny.v4.lociss" --validate
fi
# `--parquet -` / `--arrow -` spool through a temp file; honour $TMPDIR so a
# container with a tiny or read-only /tmp still converts.
SPOOL_TMP="$TMP/spool"
mkdir -p "$SPOOL_TMP"
TMPDIR="$SPOOL_TMP" "$VV" "$DATA/tiny.parquet" --parquet - > "$TMP/spooled.parquet" 2>/dev/null
TMPDIR="$SPOOL_TMP" "$VV" "$DATA/tiny.parquet" --arrow   - > "$TMP/spooled.arrow"   2>/dev/null
SPOOL_ROWS=$("$VV" --count "$TMP/spooled.parquet" 2>/dev/null)
assert_eq_file_inline "spool_tmpdir_parquet_roundtrip" "$SPOOL_ROWS" "20"
SPOOL_ROWS_A=$("$VV" --count "$TMP/spooled.arrow" 2>/dev/null)
assert_eq_file_inline "spool_tmpdir_arrow_roundtrip" "$SPOOL_ROWS_A" "20"
LEFTOVER=$(ls /tmp/vv-parquet-* /tmp/vv-arrow-* 2>/dev/null | wc -l | tr -d ' ')
assert_eq_file_inline "spool_tmpdir_leaves_tmp_alone" "$LEFTOVER" "0"

echo
echo "── Help / version ────────────────────────────────────────"
HELP_OUT=$("$VV" --help 2>&1 || true)
assert_contains "help_has_tagline" "$HELP_OUT" "vv -- universal genomic file viewer"
assert_contains "help_has_threads" "$HELP_OUT" "--threads"
assert_contains "help_has_region"  "$HELP_OUT" "--region"
VERSION_OUT=$("$VV" --version 2>&1 || true)
assert_contains "version_starts_with_vv" "$VERSION_OUT" "vv "

# ── Plain text ───────────────────────────────────────────────────────────────
# Every one of these cases used to be the same error at exit 1 ("unrecognised
# file extension"): a .txt, a shell script, an extension-less README and 4 KiB
# of /dev/urandom were indistinguishable to the user, and the error's own
# advice (`cat foo.txt | vv -`) rendered prose as a 1-column table with line 1
# promoted to a header.
TXT="$TMP/notes.txt"
printf 'first line\nsecond\n\nfourth after a blank\n' > "$TXT"

# THE assertion. Byte-identical output catches line-ending mangling, a stray
# index column, a doubled or missing trailing newline and ANSI leakage in one
# check — and it is what makes `vv f.log > copy` a safe thing to type.
"$VV" "$TXT" > "$TMP/txt.out" 2>/dev/null
if cmp -s "$TMP/txt.out" "$TXT"; then
    PASS=$((PASS+1)); echo "  ok    text_bytes_exact"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_bytes_exact"
    cmp "$TMP/txt.out" "$TXT" 2>&1 | sed 's/^/       /' | head -3
fi

# A file whose last line has no terminator must not gain one — the classic
# off-by-one, and the difference between a round-trip and a corruption.
printf 'alpha\nomega' > "$TMP/nonl.txt"
"$VV" "$TMP/nonl.txt" > "$TMP/nonl.out" 2>/dev/null
if cmp -s "$TMP/nonl.out" "$TMP/nonl.txt"; then
    PASS=$((PASS+1)); echo "  ok    text_no_trailing_newline_preserved"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_no_trailing_newline_preserved"
fi
# ...and --count must not miscount it either.
assert_eq_file_inline "text_count_no_trailing_newline" \
    "$("$VV" --count "$TMP/nonl.txt" 2>/dev/null)" "2"

# CRLF survives. LineReader (used by the preamble strippers) drops '\r'
# ANYWHERE in a line, which is why TextSource splits on '\n' only.
printf 'dos\r\nlines\r\n' > "$TMP/crlf.txt"
"$VV" "$TMP/crlf.txt" > "$TMP/crlf.out" 2>/dev/null
if cmp -s "$TMP/crlf.out" "$TMP/crlf.txt"; then
    PASS=$((PASS+1)); echo "  ok    text_crlf_roundtrip"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_crlf_roundtrip"
fi

# UTF-8 and Latin-1 are both text. Neither may be mistaken for binary.
printf 'ol\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xf0\x9f\xa7\xac\n' > "$TMP/u8.txt"
"$VV" "$TMP/u8.txt" > "$TMP/u8.out" 2>/dev/null
if cmp -s "$TMP/u8.out" "$TMP/u8.txt"; then
    PASS=$((PASS+1)); echo "  ok    text_utf8_roundtrip"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_utf8_roundtrip"
fi
printf 'caf\xe9 na\xefve\n' > "$TMP/l1.txt"
assert_exit_code "text_latin1_accepted" 0 "$VV" "$TMP/l1.txt"

# Tab-separated columns in a .txt or an unknown extension are a table; prose,
# ragged lines, indented code, one line and a .log are not.
TB="$TMP/tabbed"; mkdir -p "$TB"
printf 'g\tn\na\t1\nb\t2\n' > "$TB/a.txt"
printf '# made by x\n# v2\ng\tn\na\t1\nb\t2\n' > "$TB/c.counts"
printf 'A\tB\n"a"\t1\t2\n"b"\t3\t4\n' > "$TB/r.txt"
printf '\xff\xfeg\x00\t\x00n\x00\n\x00a\x00\t\x001\x00\n\x00' > "$TB/u.txt"
printf ' 0.10\t5\tU\n99.90\t95\tR\n' > "$TB/k.report"
gzip -c "$TB/a.txt" > "$TB/z.txt.gz"
for tc in 'a.txt|g,n;a,1;b,2;' 'c.counts|g,n;a,1;b,2;' 'r.txt|index,A,B;a,1,2;b,3,4;' 'u.txt|g,n;a,1;' \
          'z.txt.gz|g,n;a,1;b,2;' 'k.report|f0,f1,f2;0.1,5,U;99.9,95,R;'; do
    assert_eq_file_inline "tab_table_found [${tc%%|*}]" \
        "$("$VV" --tsv "$TB/${tc%%|*}" 2>/dev/null | tr '\t\n' ',;')" "${tc#*|}"
done
cp "$DATA/tiny.vcf" "$TB/v.txt"
assert_eq_file_inline "tab_table_vcf_header" "$("$VV" --tsv "$TB/v.txt" 2>/dev/null | sha256_of)" \
    "$("$VV" --tsv "$DATA/tiny.vcf" | sha256_of)"
assert_contains "tab_table_note" "$("$VV" --count "$TB/a.txt" 2>&1 >/dev/null)" "read as a table (--text shows it as text)"
printf 'a\t1\n\nb\t2\n' > "$TB/blank.txt"; printf 'a\t1\nb\t2\t3\nc\t4\n' > "$TB/ragged.txt"
printf '\tif x:\n\ty\n' > "$TB/indent.txt"; printf 'key\tvalue\n' > "$TB/one.txt"; cp "$TB/a.txt" "$TB/x.log"
for t in blank.txt ragged.txt indent.txt one.txt x.log; do
    "$VV" "$TB/$t" > "$TB/out" 2>/dev/null
    assert_eq_file_inline "tab_text_stays [$t]" "$(sha256_of < "$TB/out")" "$(sha256_of < "$TB/$t")"
done
assert_eq_file_inline "tab_table_text_flag" "$("$VV" --text "$TB/a.txt" 2>/dev/null | sha256_of)" "$(sha256_of < "$TB/a.txt")"

# ── Binary is refused, at both entry points ─────────────────────────────────
# Deliberately unlike less, which offers to dump it anyway. stdout must be
# EMPTY, not merely "not the file" — a partial dump of control bytes can leave
# a terminal in a broken state.
head -c 4096 /dev/urandom > "$TMP/rand.bin"
assert_exit_code "text_binary_refused" 1 "$VV" "$TMP/rand.bin"
BIN_OUT=$("$VV" "$TMP/rand.bin" 2>/dev/null | wc -c | tr -d ' ')
assert_eq_file_inline "text_binary_stdout_empty" "$BIN_OUT" "0"
BIN_ERR=$("$VV" "$TMP/rand.bin" 2>&1 >/dev/null || true)
assert_contains "text_binary_says_why" "$BIN_ERR" "binary file, not shown"
refute_contains "text_binary_no_rename_advice" "$BIN_ERR" "Rename to one of"

# A NUL anywhere in the first 8 KiB is binary, however much text surrounds it.
printf 'looks like text for a while\n\000\nand more text\n' > "$TMP/nul.bin"
assert_exit_code "text_nul_byte_refused" 1 "$VV" "$TMP/nul.bin"

# stdin is the second entry point. Piped binary used to reach Arrow's CSV
# reader, which echoed the raw bytes back inside a parse error.
cat "$TMP/rand.bin" | "$VV" - >/dev/null 2>&1
assert_eq_file_inline "text_binary_stdin_refused" "$?" "1"
STDIN_BIN=$(cat "$TMP/rand.bin" | "$VV" - 2>/dev/null | wc -c | tr -d ' ')
assert_eq_file_inline "text_binary_stdin_stdout_empty" "$STDIN_BIN" "0"
# ...and piped text still reaches the CSV reader, unchanged.
STDIN_TSV=$(printf 'a\tb\n1\t2\n' | "$VV" - -n 5 2>/dev/null)
assert_contains "text_stdin_tsv_unchanged" "$STDIN_TSV" "│"

# UTF-16 gets its own message naming iconv. Without the BOM test ordering,
# every Windows-exported file would hit the generic "binary" error instead.
printf '\xff\xfeh\x00e\x00l\x00l\x00o\x00\n\x00' > "$TMP/u16.txt"
assert_exit_code "text_utf16_refused" 1 "$VV" "$TMP/u16.txt"
U16_ERR=$("$VV" "$TMP/u16.txt" 2>&1 >/dev/null || true)
assert_contains "text_utf16_names_iconv" "$U16_ERR" "iconv -f UTF-16"
printf '\xff\xfe\x00\x00h\x00\x00\x00' > "$TMP/u32.txt"
U32_ERR=$("$VV" "$TMP/u32.txt" 2>&1 >/dev/null || true)
assert_contains "text_utf32_names_iconv" "$U32_ERR" "iconv -f UTF-32"
# A UTF-16 table (Excel's "Unicode text") is read, from a file and a pipe.
for c in "utf-16-le|fffe" "utf-16-be|feff"; do
    IFS='|' read -r enc bom <<<"$c"
    python3 -c "import sys; sys.stdout.buffer.write(bytes.fromhex('$bom') + 'gene\tn\n\u017b\u00f3\t3\n\U0001F600\t4\n'.encode('$enc'))" > "$TMP/u16.tsv"
    U16_WANT=$(printf 'gene\tn\n\xc5\xbb\xc3\xb3\t3\n\xf0\x9f\x98\x80\t4')
    assert_eq_file_inline "utf16_table [$enc]" "$("$VV" --tsv "$TMP/u16.tsv" 2>&1)" "$U16_WANT"
    assert_eq_file_inline "utf16_table_stdin [$enc]" "$("$VV" --tsv - < "$TMP/u16.tsv" 2>&1)" "$U16_WANT"
done
# Two numbers on the first line are not enough for PHYLIP.
printf '3 4\n5 6\n7 8\n9 10\n' > "$TMP/pairs.xyz"
assert_eq_file_inline "phylip_not_number_pairs" "$("$VV" "$TMP/pairs.xyz" 2>&1 | grep -c identity)" "0"
printf '2 8\nseqA  ACGTACGT\nseqB  ACG-ACGT\n' > "$TMP/aln.xyz"
assert_contains "phylip_by_content" "$("$VV" --tsv "$TMP/aln.xyz" 2>&1)" "identity"
# A UTF-8 BOM is text, and must be tested before the NUL rule fires.
printf '\xef\xbb\xbfbom then text\n' > "$TMP/bom.txt"
assert_exit_code "text_utf8_bom_accepted" 0 "$VV" "$TMP/bom.txt"
# An ANSI-coloured log is text: ESC is excluded from the control-byte count.
printf '\033[31mred line\033[0m\nplain line\n' > "$TMP/ansi.log"
assert_exit_code "text_ansi_log_accepted" 0 "$VV" "$TMP/ansi.log"

# ── Detection order ─────────────────────────────────────────────────────────
# Text is the FALLBACK. A known format extension must still win, in both
# directions, or adding text mode would have silently changed what vv does
# with files it already handled.
printf 'Chr\tStart\tEnd\nchr1\t1\t2\n' > "$TMP/prose.tsv"
TSV_STILL=$("$VV" -n 5 "$TMP/prose.tsv" 2>/dev/null)
assert_contains "text_still_prefers_tsv_reader" "$TSV_STILL" "│"
cp "$TMP/../$(basename "$TMP")/notes.txt" /dev/null 2>/dev/null || true
cp tests/data/tiny.parquet "$TMP/mystery.dat"
DAT_PQ=$("$VV" -n 2 "$TMP/mystery.dat" 2>/dev/null)
assert_contains "text_magic_still_wins_over_sniff" "$DAT_PQ" "Chr"

# An unknown extension that IS text now renders, with a note on stderr saying
# why — a results.dat holding a TSV used to be an error telling you to rename
# it, and silently becoming a text dump would be the regression in spirit.
cp "$TXT" "$TMP/results.dat"
assert_exit_code "text_unknown_ext_sniffed" 0 "$VV" "$TMP/results.dat"
DAT_ERR=$("$VV" "$TMP/results.dat" 2>&1 >/dev/null || true)
assert_contains "text_unknown_ext_notes_sniff" "$DAT_ERR" "shown as plain text"
# ...but an extension-less file gets no note, or every README nags.
cp "$TXT" "$TMP/README"
README_ERR=$("$VV" "$TMP/README" 2>&1 >/dev/null || true)
assert_eq_file_inline "text_extensionless_no_note" "$README_ERR" ""
assert_exit_code "text_extensionless_renders" 0 "$VV" "$TMP/README"

# --text forces text mode whatever the extension says: the escape hatch for
# reading a .md source or a .csv raw.
printf 'a,b\n1,2\n' > "$TMP/d.csv"
CSV_RAW=$("$VV" --text "$TMP/d.csv" 2>/dev/null)
assert_eq_file_inline "text_force_flag_bypasses_reader" "$CSV_RAW" "$(printf 'a,b\n1,2')"
refute_contains "text_force_flag_no_table" "$CSV_RAW" "│"
# ...but --text does not disable the binary refusal.
assert_exit_code "text_force_flag_still_refuses_binary" 1 "$VV" --text "$TMP/rand.bin"

# gzip is detected by magic, not by suffix, so a rotated log works too.
gzip -c "$TXT" > "$TMP/notes.txt.gz"
"$VV" "$TMP/notes.txt.gz" > "$TMP/gz.out" 2>/dev/null
if cmp -s "$TMP/gz.out" "$TXT"; then
    PASS=$((PASS+1)); echo "  ok    text_gz_roundtrip"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_gz_roundtrip"
fi
gzip -c "$TXT" > "$TMP/syslog.1.gz"      # no suffix list can catch this one
"$VV" "$TMP/syslog.1.gz" > "$TMP/gz2.out" 2>/dev/null
if cmp -s "$TMP/gz2.out" "$TXT"; then
    PASS=$((PASS+1)); echo "  ok    text_rotated_gz_roundtrip"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_rotated_gz_roundtrip"
fi

# An empty file is text, and renders as nothing at exit 0. NB this flips
# `vv empty.dat` from 1 to 0 — pinned deliberately.
: > "$TMP/empty.txt"
assert_exit_code "text_empty_file_ok" 0 "$VV" "$TMP/empty.txt"
EMPTY_OUT=$("$VV" "$TMP/empty.txt" 2>/dev/null | wc -c | tr -d ' ')
assert_eq_file_inline "text_empty_file_no_output" "$EMPTY_OUT" "0"

# ── Row-selection flags work naturally over one column of lines ─────────────
assert_eq_file_inline "text_count" "$("$VV" --count "$TXT" 2>/dev/null)" "4"
assert_eq_file_inline "text_head" \
    "$("$VV" -n 2 "$TXT" 2>/dev/null)" "$(printf 'first line\nsecond')"
# -n 0 means all rows everywhere else in vv; it must not mean "none" here.
"$VV" -n 0 "$TXT" > "$TMP/n0.out" 2>/dev/null
if cmp -s "$TMP/n0.out" "$TXT"; then
    PASS=$((PASS+1)); echo "  ok    text_head_zero_is_all"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_head_zero_is_all"
fi
assert_eq_file_inline "text_tail" \
    "$("$VV" --tail 2 "$TXT" 2>/dev/null)" "$(printf '\nfourth after a blank')"
# A table with many columns is summarised a column per thread; the result
# does not depend on the thread count (20 columns x 5,000 rows, with nulls,
# text and value counts).
awk 'BEGIN { OFS = "\t"; h = "c0"; for (j = 1; j < 20; j++) h = h OFS "c" j; print h
             for (i = 0; i < 5000; i++) { l = (i % 7 ? i * 0.37 : "");
                 for (j = 1; j < 20; j++) l = l OFS (j % 5 ? (i * j) % 101 / 3 : "t" (i * j) % 13); print l } }' > "$TMP/wide20.tsv"
assert_eq_file_inline "describe_threads_same" \
    "$("$VV" -@ 1 --describe "$TMP/wide20.tsv" | cksum) $("$VV" -@ 1 --value-counts c1,c5 --tsv "$TMP/wide20.tsv" | cksum)" \
    "$("$VV" -@ 4 --describe "$TMP/wide20.tsv" | cksum) $("$VV" -@ 4 --value-counts c1,c5 --tsv "$TMP/wide20.tsv" | cksum)"
# The text --tail ring drops its oldest line in constant time (it erased
# the front of a vector per line: 3 M lines, --tail 100000 took 268 s).
seq 1 200000 | sed 's/^/log line /' > "$TMP/tail200k.log"
assert_eq_file_inline "text_tail_large_ring" \
    "$(run_with_timeout 20 "$VV" --tail 50000 "$TMP/tail200k.log" | cksum)" \
    "$(tail -n 50000 "$TMP/tail200k.log" | cksum)"
# --filter over the `line` column is grep, and the column name is documented.
assert_eq_file_inline "text_filter_greps" \
    "$("$VV" --filter 'line contains "line"' "$TXT" 2>/dev/null)" "first line"
assert_eq_file_inline "text_filter_count" \
    "$("$VV" --filter 'line contains "line"' --count "$TXT" 2>/dev/null)" "1"
assert_eq_file_inline "text_list_columns" \
    "$("$VV" --list-columns "$TXT" 2>/dev/null)" "line"

# ── Flags that do NOT apply are errors, not silent no-ops ───────────────────
# This loop is the anti-rot mechanism: a flag added to the tabular surface
# without a decision here shows up as a failure.
for F in --schema --describe --stats --list-tabs --heatmap --pileup \
         --decode-pileup --tsv --csv --json --vertical; do
    assert_exit_code "text_rejects_${F#--}" 1 "$VV" "$F" "$TXT"
done
assert_exit_code "text_rejects_unique"  1 "$VV" --unique line "$TXT"
assert_exit_code "text_rejects_select"  1 "$VV" --select line "$TXT"
assert_exit_code "text_rejects_sample"  1 "$VV" --sample 2    "$TXT"
assert_exit_code "text_rejects_tab"     1 "$VV" --tab X       "$TXT"
assert_exit_code "text_rejects_expand"  1 "$VV" --expand line "$TXT"
assert_exit_code "text_rejects_parquet" 1 "$VV" --parquet "$TMP/t.parquet" "$TXT"
assert_exit_code "text_rejects_arrow"   1 "$VV" --arrow   "$TMP/t.arrow"   "$TXT"
# Rejection prints NOTHING on stdout — not the file first, then the error.
TXT_REJ=$("$VV" --schema "$TXT" 2>/dev/null | wc -c | tr -d ' ')
assert_eq_file_inline "text_reject_stdout_empty" "$TXT_REJ" "0"
TXT_REJ_ERR=$("$VV" --tsv "$TXT" 2>&1 >/dev/null || true)
assert_contains "text_reject_says_why" "$TXT_REJ_ERR" "does not apply to a text file"
# `vh` implies --vertical from argv[0]; it must not fail on a flag nobody typed.
cp "$VV" "$TMP/vh"
assert_exit_code "text_vh_argv0_vertical_allowed" 0 "$TMP/vh" "$TXT"
rm -f "$TMP/vh"
# -r has an explicit warn-don't-error precedent (#88) and keeps it here.
assert_exit_code "text_region_warns_not_errors" 0 "$VV" -r chr1 "$TXT"
TXT_REG=$("$VV" -r chr1 "$TXT" 2>&1 >/dev/null || true)
assert_contains "text_region_warning_shown" "$TXT_REG" "no region index"

# The TUI side, under a pty. The load-bearing checks are that a long line is
# CHOPPED at the screen edge rather than ellipsised at max_col_w_ (32), and
# that there is no `line / string` column header — a naive "let TextSource
# fall through to the table renderer" implementation fails both. Verified by
# running this harness against a build with the text branch removed from
# draw_data_row: it reports 8 distinct failures.
if [ -n "$TUI_PTY" ]; then
    bg_check text_tui_document_view run_with_timeout 180 python3 "$HERE/text_tui_check.py" "$VV" "$(bg_dir text_tui_document_view)"
else
    echo "  skip  text_tui_document_view (python3 not found)"
fi

# ── Type-id -> Arrow type must cover every id its callers produce ────────────
# arrow_type_for_id() handled only INT64/DOUBLE/BINARY and fell through to
# utf8(), so the declared schema said `string` while the chunk carried the real
# array. Arrow does not check that on the write path: --parquet failed loudly,
# but --arrow exited 0 and wrote an IPC file nothing could read back
# ("buffer_index out of range") — for 7 of the 9 NumPy dtypes and for every VCF
# Flag INFO key. Exit 0 plus an unreadable file is the worst failure mode there
# is, so each dtype is round-tripped rather than merely schema-checked.
# The .npz summary names why an array is not shown: only an object array is
# pickled; a datetime unit finer than ns has no Arrow type; fixed-width
# strings and datetimes in the usual units are read.
if python3 -c 'import numpy' 2>/dev/null; then
    python3 -c 'import numpy as np, sys; np.savez(sys.argv[1], o=np.array([1, "a"], dtype=object), d=np.array(["2024-01-01"], dtype="M8[D]"), u=np.array(["ab"]), p=np.array([1], dtype="M8[ps]"))' "$TMP/kinds.npz"
    assert_eq_file_inline "npz_unsupported_kind_labels" \
        "$("$VV" --tsv --tab summary "$TMP/kinds.npz" 2>/dev/null | cut -f1,4 | tail -n +2 | tr '\n' ';')" \
        "o	(pickled / object — skipped);d	1-D;u	1-D;p	(datetime — unsupported unit);"
fi
# Fixed-width strings and datetimes (tiny.strings.npz): values as numpy prints them.
STR="$DATA/tiny.strings.npz"
if [ -f "$STR" ]; then
    npzcol() { "$VV" --tab "$1" --tsv --no-header "$STR" 2>&1 | tr '\n' '|'; }
    assert_eq_file_inline "npz_unicode"       "$(npzcol labels)" "CD4 T|B cell|ß日本|"
    assert_eq_file_inline "npz_unicode_be"    "$(npzcol big)"    "ab|x|"
    assert_eq_file_inline "npz_bytes"         "$(npzcol codes)"  "AC|G||"
    assert_eq_file_inline "npz_bytes_binary"  "$(npzcol raw)"    "0xff0061|ok|"
    assert_eq_file_inline "npz_date_days"     "$(npzcol day)"    "2024-01-02||1969-12-31|"
    assert_eq_file_inline "npz_date_months"   "$(npzcol mon)"    "2024-03-01|1969-11-01|"
    assert_eq_file_inline "npz_date_years"    "$(npzcol yr)"     "2024-01-01|1900-01-01|"
    assert_eq_file_inline "npz_date_weeks"    "$(npzcol wk)"     "1970-01-01|1970-01-08|"
    assert_eq_file_inline "npz_ts_ns"         "$(npzcol ts)"     "2024-01-02 03:04:05.123456789||"
    assert_eq_file_inline "npz_ts_hours"      "$(npzcol hrs)"    "2024-01-02 05:00:00|"
    assert_eq_file_inline "npz_ts_multiplier" "$(npzcol ten)"    "1970-01-01 00:00:30|"
    assert_eq_file_inline "npz_timedelta"     "$(npzcol dur)"    "90|-5||"
    assert_eq_file_inline "npz_str_2d_c"      "$(npzcol mat)"    "a	bb|ccc	d|"
    assert_eq_file_inline "npz_str_2d_f"      "$(npzcol fmat)"   "a	bb|ccc	d|"
    assert_contains "npz_types" "$("$VV" --tab day --schema --color=never "$STR"; "$VV" --tab ts --schema --color=never "$STR"; "$VV" --tab dur --schema --color=never "$STR")" "date32"
    assert_contains "npz_types_ts" "$("$VV" --tab ts --schema --color=never "$STR")" "timestamp[ns]"
    assert_contains "npz_types_dur" "$("$VV" --tab dur --schema --color=never "$STR")" "duration[s]"
    for T in labels raw day ts dur mat; do
        "$VV" --tab "$T" --parquet "$TMP/npzs.parquet" "$STR" >/dev/null 2>&1
        assert_eq_file_inline "npz_${T}_parquet_roundtrip" \
            "$("$VV" --tsv --no-header "$TMP/npzs.parquet" 2>&1 | tr '\n' '|')" "$(npzcol "$T")"
    done
fi
DT="$DATA/tiny.dtypes.npz"
for T in i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 b; do
    assert_exit_code "npy_dtype_${T}_arrow_writes"  0 "$VV" --tab "$T" --arrow   "$TMP/dt.arrow"   "$DT"
    # The load-bearing half: the file must be READABLE, not merely written.
    "$VV" --tab "$T" --arrow "$TMP/dt.arrow" "$DT" >/dev/null 2>&1
    assert_exit_code "npy_dtype_${T}_arrow_reads_back" 0 "$VV" -n 3 "$TMP/dt.arrow"
    assert_exit_code "npy_dtype_${T}_parquet" 0 "$VV" --tab "$T" --parquet "$TMP/dt.parquet" "$DT"
done
# ...and the values survive, not just the file structure.
"$VV" --tab i32 --arrow "$TMP/dt.arrow" "$DT" >/dev/null 2>&1
assert_eq_file_inline "npy_dtype_i32_values_roundtrip" \
    "$("$VV" --tsv --no-header -n 3 "$TMP/dt.arrow" 2>/dev/null | paste -sd, -)" "-32,0,32"
"$VV" --tab b --arrow "$TMP/dt.arrow" "$DT" >/dev/null 2>&1
assert_eq_file_inline "npy_dtype_bool_values_roundtrip" \
    "$("$VV" --tsv --no-header -n 3 "$TMP/dt.arrow" 2>/dev/null | paste -sd, -)" "true,false,true"
# The declared type must be the real one, not utf8.
assert_contains "npy_dtype_i32_schema_is_int32" \
    "$("$VV" --tab i32 --schema "$DT" 2>/dev/null)" "int32"
assert_contains "npy_dtype_bool_schema_is_bool" \
    "$("$VV" --tab b --schema "$DT" 2>/dev/null)" "bool"

# A VCF Flag INFO key is the same bug reached through --expand. DB/SOMATIC/
# IMPRECISE/VALIDATED are Flag in essentially every real callset.
FLAGVCF="$TMP/flag.vcf"
{
  printf '##fileformat=VCFv4.2\n'
  printf '##INFO=<ID=AF,Number=1,Type=Float,Description="Allele frequency">\n'
  printf '##INFO=<ID=DB,Number=0,Type=Flag,Description="dbSNP membership">\n'
  printf '#CHROM\tPOS\tID\tREF\tALT\tQUAL\tFILTER\tINFO\n'
  printf 'chr1\t100\trs1\tA\tG\t30\tPASS\tAF=0.5;DB\n'
  printf 'chr1\t500\t.\tC\tT\t40\tPASS\tAF=0.1\n'
} > "$FLAGVCF"
assert_contains "expand_vcf_flag_schema_is_bool" \
    "$("$VV" --expand INFO --schema "$FLAGVCF" 2>/dev/null)" "bool"
assert_exit_code "expand_vcf_flag_parquet" 0 "$VV" --expand INFO --parquet "$TMP/f.parquet" "$FLAGVCF"
assert_exit_code "expand_vcf_flag_arrow"   0 "$VV" --expand INFO --arrow   "$TMP/f.arrow"   "$FLAGVCF"
assert_exit_code "expand_vcf_flag_arrow_reads_back" 0 "$VV" -n 2 "$TMP/f.arrow"
assert_eq_file_inline "expand_vcf_flag_values" \
    "$("$VV" --expand INFO --select DB --tsv --no-header "$FLAGVCF" 2>/dev/null | paste -sd, -)" \
    "true,false"

# ── --expand refuses a column that is not a key=value list, on VCF too ───────
# The shape gate lived only in the discovery branch. A VCF has ##INFO
# declarations, so the declared-keys branch was taken for ANY named column —
# `--expand REF` appended every declared key as an all-null column at exit 0,
# while man/vv.1 promises such a column is refused.
assert_exit_code "expand_vcf_refuses_ref"    1 "$VV" --expand REF    "$FLAGVCF"
assert_exit_code "expand_vcf_refuses_filter" 1 "$VV" --expand FILTER "$FLAGVCF"
EXP_REF_ERR=$("$VV" --expand REF "$FLAGVCF" 2>&1 >/dev/null || true)
assert_contains "expand_vcf_refuses_ref_says_why" "$EXP_REF_ERR" "does not look like a key=value list"
# ...and the column it IS for still works.
assert_contains "expand_vcf_info_still_works" \
    "$("$VV" --expand INFO --tsv "$FLAGVCF" 2>/dev/null | head -1)" "DB"

# ── --text reaches the files the docs promise it reaches ─────────────────────
# `vv --text notes.md` is the literal example in man/vv.1, docs/USAGE.md and
# the README. main() intercepted markdown before open_source() ever saw the
# flag, so it was a silent no-op: byte-identical output, exit 0, no warning.
"$VV" --text "$DATA/tiny.md" > "$TMP/mdsrc.out" 2>/dev/null
if cmp -s "$TMP/mdsrc.out" "$DATA/tiny.md"; then
    PASS=$((PASS+1)); echo "  ok    text_flag_shows_markdown_source"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_flag_shows_markdown_source"
fi
# ...and without it markdown still renders.
assert_contains "markdown_still_renders_without_text_flag" \
    "$("$VV" --no-interactive "$DATA/tiny.md" 2>/dev/null)" "•"
# wrap_runs must hard-cut a word longer than the wrap width (its doc comment
# promises this) instead of letting it overflow. A 120-char unbreakable word at
# COLUMNS=50 must leave no rendered line wider than 50; before the fix it
# produced one 120-column line. (COLUMNS drives the markdown render width.)
MDWRAP="$TMP/longword.md"
LONGW=$(awk 'BEGIN{s="";for(i=0;i<120;i++)s=s"x";print s}')
printf '# T\n\nA %s end.\n' "$LONGW" > "$MDWRAP"
MDWRAP_OK=$(COLUMNS=50 "$VV" --color=never "$MDWRAP" 2>/dev/null \
    | awk '{ if (length($0) > 50) bad=1 } END { print bad ? "OVERFLOW" : "ok" }')
assert_eq_file_inline "md_wrap_hardcuts_long_word" "$MDWRAP_OK" "ok"
rm -f "$MDWRAP"
# An unbalanced inline HTML tag must not leak its style into later blocks. A
# <b> with no </b> makes its own text bold, but the following paragraph must
# render normally (inline style/role are reset at block boundaries).
MDLEAK="$TMP/leak.md"
printf 'Intro <b>bold text\n\nSecond paragraph normal.\n' > "$MDLEAK"
MDLEAK_2ND=$("$VV" --color=always "$MDLEAK" 2>/dev/null | grep -a "Second paragraph")
if printf '%s' "$MDLEAK_2ND" | grep -qaF "$(printf '\033[1m')"; then
    MDLEAK_RES=leaked; else MDLEAK_RES=clean; fi
assert_eq_file_inline "md_unclosed_tag_no_style_leak" "$MDLEAK_RES" "clean"
rm -f "$MDLEAK"
# role is a stack: a nested span that sets its own role (inline code inside a
# link) must restore the outer role on close, not blank it. After the `code`,
# " and more" is still inside the link, so it must carry the link colour again —
# i.e. the underline SGR is NOT immediately followed by that text with no colour.
MDROLE="$TMP/role.md"
printf 'See [the `code` and more](http://x) end.\n' > "$MDROLE"
if "$VV" --color=always "$MDROLE" 2>/dev/null | grep -qaF "$(printf '\033[4m and more')"; then
    MDROLE_RES=lost; else MDROLE_RES=restored; fi
assert_eq_file_inline "md_role_restored_after_nested_span" "$MDROLE_RES" "restored"
rm -f "$MDROLE"
# A hrefless <a> opens no OSC 8 hyperlink, so its close must not emit a stray
# OSC 8 escape (which would truncate any surrounding link). With OSC 8 forced on
# (KITTY_WINDOW_ID), a <a>..</a> without href must produce zero OSC 8 sequences.
MDHREF="$TMP/href.md"
printf 'X <a>no href</a> Y.\n' > "$MDHREF"
MDHREF_N=$(KITTY_WINDOW_ID=1 "$VV" --color=always "$MDHREF" 2>/dev/null \
    | grep -oaF "$(printf '\033]8;;')" | wc -l | tr -d ' ')
assert_eq_file_inline "md_hrefless_a_no_osc8" "$MDHREF_N" "0"
rm -f "$MDHREF"

# stdin: `cat foo.log | vv --text -` must match `vv foo.log`. The flag was
# excluded from the `-` path, so piped prose still went to the CSV reader,
# which promotes line 1 to a header and drops it from the data.
printf 'first line\nsecond\n\nfourth\n' > "$TMP/pipe.txt"
"$VV" --text - < "$TMP/pipe.txt" > "$TMP/pipe.out" 2>/dev/null
if cmp -s "$TMP/pipe.out" "$TMP/pipe.txt"; then
    PASS=$((PASS+1)); echo "  ok    text_flag_stdin_verbatim"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_flag_stdin_verbatim"
fi
gzip -c "$TMP/pipe.txt" > "$TMP/pipe.txt.gz"
"$VV" --text - < "$TMP/pipe.txt.gz" > "$TMP/pipegz.out" 2>/dev/null
if cmp -s "$TMP/pipegz.out" "$TMP/pipe.txt"; then
    PASS=$((PASS+1)); echo "  ok    text_flag_stdin_gz_verbatim"
else
    FAIL=$((FAIL+1)); echo "  FAIL  text_flag_stdin_gz_verbatim"
fi
# --text must not disable the binary refusal on stdin either.
head -c 2048 /dev/urandom > "$TMP/pipe.bin"
"$VV" --text - < "$TMP/pipe.bin" >/dev/null 2>&1
assert_eq_file_inline "text_flag_stdin_still_refuses_binary" "$?" "1"
# Without --text, stdin still reaches the CSV reader — deliberately unchanged.
assert_contains "stdin_without_text_flag_unchanged" \
    "$(printf 'a\tb\n1\t2\n' | "$VV" - -n 3 2>/dev/null)" "│"

# ── --md is an output mode, and obeys the same rules as --tsv ────────────────
# It had no entry in document_flag_error()'s table, so it escaped the gate in
# both document modes: on a text file it produced the one-column `line` table
# the feature exists to remove, and on markdown it was ignored entirely, so
# `vv README.md --md > tables.md` returned the rendered prose.
assert_exit_code "text_rejects_md" 1 "$VV" --md "$TXT"
MD_TXT_ERR=$("$VV" --md "$TXT" 2>&1 >/dev/null || true)
assert_contains "text_rejects_md_says_why" "$MD_TXT_ERR" "does not apply to a text file"
MD_TBL=$("$VV" --md "$DATA/tiny.md" 2>/dev/null)
assert_contains  "markdown_md_emits_table"      "$MD_TBL" "| --- |"
refute_contains  "markdown_md_omits_prose"      "$MD_TBL" "Hand-crafted fixture"

# ── -n past 4 M cells is written a block at a time ──────────────────────────
# Up to 4 M cells (rows x columns) -n reads its rows as one table
# (read_first); past that the chunk loop writes them a block at a time. Both
# must give the head of the full export (8 columns: 524,288 rows is the line).
WIDE_N="$TMP/wide_n.tsv"
awk 'BEGIN { print "a\tb\tc\td\te\tf\tg\th";
             for (i = 0; i < 600000; i++) print i "\t" i%7 "\t" i%11 "\tx" i%13 "\t" i*3 "\t" i%5 "\t" i%17 "\ty" i }' > "$WIDE_N"
"$VV" --tsv "$WIDE_N" > "$TMP/wide_n.all"
for n in 524288 590000; do
    assert_eq_file_inline "head_n_${n}_tsv_matches_full" \
        "$("$VV" -n "$n" --tsv "$WIDE_N" | cksum)" "$(head -n $((n + 1)) "$TMP/wide_n.all" | cksum)"
done
assert_eq_file_inline "head_n_md_past_cells_rows" \
    "$("$VV" -n 590000 --md "$WIDE_N" | wc -l | tr -d ' ')" "590002"
rm -f "$WIDE_N" "$TMP/wide_n.all"

# ── Every file that hard-codes the version must agree with the binary ────────
# There is no single source of truth for vv's version — seven files carry it
# independently. CITATION.cff sat at 1.5.0 for 11 releases and docs/USAGE.md
# was stamped v1.5.0 while being edited every release, because nothing checked.
# `vv --version` is the reference: it is what the .deb build script reads and
# what the Parquet writer stamps into created_by.
VER=$("$VV" --version 2>/dev/null | awk '{print $2}')
assert_contains "version_binary_is_semver" "$VER" "."
check_version() {  # $1 = label, $2 = file, $3 = grep -E pattern that must match
    if grep -Eq "$3" "$2" 2>/dev/null; then
        PASS=$((PASS+1)); echo "  ok    version_$1"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  version_$1 (no '$VER' in $2)"
        grep -nE "1\.[0-9]+\.[0-9]+" "$2" 2>/dev/null | head -3 | sed 's/^/       /'
    fi
}
check_version "cmakelists"  CMakeLists.txt            "^[[:space:]]*VERSION[[:space:]]+$VER"
check_version "man_page"    man/vv.1                  "^\.TH VV 1 .* \"vv $VER\""
check_version "citation"    CITATION.cff              "^version: \"$VER\""
check_version "usage_stamp" docs/USAGE.md             "^date: \"v$VER\""
check_version "pkgbuild"    packaging/arch/PKGBUILD   "^pkgver=$VER"
check_version "changelog"   CHANGELOG.md              "^## \[$VER\]"

# --cite: the release year and the DOI the binary prints are the ones in
# CITATION.cff (no `doi:` there while the binary has none).
CITE=$("$VV" --cite 2>&1)
assert_contains "cite_version" "$CITE" "Version $VER,"
assert_contains "cite_bibtex"  "$CITE" "version = {$VER}"
assert_contains "cite_url"     "$CITE" "https://github.com/balwierz/vv"
CFF_YEAR=$(sed -n 's/^date-released: "\([0-9]\{4\}\)-.*/\1/p' CITATION.cff)
assert_contains "cite_year_matches_citation_cff" "$CITE" "year    = {$CFF_YEAR}"
CFF_DOI=$(sed -n 's/^doi: "\{0,1\}\([^"]*\)"\{0,1\}$/\1/p' CITATION.cff)
BIN_DOI=$(printf '%s\n' "$CITE" | sed -n 's/^DOI: //p')
assert_eq_file_inline "cite_doi_matches_citation_cff" "$CFF_DOI" "$BIN_DOI"
# The install commands users copy-paste: an un-bumped one silently installs the
# previous release, or 404s if the old assets were removed.
check_version "homebrew_url"    packaging/homebrew/vv.rb "tags/v$VER\\.tar\\.gz"

# Every artifact release.yml COLLECTS must also be PUBLISHED. v1.18.0 shipped
# a SHA256SUMS listing vv-<ver>-macos-arm64.tar.gz that was not attached to the
# release, because the macOS pattern was added to the collect step and not to
# the publish `files:` list — so `sha256sum -c SHA256SUMS` failed for everyone
# who downloaded it.
if command -v python3 >/dev/null 2>&1; then
    python3 - .github/workflows/release.yml <<'PYEOF'
import re, sys
s = open(sys.argv[1]).read()
collected = set(re.findall(r"find dist-all -name '([^']+)'", s))
i = s.find('files: |')
published = set()
if i >= 0:
    for line in s[i + len('files: |'):].split('\n'):
        t = line.strip()
        if not t:
            continue
        if not t.startswith('release/'):
            break            # end of the block
        published.add(t[len('release/'):])
missing = sorted(c for c in collected if c not in published)
if missing or not collected:
    print('release.yml collects but never publishes:', ' '.join(missing) or '(no collect patterns found)')
    sys.exit(1)
PYEOF
    if [ $? -eq 0 ]; then
        PASS=$((PASS+1)); echo "  ok    release_collected_artifacts_published"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  release_collected_artifacts_published"
    fi
fi
check_version "readme_install"  README.md   "v$VER"
check_version "install_md"      INSTALL.md  "v$VER"
# ...and no install command may still name the PREVIOUS version.
for f in README.md INSTALL.md; do
    stale=$(grep -oE "releases/download/v[0-9]+\.[0-9]+\.[0-9]+" "$f" 2>/dev/null \
            | grep -v "v$VER" | head -1)
    if [ -z "$stale" ]; then
        PASS=$((PASS+1)); echo "  ok    version_no_stale_download_url_$(basename "$f" .md)"
    else
        FAIL=$((FAIL+1)); echo "  FAIL  version_no_stale_download_url_$(basename "$f" .md) ($stale)"
    fi
done

# ── AnnData dense-2D tabs are labelled by their OWN axes ────────────────────
# apply_anndata_*_labels() was written for X (n_obs x n_var) and then called
# for every Matrix2D tab, so obsm and varm — which are indexed by an embedding
# dimension, not by gene — got gene names on their columns. A UMAP rendered as
# `gene0 | gene1`, which reads as expression data rather than coordinates.
if [ -f "$DATA/tiny.h5ad" ]; then
    UMAP=$("$VV" --tab "obsm[X_umap]" -n 2 --tsv "$DATA/tiny.h5ad" 2>/dev/null | head -1)
    assert_contains    "anndata_obsm_cols_are_dims"   "$UMAP" "X_umap1"
    assert_contains    "anndata_obsm_cols_are_dims_2" "$UMAP" "X_umap2"
    refute_contains    "anndata_obsm_cols_not_genes"  "$UMAP" "gene0"
    assert_contains    "anndata_obsm_rows_are_obs"    "$UMAP" "obs"

    # varm is indexed by GENE, so both axes were wrong: gene names across the
    # top, cell barcodes down the side.
    PCS=$("$VV" --tab "varm[PCs]" -n 2 --tsv "$DATA/tiny.h5ad" 2>/dev/null | head -1)
    assert_contains    "anndata_varm_cols_are_comps"  "$PCS" "PCs1"
    refute_contains    "anndata_varm_cols_not_genes"  "$PCS" "gene0"
    assert_contains    "anndata_varm_rows_are_var"    "$PCS" "var"
    VARM_ROW=$("$VV" --tab "varm[PCs]" -n 1 --tsv --no-header "$DATA/tiny.h5ad" 2>/dev/null | head -1)
    assert_contains    "anndata_varm_row_label_is_gene" "$VARM_ROW" "gene0"

    # layers/* DO mirror X's shape, so they must keep gene columns — the guard
    # against over-correcting.
    LAYER=$("$VV" --tab "layers[counts]" -n 2 --tsv "$DATA/tiny.h5ad" 2>/dev/null | head -1)
    assert_contains    "anndata_layer_cols_are_genes" "$LAYER" "gene0"
    assert_contains    "anndata_layer_rows_are_obs"   "$LAYER" "obs"

    # ...and so does X itself (sparse here, a different code path).
    XHDR=$("$VV" --tab X -n 2 --tsv "$DATA/tiny.h5ad" 2>/dev/null | head -1)
    assert_contains    "anndata_x_cols_are_genes"     "$XHDR" "gene0"
    assert_contains    "anndata_x_rows_are_obs"       "$XHDR" "obs"
fi

# ── AnnData storage layout in --info (Details ▸ File) ────────────────────────
# How X (and each layer) is stored, from HDF5 metadata alone: encoding, stored
# values per row, bytes on disk, and per component the chunk length / bytes
# and the filter pipeline; for a sparse matrix, how many rows one data chunk
# spans and what any row slice must decompress. tiny.chunked.h5ad: data in
# chunks of 30 with shuffle + gzip 5, indices chunks of 30 with gzip 5,
# indptr contiguous; 40 values over 10 rows.
CK="$DATA/tiny.chunked.h5ad"
if [ -f "$CK" ]; then
    CKS=$("$VV" --info --color=never "$CK")
    assert_contains "h5ad_storage_file_size" "$CKS" "$(printf '  Size: ')"
    assert_contains "h5ad_storage_x" "$CKS" "$(printf '  X storage: csr_matrix 0.1.0  |  40 stored values (4 per row)  |  ')"
    assert_contains "h5ad_storage_data" "$CKS" \
        "$(printf '  X/data: float64  |  chunks of 30 (240 B)  |  shuffle + gzip 5  |  ')"
    assert_contains "h5ad_storage_indices" "$CKS" \
        "$(printf '  X/indices: int32  |  chunks of 30 (120 B)  |  gzip 5  |  ')"
    assert_contains "h5ad_storage_indptr_contiguous" "$CKS" \
        "$(printf '  X/indptr: int32  |  contiguous  |  no compression  |  ')"
    assert_contains "h5ad_storage_row_slice" "$CKS" \
        "$(printf '  X row slice: one data chunk \xe2\x89\x88 8 rows; a slice decompresses at least 240 B of data and 120 B of indices')"
    # Unfiltered chunks: the size from the shape (2 chunks of 30 float64,
    # the last partial; h5py's get_storage_size gives the same 480 B), with
    # no read of the chunk index.
    assert_contains "h5ad_storage_unfiltered_chunks" "$CKS" \
        "$(printf '  layers[counts]/data: float64  |  chunks of 30 (240 B)  |  no compression  |  480 B on disk')"
    # The summary tab keeps what is in the file, not how it is stored.
    refute_contains "h5ad_summary_no_storage_rows" \
        "$("$VV" --tab summary --tsv --no-header "$CK")" "storage"
fi

# ── AnnData column types: bool vs categorical of bool vs of strings ─────────
# A bool column and every categorical were shown as `string` (a bool as the
# text "TRUE" / "FALSE"). A categorical is now a dictionary column shown as
# category[<category type>] — category[bool] and category[string] stay
# distinct — and a bool column is bool, so `== true` filters it.
CT="$DATA/tiny.cattypes.h5ad"
if [ -f "$CT" ]; then
    assert_eq_file_inline "h5ad_column_types" \
        "$("$VV" --tab obs --schema --color=never "$CT" | awk '/^---/{s=1;next} s&&!NF{exit} s{printf "%s=%s ", $1, substr($0, index($0,$2))}' | sed 's/  *yes//g')" \
        "_index=string doublet=bool doublet_cat=category[bool] cell_type=category[string] grade=category[string, ordered] "
    if command -v python3 >/dev/null 2>&1; then
        assert_eq_file_inline "h5ad_column_types_json" "$("$VV" --tab obs --schema --json "$CT" | python3 -c '
import json, sys; print([c["type"] for c in json.load(sys.stdin)["columns"]][1:3])')" "['bool', 'category[bool]']"
    fi
    assert_eq_file_inline "h5ad_bool_filter"         "$("$VV" --tab obs --count --filter 'doublet == true' "$CT")" "2"
    assert_eq_file_inline "h5ad_cat_bool_filter"     "$("$VV" --tab obs --count --filter 'doublet_cat == false' "$CT")" "2"
    assert_eq_file_inline "h5ad_cat_string_filter"   "$("$VV" --tab obs --count --filter 'cell_type == "T"' "$CT")" "2"
    assert_eq_file_inline "h5ad_cat_missing_is_null" "$("$VV" --tab obs --count --filter 'cell_type is null' "$CT")" "1"
    assert_eq_file_inline "h5ad_bool_values" "$("$VV" --tab obs --tsv --no-header --select doublet,doublet_cat "$CT" | tr '\t\n' ',;')" \
        "true,true;false,false;true,false;false,true;"
fi

# ── anndata < 0.8 categoricals (integer codes + __categories) ───────────────
# The legacy encoding stores a categorical as a plain integer code array whose
# `categories` attribute is an HDF5 object reference into a `__categories`
# group beside the columns — not the modern {codes, categories} sub-group.
# vv read the codes raw, so a real Perturb-seq file showed `gene = 1_157` and
# `strand = 0` where gene names and +/- belong. Digit grouping made the codes
# look like measurements.
if [ -f "$DATA/tiny.legacy_cat.h5ad" ]; then
    LC=$("$VV" --tab obs --tsv "$DATA/tiny.legacy_cat.h5ad" 2>/dev/null)
    assert_contains "legacy_cat_decoded_gene"    "$LC" "BRCA1"
    assert_contains "legacy_cat_decoded_strand"  "$LC" "+"
    refute_contains "legacy_cat_no_raw_codes"    "$LC" "	2	"
    # The mapping must be RIGHT, not merely string-shaped: codes are
    # [2,0,1,2] over [BRCA1,TP53,EGFR], so row 0 is EGFR and row 1 BRCA1.
    # A sorted-order or off-by-one decode would still produce gene names.
    assert_eq_file_inline "legacy_cat_code_order" \
        "$("$VV" --tab obs --tsv --no-header --select gene "$DATA/tiny.legacy_cat.h5ad" 2>/dev/null | paste -sd, -)" \
        "EGFR,BRCA1,TP53,EGFR"
    # strand is the genomics case that matters: 0/1 must read as +/-.
    assert_eq_file_inline "legacy_cat_strand_signs" \
        "$("$VV" --tab obs --tsv --no-header --select strand "$DATA/tiny.legacy_cat.h5ad" 2>/dev/null | paste -sd, -)" \
        "+,-,-,+"
    # The decoded column is a string, so --filter and --unique work on values.
    assert_eq_file_inline "legacy_cat_filterable" \
        "$("$VV" --tab obs --filter 'gene == "EGFR"' --count "$DATA/tiny.legacy_cat.h5ad" 2>/dev/null)" "2"
    # __categories is metadata, not a column: it must not be rendered...
    LC_HDR=$(printf '%s' "$LC" | head -1)
    refute_contains "legacy_cat_categories_not_a_column" "$LC_HDR" "__categories"
    # ...nor counted. The skip used to test the name "__categories__", which
    # anndata has never written, so the real group was counted by H5Gget_info.
    assert_contains "legacy_cat_column_count" \
        "$("$VV" --tab summary --tsv "$DATA/tiny.legacy_cat.h5ad" 2>/dev/null | grep '^obs')" \
        "4 columns"
fi

# ── Paged obs/var retain their full count in reports, exports and previews ──
if [ -f "$DATA/tiny.bigobs.h5ad" ]; then
    BIGF="$DATA/tiny.bigobs.h5ad"
    assert_eq_file_inline "h5ad_count_not_capped" \
        "$("$VV" --tab obs --count "$BIGF" 2>/dev/null)" "1500"
    "$VV" --tab obs --parquet "$TMP/bigobs.parquet" "$BIGF" >/dev/null 2>&1
    assert_eq_file_inline "h5ad_parquet_export_not_capped" \
        "$("$VV" --count "$TMP/bigobs.parquet" 2>/dev/null)" "1500"
    "$VV" --tab obs --arrow "$TMP/bigobs.arrow" "$BIGF" >/dev/null 2>&1
    assert_eq_file_inline "h5ad_arrow_export_not_capped" \
        "$("$VV" --count "$TMP/bigobs.arrow" 2>/dev/null)" "1500"
    assert_contains "h5ad_unique_not_capped" \
        "$("$VV" --tab obs --unique grp "$BIGF" 2>/dev/null)" "of 1500"
    # A three-row preview reads a bounded head, but reports the full shape.
    assert_contains "h5ad_table_preview_full_count" \
        "$("$VV" --tab obs -n 3 --no-interactive --color=never "$BIGF" 2>/dev/null)" \
        "1500 rows"
fi


# scripts/bench: the scripts parse and print their usage (they need network
# and large downloads, so the suite runs nothing else of them).
assert_exit_zero "bench_fetch_parses" bash -n "$ROOT/scripts/bench/fetch.sh"
assert_exit_zero "bench_run_parses"   bash -n "$ROOT/scripts/bench/run.sh"
assert_contains "bench_run_help" "$(bash "$ROOT/scripts/bench/run.sh" -h 2>&1)" "scripts/bench/run.sh [-v VV] [-n REPS] DIR"
if command -v python3 >/dev/null 2>&1; then
    assert_contains "bench_comparators_usage" "$(python3 "$ROOT/scripts/bench/comparators.py" 2>&1)" "parquet_head"
fi

# ── vv-convert: Dolphin's "Convert with vv" actions ─────────────────────────
# The script behind the service menu (gui/kde/vv-convert; not installed on
# Windows). Output beside the input as <stem>.<format>, compression and
# format suffixes dropped; a taken name gets -1, -2; a failed file leaves no
# output or temporary file and makes the exit status 1.
if [ -z "$WINDOWS" ]; then
    CONV="$ROOT/gui/kde/vv-convert"
    C="$TMP/convert"; mkdir -p "$C"
    cp "$DATA/tiny.parquet" "$DATA/tiny.vcf.gz" "$C/"
    cp "$HERE/fuzz/regress/parquet-row-count.parquet" "$C/corrupt.parquet"
    conv() { VV="$VV" VV_CONVERT_REPORT=stderr sh "$CONV" "$@"; }
    assert_exit_code "convert_csv_exit0" 0 conv csv "$C/tiny.parquet"
    assert_eq_file_inline "convert_csv_matches_vv" "$(cat "$C/tiny.csv")" "$("$VV" --csv "$DATA/tiny.parquet")"
    conv tsv "$C/tiny.parquet" 2>/dev/null
    assert_eq_file_inline "convert_tsv_matches_vv" "$(cat "$C/tiny.tsv")" "$("$VV" --tsv "$DATA/tiny.parquet")"
    assert_contains "convert_taken_name" "$(conv csv "$C/tiny.parquet" 2>&1)" "tiny-1.csv"
    rm "$C/tiny.parquet"
    assert_contains "convert_suffixes_dropped" "$(conv parquet "$C/tiny.vcf.gz" 2>&1)" "tiny.parquet"
    assert_eq_file_inline "convert_parquet_rows" "$("$VV" --count "$C/tiny.parquet")" "$("$VV" --count "$DATA/tiny.vcf.gz")"
    before=$(ls -A "$C")
    assert_exit_code "convert_failure_exit1" 1 conv csv "$C/corrupt.parquet"
    assert_contains "convert_failure_named" "$(conv csv "$C/corrupt.parquet" 2>&1)" "Not converted:"
    assert_eq_file_inline "convert_failure_leaves_nothing" "$(ls -A "$C")" "$before"
    assert_exit_code "convert_usage_exit2" 2 conv xlsx "$C/tiny.parquet"
fi

# ── Remote URLs: https:// / s3:// / gs:// through htslib's hFILE layer ───────
# A build whose htslib has libcurl reads a URL like a local file: htslib's own
# readers (BAM, VCF.gz + tabix, FASTA) take it as it is, the Arrow readers read
# byte ranges, and formats whose libraries need a local path (HDF5, xlsx,
# SQLite) are copied to a temporary file first. Every output is compared with
# the same command on the local file, from a server on 127.0.0.1 that serves
# tests/data with and without range support. A build without libcurl (the
# static binary) says so instead.
REMOTE=$("$VV" --formats | sed -n 's/^remote: URL schemes this build reads: //p')
assert_contains "remote_schemes_listed" "$("$VV" --formats)" "remote: URL schemes this build reads:"
# A host that cannot be reached: exit 1 and a message. The name is one that
# never resolves (RFC 6761); a closed port on 127.0.0.1 is refused at once on
# some systems and after minutes on others.
remote_unreachable() {
    local err rc
    err=$(run_with_timeout 120 "$VV" --count "https://no-such-host.invalid/x.parquet" 2>&1); rc=$?
    case "$rc:$err" in
        1:*"cannot open https:// URLs"*|1:*"cannot open the URL"*|1:*"Cannot open"*) return 0 ;;
    esac
    echo "exit $rc: $err"
    return 1
}
bg_check remote_unreachable remote_unreachable
if require "text input" python3; then
    bg_check text_input run_with_timeout 300 python3 "$HERE/text_input_check.py" "$VV" "$DATA" "$(bg_dir text_input)"
fi
if require "transcript annotations" python3; then
    bg_check annotations run_with_timeout 300 python3 "$HERE/annotation_check.py" "$VV" "$(bg_dir annotations)"
fi
if require "--diff --key" python3; then
    bg_check diff_key run_with_timeout 300 python3 "$HERE/diff_key_check.py" "$VV" "$(bg_dir diff_key)"
fi
if require "Excel workbooks" python3 && python3 -c "import openpyxl" 2>/dev/null; then
    bg_check xlsx_workbooks run_with_timeout 300 python3 "$HERE/xlsx_check.py" "$VV" "$(bg_dir xlsx_workbooks)"
fi
case " $REMOTE " in
    *" http "*) HAVE_HTTP=1 ;;
    *)          HAVE_HTTP=0; SKIP=$((SKIP+1)); echo "  skip  remote URLs (this build reads no http:// URLs)" ;;
esac
if [ "$HAVE_HTTP" = 1 ] && require "remote URLs" python3; then
    python3 "$HERE/http_range_server.py" "$DATA" --ranges > "$TMP/srv_ranges.port" 2>/dev/null &
    SRV_R=$!
    python3 "$HERE/http_range_server.py" "$DATA" > "$TMP/srv_plain.port" 2>/dev/null &
    SRV_P=$!
    trap 'kill $SRV_R $SRV_P 2>/dev/null; rm -rf "$TMP"' EXIT
    for _ in $(seq 100); do
        [ -s "$TMP/srv_ranges.port" ] && [ -s "$TMP/srv_plain.port" ] && break
        sleep 0.1
    done
    U="http://127.0.0.1:$(cat "$TMP/srv_ranges.port")"
    UP="http://127.0.0.1:$(cat "$TMP/srv_plain.port")"
    remote_same() {   # name, base URL, file, vv args...
        local name="$1" base="$2" f="$3"; shift 3
        "$VV" --color=never "$@" "$DATA/$f" > "$TMP/remote.local" 2>&1
        run_with_timeout 60 "$VV" --color=never "$@" "$base/$f" > "$TMP/remote.url" 2>&1
        assert_eq_file "$name" "$TMP/remote.url" "$TMP/remote.local"
    }
    remote_same remote_parquet_tsv   "$U" tiny.parquet --tsv
    remote_same remote_arrow_tsv     "$U" tiny.arrow --tsv
    remote_same remote_tsv_head      "$U" tiny.tsv --tsv -n 3
    remote_same remote_gtf_tsv       "$U" tiny.gtf --tsv
    remote_same remote_fastq_tsv     "$U" tiny.fq --tsv
    remote_same remote_bam_region    "$U" tiny.bam --tsv -r chr1:1-1000
    remote_same remote_vcf_tabix     "$U" tiny.vcf.gz --tsv -r chr1:1-1000
    remote_same remote_bed_tabix     "$U" tiny.bed.gz --tsv -r chr1:5000-15000
    remote_same remote_fasta_region  "$U" tiny.fa --tsv -r seq1:5-12
    remote_same remote_bam_count     "$U" tiny.bam --count
    remote_same remote_h5ad_obs      "$U" tiny.h5ad --tsv --tab obs
    remote_same remote_xlsx_tsv      "$U" tiny.xlsx --tsv
    remote_same remote_sqlite_tsv    "$U" tiny.sqlite --tsv
    # A server without range support: the seeking readers read a local copy.
    remote_same remote_noranges_parquet "$UP" tiny.parquet --tsv
    remote_same remote_noranges_arrow   "$UP" tiny.arrow --tsv
    # A pre-signed URL's query is ignored for dispatch and never echoed.
    assert_eq_file_inline "remote_query_dispatch" \
        "$(run_with_timeout 60 "$VV" --count "$U/tiny.parquet?X-Amz-Signature=abc" 2>&1)" "20"
    R_TAB=$(run_with_timeout 60 "$VV" --color=never -n 1 -t "$U/tiny.parquet?X-Amz-Signature=abc" 2>&1)
    assert_contains "remote_footer_names_url" "$R_TAB" "File: $U/tiny.parquet"
    refute_contains "remote_footer_hides_query" "$R_TAB" "X-Amz-Signature"
    assert_exit_code "remote_404_exits_1" 1 run_with_timeout 60 "$VV" --count "$U/nope.parquet"
    assert_contains "remote_404_message" "$(run_with_timeout 60 "$VV" --count "$U/nope.parquet" 2>&1)" \
        "cannot open the URL"
    assert_contains "remote_zarr_dir_refused" \
        "$(run_with_timeout 60 "$VV" --count "$U/tiny.zarr" 2>&1)" "Zarr directory store"
    # Neither the copies nor htslib's index downloads stay behind.
    mkdir -p "$TMP/rtmp" "$TMP/rcwd"
    (cd "$TMP/rcwd" && TMPDIR="$TMP/rtmp" run_with_timeout 60 "$VV" --count "$U/tiny.h5ad" >/dev/null 2>&1 &&
        run_with_timeout 60 "$VV" --count -r chr1:1-1000 "$U/tiny.bam" >/dev/null 2>&1)
    assert_eq_file_inline "remote_copies_removed" "$(ls -A "$TMP/rtmp")" ""
    assert_eq_file_inline "remote_index_not_saved_in_cwd" "$(ls -A "$TMP/rcwd")" ""
    kill $SRV_R $SRV_P 2>/dev/null
    trap 'rm -rf "$TMP"' EXIT
fi

# ── Values that were read as something else ──────────────────────────────────
# Times outside 1677-2262, which 64-bit nanoseconds do not hold (9999-12-31 was
# shown as 1816): Parquet INT96, where Arrow's writer stores a time before 1970
# as a day and a negative count of nanoseconds, and ORC. Alone, in a list and in
# a struct; nanosecond digits stay where every value fits.
FAR='1 9999-12-31 01:02:03.456789 [9999-12-31 01:02:03.456789, 1500-01-01 06:00:00.000001] {t: 9999-12-31 01:02:03.456789, k: 0}|2 1500-01-01 06:00:00.000001 [] {t: 1500-01-01 06:00:00.000001, k: 1}|3 1969-12-31 23:59:59.999999  {t: 1969-12-31 23:59:59.999999, k: 2}|4  [1969-12-31 23:59:59.999999, ∅] {k: 3}|5 2020-05-17 12:00:00.000005 [2020-05-17 12:00:00.000005] {t: 2020-05-17 12:00:00.000005, k: 4}|'
NANOS='1970-01-01 00:00:00.000000001|2020-05-17 12:00:00.000000005||1969-12-31 23:59:59.999999999|'
tsv_line() { "$VV" --tsv --no-header "$@" 2>&1 | tr '\t\n' ' |'; }
assert_eq_file_inline "int96_far_times" "$(tsv_line "$DATA/tiny.int96.parquet")" "$FAR"
assert_eq_file_inline "int96_far_times_head" "$(tsv_line -n 1 "$DATA/tiny.int96.parquet")" "${FAR%%|2 *}|"
assert_eq_file_inline "int96_nanoseconds_kept" "$(tsv_line "$DATA/tiny.int96ns.parquet")" "$NANOS"
assert_eq_file_inline "int96_far_times_filter" \
    "$("$VV" --count --filter 't > "9000-01-01"' "$DATA/tiny.int96.parquet" 2>&1)" "1"
# One unit for the files of a directory, whatever each of them holds.
mkdir -p "$TMP/ds96"
cp "$DATA/tiny.int96ns.parquet" "$TMP/ds96/a.parquet"
assert_eq_file_inline "int96_dataset" "$(tsv_line "$TMP/ds96")" \
    "1970-01-01 00:00:00.000000|2020-05-17 12:00:00.000000||1969-12-31 23:59:59.999999|"
if "$VV" --schema "$DATA/tiny.orc" >/dev/null 2>&1; then
    assert_eq_file_inline "orc_far_times" "$(tsv_line "$DATA/tiny.times.orc")" "$FAR"
    assert_eq_file_inline "orc_nanoseconds_kept" "$(tsv_line "$DATA/tiny.timesns.orc")" "$NANOS"
    assert_eq_file_inline "orc_far_times_select" "$(tsv_line --select t -n 2 "$DATA/tiny.times.orc")" \
        "9999-12-31 01:02:03.456789|1500-01-01 06:00:00.000001|"
    # Written in UTC: no time zone database is needed (Windows has none).
    assert_eq_file_inline "orc_times_without_zones" \
        "$(export TZDIR=/nonexistent; tsv_line "$DATA/tiny.times.orc")" "$FAR"
    # Written elsewhere (CET): the wall clock there, summer time included. The
    # seconds count from 2015-01-01 there, so 12:00 as written is 13:00 in July.
    ZONED=$(tsv_line "$DATA/tiny.timeszone.orc")
    case "$ZONED" in
        *"TZDIR names the time zone database"*) echo "  skip  orc_times_in_a_zone (no time zone database)" ;;
        *) assert_eq_file_inline "orc_times_in_a_zone" "$ZONED" \
               "2020-01-15 12:00:00.000000|2020-07-15 13:00:00.000000|9999-01-15 12:00:00.000000|9999-07-15 13:00:00.000000||" ;;
    esac
    assert_contains "orc_missing_zone_message" "$(TZDIR=/nonexistent "$VV" --tsv "$DATA/tiny.timeszone.orc" 2>&1)" \
        "was written in the time zone CET"
fi

# --stats: a nested Parquet column is all its leaves (the first one was
# counted), so the columns add up to the file; its nulls are not a leaf's.
if command -v python3 >/dev/null 2>&1; then
    assert_eq_file_inline "stats_all_leaves" "$("$VV" --stats --json "$DATA/tiny.leaves.parquet" | python3 -c '
import json, sys
d = json.load(sys.stdin)
c = d["columns"]
print(all(sum(x[k] for x in c) == d[k] for k in ("compressed_bytes", "uncompressed_bytes")), [x["nulls"] for x in c])' | tr -d '\r')" \
        "True [0, None, None, None]"
fi

# Arrow run-end encoded and list-view columns are the plain columns they stand
# for (Arrow's debug text was shown), in the stream format and every output too.
VIEWS='a 7 [a, a] [7, ∅, -1]  1| 7 [] [] {v: []} 2|b  [a, ∅, b] [7, 7, 7, ∅, -1] {r: b, v: [a, ∅, b]} 3|b -1  [7, 7] {r: b} 4|'
ALLVIEWS="${VIEWS}a 7 [b, b] [7] {r: a, v: [b, b]} 0|$VIEWS"
for f in tiny.views.arrow tiny.views.arrows; do
    assert_eq_file_inline "plain_columns_$f" "$(tsv_line "$DATA/$f")" "$ALLVIEWS"
done
"$VV" --parquet "$TMP/views.parquet" "$DATA/tiny.views.arrow"
assert_eq_file_inline "plain_columns_to_parquet" "$(tsv_line "$TMP/views.parquet")" "$ALLVIEWS"
assert_eq_file_inline "plain_columns_filter_sort" \
    "$(tsv_line --filter 'r == "b"' --sort k:desc --select r,k "$DATA/tiny.views.arrow")" "b 4|b 4|b 3|b 3|"
assert_contains "plain_columns_schema" "$("$VV" --schema "$DATA/tiny.views.arrow" | tr -s ' ')" "w large_list<item: int16> yes"
# A run of 2^31 - 1 rows in a few hundred bytes is refused, not laid out.
assert_exit_code "long_run_exits_1" 1 "$VV" --tsv "$DATA/tiny.longrun.arrow"
assert_contains "long_run_message" "$("$VV" --tsv "$DATA/tiny.longrun.arrow" 2>&1 >/dev/null)" "over 2^28 values in one record batch"

# NDJSON: keys and types first seen after the reader's first block (here 1 MiB),
# in the records, a gzipped file, an array and a pretty-printed one.
# awk reads the \n of an argument itself: macOS's takes no line break in -v, and
# no comparison in the arguments of printf without parentheses.
late_json() {   # before-each, between, after-each record
    awk -v a="$1" -v s="$2" -v z="$3" 'BEGIN {
        p = sprintf("%200s", ""); gsub(/ /, "x", p)
        for (i = 0; i < 8000; ++i) printf "%s{\"id\": %d, \"v\": 1, \"o\": {\"a\": 1}, \"d\": \"2024-01-01\", \"e\": null,%s\"pad\": \"%s\"}", (i ? s : a), i, z, p
        printf "%s{\"id\": 8000, \"v\": 1.5, \"o\": {\"b\": [2]}, \"d\": \"soon\", \"e\": 7, \"late\": {\"k\": true}}%s\n", s, (a == "[" ? "]" : "") }'
}
late_json "" '\n' " " > "$TMP/late.ndjson"
late_json "[" "," " " > "$TMP/late_array.json"
late_json "" '\n' '\n' > "$TMP/late_pretty.ndjson"
gzip -c "$TMP/late.ndjson" > "$TMP/late_gz.ndjson.gz"
LATE='{"id": 8000, "v": 1.5, "o": {"a": null, "b": [2]}, "d": "soon", "e": 7, "pad": null, "late": {"k": true}}'
for f in late.ndjson late_array.json late_pretty.ndjson late_gz.ndjson.gz; do
    assert_eq_file_inline "json_late_keys_$f" \
        "$(VV_CSV_BLOCK_MB=1 "$VV" --ndjson "$TMP/$f" 2>&1 | tail -n 1)" "$LATE"
done
assert_eq_file_inline "json_late_keys_count" "$(VV_CSV_BLOCK_MB=1 "$VV" --count --filter 'v > 1' "$TMP/late.ndjson" 2>&1)" "1"
assert_contains "json_late_keys_schema" "$(VV_CSV_BLOCK_MB=1 "$VV" --schema "$TMP/late.ndjson" | tr -s ' ')" "late struct<k: bool> yes"
# Standard input is read once: the error says where the columns come from.
assert_contains "json_late_keys_stdin" "$(VV_CSV_BLOCK_MB=1 "$VV" --count - < "$TMP/late.ndjson" 2>&1)" \
    "the columns and their types come from the first 1 MiB"
# A key that is a number in one record and text in another makes no table.
{ cat "$TMP/late.ndjson"; echo '{"id": "x"}'; } > "$TMP/late_mixed.ndjson"
assert_exit_code "json_late_conflict_exits_1" 1 env VV_CSV_BLOCK_MB=1 "$VV" --count "$TMP/late_mixed.ndjson"

# Text whose lines end in a lone CR (old Mac exports) was one line.
printf 'a,b,c\r1,2,"x\ry"\r3,4,z\r' > "$TMP/cr.csv"
assert_eq_file_inline "cr_only_csv" "$("$VV" --ndjson "$TMP/cr.csv" | tr '\n' '|')" \
    '{"a": 1, "b": 2, "c": "x\ny"}|{"a": 3, "b": 4, "c": "z"}|'
printf 'a\tb\r1\t2\r3\t4' > "$TMP/cr.tsv"
assert_eq_file_inline "cr_only_tsv" "$(tsv_line "$TMP/cr.tsv")" "1 2|3 4|"
assert_eq_file_inline "cr_only_stdin" "$("$VV" --tsv --no-header - < "$TMP/cr.tsv" | tr '\t\n' ' |')" "1 2|3 4|"
gzip -c "$TMP/cr.csv" > "$TMP/cr_gz.csv.gz"
assert_eq_file_inline "cr_only_gz" "$("$VV" --count "$TMP/cr_gz.csv.gz")" "2"
printf 'chr1\t1\t5\tx\rchr1\t7\t9\ty\r' > "$TMP/cr.bed"
assert_eq_file_inline "cr_only_bed" "$(tsv_line "$TMP/cr.bed")" "chr1 1 5 x|chr1 7 9 y|"
# CR LF, and a CR inside the lines of an LF file, stay as they were.
printf 'a\tb\r\n1\t2\r\n' > "$TMP/crlf.tsv"
assert_eq_file_inline "crlf_tsv_unchanged" "$(tsv_line "$TMP/crlf.tsv")" "1 2|"

# NumPy: big-endian numbers, and structured arrays with a column per field
# (sub-arrays as lists, nested records flattened, padding left out, a complex
# field as its bytes); a field may be named like a key of the .npy header.
if [ -f "$DATA/tiny.records.npy" ]; then
    assert_eq_file_inline "npy_big_endian" "$("$VV" --tsv "$DATA/tiny.bigendian.npy" | tr '\t\n' ' |')" \
        "c0 c1|1.5 -2.25|nan 1e+300|"
    assert_eq_file_inline "npy_records" "$("$VV" --tsv "$DATA/tiny.records.npy" | tr '\t\n' ' |' | sed "s/f[0-9]* it's/it's/; s/ 0x000000 / /g")" \
        "id shape tag name ok v p.a p.b q[0].a q[0].b q[1].a q[1].b when it's z|1 2.5 ab żx true [[1, 2], [3, 4]] 10 0.5 1 0.25 2 0.5 2024-02-29 12:00:00 7 0x0000803f00000040|-2 nan  y false [[5, 6], [7, 8]] 20 1.5 3 0.75 4 1  65535 0x0000000000000000|"
    for t in grid fgrid; do
        assert_eq_file_inline "npz_records_$t" "$("$VV" --tsv --tab $t "$DATA/tiny.records.npz" | tr '\t\n' ' |')" \
            "c0.x c0.y c1.x c1.y|1 0.5 2 1.5|3 2.5 4 3.5|"
    done
    assert_eq_file_inline "npz_big_endian" "$(tsv_line --tab be "$DATA/tiny.records.npz")" "1|256|"
fi

bg_collect
summarize
