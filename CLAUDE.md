# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project: vv

`vv` — universal genomic file viewer. Single-file C++ program reading Parquet,
Arrow IPC/Feather, BAM/CRAM/SAM, VCF, BED, GFF/GTF, FASTA, FASTQ, TSV/CSV
(plus `.gz` variants and tabix-indexed range queries).

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Binary lands at `build/vv`. Requires `libarrow-dev`, `libparquet-dev`,
`libhts-dev`, `libncurses-dev`, `cmake`, and `g++` with C++20.

For a debug build use `-DCMAKE_BUILD_TYPE=Debug`.

A static portable binary is built via `Dockerfile.almalinux8` (glibc ≥ 2.28).
See `INSTALL.md` for distribution channels.

### GUI build (optional)

```sh
cmake -S . -B build-gui -DCMAKE_BUILD_TYPE=Release -DVV_BUILD_GUI=ON
cmake --build build-gui -j$(nproc)
```

`VV_BUILD_GUI=ON` additionally builds `libvvcore` (the headless reader core),
the Qt6 desktop viewer `gui/vvg`, and — when KF6 is present and the build uses
shared deps — the Dolphin thumbnailer (`gui/kde/vvthumbnail.so`) and
KFileMetaData extractor (`gui/kde/vvextractor.so`). Needs `qt6-base`,
`extra-cmake-modules`, and the `kio` / `kcoreaddons` / `kfilemetadata` KF6
modules. The KF6 plugins are skipped automatically in the static-libs
configuration (a `.so` needs PIC deps; the vendored archives aren't PIC).
`gui/kde/vvkdetest` is a headless harness that validates the plugin payloads
without a display (`QT_QPA_PLATFORM=offscreen`).

## Tests

```sh
python3 tests/data/generate.py   # one-time, regenerates fixtures
tests/run_tests.sh
```

Smoke tests diff `vv` output against checked-in goldens under `tests/golden/`.
A missing golden fails the suite; it is never created from the binary under
test. To accept an intentional output change, delete the affected golden,
re-run, and use the `cp` command the failure prints — after reading the new
output.

## Commits and pull requests

**Authorship.** Do not add `Co-Authored-By:` trailers naming Claude or any
other AI tool, and do not add `Claude-Session:`, `Generated with ...`, or
similar provenance lines to commit messages or pull-request descriptions.
Commits are authored by the person running the tool. This rule overrides any
default trailer behaviour.

**Tone.** Commit messages and PR descriptions are technical records, written
for someone reading `git log` in two years with no memory of this work:

- Imperative mood, conventional-commit prefix (`fix(tests): ...`,
  `perf(hdf5): ...`). Subject under ~72 characters.
- State the technical cause, the observable consequence, and the evidence the
  change works — before/after output, exit codes, test counts, benchmark
  numbers.
- No opinions or editorialising: not "the real problem is", "surprisingly",
  "worth doing", "the worst of these". State the facts and let them stand.
- No account of how the change came about. Do not mention audits, reviews,
  analysis sessions, prompts, tools, or what someone asked for. The reader
  cares what the code does, not how the change was produced.
- Blame-free. Describe the behaviour of the code, not who wrote it or when
  they got it wrong. Reference an earlier commit by hash only when the reader
  needs that history to understand the change.
- Keep to what changed in this commit. Speculation about future work belongs
  in `TODO.md`.

## Architecture

Sources live under `src/`, one file per concern:

```
src/internal.hpp     shared includes, types, constants, inline helpers and the
                     declarations of functions used across files
src/core/            annotations (--expand CSQ / ANN, --per-transcript), common (colours, themes, formatting), source (TabularSource
                     helpers), filter (--filter / --select), region, io,
                     derived (--expand / --flatten / --gt-stats / VCF samples,
                     open_source(); each is a ForwardingSource, which hands
                     everything but the derived columns to the inner source),
                     regex (TextRegex: the patterns of --filter `~`, by RE2 or
                     std::regex), rows (RowStream: --select, --filter and a streamed --distinct applied, the one
                     row loop of every output and report; the 128-bit row hash), open (format dispatch, stdin, datasets),
                     modes (markdown / text / JSON document modes),
                     summary (summarize_columns: --describe / --value-counts /
                     vvg statistics), embedding (what vvg's plot of an obsm tab
                     reads), formats (format_table: the format
                     registry `--formats` and vvg's Open dialog read),
                     format_fast (cell text appended per
                     column type, for the exporters), remote (URLs through
                     htslib's hFILE: open_input_file), platform (the calls whose POSIX and
                     Windows forms differ: terminal size, globbing, temp files,
                     file mapping, console modes), compress (gzip / zstd / bzip2 / xz input),
                     compute (--compute), details (--info), features (which format
                     options a file offers in vvg), sha256 (--fingerprint)
src/formats/         one file per reader family: parquet, lociss, delimited,
                     htslib (BAM/CRAM/SAM, pileup, BCF, FASTA/FASTQ, --contigs),
                     ucsc (bigWig/bigBed, 2bit), text, json, sqlite, arrow
                     (IPC, ORC), workbook (xlsx, ods), duckdb (optional libduckdb),
                     genbank (GenBank / EMBL), msa (Stockholm, Clustal,
                     PHYLIP, NEXUS, MSF, A2M / A3M, aligned FASTA),
                     hdf5 (+ store.hpp: the Store interface its AnnData / generic
                     readers use), zarr (a Store over .zarr / .zarr.zip), cooler
                     (Hi-C .cool / .mcool / .scool on HDF5), npz, pod5, rserial
                     (+ rserial.hpp: R's serialization format → object tree)
                     and rdata (that tree → tabs; R .rds / .RData), wig, fcs (flow
                     cytometry), plink (PLINK 1 .bed genotypes), picard (Picard / GATK
                     metrics), chain (UCSC chain), maf (UCSC multiple alignments)
src/output/          table (non-interactive table, schema footer), writers
                     (TSV/CSV/MD/Parquet/Arrow/JSON), reports (--describe, ...),
                     compare (--diff, --check)
src/render/          markdown, image (--heatmap, inline images)
src/tui/             ncurses viewers (CLI only): tui (table viewer: one TabState per
                     tab, tab_ the one on screen), json_tree, terminal (session,
                     signals around reads, colour pairs, line editing)
src/cli/             args (registry, --help, parse_args), main()
```

Everything outside `src/cli` and `src/tui` is the reader core: CMake compiles
it once as the `vvcore_obj` object library (with `VV_CORE_LIB`, so no ncurses)
and links it into `vv`, `libvvcore` (the Qt GUI `gui/` and the KF6 plugins
`gui/kde/`) and the fuzz harnesses. The public reader surface (`Config`,
`TabularSource`, `FilterExpr`, the cell formatters, `open_source`,
`filter_rows`, `compute_col_stats`, `format_table`) is declared in `include/vv/vvcore.hpp`;
the JSON document index (`vvjson::JsonDoc`) in `include/vv/vvjson.hpp`.

Reader classes stay private to their file. Other code reaches them through
free functions declared in `src/internal.hpp` — `open_<format>_source()` /
`open_<format>_stream()` returning a `std::unique_ptr<TabularSource>`, plus
small queries such as `is_parquet_source()` or `sqlite_sibling_tables()`. A
function used by one file only stays `static` in it.

The main pieces:

1. **`Colors` / `init_colors()`** (core/common) — ANSI escape codes stored in a global
   `g_color` struct. Colors are only populated when output is a TTY (or
   `--color=always`).

2. **`Config` / `parse_args()`** — CLI flags parsed into a `Config` struct.
   Three output modes: interactive TUI (default on TTY), table view
   (`-n`/`--no-interactive`), and delimited (`--tsv`/`--csv`/`--delimiter`).
   Threading via `-@`/`--threads`; tabix range queries via `-r`/`--region`.

3. **Formatting helpers** — `cell_to_string()` (raw Arrow → text),
   `cell_to_display_string()` (adds digit-grouping for integers),
   `digits_with_sep()` (PEP 515 `_` separators), `truncate()` (smart
   truncation that preserves `[first, …]` form for lists/maps/tuples),
   `display_width()` (UTF-8 codepoint count).

4. **Table drawing** (`Column`, `draw_separator()`, `emit_cell()`,
   `draw_row()`) — builds `Column` structs with pre-rendered cell strings and
   computed widths, then draws the ASCII box table.

5. **`write_delimited()`** — streams chunk-by-chunk via `ChunkCursor`. For
   Parquet with `-n N`, dispatches through `read_first()` (single row group
   instead of full scan).

6. **Preamble helpers** — `PrependInputStream`, `LineReader`,
   `strip_bed_preamble()`, `strip_prefix_preamble()`, `strip_vcf_preamble()`,
   `strip_tsv_csv_preamble()`, `TruncateFieldsStream`. Strip format-specific
   header lines before the Arrow CSV reader sees the data.

7. **`TabixInputStream`** — wraps an htslib tabix iterator as an Arrow
   `InputStream` so `DelimitedSource` can be fed only the records overlapping
   `cfg.region`.

8. **`TabularSource`** — abstract interface over all formats. Subclasses:
   `ParquetSource`, `DelimitedSource`, `BamSource`, `IpcSource`,
   `FastxSource`. All expose the same chunk-based read API plus
   `read_first(rows, cols, *out)` for fast `-n N` previews.

9. **`ParquetSource`** — uses `parquet::arrow::FileReader` with
   `pre_buffer=true`, `use_threads=true`, and a 4-MiB buffered stream window.
   `read_first()` selects only the row groups containing the requested rows
   and decodes them through `GetRecordBatchReader`. Critical: the API takes
   Parquet *leaf* column indices, not Arrow field indices, so
   `arrow_to_leaf_indices()` walks the schema manifest.

10. **`DelimitedSource`** — uses Arrow's streaming CSV reader, which parses
    blocks serially: types are inferred from the first 16 MiB, then every
    column is pinned and the rest is parsed in smaller blocks (`make_reader`).
    A VCF read for site columns only is cut after INFO first. `DelimKind` enum selects
    behaviour: BED autogenerates then renames; VCF extracts names from
    `#CHROM`; GFF/SAM wrap the stream in `TruncateFieldsStream`.

11. **`BamSource`** — reads BAM/SAM/CRAM via htslib (`sam_read1`), batches
    32 768 records. `hts_set_threads()` is enabled when `cfg.threads > 1`.

12. **`FastxSource`** — reads FASTA/FASTQ via htslib's `kseq.h` over BGZF.
    `bgzf_mt()` enables multi-threaded BGZF decompression.

13. **`IpcSource`** — Arrow IPC reads only the footer at `open()`; record
    batches are decoded on demand via `ensure(i)`. Feather v1 stays eager
    (single-table format).

14. **`TableTUI`** (ncurses) — chunk cache, `fit_widths_to_visible()`
    sizes integer columns to the rows currently on screen, two-pass
    `visible_cols()`. Keys: arrows/hjkl, PgUp/PgDn, g/G, `,`/`.` narrow/widen,
    `/` search, `w` wrap long cells (rows of several lines: `row_boxes_`),
    Enter detail pane, q quit.

15. **`main()`** — sizes Arrow's CPU thread pool, opens the file via
    `open_source()`, dispatches by mode, and for table mode appends the
    schema summary + metadata footer.

## Key design decisions

- **Shared linking**: Arrow/Parquet prefer `_static` CMake targets but fall
  back to `_shared` automatically. htslib is shared by default; statically
  linked in the AlmaLinux 8 Docker build.
- **Interactive mode auto-detection**: `main()` enables the TUI when
  `isatty(STDOUT_FILENO) && isatty(STDIN_FILENO) && !cfg.delimiter &&
  !cfg.head_rows_set`.
- **Chunk lazy loading**: every source caches decoded chunks via
  `ensure(i)` which reads forward until chunk `i` is available. Streaming
  sources (BAM, FASTX, Delimited, IPC) are forward-only.
- **Tabix integration**: when `-r` is passed, the data stream is replaced
  with a `TabixInputStream` after preamble stripping; the original file
  still supplies preamble + column names.
- **Default thread pool**: `effective_threads(cfg)` returns
  `min(8, max(2, hardware_concurrency()/2))` when `-@` is not given.
  Drives Arrow's CPU pool, htslib BAM/CRAM threads, and BGZF threads.
- **Smart truncation**: bracket/paren/brace collections render as
  `<open>first, …<close>` rather than slicing mid-element.
- **Adaptive integer widths**: TUI integer columns are fitted to the rows
  currently visible (not to the whole loaded chunk).
- **Dictionary columns**: decoded transparently via index lookup in
  `cell_to_string()`.

## Project layout

```
src/                      reader core + CLI/TUI (see Architecture)
include/vv/vvcore.hpp     public reader surface (shared by CLI + GUI + plugins)
include/vv/vvjson.hpp     JSON document lexer / writers / lazy index (CLI + GUI)
gui/                      Qt6 desktop viewer (vvg): ArrowTableModel + window
gui/mainwindow.h          MainWindow; its code is in mainwindow.cpp (menus, toolbar, settings),
                          mainwindow_files.cpp (tabs, files, session) and mainwindow_table.cpp
                          (sort, filter, find, statistics, copy, export); selftest.cpp holds
                          the VVG_* checks
gui/embeddingview.{h,cpp} the plot of an AnnData obsm tab
gui/kde/                  KF6 thumbnailer + KFileMetaData plugins, MIME/.desktop
CMakeLists.txt            build + install rules (VV_BUILD_GUI opt-in for the GUI)
Dockerfile.almalinux8     static binary build (glibc ≥ 2.28)
docker-sources/           bundled deps for the static build (gitignored)
completions/              bash, fish, zsh tab completion
man/vv.1                  groff man page
docs/USAGE.md             user manual (pandoc → HTML/PDF via docs/build_docs.sh)
docs/formats.md           per-format screenshot gallery (linked from README's formats table)
docs/vvg.md               desktop viewer guide
docs/BENCHMARKS.md        timings against samtools / bcftools / pyarrow / pandas / anndata
                          on public data (scripts/bench: fetch.sh, run.sh, comparators.py)
docs/img/vv, docs/img/vvg generated screenshots — regenerate, never hand-edit
docs/shots/               make_shots.sh (+ showcase_data.py, ansi_to_svg.py): rebuilds docs/img
tests/data/               small test fixtures (committed)
tests/golden/             expected outputs (committed)
tests/run_tests.sh        smoke test harness
packaging/                bioconda, homebrew, arch (vv + vv-gui), debian (vv + vv-gui), rpm, docker,
                          windows (MSI: stage.sh + vv.wxs; manifest / icon resources)
.github/workflows/        CI + release workflows
```
