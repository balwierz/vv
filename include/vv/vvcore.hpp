// vvcore.hpp — public surface of the vv reader core (libvvcore).
//
// libvvcore is the headless half of vv: every file-format reader plus the
// Arrow plumbing, the filter engine, and the cell formatters, with no
// ncurses and no main(): the sources under src/ except src/cli and src/tui,
// compiled with VV_CORE_LIB. The CLI/TUI, the Qt GUI (vvg), and the KF6
// thumbnailer / metadata plugins all consume this header.
//
// Only the surface a frontend needs lives here. Concrete source classes
// (ParquetSource, Hdf5Source, …) stay private to libvvcore — frontends see
// them only through the TabularSource base returned by open_source().
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>
#include <utility>

#include <arrow/api.h>
#include <arrow/type.h>

namespace arrow { namespace io { class InputStream; } }

// ── CLI / reader configuration ───────────────────────────────────────────────
// Knobs consumed by open_source() and the readers. Frontends populate the
// handful they care about (path, region, threads, filter_expr, …) and leave
// the rest at their defaults.
enum class ColorMode { Auto, Always, Never };

// Whether a CSV/TSV file's first row is a header. Auto = detect by comparing
// row 0 against the types inferred from the rows below it (see DelimitedSource).
enum class HeaderMode { Auto, On, Off };

// One genomic window: 0-based half-open, INT64_MIN / INT64_MAX for an open
// bound. `whole` is the text it was written as when that could itself be a
// contig's name ("HLA-A*01:01" is also "contig HLA-A*01, position 1"); a file
// with a contig of that name and none called `chrom` is asked for all of it.
struct Region {
    std::string chrom;
    int64_t     start = INT64_MIN;
    int64_t     end   = INT64_MAX;
    std::string whole = {};
};

struct Config {
    std::string path;                    // first positional (back-compat)
    std::vector<std::string> paths;      // every positional (multi-file TUI)
    std::string region;                  // -r as text, e.g. "chr1:1000-2000": for
                                         // provenance and the command line
    std::vector<Region> windows;         // the windows of -r, --regions-file and
                                         // --slop (apply_region_modifiers): what the
                                         // readers use
    std::string index_path;              // --index: the input's index when it is not
                                         // beside it (.bai / .crai / .csi / .tbi)
    std::vector<std::string> references; // "reference =" lines of the config file:
                                         // FASTAs a CRAM without its own is matched to
    std::string regions_file;            // --regions-file BED: many windows from a BED
    bool        no_windows = false;      // -r / --regions-file gave no window of any
                                         // length (apply_region_modifiers): no rows
    std::string region_cols;             // --region-cols Chr,Start,End for generic Parquet
    int64_t     slop = 0;                // --slop N: pad each region by N bp
    std::string parquet_out;             // --parquet <file>: write Parquet to this path
    std::string arrow_out;               // --arrow/--feather <file>: write Arrow IPC (Feather v2)
    std::string compression = "zstd";    // --compression: parquet codec
    int         head_rows      = 10;
    bool        head_rows_set  = false;  // true when -n was given explicitly
    int         max_col_w      = 32;
    bool        max_col_w_set  = false;  // true when -w was given explicitly
    int         max_cols       = 0;
    bool        max_cols_set   = false;  // true when -c was given explicitly
    int         threads        = 0;      // -@ / --threads (0 = auto-detect)
    int         decode_threads = 0;      // --decode-threads (0 = follow --threads;
                                         // dedicated knob for Arrow's CPU pool
                                         // which handles Parquet column decode)
    bool        no_index       = false;
    ColorMode   color          = ColorMode::Auto;
    char        delimiter      = 0;      // 0 = table/interactive; '\t'/','= delimited
    char        in_delimiter   = 0;      // -d/--in-delimiter: input field sep (0 = auto by extension)
    HeaderMode  header         = HeaderMode::Auto; // --header: is CSV/TSV row 0 a header?
    bool        no_header      = false;
    bool        interactive    = false;  // -i / --interactive
    bool        no_interactive = false;  // --no-interactive
    bool        vertical       = false;  // --vertical (or invoked as `vh`)
    bool        schema_only    = false;  // --schema: print schema + footer, exit
    bool        describe       = false;  // --describe: per-column statistics
    std::vector<double> percentiles{25, 50, 75};  // --percentiles: --describe's
                                         // quantile columns (0-100, ascending)
    bool        stats_only     = false;  // --stats: Parquet metadata dump (no data read)
    bool        info           = false;  // --info: how the file is stored (no data read)
    bool        count          = false;  // --count: print row count and exit
    std::string unique_cols;             // --value-counts / --unique COL[,COL,...]
    bool        distinct       = false;  // --distinct: drop duplicate rows (SQL
                                         // SELECT DISTINCT), over the shown columns
    bool        stream_distinct = false; // internal: the export drops them as it reads
    bool        json_types      = false; // internal: read a JSON file's keys and types from
                                         // all its records at open (up to 1 GiB), as a run
                                         // that reads every row always does
    bool        timestamps_us   = false; // internal: ORC and Parquet INT96 times in
                                         // microseconds (one unit for a dataset's files)
    int         sample_n       = 0;      // --sample N (reservoir sample of N rows)
    std::string box_style;               // --box unicode|ascii; "" = auto (ASCII
                                         // when the locale is not UTF-8)
    std::string filter_expr;             // --filter "<col> <op> <literal> ..."
    std::string select_cols;             // --select Chr,Start,End (name-based projection)
    bool        json_array     = false;  // --json
    bool        json_lines     = false;  // --ndjson
    bool        md             = false;  // --md (GitHub-flavored markdown table)
    bool        validate       = false;  // --validate (LociSSD invariants check)
    bool        coords_one_based = false; // --coords NCBI (1-based inclusive)
    // --coords NCBI was given. apply_region_modifiers converts the region and
    // clears coords_one_based; this keeps the convention for regions typed
    // later (the viewer's :region).
    bool        coords_ncbi_given = false;
    std::string theme;                    // --theme NAME (empty = "use config-file value or default")
    int         scrolloff  = -1;         // TUI: rows kept between the cell
                                         // cursor and the top/bottom edge.
                                         // -1 = unset (use the built-in
                                         // default); config-file key only.
    int         tail_rows      = 0;      // --tail N
    bool        tail_rows_set  = false;
    std::string sort_col;                // --sort COL[:asc|:desc]: order rows
    bool        sort_desc      = false;  // by one column before output
    // Further --sort keys, in order: ties of sort_col are ordered by the
    // first, its ties by the next, …
    struct SortKey { std::string col; bool desc = false; };
    std::vector<SortKey> sort_then;
    // export_view only (vvg's Export Selection): write just these source
    // rows (any order; the view's filter and sort still apply). Empty = all.
    std::vector<int64_t> row_subset;
    std::string bam_tags;                // --tags LIST: BAM/CRAM/SAM only — add
                                         // one typed column per named aux tag
                                         // (comma-separated 2-char SAM tags)
    bool        check          = false;  // --check A B …: do the files agree on
                                         // their reference sequences?
    bool        diff           = false;  // --diff A B: compare two tables' values
    std::string diff_key;                // --key COL[,COL]: match --diff's rows by these
    int64_t     bins           = 0;      // --bins N: bigWig summary, N bins per window
    bool        no_provenance  = false;  // --no-provenance: no vv.* keys in output files
    bool        fingerprint    = false;  // --fingerprint: SHA-256 of the --tsv text per file
    // vv.* key-value metadata a Parquet / Arrow file is written with (what
    // made it: version, source, region, filter, columns, sort); filled by
    // the CLI from the command line, empty elsewhere.
    std::vector<std::pair<std::string, std::string>> provenance;
    bool        contigs        = false;  // --contigs: list a file's reference
                                         // sequences (name, length) and detect
                                         // the assembly (BAM/CRAM/SAM, VCF/BCF)
    bool        flatten        = false;  // --flatten: struct columns become
                                         // one column per leaf, "parent.child"
    bool        seq_stats      = false;  // --seq-stats: one-row summary of a
                                         // FASTA / FASTQ (count, lengths, N50,
                                         // GC, Q20 / Q30)
    std::string samples        = "struct"; // --samples: VCF/BCF sample columns —
                                         // "struct" (one typed struct column per
                                         // sample, fields from ##FORMAT), "long"
                                         // (one row per variant × sample), or
                                         // "text" (the packed strings)
    int64_t slice              = -1;     // --slice: the slice (0-based, along the
                                         // leading axis) a NumPy array of 3+ axes
                                         // opens at; -1: not given, the first
    std::string matrix         = "wide"; // --matrix: HDF5 / AnnData matrix tabs —
                                         // "wide" (cells × genes) or "long" (one
                                         // row per stored non-zero value)
    bool        gt_stats       = false;  // --gt-stats: VCF/BCF per-variant
                                         // genotype aggregate columns (het/hom/
                                         // missing counts, AC/AN/AF, call_rate)
    bool        decode_pileup  = false;  // --decode-pileup: explode mpileup's
                                         // packed bases column into per-allele
                                         // counts (A/C/G/T/N + ins/del + strand)
    bool        pileup         = false;  // --pileup: BAM/CRAM only — emit
                                         // mpileup-style per-base rows via
                                         // htslib's bam_plp_auto engine
                                         // instead of alignment records
    // --pileup read / base filters, samtools mpileup's defaults: skip reads with
    // any pileup_excl_flags bit (UNMAP|SECONDARY|QCFAIL|DUP), without every
    // pileup_incl_flags bit, below pileup_min_mapq, or paired but not properly
    // paired (unless pileup_count_orphans); drop bases below pileup_min_bq;
    // merge overlapping mates' qualities (unless pileup_ignore_overlaps).
    int         pileup_excl_flags = 0x704;   // --exclude-flags / --ff
    int         pileup_incl_flags = 0;       // --require-flags / --rf
    int         pileup_min_mapq   = 0;       // --min-mapq
    int         pileup_min_bq     = 13;      // --min-bq
    bool        pileup_count_orphans  = false;   // --count-orphans
    bool        pileup_ignore_overlaps = false;  // --ignore-overlaps
    std::string pileup_ref;              // -f/--fasta: reference FASTA for
                                         // --pileup; enables ref column + the
                                         // ./, match notation (samtools -f)
    bool        heatmap        = false;  // --heatmap: render the numeric matrix
                                         // as a colour heatmap to the terminal
    std::string image_mode;              // --image-mode auto|kitty|sixel|halfblock|ascii
    bool        list_columns = false;    // --list-columns: names, one per line
    bool        list_tabs    = false;    // --list-tabs: component tab labels
    bool        list_formats = false;    // --formats: the supported-format table
    bool        force_text   = false;    // --text: read as plain text whatever
                                         // the extension says
    std::string on_bad_row;              // --on-bad-row stop|skip|null: a delimited
                                         // row with the wrong number of fields ("":
                                         // stop, the TUI and vvg skip)
    std::string bad_rows_path;           // --bad-rows FILE: those rows, "line<TAB>text"
    // --types COL:TYPE,…: CSV / TSV column types instead of inferred ones;
    // TYPE is string, int or float; COL `*` is every column not named.
    std::vector<std::pair<std::string, std::string>> col_types;
    std::vector<std::string> compute;    // --compute NAME=EXPR (repeatable): row-wise
                                         // derived columns, appended in order
    bool per_transcript        = false;  // --per-transcript: with --expand CSQ / ANN,
                                         // one row per annotated transcript
    std::string expand_col;              // --expand COL: unpack a packed
                                         // key=value column (VCF INFO,
                                         // GFF/GTF attributes) into real
                                         // columns appended to the schema
    std::string tab;                     // --tab NAME: view a named component
                                         // tab (AnnData obs/var/X, sheet, …)
    // JSON documents (.json / .ndjson / .jsonl, JSON on stdin).
    bool        json_tree      = false;  // --tree: the tree viewer even when a
                                         // flag would pick the table
    bool        json_no_tree   = false;  // --no-tree: today's table view
    bool        json_pretty    = false;  // --pretty: print the document
                                         // re-indented
    bool        json_paths     = false;  // --json-paths: `path = value` lines
    std::string json_view;               // config `json_view = tree|table`
    bool        json_document  = false;  // set by the CLI: JSON on stdin is
                                         // wanted as a document, not a table
};

// ── Cell formatting helpers (defined in libvvcore) ───────────────────────────
// display_width: terminal column width (wcwidth-style: wide CJK/fullwidth/emoji
// count as 2, combining/zero-width as 0), not byte length or codepoint count.
// truncate: smart truncation preserving [first, …] form for collections.
// digits_with_sep: integers grouped in threes, with `_` (PEP 515) unless a
// host chose otherwise: set_digit_separator(',') groups with a comma, 0 turns
// grouping off. The setting is process-wide and covers every text libvvcore
// groups (integer cells, the position columns format_cell groups, the counts
// in file_details); the vv command line never changes it.
// cell_to_string: raw Arrow value → text. cell_to_display_string adds
// digit-grouping for integers. Both are what a GUI model wants for display.
int         display_width(const std::string& s);
std::string truncate(const std::string& s, int max_w);
std::string digits_with_sep(const std::string& s);
void        set_digit_separator(char sep);
char        digit_separator();
std::string cell_to_string(const arrow::Array& arr, int64_t row);
std::string cell_to_display_string(const arrow::Array& arr, int64_t row);
// cell_text_capped: cell_to_display_string's text cut to about max_bytes
// without formatting the rest. A list, map or struct keeps its leading
// elements and ends ", …" and its closing bracket; text ends "…".
// *faithful: the number of leading bytes equal to the full text (the whole
// size when nothing was cut).
std::string cell_text_capped(const arrow::Array& arr, int64_t row, size_t max_bytes,
                             size_t* faithful = nullptr);
// type_label: a column type as vv shows it — Arrow's name, except that a
// dictionary (categorical) type reads "category[string]".
std::string type_label(const arrow::DataType& t);
// is_numeric_type: integers, floats, decimals, dates, times, durations and
// timestamps. is_date_or_timestamp: the date / timestamp subset.
// array_value_as_double: a cell as a number (decimals scaled, dates and
// timestamps as epoch counts, dictionary cells decoded); false for a null or
// a non-numeric cell.
bool is_numeric_type(arrow::Type::type t);
bool is_date_or_timestamp(const arrow::DataType& t);
bool array_value_as_double(const arrow::Array& a, int64_t r, double* out);

// Stable sort order (a row permutation) over one or more keys of equal length
// (a column's chunks, descending), the first deciding, each next one ordering
// the ties of the ones before. Values compare in the column's own type,
// dictionary columns by their values; NaN after every number, nulls last, in
// both directions; equal keys keep input order. Shared by --sort, the terminal
// viewer and the GUI's click-to-sort.
std::vector<int64_t> stable_sort_order(const std::vector<std::pair<arrow::ArrayVector, bool>>& keys);

// The source rows of `src` in the order of column `col` (stable_sort_order's
// order), reading only that column, chunk by chunk. A forward-only source is
// read to its end with retention pinned (set_retain_all), since a sorted view
// later reads rows of every chunk; rows of chunks it cannot read (freed before
// the call) are left out — src.evicted_any() then says so. `subset`
// (ascending source rows, e.g. filter_rows' result) limits the result to
// those rows. Returns false when *cancel was set.
class TabularSource;
bool sort_rows_by_column(TabularSource& src, int col, bool descending,
                         const std::vector<int64_t>* subset,
                         const std::atomic<bool>* cancel, std::vector<int64_t>* out);
// The same by several columns: `keys` = (column, descending), the first
// deciding. Reads only those columns.
bool sort_rows_by_columns(TabularSource& src, const std::vector<std::pair<int, bool>>& keys,
                          const std::vector<int64_t>* subset,
                          const std::atomic<bool>* cancel, std::vector<int64_t>* out);

// ── Filter engine ────────────────────────────────────────────────────────────
// The same DSL behind --filter and the TUI's `&` live filter. Parse once
// against the source schema, then evaluate per row. Reused verbatim by the
// GUI's filter bar.
// A number as a decimal column of some scale compares with it, exactly: the
// largest value of that scale at or below it (as the unscaled integer), and
// whether the number lies above that value. beyond: -1 / 1 when it is outside
// what 256 bits hold.
struct DecimalLiteral {
    arrow::Decimal256 floor;
    bool above  = false;
    int  beyond = 0;
};
struct FilterAtom {
    int      col_idx = -1;
    int      col2_idx = -1;       // Eq..Ge against this column's cell, not a literal
    bool     list   = false;      // a list on either side: any of its values may match
    bool     negate = false;      // the test is false; a null cell matches neither way
    // Eq..Ge are the ordering comparisons. The rest are string / set / null
    // predicates: Match/NotMatch take an ECMAScript regex, Contains/StartsWith/
    // EndsWith a substring, In/NotIn a set, IsNull/NotNull no literal at all.
    // Has/Lacks test bits of an integer column against the mask in i_lit (all
    // set / none set) — `FLAG lacks UNMAP,SECONDARY,DUP`.
    enum Op { Eq, Ne, Lt, Le, Gt, Ge,
              Match, NotMatch, Contains, NotContains,
              StartsWith, EndsWith, In, NotIn, IsNull, NotNull,
              Has, Lacks } op = Eq;
    // K_None: the operator takes no literal (IsNull / NotNull).
    // K_UInt: an integer past int64 (u_lit).
    enum Kind { K_Int, K_Double, K_String, K_None, K_UInt } kind = K_String;
    int64_t  i_lit = 0;
    uint64_t u_lit = 0;
    double   f_lit = 0.0;
    std::string s_lit;                    // literal, substring, or regex source
    std::vector<std::string> set_lits;    // In / NotIn members
    // In / NotIn members hashed at parse time: as text, or for a column of
    // numbers as doubles (float and decimal cells) and exact integers (integer,
    // date, timestamp and boolean cells; set_uint: past int64). Shared, so
    // copying an atom is cheap even for a set read from a file
    // (`col in @ids.txt`).
    std::shared_ptr<const std::unordered_set<std::string>> set_text;
    std::shared_ptr<const std::unordered_set<double>>      set_num;
    std::shared_ptr<const std::unordered_set<int64_t>>     set_int;
    std::shared_ptr<const std::unordered_set<uint64_t>>    set_uint;
    // A decimal column's literal, and its In / NotIn members (unscaled
    // integers, sorted).
    std::shared_ptr<const DecimalLiteral>                  dec_lit;
    std::shared_ptr<const std::vector<arrow::Decimal256>>  set_dec;
};
struct FilterExpr {
    // OR of AND clauses; row matches iff some clause's atoms all match. The
    // parser brings parentheses and `not` into this form.
    std::vector<std::vector<FilterAtom>> groups;
};

// The column a --sort key names: the first of that name, else "N-N", its
// 1-based position as in --select; -1 for none.
int sort_field_index(const arrow::Schema& schema, const std::string& term);
// Column `i` as a --select term or --sort key: its name, or "N-N" when the
// name is another column's too or --select would split or trim it.
std::string field_term(const arrow::Schema& schema, int i);

// Parse the user's `--filter` expression. Returns true on success and
// populates `out`. On failure, writes a human-readable reason to `err`.
bool parse_filter_expr(const std::string& expr,
                       const arrow::Schema& schema,
                       FilterExpr* out, std::string* err);

// Evaluate a parsed filter over the whole source; returns matching source
// row indices in source order. Drives the GUI's live filter. `cancel`, when
// set, is checked between chunks; a cancelled call returns {}.
class TabularSource;
std::vector<int64_t> filter_rows(TabularSource& src, const FilterExpr& expr,
                                 const std::atomic<bool>* cancel = nullptr);

// ── Per-column summary ───────────────────────────────────────────────────────
// What --describe, --value-counts and vvg's Column tab compute, in one pass
// over a source.
struct ValueCount {
    std::string value;                  // as the column renders it (exact floats)
    int64_t     count = 0;
    bool        null  = false;          // the null entry (value is empty)
};
struct ColumnSummary {
    std::string name, type;
    bool        numeric  = false;       // numbers, dates, timestamps, decimals
    bool        temporal = false;       // a date, timestamp or time of day (stats are its counts)
    int64_t     count = 0;              // non-null values
    int64_t     nulls = 0;              // count + nulls = rows summarised
    // Numeric. min / max are NaN when no cell is a number; mean = sum / count.
    double      min = 0, max = 0, mean = 0, sum = 0;
    // min / max of an integer, decimal, date or time column with every digit,
    // as a cell shows it (else "").
    std::string min_text, max_text;
    // The same as the count the column stores: integers, dates and times.
    std::string min_count, max_count;
    double      std = 0;                // n - 1 denominator; valid when has_std
    bool        has_std = false;        // at least two values
    std::string s_min, s_max;           // non-numeric
    // Parallel to SummaryOptions::percentiles; empty when no value was kept.
    std::vector<double> percentiles;
    bool        percentiles_sampled = false;   // from a uniform sample, not every value
    // SummaryOptions::hist_bins equal-width bins over [min, max] (the last bin
    // closed), counted over the values kept for the percentiles — so from a
    // sample when percentiles_sampled. Empty when not asked for, when no
    // finite value was kept, or for a non-numeric column.
    std::vector<int64_t> hist;
    // Distinct non-null values: tracked for non-numeric columns, and for every
    // column when value_counts is set. -1 = more than distinct_cap (or not
    // tracked).
    int64_t     distinct = -1;
    // value_counts: count descending, equal counts by value (numerically for a
    // numeric column), null last among equals. Empty past distinct_cap.
    std::vector<ValueCount> values;
};
struct SummaryOptions {
    std::vector<int>    cols;                 // source column indices
    const FilterExpr*   filter = nullptr;     // parsed against the source's schema
    int64_t             max_rows = -1;        // -1 = every row
    std::vector<double> percentiles{25, 50, 75};
    int                 hist_bins = 0;        // > 0: fill ColumnSummary::hist
    size_t              distinct_cap = 16;
    bool                value_counts = false;
    const std::atomic<bool>* cancel    = nullptr;   // polled once per chunk
    std::atomic<int64_t>*    rows_done = nullptr;   // rows read so far
    // Threads for a table with many columns (each column on one thread at a
    // time, so the result does not depend on it); 0 = effective_threads'
    // default.
    int                 threads = 0;
};
// "" on success; "canceled" when *cancel was set; else the read error. Reads
// each chunk once in order (ensure + read_chunk): a caller sharing a
// streaming source with a viewer calls set_retain_all(true) first.
std::string summarize_columns(TabularSource& src, const SummaryOptions& opt,
                              std::vector<ColumnSummary>* out);

// A date / timestamp statistic (a count of days / ms / … since the epoch, as
// ColumnSummary holds it) as the column shows its values: 2024-06-15,
// 2024-06-15 12:30:00.000. "" for any other type.
std::string format_temporal_value(double v, const std::shared_ptr<arrow::DataType>& t);

// The --filter expression keeping only the rows whose column `col` holds `v`
// (`col == value`, or `col is null`), ANDed into every OR branch of `current`
// ("" = no filter yet). False, with *why set, when no expression can name the
// value (a nested or binary column, a value holding both quote characters) or
// the result does not parse as that combination.
bool narrow_filter_to_value(const std::string& current, const arrow::Schema& schema,
                            int col, const ValueCount& v, std::string* out,
                            std::string* why);
// The same for several values of column `col` at once: keep the rows holding
// any of them (`== v`, `in (a, b)`, `is null`), or with `exclude` drop them
// (`!= v`, `not in (a, b)`, `is not null`), in every OR branch of `current`.
bool narrow_filter_by_values(const std::string& current, const arrow::Schema& schema,
                             int col, const std::vector<ValueCount>& values, bool exclude,
                             std::string* out, std::string* why);

// ── Source interface ─────────────────────────────────────────────────────────
struct ChunkMeta { int64_t first_row; int64_t num_rows; };

// The shown and full shape of a tab that holds only a bounded preview of a
// larger dataset (see TabularSource::preview_limit). Columns count the data
// columns, not added row labels.
struct PreviewLimit {
    int64_t shown_rows = 0, full_rows = 0;
    int64_t shown_cols = 0, full_cols = 0;
    bool rows_capped() const { return shown_rows < full_rows; }
    bool cols_capped() const { return shown_cols < full_cols; }
    bool capped() const { return rows_capped() || cols_capped(); }
};

// ── File details ─────────────────────────────────────────────────────────────
// How a file is stored, as a tree of labelled values: sections at the top
// ("File", "Parquet", "Columns", "Metadata"), their rows below, and a row may
// hold rows of its own (a column's storage). Read from footers, headers and
// the file system only; never from the data. Backs `--info` and vvg's
// Details ▸ File.
struct DetailItem {
    std::string key, value;
    std::vector<DetailItem> children;
};
using FileDetails = std::vector<DetailItem>;

// The common "File" section (path, format, size, compression, index files,
// rows, columns, writer), the source's own sections (add_details), then
// "Metadata" (the schema's key-value pairs, full values).
FileDetails file_details(TabularSource& src);
// The rows of `d` as text: "Section" lines, then "  key: value" indented two
// spaces a level. `max_value` > 0 cuts a Metadata value to that many
// columns, with its size; newlines and tabs are shown as \n / \t.
std::string details_text(const FileDetails& d, int max_value = 0);
// The section named `key`, or nullptr.
const DetailItem* find_detail(const FileDetails& d, const std::string& key);

// Abstract interface over every supported format. Frontends drive it
// chunk-by-chunk: total_rows() (−1 while a streaming source is not fully
// scanned), num_chunks()/chunk_meta(i), read_chunk(i, cols, &out) for lazy
// paging, read_first(rows, cols, &out) for fast previews (thumbnails),
// change_slice() for NPZ 3-D+ arrays, and tab_label()/footer()/schema() for
// chrome. Concrete subclasses live inside libvvcore.
// The name to show for `path`: for a temporary local copy of a remote file,
// the URL it was fetched from; otherwise `path` itself.
std::string display_path(const std::string& path);
// The last component of display_path(path), without a URL's ?query.
std::string display_basename(const std::string& path);

// What a source knows about one column of one chunk without reading it (a
// Parquet row group's statistics): its smallest and largest value, as a
// two-row array of the column's value type, and its null and row counts.
// Unknown parts are null / -1.
struct ChunkBounds {
    std::shared_ptr<arrow::Array> minmax;
    int64_t null_count = -1;
    int64_t num_rows   = -1;
};

class TabularSource {
public:
    virtual ~TabularSource() = default;
    virtual std::shared_ptr<arrow::Schema> schema() const = 0;
    virtual int64_t total_rows() const = 0;     // -1 = not yet fully scanned
    virtual int     num_chunks() const = 0;     // known so far
    virtual ChunkMeta chunk_meta(int i) const = 0;
    // Read chunk i, keeping only col_indices columns.
    virtual arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                                      std::shared_ptr<arrow::Table>* out) = 0;
    // Read only the first `rows` rows with col_indices columns. Default impl
    // reads forward via read_chunk() and concatenates; Parquet overrides with
    // a RecordBatchReader-based fast path so a 10-row preview doesn't decode
    // a whole 1M-row row group.
    virtual arrow::Status read_first(int64_t rows,
                                     const std::vector<int>& col_indices,
                                     std::shared_ptr<arrow::Table>* out) {
        std::shared_ptr<arrow::Table> acc;
        for (int c = 0; ; ++c) {
            ensure(c);
            if (c >= num_chunks()) break;
            std::shared_ptr<arrow::Table> chunk;
            ARROW_RETURN_NOT_OK(read_chunk(c, col_indices, &chunk));
            if (!acc) acc = chunk;
            else {
                auto r = arrow::ConcatenateTables({acc, chunk});
                ARROW_RETURN_NOT_OK(r.status());
                acc = r.ValueOrDie();
            }
            if (acc->num_rows() >= rows) break;
        }
        if (acc && acc->num_rows() > rows) acc = acc->Slice(0, rows);
        *out = acc;
        return arrow::Status::OK();
    }
    // Ensure chunk i is loaded (triggers forward reads for streaming sources).
    virtual void ensure(int i) {}
    // Pin/unpin batch retention. Forward-only streaming sources keep only a
    // bounded trailing window of decoded batches by default (so deep scrolling
    // / G on a huge file doesn't grow RAM without bound); a full-pass operation
    // that must read every row (search, sort, filter, column stats) calls
    // set_retain_all(true) first so nothing it has already passed is evicted.
    // No-op for random-access / in-memory sources. Default: no-op.
    virtual void set_retain_all(bool /*retain*/) {}
    // True if this source has freed any already-read batch under the retention
    // window — i.e. a full-pass result may be incomplete for the freed range.
    // Default: false (nothing is ever evicted).
    virtual bool evicted_any() const { return false; }
    // Bytes chunk i holds in memory while the source keeps it (a forward-only
    // stream's decoded batch); -1 when not known or not held (random-access
    // sources read a chunk on demand). A viewer that keeps every batch it
    // has read (set_retain_all) bounds its memory with this.
    virtual int64_t chunk_bytes(int /*i*/) const { return -1; }
    // True when every chunk is known at open (num_chunks / chunk_meta exact)
    // and read_chunk(i) works for any i in any order, without reading the
    // chunks before it — Parquet row groups, ORC stripes, an in-memory table.
    // A whole-source pass (--tail) may then read only the chunks it needs.
    // Default: false (a forward-only stream).
    virtual bool random_access() const { return false; }
    // Column `col`'s bounds in chunk `chunk` (ChunkBounds), from metadata only;
    // false when the source keeps none. A filter skips a chunk its bounds
    // rule out (chunk_may_match). Default: false.
    virtual bool chunk_bounds(int /*chunk*/, int /*col*/, ChunkBounds* /*out*/) { return false; }
    // True when this source actually restricted its scan to Config::region.
    // Only some formats carry an index vv can query (tabix'd text, indexed
    // BAM/CRAM/BCF, bigBed/bigWig, LociSSD, sorted Parquet with chrom/start/
    // end columns); the rest used to ignore `-r` silently and hand back the
    // whole file. A frontend that offers region queries checks this after
    // open_source() and tells the user when the filter was not applied.
    // Default: false (this format has no region index).
    virtual bool region_applied() const { return false; }
    // Sticky status of the underlying streaming read. A source that hits an
    // I/O or parse error mid-stream records it here so callers can tell a
    // complete result apart from a silently truncated one (and exit non-zero).
    // Default: always OK.
    virtual arrow::Status read_status() const { return arrow::Status::OK(); }
    // True for a plain-text source: one utf8 column of lines, to be rendered
    // as a document (no header row, no truncation, chop-and-scroll) rather
    // than as a table. Default: false.
    virtual bool is_text() const { return false; }
    // Step the slice axis for 3-D+ array sources (NPZ today). Default no-op.
    // Returns true if the source rebuilt its table and the TUI should
    // drop cached chunks + reset the viewport.
    virtual bool change_slice(int /*delta*/, bool /*absolute*/,
                                int64_t /*target*/) {
        return false;
    }
    // How many slices change_slice() steps this tab through (the length of the
    // leading axis of a NumPy array of 3+ axes), -1 when it has no such axis;
    // and the slice the tab shows.
    virtual int64_t slice_count() const { return -1; }
    virtual int64_t slice() const { return 0; }
    bool has_slices() const { return slice_count() >= 0; }
    // True for a matrix tab that --matrix long can show as entry rows (an
    // HDF5 / AnnData / Loom / 10x / Zarr matrix, an R sparse matrix), in
    // either layout; false for its obs / var / summary tabs.
    virtual bool is_matrix_tab() const { return false; }
    virtual const std::string& path() const = 0;
    // Short label shown on the multi-tab TUI tab bar. Defaults to the
    // basename of path(); sub-tab sources (xlsx sheets, sqlite tables,
    // HDF5 datasets) override to return the sheet/table/dataset name.
    virtual std::string tab_label() const { return display_basename(path()); }
    // One-line footer shown after the table / in the TUI status bar.
    virtual std::string footer() const = 0;
    virtual std::string created_by() const { return ""; }
    // Append this format's sections to file_details(): how the file is
    // stored (a Parquet file's codecs and encodings, a dataset's chunks).
    virtual void add_details(FileDetails& /*d*/) const {}
    // Header lines shown before the table (BED track/browser lines).
    virtual std::vector<std::string> preamble_above() const { return {}; }
    // One-line banner shown prominently on top (non-interactive: above the
    // table via preamble_above(); TUI: a reserved top row). Empty = none.
    // Used for the LociSSD genome assembly / species / element-count summary.
    virtual std::string top_banner() const { return ""; }
    // Meta header lines shown after the schema (VCF/BAM/SAM/GFF).
    virtual std::vector<std::string> preamble_below() const { return {}; }
    // The input's own record of where it came from, in full: a BAM / CRAM /
    // SAM's @PG lines; a VCF / BCF's ## lines other than the INFO / FORMAT /
    // FILTER / ALT / contig / fileformat / SAMPLE / PEDIGREE / META
    // definitions (##source, ##reference, ##…Command); a GFF / GTF's #! and
    // ## pragmas other than ##gff-version and ##sequence-region; for a
    // Parquet / Arrow file vv wrote, its vv.source_header. Parquet / Arrow
    // output carries it as vv.source_header.
    virtual std::vector<std::string> source_header() const { return {}; }
    // Post-process a cell value for human-readable display (table view and TUI).
    // NOT called for delimited (--csv/--tsv) output.
    virtual std::string format_cell(int /*col_idx*/, std::string val) const { return val; }
    // Minimum display-column width for a given column index (TUI pre-sizes columns from this).
    virtual int min_col_width(int /*col_idx*/) const { return 4; }
    // True for a tab of short metadata (an AnnData / Loom / 10x summary) whose
    // cells the table view and TUI show in full instead of eliding at the -w
    // cap (an explicit -w still applies).
    virtual bool show_cells_in_full() const { return false; }
    // A tab of aligned sequences: "nucleotide" or "protein" (how a viewer
    // colours its residues); "" for any other tab.
    virtual std::string sequence_alphabet() const { return ""; }
    // Column names that should be hidden from human-facing views (table,
    // vertical-head, TUI). Delimited and Parquet output keep all columns.
    // Used e.g. to hide the derived `MaxEndSoFar` column in LociSSD files.
    virtual std::vector<std::string> hidden_for_display() const { return {}; }
    // A tab that holds only a preview of a larger dataset — an HDF5 / AnnData /
    // Loom / 10x matrix read as its first rows × columns, or a NumPy array
    // wider than the column cap — reports its shown and full shape. Modes that
    // write or aggregate every row refuse such a tab (preview_refusal) rather
    // than present the preview as the whole dataset.
    virtual PreviewLimit preview_limit() const { return {}; }
    // For a capped matrix preview that can be read in full: a source streaming
    // the whole matrix (same columns, every row and column), which the export
    // modes use instead of refusing. nullptr when there is none.
    virtual std::unique_ptr<TabularSource> full_matrix() const { return nullptr; }
    // Sibling "tabs" for multi-tab containers (xlsx/ods sheets, sqlite
    // tables, hdf5/npz datasets). Returns the OTHER tabs beyond this one,
    // each a ready-to-read source sharing the underlying file handle.
    // Default: a single-tab source has no siblings. Frontends concatenate
    // {this, *expand_tabs()...} into their tab strip.
    virtual std::vector<std::unique_ptr<TabularSource>> expand_tabs() const {
        return {};
    }
};

// ── Factory ──────────────────────────────────────────────────────────────────
// The single entry point: dispatch by extension/magic, open the file, and
// return a ready-to-read source. Returns "" on success or a human-readable
// error. Multi-tab containers (xlsx/ods/sqlite/hdf5/npz) return their first
// tab; siblings expand via the WorkbookSource / SqliteSource hooks.
std::string open_source(const std::string& path, const Config& cfg,
                        std::unique_ptr<TabularSource>* out);

// JSON records — a top-level array of objects, NDJSON, concatenated objects —
// read from `in` as a table, as open_source() reads a JSON file; for bytes
// from elsewhere, such as an array inside a document (vvg's tree tab).
// `label` names the table in its tab and in messages. "" or an error.
std::string open_json_records(std::shared_ptr<arrow::io::InputStream> in,
                              const std::string& label,
                              std::unique_ptr<TabularSource>* out);

// Read the region inputs of `cfg` *before* open_source(): -r with --coords
// (NCBI / UCSC), --regions-file and --slop become cfg.windows, 0-based
// half-open; cfg.region is rewritten to match and cfg.coords_one_based
// cleared. A frontend offering region queries calls this once before
// open_source(). Returns "" on success or a human-readable error.
std::string apply_region_modifiers(Config& cfg);
// What a -r query on `path` had to say since the last call: contigs the file
// does not have, or that it was asked under the other naming (chr1 / 1). "" if
// nothing. The same goes to stderr, unless region_notes_on_stderr(false)
// (the terminal viewer, whose screen it would break).
std::string take_region_note(const std::string& path);
void region_notes_on_stderr(bool on);

// `--types` spec "COL:TYPE[,COL:TYPE…]" appended to `out` as (column, type),
// TYPE normalised to string / int / float (also str, text, integer, int64,
// double, float64). The last ':' separates the type, so a name may hold ':'.
// "" or the reason the spec is malformed.
std::string parse_col_types(const std::string& spec,
                            std::vector<std::pair<std::string, std::string>>* out);

// The packed key=value column a file of this kind carries, for --expand:
// "attributes" for GFF / GTF, "INFO" for VCF / BCF, "" for anything else.
// Decided from the extension (a .gz / .zst wrapper is looked through), the
// same way open_source() picks the reader, so no file is opened.
std::string packed_column_for(const std::string& path);

// What a viewer can offer for a file: which of vv's format options apply
// (--region, --pileup, --tags, --contigs, --gt-stats, --samples, --expand),
// decided as open_source() dispatches — by extension, a .gz / .bgz / .zst
// wrapper looked through — plus the index files beside it and, for
// alignments and variants, the header (no records are read).
struct FileFeatures {
    enum class Region {
        None,         // the format has no region query
        Ready,        // -r works (region_hint may say it reads the whole file)
        NeedsIndex    // -r needs an index file first; region_hint says how
    };
    Region      region = Region::None;
    std::string region_hint;
    // -r works on a tab with chromosome / start / end columns (Parquet):
    // see TabTraits::coord_columns.
    bool        region_by_columns = false;
    bool        pileup = false;        // BAM / CRAM
    bool        tags = false;          // BAM / CRAM / SAM / PAF
    bool        contigs = false;       // the header names reference sequences
    bool        variants = false;      // VCF / BCF
    bool        has_samples = false;   // VCF / BCF with sample columns (--samples, --gt-stats)
    bool        text_table = false;    // read as a table by its content; --text shows it as text
    std::string expand_column;         // packed_column_for(path)
    std::vector<std::string> annotations;  // transcript annotations in INFO: --expand CSQ
    // The format_table() row its extension names ("VCF", "HDF5 / AnnData /
    // Loom") and that row's family; "" for a file named by none (a dataset
    // directory, an unknown extension sniffed by content).
    std::string format;
    std::string family;
};
FileFeatures file_features(const std::string& path);
// The same, with `index` (Config::index_path) standing in for an index beside
// the file when it exists.
FileFeatures file_features(const std::string& path, const std::string& index);

// An index for a region query on `path` that vv can build: ".bai" (BAM),
// ".crai" (CRAM) or ".csi" (BCF); "" for other formats.
std::string index_suffix(const std::string& path);
// Build that index at `out` (written under a temporary name and renamed when
// complete) on `threads` threads, reading the whole file. "" or why it failed
// (an unsorted file, a read error, a directory it cannot write).
std::string build_index(const std::string& path, const std::string& out, int threads);

// The reference a CRAM was written against: the path its first @SQ records
// (UR, file:// stripped) and whether decoding its reads needs one given here
// — that path is missing and the first contig's MD5 is in no local htslib
// cache ($REF_CACHE, local $REF_PATH entries). `cram` is false for another
// format (needed is then false too).
struct CramReference {
    bool        cram = false;
    bool        needed = false;
    std::string recorded;
};
CramReference cram_reference_status(const std::string& path);
// `fasta` holds every reference sequence the BAM / CRAM / SAM header of
// `alignment` names, with the same length (by the FASTA's .fai; sequence
// contents are not compared). False with `why` ("no .fai", the first
// contig that differs) otherwise.
bool reference_matches(const std::string& alignment, const std::string& fasta, std::string* why = nullptr);
// The first of `candidates` that matches `alignment`, or "".
std::string choose_reference(const std::string& alignment, const std::vector<std::string>& candidates);
// The "reference =" lines of the user's config file (~/.config/vv/config).
std::vector<std::string> config_references();
// Write the .fai of `fasta` at `fai` (and, for a bgzip FASTA, its .gzi at
// `gzi`), reading the whole file. "" or why it failed.
std::string build_fasta_index(const std::string& fasta, const std::string& fai, const std::string& gzi);

// The formats vv reads, one row per format (what `vv --formats` prints).
struct FormatInfo {
    const char* name;      // human label
    const char* exts;      // space-separated, leading dot, canonical case
    const char* reader;    // the source class it dispatches to
    bool gz;               // .gz variants dispatched too
    bool region;           // -r honoured (see `region_note` for the condition)
    bool tabs;             // expands into component tabs (--tab / TUI tabs)
    bool streaming;        // forward-only reader (vs random access)
    bool magic;            // also detected by magic bytes on an unknown ext
    const char* region_note;
    const char* family;    // the underlying format, grouping rows (vvg's Open dialog)
};
const std::vector<FormatInfo>& format_table();
// Remote input: a URL (https://, s3://, gs://, …; not file://) is read
// through htslib's hFILE layer when this build's htslib has libcurl.
bool is_remote_url(const std::string& path);
// The URL schemes this build opens ("https http s3 gs ftp ..."), or "none".
std::string remote_schemes();
bool remote_supported(const std::string& url);

// This build's version ("1.32.0") and the DOI to cite (Zenodo's concept DOI).
const char* vv_version();
const char* vv_doi();
// `f.exts` split: ".vcf", ".bed", … in their canonical case.
std::vector<std::string> format_extensions(const FormatInfo& f);
// File-name patterns for `f`: "*.vcf", plus "*.vcf.gz" "*.vcf.bgz" "*.vcf.zst"
// "*.vcf.bz2" "*.vcf.xz" where it reads compressed input, plus lower-case
// spellings of mixed-case extensions (*.bigwig beside *.bigWig).
std::vector<std::string> format_globs(const FormatInfo& f);

// What one tab of a file offers beyond its file's features. Reads the tab's
// schema, so call it where `src` is read (vvg: the tab's reader thread).
struct TabTraits {
    bool matrix_tab = false;      // is_matrix_tab(): --matrix wide | long
    bool slices = false;          // has_slices(): the slice stepper
    int64_t slice = 0;            // the slice shown
    bool coord_columns = false;   // chromosome / start / end columns (-r on Parquet)
    bool cells_in_full = false;   // show_cells_in_full(): a summary, no width cap
    std::string alphabet;         // sequence_alphabet(): an alignment's residues
    bool embedding = false;       // is_embedding_tab(): coordinates to plot
};
TabTraits tab_traits(const TabularSource& src);

// Where a row of a tab says its genomic position: the chromosome, start and
// end columns (-1 when absent), whether the format numbers them 1-based
// inclusive (VCF, BCF, SAM / BAM / CRAM, GFF / GTF, mpileup, GenBank) or
// 0-based half-open (BED and its relatives, bigBed, PAF, Parquet, …), and
// for a row without an end the column whose length gives it: REF (VCF /
// BCF: end = POS + len(REF) - 1) or SEQ (alignments: POS + len(SEQ) - 1).
// `format` is FileFeatures::format.
struct LocusColumns {
    int  chrom = -1, start = -1, end = -1;
    int  length_from = -1;   // REF / SEQ when there is no end column
    bool one_based = false;
    bool ok() const { return chrom >= 0 && start >= 0; }
};
LocusColumns locus_columns(const arrow::Schema& schema, const std::string& format);

// Resolve a --select spec (names, globs, 1-based ranges, @type classes,
// !exclusions — see --help) against `src`'s schema: the selected field
// indices in the spec's order. Terms matching nothing go to `unknown`.
std::vector<int> select_columns(const TabularSource& src, const std::string& spec,
                                std::vector<std::string>* unknown);

// ── Export ───────────────────────────────────────────────────────────────────
// Write the view `cfg` describes — the same options the CLI takes: --tab,
// region options, --pileup / --tags / --gt-stats / --contigs, --filter,
// --sort, --select — of cfg.path to `out_path`, through the CLI's own writers,
// so the file equals `vv <options> --parquet/--arrow/--tsv/--csv/--json/
// --ndjson`. Opens its own source (never a frontend's). Every row is written
// (cfg.head_rows is ignored).
//
// Safe to run on a worker thread: `progress` (may be null) receives the
// number of rows written so far, and setting progress->cancel stops the
// export between chunks. The output is written to "<out_path>.part" and
// renamed on success; on error or cancel it is removed and an existing
// out_path is left untouched. Refuses an out_path that is the input file, or
// that lies inside an input dataset directory. Returns "" on success,
// "canceled", or a human-readable error.
enum class ExportFormat { Parquet, Arrow, Tsv, Csv, Json, Ndjson };
struct ExportProgress {
    std::atomic<bool>    cancel{false};
    std::atomic<int64_t> rows{0};
};
// Open the tab `cfg` names (path, tab, region options, expand / samples /
// matrix) as a new, independent source — what export_view and vvg's Column
// tab read on a worker thread while the window keeps its own copy. The output
// modes set in cfg size an AnnData frame's preview as for the CLI.
std::string open_view_source(Config cfg, std::unique_ptr<TabularSource>* out);

// ── Embedding plots ──────────────────────────────────────────────────────────
// A tab of coordinates per cell: AnnData / MuData obsm[KEY]. Each call opens
// the file `cfg` names anew, so it can run on any thread.
bool is_embedding_tab(const std::string& tab_label);
struct EmbeddingFields {
    std::string name;                                 // "X_umap"
    std::vector<std::pair<int, std::string>> axes;    // the tab's numeric columns
    std::shared_ptr<arrow::ChunkedArray> cells;       // the cells' names; null for none
    std::string obs_tab, matrix_tab;                  // "" when the file has none
    std::vector<std::string> obs;                     // obs_tab's columns
    std::vector<std::string> genes, symbols;          // gene g is matrix_tab's column g + 1; symbols may be empty
};
std::string read_embedding_fields(const Config& cfg, const std::string& tab, EmbeddingFields* out);
// One column, a value per row: numbers (NaN for none), or for text, booleans
// and whole numbers with few values the level each row has.
struct PlotColumn {
    static constexpr uint32_t kMissing = UINT32_MAX;
    static constexpr size_t   kMaxLevels = 1000;      // more is an error
    std::string              name;
    bool                     categorical = false;
    std::vector<float>       value;
    std::vector<uint32_t>    code;                    // into levels; kMissing
    std::vector<std::string> levels;                  // in natural order
    std::vector<int64_t>     counts;                  // rows per level
    size_t size() const { return categorical ? code.size() : value.size(); }
};
// `coordinate`: always as numbers. "canceled" once progress->cancel is set.
std::string read_plot_column(const Config& cfg, const std::string& tab, int column, bool coordinate,
                             PlotColumn* out, ExportProgress* progress);
// The export format a file name's extension names: .parquet / .pq, .arrow /
// .feather / .ipc, .tsv / .tab / .txt, .csv, .json, .ndjson / .jsonl (any
// case); false for any other.
bool export_format_for_path(const std::string& path, ExportFormat* f);
// Fill cfg.provenance with the vv.* keys of what `cfg` asks for: vv.version,
// vv.source (file name, or "standard input"), vv.source_bytes, and vv.tab,
// vv.region, vv.filter, vv.select, vv.sort, vv.types when set, and
// vv.selection ("N rows") for a row subset (vvg's Export Selection). Nothing with
// cfg.no_provenance. Call before a sort clears the filter it applies.
void fill_provenance(Config& cfg);
// Add the opened source's source_header() to a filled cfg.provenance as
// vv.source_header (its lines joined by "\n", cut at 64 KiB), after
// vv.source_bytes. Nothing when cfg.provenance is empty. Call with the
// source as opened, before a sort or sample replaces it.
void add_source_header(Config& cfg, const TabularSource& src);
// The vv command line that reproduces `cfg`'s view: the file, --tab, the
// format options (-r, --index, -f, --pileup, --tags, --gt-stats, --expand,
// --samples, --matrix, --types), --filter, one --sort per key, --select and
// --describe, each argument shell-quoted when it needs it. The viewer's `Y`
// and vvg's Copy as vv Command both print it.
std::string view_command_line(const Config& cfg);
// POSIX shell quoting: the word unchanged when it holds only characters no
// shell treats specially, otherwise in single quotes ('\'' for a quote).
std::string shell_quote(const std::string& word);
// With `rows`, the view is cfg's filter, sort and columns applied to them
// instead of to the file, and cfg.provenance is written as given.
std::string export_view(const Config& cfg, const std::string& out_path,
                        ExportFormat format, ExportProgress* progress,
                        std::unique_ptr<TabularSource> rows = nullptr);

// ── Genomics header summary ──────────────────────────────────────────────────
// What a BAM / CRAM / SAM or VCF / BCF header says about the file, read from
// the header alone (no records, so a CRAM never needs its reference). Backs
// `--contigs` and the KDE metadata extractor.
struct GenomicHeader {
    std::vector<std::string> contig_names;    // @SQ SN / ##contig ID, in order
    std::vector<int64_t>     contig_lengths;  // <= 0: not stated in the header
    std::string              assembly;        // e.g. "GRCh38 / hg38 (Homo sapiens)"
    std::string              sort_order;      // @HD SO (alignments)
    int64_t                  read_groups = 0; // @RG lines (alignments)
    std::vector<std::string> samples;         // distinct @RG SM / VCF sample columns
    std::vector<std::string> programs;        // distinct @PG "PN VN" / VCF ##source
    std::vector<std::string> annotations;     // INFO keys --expand takes by name (CSQ, ANN, …)
};

// Read `path`'s header into `out`. `reference` is an optional FASTA for CRAM
// (may be empty). Returns "" on success or a human-readable error, including
// for files that are not BAM / CRAM / SAM / VCF / BCF.
std::string read_genomic_header(const std::string& path, const std::string& reference,
                                GenomicHeader* out, bool by_content = false);

// The header summary as ordered (label, value) pairs, omitting what the header
// does not state: "Reference sequences", "Assembly", "Sorted", "Read groups",
// "Samples", "Programs". Long sample / program lists are abbreviated.
std::vector<std::pair<std::string, std::string>>
genomic_header_fields(const GenomicHeader& h);

// ── Column-width planning ────────────────────────────────────────────────────
// Frontend-agnostic width heuristic shared by the TUI and the Qt GUI. Works in
// whatever integer unit the caller measures in (terminal columns or pixels) —
// every field below is in that same unit.
//
// For each column the caller supplies a sample of rendered cell widths (the
// first ~1-2k rows is plenty). The plan gives each column the `percentile`-th
// of its own sample, so the common case shows in full and rare long values
// elide, capped at `c_max` so a prose column can't dominate. The desired widths
// are then packed into `viewport` by max-min fair water-filling: narrow columns
// keep their width and the pressure falls on the widest columns first, which is
// where truncation belongs. `viewport <= 0` skips the budget step (unbounded).
struct WidthPlanOptions {
    int percentile = 95;   // target coverage, 1..100
    int c_max      = 50;   // per-column ceiling for the auto width
    int slack      = 2;    // if max_sample <= percentile_width + slack, use the max
    int min_floor  = 4;    // absolute lower bound if a floor is smaller
};

// per_column_samples[i] = sampled rendered widths of column i's cells (may be
// empty for an all-null column). floors[i] = that column's minimum (e.g. its
// header width); floors may be shorter than per_column_samples (missing = 0).
// Returns one planned width per column, each >= max(floor, min_floor).
std::vector<int> plan_column_widths(
    const std::vector<std::vector<int>>& per_column_samples,
    const std::vector<int>& floors,
    int viewport,
    const WidthPlanOptions& opt = WidthPlanOptions());
