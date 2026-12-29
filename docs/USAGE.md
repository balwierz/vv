---
title: "vv — User manual"
subtitle: "Universal genomic file viewer"
author: "Piotr Balwierz and contributors"
date: "v1.41.1"
papersize: a4
fontsize: 10pt
geometry: margin=2.4cm
mainfont: "DejaVu Sans"
monofont: "DejaVu Sans Mono"
colorlinks: true
linkcolor: blue
urlcolor: blue
toc: true
toc-depth: 2
header-includes:
  - \usepackage{fvextra}
  - \DefineVerbatimEnvironment{Highlighting}{Verbatim}{breaklines,commandchars=\\\{\}}
---

# Introduction

`vv` is a fast command-line viewer for tabular and bioinformatics file
formats. The same binary covers Parquet / Arrow IPC / Feather / LociSSD,
the htslib formats BAM / CRAM / SAM / VCF / BCF, the genomics text
formats GFF3 / GTF / BED / PAF / FASTA / FASTQ, plain delimited
text (TSV / CSV) and JSON / NDJSON — gzip, zstandard, bzip2 or xz
decompressed on the fly.

This manual covers every flag with a concrete example. The full flag
reference also lives in `vv --help` and `man vv`.

Sample fixtures live under `tests/data/` in the repository; commands
below use them so they're reproducible from a fresh clone.

# Quick start

```sh
# Compile
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)

# Run on the smallest fixture
build/vv tests/data/tiny.parquet
```

When stdout is a terminal `vv` opens an ncurses row browser; otherwise
it prints an ASCII table to stdout. Use `--no-interactive` to force
the table view in any context.

`vv` is the **Vertical Viewer**. A symlinked binary named **`vh`** — the
viewer, horizontal — flips the default preview to a transposed layout,
records running across the screen and fields down it: useful for wide
tables that would need horizontal scrolling.

## Common flags

| Flag | Purpose |
|---|---|
| `-n N` | rows to show (default 10; `0` = all) |
| `--tail N` | the last N rows instead of the first N |
| `-w W` / `-c N` | maximum cell width (default 32; an AnnData / Loom summary tab shows its cells whole unless `-w` is given) / maximum columns |
| `--no-index` | no row-index column |
| `--select COLS` | columns by name, glob, range or type class |
| `--filter EXPR` | row predicate (`<col> <op> <value>`, `AND` / `OR` / `NOT`, parentheses) |
| `--sort COL[:desc]` | order the rows (repeat for more keys) |
| `-r REGION` / `--coords UCSC\|NCBI` | range query / its coordinate convention |
| `--tab NAME` | a sheet, table or component of a multi-table file |
| `--tsv` `--csv` `--json` `--ndjson` `--md` | text output |
| `--parquet OUT` / `--arrow OUT` | convert (`-` for stdout) |
| `--schema` `--info` `--describe` `--stats` `--value-counts` `--distinct` `--sample N` `--contigs` `--seq-stats` `--gt-stats` | data exploration |
| `--heatmap` | numeric columns as a terminal image |
| `--vertical` | transposed (`vh`) preview |
| `--theme NAME` / `--box unicode\|ascii` / `--color auto\|always\|never` | appearance |
| `-@ N` | worker threads (default auto, at most 8) |

`vv --help` and `man vv` list every flag.

# Supported formats

| Family            | Extensions                                                  |
|-------------------|-------------------------------------------------------------|
| Apache Parquet    | `.parquet`                                                  |
| Arrow IPC, Feather| `.arrow`, `.feather`                                        |
| Arrow IPC stream  | `.arrows` — the footer-less stream format, read front to back as it arrives, so it works from stdin or a pipe with no temporary copy. A stream saved as `.arrow`, or under an unknown extension, is recognised by its leading 0xFFFFFFFF marker. |
| **LociSSD**       | `.lociss` (auto-detected via the `lociSSD_manifest` footer; `MaxEndSoFar` hidden from views) |
| TSV layouts       | `.bedpe`, `.pairs`, `.gct`, `.maf` (plus `.gz` / `.zst` / `.bz2` / `.xz`). **BEDPE** has no header row and is named with bedtools' columns `chrom1 start1 end1 chrom2 start2 end2 name score strand1 strand2` (a leading `#chrom1 …` line is read as the header instead). **4DN pairs** take their column names from the `#columns:` header line (the seven mandatory names without one); the other `#` lines are shown above the schema. **GenePattern GCT** 1.2 / 1.3: the `#1.x` and dimensions lines, and 1.3's column-metadata rows, are shown above the schema rather than read as data, so the sample columns stay numeric. **MAF** (mutation annotation format): `#version` lines, then the header. A UCSC multiple-alignment `.maf` (first line `##maf`) is read as an alignment, streamed: a row per `s` line — `block`, its `score`, `src`, `start` (0-based on its strand), `size`, `strand`, `srcSize` and the aligned `text`; the `##maf` header and comments are shown above the table. The footer names the layout. |
| GenBank / EMBL    | `.gb`, `.gbk`, `.gbff`, `.genbank`, `.embl` (plain or compressed) — tabs features (record, type, 0-based half-open start / end, strand, the location as written, one column per qualifier; repeated qualifiers joined with `; `), records (locus, length, molecule, topology, division, date, definition, organism, taxonomy, keywords) and sequences. `-r` keeps the features overlapping a window on a record (accession.version, accession or locus). |
| Multiple sequence alignments | Stockholm `.sto`, `.stk`, `.stockholm`; Clustal `.aln`, `.clustal`, `.clw`, `.clustalw`; PHYLIP `.phy`, `.phylip` (sequential / interleaved, strict / relaxed names); NEXUS `.nex`, `.nxs`, `.nexus`; GCG MSF `.msf`; A2M / A3M `.a2m`, `.a3m`; aligned FASTA `.afa`, `.afasta` and a `.fa` whose records have one length and gaps (plain or compressed). One row per sequence: name, description, start / end from `name/12-345` (1-based), length (residues), gaps, identity (% to the first sequence), the aligned sequence; A2M / A3M `inserts`. Stockholm `#=GC` / `#=GR` and Clustal's conservation line are rows under the sequences; `#=GF` / `#=GS` are the annotations tab. Stockholm, Clustal, NEXUS and MSF are also recognised by their first line, on stdin too. |
| Nanopore POD5     | `.pod5` — the embedded Arrow tables as tabs: reads (`read_id` as UUID text), signal (VBZ-compressed samples decoded to `list<int16>`, one row per stored chunk) and run_info. Batches are read on demand. |
| Zarr store        | `.zarr` (a directory, or any directory with Zarr metadata at its root), `.zarr.zip` — Zarr v2 and v3. AnnData / MuData stores open with the same tabs as their `.h5ad` / `.h5mu`; other stores (OME-Zarr, xarray) as a hierarchy tab plus one tab per 1-D / 2-D array. Codecs blosc, zstd, gzip, zlib, lz4, bz2 and the filters delta, fixedscaleoffset, quantize, astype, bitround, packbits, shuffle, categorize, vlen-utf8, crc32, crc32c, adler32, fletcher32 (v2), and transpose, bytes, vlen-utf8, blosc, gzip, zstd, crc32c and sharding_indexed (v3); vlen-utf8 and fixed-width strings; missing chunks read as the fill value. |
| DuckDB            | `.duckdb`, `.ddb` (and a `.db` with DuckDB's header) — one tab per table and view, read-only, external file access off (a view over other files shows an error in its tab). Optional: vv links libduckdb ≥ 1.5.6 when found at build time; the static release binary does not. |
| Cooler Hi-C       | `.cool`, `.mcool`, `.scool` — tabs summary, chroms, pixels (joined to bin coordinates as `cooler dump --join`, plus `balanced` = count × weight₁ × weight₂ when bins carry a weight) and bins; an `.mcool` has `pixels@<res>` / `bins@<res>` per resolution; a single-cell `.scool` has a cells tab and one pixels tab over every cell (leading `cell` column). Streamed in chunks; `-r` selects the region × region submatrix through the bin index. |
| R data            | `.rds`, `.RData`, `.rda` — data frames, vectors and matrices as tables (factors categorical, `Date` / `POSIXct` date / timestamp, character row names an `index` column); a list column shows each element as text (`1, 2, 3`, `{a: 1, b: [2, 3]}`). Lists, S4 objects (Seurat, SingleCellExperiment) and environments: a structure tab (every element / slot: path, class, type, size, first values) plus a tab per table-like part named by its R path (`@meta.data`, `@assays$RNA@layers$counts`, `$df`). DFrames and GRanges are tables; sparse `Matrix` objects (and dense matrices past 4096 columns) hold every row and column, read a block of rows and the columns shown at a time, and `--matrix long` lists every stored value. |
| UCSC wiggle       | `.wig` (compressed too) — `fixedStep` / `variableStep` sections expanded into bedGraph rows (`Chr`, `[Beg`, `End)`, `value`; 0-based half-open). |
| BLAST / DIAMOND tabular | `.m8`, `.blast6`, `.outfmt6` (compressed too) — `-outfmt 6` output, no header row; the 12 standard columns (`qseqid` … `bitscore`) are named and typed when the first line has that layout; a custom `-outfmt "6 …"` keeps generic names. |
| PLINK             | `.bim`, `.fam`, `.pvar`, `.psam` (plus `.gz` / `.zst` / `.bz2` / `.xz`). `.bim` and `.fam` have no header row and are named with PLINK 2's columns: `CHROM ID CM POS ALT REF` (allele 1 is `ALT`, as plink2 reads it) and `FID IID PAT MAT SEX PHENO1`; a space-separated `.fam` (PLINK 1) is read too. `.pvar` / `.psam` take their `#CHROM` / `#FID` / `#IID` header line, and without one use the `.bim` / `.fam` order. The genotypes of a PLINK 1 `.bed` (recognised by its magic bytes `6c 1b`; a text BED is unaffected) open with the `.bim` and `.fam` of the same name in the columns of a VCF, a `GT` per sample; see [Sample columns](#sample-columns---samples). A PLINK 2 `.pgen` is refused with the command that exports it: `plink2 --pfile NAME --export vcf bgz --out NAME`. |
| Sparse matrices   | `.mtx`, `.mtx.gz` — MatrixMarket coordinate files (Cell Ranger / STARsolo `matrix.mtx.gz`, `scipy.io.mmwrite`, R `Matrix::writeMM`). One row per stored entry: `row`, `col`, `value` (no `value` for a `pattern` matrix), indices 0-based like `scipy.io.mmread`. The footer shows the shape and entry count. Only `coordinate` + `general` symmetry is read; symmetric (one triangle stored) and dense `array` files are refused, and an out-of-range index or an entry count that disagrees with the size line is an error. A 10x Genomics / STARsolo matrix directory (`matrix.mtx(.gz)` + `barcodes.tsv(.gz)` + `features.tsv(.gz)` or v2 `genes.tsv`) opens as `matrix`, `features` and `barcodes` tabs; the matrix entries stream with `feature_id`, `feature_name`, `feature_type` and `barcode` appended, so `vv filtered_feature_bc_matrix/ --filter 'feature_name == "CD74"'` works. A shape that fits neither orientation of the sidecars is an error. |
| Sequence alignments | `.bam`, `.cram`, `.sam`, `.sam.gz`, `.paf` / `.paf.gz`. `--tags` surfaces optional aux tags as typed columns (see [`--tags`](#--tags-list-bam--cram--sam-aux-tags)). |
| Pairwise alignments | `.psl`, `.pslx` (BLAT, UCSC tools; with or without the `psLayout` header) and `.chain` (UCSC, liftOver), compressed too. A chain file has two tabs: `chains` (the fields as in the file, plus the number of blocks and aligned bases) and `blocks` (each ungapped block at its 0-based half-open position on both forward strands). |
| Picard / GATK     | `.interval_list` (compressed too): `chrom start end strand name`, 1-based with both ends included. Metrics files of any name, found by their first line (`## htsjdk.samtools.metrics…`): tabs `metrics` and `histogram`. |
| Flow cytometry    | `.fcs` (FCS 2.0 - 3.2): tabs `events` (a column per parameter, named by `$PnS` or else `$PnN`), `parameters` and `keywords`; further data sets as `events 2`, …. Values as stored: no compensation, gain or logarithmic scale. |
| Variant calls     | `.vcf`, `.vcf.gz`, `.bcf` (with `.csi` / `.tbi` for range queries) |
| Genome annotation | `.gff`, `.gff3`, `.gtf` (plus `.gz` / `.zst` / `.bz2` / `.xz`) |
| Genomic intervals | `.bed`, `.bed.gz`                                           |
| ENCODE peaks / signal | `.narrowPeak`, `.broadPeak`, `.gappedPeak`, `.bedGraph` / `.bg`, `.tagAlign` (plus `.gz` / `.zst` / `.bz2` / `.xz`); BED-family with `signalValue` / `pValue` / `qValue` / `peak` / `value` named columns |
| UCSC big files    | `.bb` / `.bigBed`, `.bw` / `.bigWig` (vendored libBigWig — bigBed's autoSql definition is parsed into typed columns) |
| UCSC 2bit         | `.2bit` (sequence index: `name`, `length`, `n_blocks`, `mask_blocks`) |
| SQLite            | `.sqlite`, `.sqlite3`, `.db`; each table becomes a TUI tab, then each view, whose query runs when its tab is read (its row count shows once it has been read to the end); a view that cannot run is left out with a note; a column takes the type of the values its first 100,000 rows hold (integers → int64, integers and reals → double, any text → string, any blob → binary); a later value that does not fit is an error naming the row |
| Excel             | `.xlsx`, `.xlsm`; each sheet with a value becomes a TUI tab, and the first of them opens. Column types are inferred from the cells via Arrow's CSV reader (int / float / bool / date / time / timestamp / string). A number whose format is a date or time is read as one, in both the 1900 and the 1904 date system (elapsed formats such as `[h]:mm` as hours past 24); other formats (`%`, currency, decimals) are not applied, the stored value is shown. A column stays text when a cell stored as text would change as a number, boolean or time (`007`, `1.10`, `2310009E13`, `TRUE`, `10:30`); text such as `12` or `2024-01-05` is typed. A formula cell has the result stored in the file. Hand-rolled parser: minizip + expat. `.xls` (legacy binary) is not supported. |
| OpenDocument      | `.ods` and flat-XML `.fods`; each sheet becomes a TUI tab. Hand-rolled parser: `content.xml` is inflated with minizip (a `.fods` is that document as a plain file) and SAX-parsed with expat. The cell's typed value attribute (`office:value` / `office:date-value` / `office:boolean-value`) wins over its display text for numeric / date / boolean cells, so locale-formatted thousands separators and currency glyphs don't confuse type inference. Honours `table:number-columns-repeated`. Line breaks and repeated spaces in a cell are kept; comments are left out. Column types follow the same rule as Excel's. |
| AnnData / HDF5    | `.h5ad`, `.h5mu` (MuData: joint obs / var / obsm / obsp / uns, then each modality's tabs as `name:tab`), `.h5`, `.hdf5`, `.loom`, `.h5seurat`, `.fast5`, `.nc` / `.nc4` (NetCDF-4) via libhdf5. AnnData is detected by the root `encoding-type` attribute (or the modern heuristic `/obs` + `/var` + `X` all present). Tab 0 = summary, three columns: `key` (the file's own name for each part — `X`, `obs`, `obsm`, `obsp`, `layers`, `raw.X`, `uns`, …), `value` and `about` (what that part holds, in words: `obsp` is "cell × cell matrices: neighbour graph", `X profile` "value type, how many values are stored, their range; whether they look like raw counts"). Rows: shape and X encoding, X's profile (dtype, stored fraction, maximum, whether the values are whole numbers — raw counts — or not), obs / var sizes, the number of `obsm` / `varm` / `layers` entries with a profile per layer, the `obsp` / `varp` graph names, `raw.X` / `raw.var`, the `uns` entry count. How the matrices are stored is in `--info` (vvg: *Details ▸ File*) under Storage: for `X`, `raw.X` and each `layers[…]`, the encoding and version, stored values per row, bytes on disk against raw size, and for each component — `data`, `indices`, `indptr` — its dtype, chunk length and bytes (or contiguous) and filter pipeline (`shuffle + gzip 5`, `lzf`, …); for a sparse matrix, how many rows one `data` chunk spans and the least a row slice decompresses, marked `(large chunks)` above 64 MiB — all from HDF5 metadata, no array reads); subsequent tabs are `obs`, `var` (the index, then the columns in the data frame's own order), `X`, and each entry under `obsm` / `varm` / `layers` — sortable / filterable through the regular `TableTUI` machinery. Frames, 1-D arrays, dense matrices, CSR and CSC read projected row blocks on demand and allow navigation to every row, with cell / gene labels; a CSC matrix reads each column the view shows once (its stored rows, sorted by row) and keeps up to 256 MiB of them. Matrix views hold every column — a viewer reads only the columns it shows, the table view (`-n`) prints the first 200 (`--select` or `-c` choose others), and `--select` / `--filter` / `--sort` name any gene. The footer and TUI status identify capped scope. CSR still inspects all stored entries of the requested rows, in bounded segments; entries a sparse matrix stores twice add up, as in scipy; projection avoids allocating undisplayed dense columns, not necessarily reading their sparse indices. An export (`--tsv`, `--parquet`, `--describe`, vvg's *Export*, …) of a dense or CSR matrix streams the whole matrix in row blocks of about 4 million cells, with the same labels — Loom and Cell Ranger matrices too, cells × genes; a CSC matrix whose exported columns hold more than 256 MiB of stored values is transposed to CSR first — in memory (about 12 bytes per stored value) up to 2 GiB, above that through a temporary file under `$TMPDIR` (16 bytes per stored value, removed when vv exits) that is read back one band of rows at a time. `--matrix long` shows and exports a matrix tab instead as one row per stored entry (sparse) or non-zero cell (dense) — `obs`, `var`, `value`, or the file's own index names (`CellID` / `Gene` in Loom, `barcode` / `feature` in Cell Ranger, `dim` for an obsm / varm embedding) — with categorical labels; the tab reads `X (long)` and covers the whole matrix, in the viewer too. `uns` becomes a key/value tab (scalars, strings, short arrays; nested dicts flattened to dotted keys). AnnData categoricals (`encoding-type="categorical"` group with `codes` + `categories`, or the pre-0.8 codes + `__categories` layout) become dictionary columns typed by their categories and shown as `category[string]`, `category[bool]`, `category[string, ordered]` …; a bool column (h5py's enum `{FALSE, TRUE}`) is `bool`. So a categorical of strings and a categorical of booleans are told apart in `--schema` — converting the former to bool would make every value True. Generic HDF5 (`.h5`, `.hdf5`, `.loom`) gets a hierarchy table (`path` / `kind` / `shape` / `dtype` / `n_attrs`) plus a tab for every 1-D and 2-D dataset (up to 32 datasets so a chunky file doesn't explode the tab bar; all rows and columns on demand). A compound dataset (records: PyTables / pandas tables, a structured NumPy array, complex numbers) has a column per field, nested ones as `outer.inner`, an array field as a list; opaque, reference and variable-length elements are not read, and their tab is an error. Datasets compressed with gzip or LZF (h5py `compression="lzf"`, HDF5 filter 32000, decoded by vv itself) are read; a dataset that cannot be decoded is reported with the dataset and missing filter named — a scripted export of that tab exits 1 — rather than shown as zeros. Cell Ranger HDF5 (`filtered_feature_bc_matrix.h5`: v3's `/matrix` group or v2's per-genome groups) opens as `summary` (shape, stored entries, counts per `feature_type`, chemistry), `matrix` — stored features × barcodes, shown cells × features, every row and column, labelled by barcode and feature name (a repeated name gets its id appended) — `features` (`id`, `name`, `feature_type`, `genome`, …) and `barcodes`. Loom files (loompy / velocyto / SCope: `/matrix` + `/row_attrs` + `/col_attrs`) open as `summary` (spec version, shape, layers, attributes, graphs), `matrix` and one `layers[…]` tab per layer — stored genes × cells, shown cells × genes, every row and column, labelled by the cell and gene ID attributes (`CellID` / `Gene`, or `obs_names` / `var_names` and other writers' names; a repeated gene name gets its accession appended) — plus `cells` (`col_attrs`) and `genes` (`row_attrs`) tables, where a two-dimensional attribute (an embedding) is a column per dimension, `UMAP.1`, `UMAP.2`. |
| samtools mpileup  | `.pileup`, `.mpileup`, `.pile` (plus `.gz` / `.zst` / `.bz2` / `.xz`). The per-base pileup format that `samtools mpileup` produces — every covered position becomes one row with `chrom`, `pos`, `ref`, then a `depth` / `bases` / `quals` triplet per sample. vv counts tabs on the first row to infer the sample count: single-sample files get unsuffixed names; multi-sample files get `depth_1`, `bases_1`, `quals_1`, `depth_2`, … Bgzipped + tabix-indexed `.mpileup.gz` files support range queries via `-r chrom:start-end` (index with `tabix -s 1 -b 2 -e 2`). Pass `--decode-pileup` to replace the packed `bases` / `quals` columns with typed per-allele counts (`A`, `C`, `G`, `T`, `N`, `del_placeholder`, `ins`, `del`, `fwd`, `rev`, `mean_qual`), so `--filter 'A >= 5 and mean_qual >= 30'` etc. works on the parsed data. |
| BAM/CRAM pileup   | `vv x.bam --pileup` (or `.cram`) walks the alignments through htslib's `bam_plp_auto` engine and emits mpileup-style rows directly — equivalent to `samtools mpileup -B x.bam` (no BAQ). The output schema matches the file-based mpileup reader, so `--decode-pileup` composes naturally. Range queries via `-r chrom:start-end` need a BAM index (`.bai` / `.csi`) or CRAM index (`.crai`); positions emitted are trimmed to the requested span just like `samtools mpileup -r`. `-f ref.fa` (with its `.fai`) fills the `ref` column and prints matching bases as `.` / `,`; without it `ref` is `N` and every base is its letter, upper case on the forward strand. samtools' read and base filters apply with its defaults; change them with `--exclude-flags` / `--require-flags` (`--ff` / `--rf`), `--min-mapq`, `--min-bq`, `--count-orphans` and `--ignore-overlaps`. |
| NumPy             | `.npz` (archive → a summary tab plus one tab per array), `.npy` (a single array). 1-D renders as a column, 2-D as a table, 3-D+ as 2-D slices of the leading axis, stepped with `[` / `]` and chosen with `:slice N` or `--slice N` (0-based), which exports and reports (`--tsv`, `--describe`, `--count`, …) take too; without it they read slice 0 and say so. An array tab reads a block of rows and the columns shown at a time (a `.npy` is memory-mapped); an array wider than 65,536 columns shows its first 65,536 as a preview, which exports refuse. Both byte orders are read. A structured (record) array has a column per field: a sub-array field is a list, a nested record's fields are `p.a`, those of an array of records `q[0].a`, and in a 2-D array each column has its own (`c0.x`, `c0.y`, `c1.x`); a field with no column type of its own (complex, raw bytes) is shown as its bytes. Arrays of Python objects are not read. |
| Apache ORC        | `.orc`; columnar Hadoop/Hive/Spark format. Each ORC stripe is treated as one chunk for lazy loading. Read via Arrow's ORC adapter — Arrow must be built with `-DARROW_ORC=ON` (the default in the Apache Arrow apt repo, Homebrew `apache-arrow`, and the conda-forge wheel). The AlmaLinux 8 static binary currently ships without ORC support; rebuild from source against a system Arrow with ORC for that platform. Timestamps are nanoseconds; a column with times outside what they hold (1677 to 2262) is read in microseconds. |
| Markdown          | `.md`, `.markdown`, `.mdown`, `.mkd` — CommonMark + GFM (tables, strikethrough, task lists, autolinks) via the vendored [md4c](https://github.com/mity/md4c) parser. Renders the prose body as ANSI on stdout — headings get `g_color.header` styling, bold/italic/strike map to SGR codes, links show as `text (url)` (or via OSC 8 hyperlinks on terminals that advertise them), block quotes get a `▌` lead glyph, lists get `•` / `1.` markers. GFM `\|` tables are pulled out of the prose stream and rendered separately through vv's normal table renderer, complete with column-type inference (so a benchmark column of `121.7` / `1240.3` becomes `double`). Local PNG/JPEG/GIF images render inline on kitty / iTerm2 / WezTerm terminals via their respective graphics protocols; remote URLs, SVGs, and other terminals fall back to a `🖼 [alt-text]` stub. On a terminal the document opens in the interactive viewer: the rendered prose as a text tab (scroll, `/` search, `h` / `l` along long lines) and each GFM table as a further tab (Tab / Shift+Tab); there images show their `[alt-text]` stub and links their URL. A pipe, `-n`, `--tsv` / `--csv` / `--md` or `--no-interactive` print as before. |
| Plain text        | `.txt`, `.text`, `.log` (plus `.gz` / `.zst` / `.bz2` / `.xz`) — and **the fallback for any file no other format claims**: if a file's extension matches nothing and its content is no format vv knows (a binary format by its first bytes, a VCF, GFF or SAM by its header line: those open as what they are), the first 8 KiB are sniffed and, if they look like text, the file is shown as text, or as a table when it is clearly tab-separated ([rules](#which-files-count-as-text)) (with a one-line note on stderr saying so, unless the file has no extension at all — a bare `README` should not nag). The extension list is deliberately short: `.py`, `.c`, `.conf`, `.toml`, `.rst` all reach the same reader through the sniff, and claiming them in `--formats` would advertise vv as a code viewer with no highlighting. Modelled internally as one `utf8` column named `line`, which is why `--filter 'line contains "ERROR"'` is grep and `--count` is `wc -l`. |
| Sequences (FASTA) | `.fa`, `.fasta`, `.fna`, `.faa`, `.ffn`, `.frn` (plus `.gz` / `.zst` / `.bz2` / `.xz`) |
| Sequencing reads  | `.fq`, `.fastq` (plus `.gz` / `.zst` / `.bz2` / `.xz`) |
| Delimited text    | `.tsv`, `.csv` (plus `.gz` / `.zst` / `.bz2` / `.xz`); a `.txt` or unknown extension with tab-separated columns too ([rules](#which-files-count-as-text)) |
| JSON / NDJSON     | `.json`, `.ndjson`, `.jsonl`, `.geojson`, `.ipynb`, `.har` (plus `.gz` / `.zst` / `.bz2` / `.xz`, and JSON on stdin, recognised by its content) are documents: on a pipe `vv x.json` prints the document re-indented (`--pretty`) and `--json-paths` prints `path = value` lines — see *JSON documents*. With a table flag (an export, a report, `--filter`, `-n`, `--table`, `--no-tree`) the file is read as records via Arrow's streaming JSON reader. Two shapes are accepted: a top-level array of objects `[{…},{…}]` (pretty-printed or compact), and newline-delimited / concatenated objects (JSON Lines). The array form is unwrapped into records by a small stream filter — it drops the enclosing `[` `]` and turns the commas between elements into newlines, tracking string and nesting state so structural characters inside a value are left alone — before Arrow parses it; NDJSON passes straight through. Records need not share a schema: `unexpected_field_behavior = InferType` means Arrow infers the union of all fields and fills the gaps with nulls. An export or a report of a local file, and the viewers for a file up to 1 GiB, take the fields and their types from every record; otherwise (`-n`, standard input, a URL) they come from the first 16 MiB, and a later record that does not fit them is an error. Nested objects become `struct` columns and nested arrays become `list` columns, rendered by the same cell formatters as Parquet. Streaming and forward-only, so a file larger than memory still previews. An empty array, an array of scalars, or a field whose type changes between rows is not tabular and errors with a pointer to `--text`, which shows the raw JSON source instead. |
| Stdin             | `vv -` reads text from stdin as it streams in (auto-decompresses gzip / zstd / bzip2 / xz); a binary format (Parquet, Arrow, BAM, BCF, HDF5, SQLite, xlsx, …) is copied to a temporary file first. Process substitution (`vv <(zcat x.parquet.gz)`) works the same way. A CSV / TSV is read as the file would be: a missing header, R's row names and `007` are recognised. `--tags` reads a SAM or BAM from stdin |

A file with an unknown extension is identified by its content: a binary format
by its first bytes, a text format by its header or first lines. What is left is
a table when it is clearly tab-separated, else text ([rules](#which-files-count-as-text)).

Every tab of these files — matrices, frames, Loom `cells` / `genes`, Cell Ranger
`features` / `barcodes` — holds every row and column, read in blocks on demand.

# Output modes

Pick one. Default is **interactive TUI** when stdout is a terminal and
`-n` was not given; **ASCII table** otherwise; or a delimited / JSON /
Parquet writer when its flag is set.

## ASCII table (`--no-interactive`)

```sh
$ vv --no-interactive tests/data/tiny.parquet
╭───┬──────┬───────┬───────┬───────┬──────────────────╮
│   │ Chr  │ Start │ End   │ Score │ Tags             │
├───┼──────┼───────┼───────┼───────┼──────────────────┤
│ 0 │ chr1 │   100 │   200 │     0 │ [promoter]       │
│ 1 │ chr1 │ 1_100 │ 1_200 │  0.05 │ [enhancer, open] │
...
```

Integer columns get `_` digit grouping (PEP 515). Numbers right-align;
lists / fixed-size lists / maps render Python-style as
`[v1, v2, …]`, `(v1, v2, …)`, `{key: value, …}`. The first element of
a collection is always preserved when truncation kicks in
(`[0.0904, …]`, not `[0.0…`).

### ASCII frame (`--box ascii`)

```sh
$ vv --no-interactive --box ascii tests/data/tiny.parquet
+---+------+-------+-------+-------+------------------+
|   | Chr  | Start | End   | Score | Tags             |
+---+------+-------+-------+-------+------------------+
| 0 | chr1 |   100 |   200 |     0 | [promoter]       |
| 1 | chr1 | 1_100 | 1_200 |  0.05 | [enhancer, open] |
+---+------+-------+-------+-------+------------------+
```

`--box unicode` (the default) uses the rounded box-drawing characters
above; `--box ascii` draws the frame with `+` `-` `|` and uses `...` (not
`…`) as the truncation marker, so the whole table is plain 7-bit ASCII.
Reach for it when the box-drawing bytes would turn to mojibake or misalign:
a terminal in the **`C` / `POSIX` locale**, an ASCII-only pipe, or a paste
into an email or ticket without the font.

With no `--box` given, vv reads `LC_ALL` / `LC_CTYPE` / `LANG` and defaults
to the ASCII frame when the locale is **not** a UTF-8 one — so `LC_ALL=C vv
data.parquet` already draws a clean table instead of a garbled one, with no
flag needed. `--box` affects only the non-interactive table; the ncurses
viewer always uses the Unicode frame (it runs in an interactive terminal,
which handles UTF-8).

## Transposed preview (`vh`, or `--vertical`)

```sh
$ vh tests/data/tiny.lociss
╭─────────────┬─────────────────────────────────┬───
│ field       │ #0                              │ #1
├─────────────┼─────────────────────────────────┼───
│ Chromosome  │                            chr1 │  c
│ Start       │                             100 │  5
│ End         │                             200 │  8
│ Name        │                          peak_0 │  p
│ Score       │                             0.5 │  0
╰─────────────┴─────────────────────────────────┴───
```

Each input field is a row; each record becomes a column. Useful for
files with many columns. Hidden-by-default columns (e.g. LociSSD's
`MaxEndSoFar`) are still hidden in this view.

## Interactive TUI

```sh
$ vv tests/data/tiny.lociss        # default when stdout is a terminal
```

| Key            | Action                                                  |
|----------------|---------------------------------------------------------|
| `h j k l` / ←↓↑→ | move the cell cursor (the viewport follows it)      |
| `Space` / `PgDn` / `b` / `PgUp` | scroll one page                       |
| `g` / `G`      | top / bottom of file                                    |
| Ctrl-D / Ctrl-U | half a page down / up                                  |
| *count* + move | `12j`, `5l`, `3` Space repeat the move; `100G` goes to the row numbered 100 |
| *N* `%`        | go to N percent of the rows (`50%`: half way)           |
| `Enter`        | open the detail pane for the cursor's row; in it, `J` / `K` step to the next / previous row |
| `/` / `?`      | search forward / backward (case-insensitive ECMAScript regex with literal fallback); on a matrix tab, gene (column) names, then row labels |
| `n` / `N`      | next / previous match (direction-aware)                 |
| `*`            | search the cursor's value as a whole cell (for an INFO key, its `KEY=VALUE` item) |
| `,` / `.`      | narrow / widen the column under the cursor              |
| `z` / `Z`      | freeze the first column / the columns through the cursor (again: unfreeze) |
| `<` / `>`      | move the cursor's column left / right (`Y` and `:w` keep the new order) |
| `S`            | per-column stats popup (count, nulls, min, max, mean, histogram / distinct) |
| `F`            | value counts of the cursor's column over the filtered rows; Enter filters to the value |
| editing in `/ ? & :` | ←/→ (Ctrl-B/F), Home/End (Ctrl-A/E), Backspace, Delete (Ctrl-D), Ctrl-U / Ctrl-K (to start / end), Ctrl-W (word); UTF-8 text; ↑ / ↓ recall the lines entered in that bar this session |
| `s`            | sort by the cursor's column (toggle asc / desc)         |
| `u`            | undo / clear the active sort                            |
| `&`            | live filter: hide non-matching rows (empty input clears)|
| `c`            | open the show/hide columns picker                       |
| `w`            | wrap cells wider than their column onto up to 8 lines (a list / map at its elements, text at spaces); a row is as tall as its tallest cell. `w` again: one line a row |
| `H` / `F1`     | help overlay with every keybinding                      |
| mouse wheel    | scroll three rows (in the detail pane: three lines)     |
| mouse click    | column header → sort by it; cell → put the cursor on it |
| mouse 2-click  | data row → open detail pane (same as `Enter`)           |
| Shift + drag   | select text for the OS clipboard (terminal-side)        |
| `:`            | command line — `:N` (the row numbered N), `:q` (quit), `:theme NAME`, `:w FILE` (write the view — filter, sort, shown columns — in the format of FILE's extension; `:w!` replaces an existing file), `:region R` (read the file again for region R, in UCSC coordinates, or NCBI ones after `--coords NCBI`; `:region` alone: the whole file) |
| `Y`            | copy the `vv` command that reproduces the view (file, tab, region, filter, sort, shown columns) |
| `m` *letter* / `'` *letter* | mark the cursor's row and column / jump back to it, per tab (marks follow their row through a sort or filter); `''` returns to where the last jump came from |
| Tab / Shift+Tab| next / previous file tab (when multiple files are opened) |
| `t`            | on a JSON file's tab: its tree view (`t` there on the document comes back) |
| `q`            | quit (Esc clears search / filter / closes overlays)     |

All visible matches are highlighted; the n/N target gets reverse video.

When the columns do not all fit, the first one that does not is drawn cut
at the right edge, its header and cells ending in `…`; moving the cursor
onto it scrolls it into view. With fewer than three cells left, a `›` at
the end of the header row marks the columns further right. The status
bar's `Col 1-5/15` counts the columns shown whole.

**`S` (stats popup).** Computes count, null count, min, max, mean (numeric
columns), and distinct-value count (strings, capped at 16) for the active
column. A numeric column also gets a histogram row: 32 equal-width bins
from min to max, one block glyph (`▁`…`█`) per bin scaled to the fullest,
with the range under it (counted over a uniform sample of 1 Mi values on
a longer column). Triggers a full-file scan with a progress line in the status bar.
Any key dismisses the overlay. The active column is the one under the cell
cursor — the same column that `,` and `.` resize.

**`s` (sort).** Builds an in-memory permutation of the source rows ordered
by the active column. Numeric types sort by raw value, others by string
comparison; nulls go last regardless of direction. Pressing `s` again on
the same column toggles ascending / descending; pressing `s` on a
different column re-sorts ascending. `u` clears the sort. Search (`/`)
continues to work — it follows the sorted display order.

**`c` (column picker).** Opens an overlay listing every column with a
checkbox; `j` / `k` move the cursor, `Space` / `Enter` toggle the column,
`Esc` / `q` / `c` closes the overlay. Hidden columns are dropped from the
table layout; the status bar shows a `hidden:N` indicator. At least one
column always stays visible.

**`&` (live filter).** Opens a `&<expression>` input bar at the bottom
of the screen. The grammar is the same as the `--filter` CLI flag —
`<col> <op> <value>` joined with `AND` / `OR`, `NOT`, parentheses, text
quoted with `'` or `"`. Examples:

```
& Score > 0.5
& Chromosome == "chr1" AND Start > 1000000
```

Hit `Enter` to commit. Rows not matching the predicate are hidden
from the display — the status bar shows `filter:<expr>  N/M` (rows
kept / total). Committing an empty input clears the filter; `Esc` in
normal mode also clears an active filter (before quitting).

Live filter composes with sort: build a filter, then press `s` on a
column to sort the visible rows. The combined view is rebuilt in
one pass through the file. Search (`/`) follows the filtered view.

## Plain text (`.txt`, `.log`, and the sniffed fallback)

`vv server.log` opens the file in the TUI as a document, not as a table:

```
  1 2026-07-25 09:14:02 INFO  starting run, 4 threads
  2 2026-07-25 09:14:03 WARN  index older than data, rebuilding
  3 2026-07-25 09:14:19 ERROR chr7:1_240_000 out of range
 Line 1-3/3  [h/l]:←→scroll  [0]:home  [j/k]:lines  /:search  &:filter  …
```

There is no column header and no truncation: a long line is **chopped** at the
screen edge and `h` / `l` scroll sideways by half a screen (`0` returns to
column 0). That is `less -SN`. Wrapping is deliberately not offered — the whole
TUI is built on one screen row per data row, and the line-number gutter, the
scroll clamping and the status bar's row range all depend on it.

Everything else the TUI does still works, because a text file is modelled
internally as a table of exactly one `utf8` column named `line`:

| | |
|---|---|
| `/pattern` | search, `n` / `N` to step |
| `&line contains "ERROR"` | live filter — grep, with the row numbers kept |
| `Tab` | next file, when several are open (the tab bar hides for one file) |
| `y`, `Enter`, `T`, `:` | copy the line, detail pane, theme, command line |

`s` (sort), `S` (stats), `c` (column picker) and `z` (freeze) say so on the
status bar rather than doing nothing — there is only one column.

### In a pipe it is written back verbatim

```console
$ vv server.log > copy && cmp server.log copy && echo identical
identical
```

No index gutter, no box, no schema block, no ANSI. Line endings, a missing
final newline and CRLF all survive. On **screen** the line is sanitised
instead: SGR colour is honoured, so a coloured log looks like one, but every
other escape sequence (cursor moves, OSC window-title sets) is dropped whole
— neither executed nor shown as literal `]0;…` garbage.

### Which files count as text

1. `.log` — plus `.gz`, `.zst`, `.bz2` or `.xz` on it — and anything with
   `--text`.
2. `.txt` and `.text`, unless they hold a table: see below.
3. Otherwise, whatever the extension and magic bytes say (a `.tsv` of prose is
   still a table; a `foo.dat` starting with `PAR1` is still Parquet).
4. Otherwise the first 8 KiB are sniffed. Text is shown, with a note on stderr
   when the file had an unrecognised extension — `results.dat` used to be an
   error telling you to rename it, so it should not silently become a text
   dump. Extension-less files (`README`, `Makefile`) get no note.

**Tab-separated tables.** A `.txt` file, or one whose extension vv does not
know, opens as a table when its content is one: every line of the first 256 KiB
has the same number of tabs, over two lines or more, after any leading `#`
lines (R's header, one column shorter, counts too). A note on stderr says so;
`--text` shows the lines instead, as does **As text** in vvg. A file with a
VCF, GFF or SAM header is read as that format. Other separators need `-d`:
`vv -d ';' export.txt`. Whether the first row is a header is decided from the
rows below it; `--header on` / `--header off` says so instead (without one the
columns are named `f0`, `f1`, …).

```console
$ vv kraken.report
vv: kraken.report: tab-separated columns, read as a table (--text shows it as text)
```

Compression is detected by magic rather than by suffix, so `syslog.1.gz` works
as well as `notes.txt.gz`, and `dump.xz` as well as `notes.txt.xz`. Every text
reader — plain text, the delimited and genomics text formats (VCF, GFF/GTF, BED
and the peak family, TSV/CSV, mpileup, PAF, MatrixMarket, ...), FASTA/FASTQ and
JSON — accepts gzip / bgzip, zstandard (`.zst`), bzip2 (`.bz2`) and xz (`.xz`),
including several concatenated streams (`pbzip2`, `pixz`, `cat a.xz b.xz`).
Range queries (`-r`) still require a bgzipped + tabix-indexed file.

**Binary is refused**, deliberately unlike `less`:

```console
$ vv /bin/ls
vv: /bin/ls: binary file, not shown. vv views text and the formats
listed by `vv --formats`; it has no hex view.
$ echo $?
1
```

stdout stays empty — a partial dump of control bytes can leave a terminal
unusable. The same rule applies to `cat foo.bin | vv -`. A UTF-16 CSV / TSV
with a byte-order mark is read as a table, and so is one whose lines end in a
lone CR (old Mac exports); other UTF-16/32 text gets its own
message naming `iconv` rather than the generic one, because a NUL-heavy
Windows export is not what "binary file" means to the person who exported it.

### Flags

`-n N` (`0` = all), `--tail N`, `--count` (= `wc -l`), `--filter`,
`--list-columns` and `-r` (which warns, per `--region`'s usual rule) all work.
The column-shaped flags — `--schema`, `--describe`, `--stats`, `--value-counts`,
`--sample`, `--select`, `--tsv`/`--csv`, `--json`, `--parquet`, `--arrow`,
`--heatmap`, `--tab`, `--expand` — exit 1 with a message, rather than
answering a question that has no meaning over one column of prose.

`--text` forces text mode whatever the extension says: `vv --text notes.md`
shows the markdown source, `vv --text data.csv` shows the raw lines. The
content is still sniffed, so `vv --text foo.bam` is refused.

## Delimited output (`--tsv`, `--csv`, `--delimiter`)

```sh
$ vv --tsv --no-header tests/data/tiny.bed.gz
chr1	100	200	peak_0	0
chr1	1100	1200	peak_1	0.05
...
```

* `--tsv` and `--csv` use RFC 4180 quoting.
* `--delimiter <char>` lets you pick any single character.
* `--no-header` omits the header row.
* In delimited mode `-n` defaults to all rows, `-c` still applies.
* For Parquet input, `--tsv -n 100` uses a fast-path single-row-group
  decode — multi-GB files preview in milliseconds.

## JSON / NDJSON (`--json`, `--ndjson`)

```sh
$ vv --ndjson --select Chromosome,Start tests/data/tiny.lociss
{"Chromosome": "chr1", "Start": 100}
{"Chromosome": "chr1", "Start": 500}
{"Chromosome": "chr1", "Start": 1000}
{"Chromosome": "chr2", "Start": 200}
{"Chromosome": "chr2", "Start": 1500}
```

* `--json` writes one big JSON array of row objects.
* `--ndjson` writes one JSON object per line (JSON Lines), the
  pipe-friendly form. Combine with `jq`:

```sh
vv --ndjson reads.fastq.gz | jq 'select(.seq | length > 50)'
```

* Scalar Arrow types emit as proper JSON; a list becomes a JSON
  array, a struct or a map a JSON object.

## Markdown output (`--md`, `--markdown`)

```sh
$ vv --md -n 3 tests/data/tiny.lociss
| Chromosome | Start | End | Name | Score | MaxEndSoFar |
| --- | --- | --- | --- | --- | --- |
| chr1 | 100 | 200 | peak_0 | 0.5 | 200 |
| chr1 | 500 | 800 | peak_1 | 0.7 | 800 |
| chr1 | 1_000 | 1_200 | peak_2 | 0.2 | 1_200 |
```

* GitHub-flavored table for pasting into issues, READMEs, and
  reports. Renders natively on GitHub / GitLab / most static-site
  generators.
* Pipes inside cells are backslash-escaped (`\|`), as are the characters
  Markdown would read as formatting (`*`, backticks, backslashes, `_` at the
  edge of a word, the `<` of `<DEL>`); newlines become `<br>`.
* Honours `--select`, `--filter`, `-n`, `--no-header`, `-r`,
  `--sample`. Numbers keep their `_` thousands separators for
  human readability — switch to `--tsv` for machine-consumable
  output without grouping.

## Parquet output (`--parquet`, `--compression`)

```sh
$ vv --parquet peaks.parquet --compression zstd tests/data/tiny.bed
[20 rows → peaks.parquet, zstd]
```

* Converts any supported input into a Parquet file.
* Streams chunk-by-chunk; multi-GB conversions don't need to fit in RAM.
* Small chunks of the input are gathered into row groups of up to 1,048,576
  rows or 128 MB in memory; a larger chunk (a row group of a Parquet input) is
  a row group of its own.
* `--compression {zstd, snappy, gzip, lz4, none}`, default `zstd`.
* Honours `--select` (column subset) and `--filter` (row predicate).
* The file is written as `<file>.part` and renamed once the whole input was
  read. A read that fails part-way (a malformed row, a value a column's type
  cannot hold) leaves no file, keeps an existing one as it was, and exits 1.
  The same holds for `--arrow`. Naming the input file as the output is
  refused.
* The file carries what made it as key-value metadata: `vv.version`,
  `vv.source` (the input's file name) and `vv.source_bytes`, and when given
  `vv.tab`, `vv.region`, `vv.filter`, `vv.select`, `vv.sort` and `vv.types`
  (`--info` lists them). `--no-provenance` leaves them out — for files
  that must be byte-identical across runs or must not name their source.
  The same holds for `--arrow`, for the viewer's `:w` and for vvg's
  Export, which record the view's filter, sort and shown columns.
* `vv.source_header` carries the input's own record of where it came from,
  one line per header line: a BAM / CRAM / SAM's `@PG` lines; a VCF / BCF's
  `##` lines other than the `INFO`, `FORMAT`, `FILTER`, `ALT`, `contig`,
  `fileformat`, `SAMPLE`, `PEDIGREE` and `META` definitions (`##source`,
  `##reference`, `##bcftools_viewCommand`, `##GATKCommandLine`); a GFF /
  GTF's `#!` and `##` pragmas other than `##gff-version` and
  `##sequence-region`. Converting a file vv wrote passes its
  `vv.source_header` on. The value is cut at 64 KiB.
* `--parquet -` writes to stdout, only once the whole input was read. Parquet's footer-at-end requires
  seekable writes, so the data is spooled to a temp file under
  `/tmp` first and then streamed out — the result is
  bit-identical to writing to a file path:
  ```sh
  vv --parquet - --filter 'Score > 0.5' big.lociss | duckdb -c "..."
  ```

# Column projection (`--select`)

Pick specific columns by name. Comma-separated:

```sh
$ vv --no-interactive --select Chromosome,Start,Score tests/data/tiny.lociss
╭───┬────────────┬───────┬───────╮
│   │ Chromosome │ Start │ Score │
├───┼────────────┼───────┼───────┤
│ 0 │ chr1       │   100 │   0.5 │
...
```

Beyond plain names, each comma-separated term can be a pattern:

| Term | Meaning |
|---|---|
| `Chromosome` | an exact column name — **always wins** over pattern interpretation, so a column literally called `2-4` or `log2-ratio` stays addressable |
| `chr*`, `?_pct` | a glob (`fnmatch(3)`; `*` and `?`, case-sensitive) |
| `2-4`, `5-` | a 1-based inclusive index range (`5-` runs to the last column) |
| `@numeric` | a type class: `@numeric`, `@string`, `@list`, `@bool`, `@temporal` |
| `!TERM` | exclusion — remove everything `TERM` matches |

```sh
# every column except the percentage ones, numeric columns only, reordered
$ vv --tsv --select '*,!*_pct'   data.parquet
$ vv --tsv --select '@numeric'   data.parquet
$ vv --tsv --select 'End,Start'  data.parquet     # output follows spec order
```

Quote patterns — otherwise the shell expands `*` against your filenames
before vv sees it.

* Output follows the order given, so `--select` doubles as a reorder.
  Duplicates collapse to their first occurrence.
* Unknown names produce a clear error, with a did-you-mean suggestion. A
  **pattern that matches nothing** is also an error, reported separately:
  a silently-empty `!pct_*` typo would otherwise quietly drop data from a
  conversion.
* In display modes (table, vh, TUI) the format's hidden columns
  (e.g. LociSSD's `MaxEndSoFar`) stay hidden — and a bare `!exclusion`
  starts from that same visible set.
* In export modes (`--tsv` / `--csv` / `--json` / `--parquet`) the
  user's explicit list is honoured exactly — conversions round-trip
  the user's choice, and a bare `!exclusion` starts from **all** fields,
  so `--select '!Chromosome' --parquet out.parquet` keeps `MaxEndSoFar`.
* Numeric count form `-c 5` (first 5 columns) still works; it clamps the
  default column set and does not clip an explicit `--select`.

# Row filtering (`--filter`)

Value-predicate filter. Grammar:

```
<column> <op> <value>    joined by AND / OR, negated by NOT, grouped by ( )
<column> <op> <column>
```

```sh
$ vv variants.vcf --filter 'QUAL > 30 and (FILTER == "PASS" or FILTER is null)'
$ vv genes.csv    --filter 'not (type in ("exon", "CDS") or name startswith "ENS")'
$ vv calls.csv    --filter 'end > start and `ref count` >= alt_count'
```

| Operator | Meaning |
|---|---|
| `==` `!=` `<` `<=` `>` `>=` | compare (numeric or lexicographic) |
| `~` `!~` | ECMAScript regex, **unanchored** — use `^` / `$` to anchor |
| `contains` `startswith` `endswith` | substring tests |
| `in (a, b, c)`, `not in (…)` | set membership; numeric columns compare numerically |
| `in @ids.txt`, `not in @…` | members read from a file: one per line, first tab field; compressed files too |
| `is null`, `is not null` | the column's actual nulls |
| `has`, `lacks` | bit flags by name or number: `FLAG lacks UNMAP,SECONDARY,DUP` (samtools `-F 0x504`), `FLAG has PAIRED,READ1`, `FLAG lacks 0x904` |

* Literals: integer, float, single- or double-quoted string; `true` /
  `false` against a boolean column; a date or time against a date /
  timestamp column (`day >= 2024-01-01`, `ts < "2024-06-15 12:30:00Z"`, a
  zone offset converted to UTC; quotes are needed only around a space).
* Integers compare exactly, over the whole int64 and uint64 range and
  against a fraction (`n > 5.5`).
* A literal compares in the column's kind. Against a text column a bare
  number is the text written: `CHROM == 1` matches the cell `1`; an
  ordering compares text and needs quotes (`CHROM > "1"`). Against a number
  column a quoted number is the number (`POS == "100"`), and other quoted
  text is an error.
* `NOT` binds closest, then `AND`, then `OR`. A null cell matches neither a
  condition nor its `NOT`: `not Score > 0.5` leaves out the rows without a
  score, as `Score <= 0.5` does.
* Several `--filter` options must all hold.
* `== != < <= > >=` also take another column: a bare word that is no value of
  the first column but names one, or a name in backticks. Both must hold
  numbers, both text, both dates / timestamps, … (integers, decimals and
  floats compare by value, dates and timestamps across units).
* A test of a **list** column holds when any of its values matches, as in
  bcftools: `AF > 0.05` on `[0.01, 0.2]`, `AD == 0`. So `AC != 1` means "some
  value differs from 1", and `not AC == 1` "no value is 1". A list without a
  value (null, empty, only nulls) matches neither.
* A column name with spaces or operator characters goes in backticks:
  `` `Sample ID` == "S1" ``, `` `End)` > 100 ``.
* `AND` / `OR` case-insensitive. One with no condition after it is an error.
* A test the column's type has no answer for is an error, not an empty
  result: `~`, `contains`, `startswith` and `endswith` on a column that is
  not text, anything but `is null` on a struct, a map or a list of those, a value that is
  not wholly a number (`1.5abc`, `0x10`) or a date, and such a member of
  `in (…)`. In `in @file` such lines are skipped (a header line, say) unless
  no line fits the column.
* The word operators are operators only in *operator position*, so a
  column genuinely named `in`, `is` or `contains` stays filterable:
  `--filter 'is contains "x"'` works.
* A malformed regex is a parse error, not a silently-empty result — in a
  CLI a silent degrade is worse than a hard failure.
* `is null` selects exactly the rows `--describe` reports as null for that
  column; nothing else in vv could select them before.

```sh
$ vv variants.vcf --filter 'FILTER is null OR Gene ~ "^BRCA"'
$ vv peaks.bed    --filter 'Chr in (chr1, chrX) AND Score > 100'
$ vv obs.parquet  --filter 'cell_type contains "T "'
```

```sh
$ vv --tsv --no-header --filter 'Score > 0.4' tests/data/tiny.lociss
chr1	100	200	peak_0	0.5	200
chr1	500	800	peak_1	0.7	800
chr2	200	400	peak_3	0.9	400

$ vv --tsv --no-header \
      --filter 'Chromosome == "chr1" AND Score > 0.4' \
      tests/data/tiny.lociss
chr1	100	200	peak_0	0.5	200
chr1	500	800	peak_1	0.7	800
```

Filter is evaluated per row in C++ after the source's own pruning
(tabix iterator / LociSSD row-group stats / BCF iterator), so
combining with `-r` is fine and fast.

On Parquet (and a directory of Parquet files) a row group whose column
statistics show that no row can match is not read at all: `start >
248000000` on a 62-row-group GENCODE file reads one group. That takes `==`,
`<`, `<=`, `>`, `>=`, `in (…)`, `is null` and `is not null` on plain
number, text, date and timestamp columns, and a partition column of a
directory; `!=`, `not in`, regular expressions and text tests always read.
The result is the same as reading every row group, except that a corrupt
row group the statistics rule out is not read, so its error is not seen.
A row group that is read has its filter columns decoded first and the other
columns only when some row matches, so `gene_name == "BRCA1"` decodes the
gene names of every group but the 27 other columns of one.
`VV_NO_PUSHDOWN=1` reads every row group whole.

# Malformed rows (`--on-bad-row`, `--bad-rows`)

A text table row with another number of fields than the header (or, with
no header, the first row) — a line cut short in a GTF, an extra comma in a
CSV — is handled by `--on-bad-row`:

| Policy | The row | Exit |
|---|---|---|
| `stop` (scripted runs) | ends the run, with its line in the file | 1 |
| `skip` (the TUI and `vvg`) | left out | 0 |
| `null` | short: padded with empty fields (null); long: cut | 0 |

```
$ vv --tsv genes.gtf
vv: genes.gtf: Invalid: line 1500000: CSV parse error: Expected 9 columns, got 3: chr14	HAVANA	exon
$ vv --on-bad-row skip --bad-rows bad.txt --count genes.gtf
2223366
$ cat bad.txt
1500000	chr14	HAVANA	exon
```

`--bad-rows FILE` (with `skip` or `null`) lists each such row as
`line<TAB>text`. Line numbers count every line of the file, preamble
included. A quoted delimiter in a CSV field is part of the field. SAM, PAF,
GFF / GTF and a VCF read without its samples accept more fields than their
columns (optional fields, a FASTA section). The table view's footer and
`vvg`'s status bar say how many rows were skipped and the first one's line.

A value its column's type cannot hold (a word in an integer column after the
first 16 MiB, which the types come from) is not a malformed row: it stops the
run under every policy, with its line; `--types` (below) sets that column's
type. A `-r` region query reads records, not file lines: its rows are not
checked.

# Column types (`--types`)

A CSV / TSV column's type is inferred from the first 16 MiB of the file. A
column that changes kind later — chromosomes `1` … `22` and then `X` in a file
sorted by chromosome, whole numbers and then `0.5` — fails the read at that
line. `--types` gives the type instead:

```
$ vv --tsv gwas.tsv.gz
vv: gwas.tsv.gz: Invalid: line 1320002: column 'CHR' holds 'X', which is not int64; the column types come from the first 16 MiB, and --types CHR:string reads it
$ vv --types CHR:string --value-counts CHR gwas.tsv.gz
```

* `COL:TYPE`, comma-separated or repeated; `TYPE` is `string`, `int` or
  `float`. `*` stands for every column not named: `--types '*:string'` reads
  everything as text.
* Names are the header's (`f0`, `f1`, … for a file without one; `index` for
  R's unnamed row-names column). A name the file lacks is an error.
* Without `--types`, integers keep their digits: a column with a value like
  `007` in the first 16 MiB is text, one with values from 2^63 to 2^64 - 1 is
  `uint64`, and one with longer integers is text.
* The given type wins over vv's own choices, such as keeping `007` as text.
* Plain CSV / TSV only (also `-d` and standard input); BED, VCF, GFF, SAM and
  the other text formats have fixed columns, and `--types` on them is an
  error. Their chromosome and name columns are always text, whatever the
  first 16 MiB hold: BED `Chr`, VCF `CHROM`, GFF `seqname`, SAM `QNAME` /
  `RNAME` / `RNEXT` (and `CIGAR`, `SEQ`, `QUAL`), PAF `qname` / `tname`,
  mpileup `chrom` and bases / qualities, and the chromosome columns of BEDPE,
  4DN pairs and mutation MAF files.

The scores that BED, narrowPeak, broadPeak, gappedPeak, bedGraph and GFF define
as reals are read as reals in a file larger than 16 MiB, whole numbers so far or
not; a `.` there is missing.

Text is UTF-8. Bytes that are not are read as Windows-1252, of which Latin-1 is
part, with a note on stderr; characters stored as valid UTF-8 stay as they are.

A run that writes its result only at the end — `--parquet`, `--arrow`,
`--count`, `--sort`, `--describe`, `--value-counts`, `--distinct`,
`--sample`, `--tail` — reads a local file again with the column widened (a
whole-number column to `float` for a number, else to `string`), up to four
times, and says so:

```
$ vv --parquet gwas.parquet gwas.tsv.gz
vv: gwas.tsv.gz: line 1320002: column 'CHR' holds 'X'; reading it again with --types CHR:string
[1320010 rows → gwas.parquet, zstd]
```

Output that streams (`--tsv`, `--json`, the table) has written rows by then,
and standard input cannot be read twice: those stop with the error, which
names the `--types` to add.

# Range queries (`-r`, `--regions-file`, `--slop`)

```sh
$ vv -r chr1:78-99 file.lociss
```

Supported sources:

* **BAM / CRAM**: requires an index (`.bai` / `.csi` / `.crai`) from
  `samtools index`. vv uses htslib's multi-region iterator, so several
  comma-separated windows are walked in one pass. CRAM decoding needs
  the reference the file was written against: the path its header records,
  or `-f ref.fa`, or a `reference =` FASTA of the config file whose contigs
  match the CRAM's (names and lengths; see [the config file](#user-config-file-configvvconfig)), or
  htslib's `$REF_PATH` / `$REF_CACHE`. Without one vv says which reference
  the file recorded;
* **tabix-indexed text**: `.vcf.gz`, `.bed.gz`, `.gff.gz`, `.tsv.gz`
  (requires a `.tbi`);
* **unindexed text** — BED and its peak / signal variants, VCF, GFF / GTF,
  SAM, PAF, PSL, chain, Picard interval lists and mpileup, plain or gzipped:
  the whole file is read and each
  line kept when it overlaps a window by tabix's rules (VCF spans `POS` plus
  the `REF` length or `INFO` `END=`, SAM `POS` plus the `CIGAR`'s reference
  length, PAF, PSL and chain the target span). stderr notes `no tabix index; -r reads the
  whole file`. A CSV / TSV names its coordinate columns only in its header,
  so it still needs a tabix index (or use `--filter`);
* **PLINK 1 `.bed`**: the `.bim` is read whole, the genotypes of the variants in
  the window from their place in the file;
* **BCF**: requires `.csi` / `.tbi` from `bcftools index`;
* **LociSSD Parquet** (`.lociss`, formats 2, 3 and 5): pruning uses the
  embedded manifest to locate each chromosome's row range, then Parquet's
  column statistics on `Start` and `End` (and a format-2 file's
  `MaxEndSoFar`) to skip row groups outside the window, then a per-row
  predicate on the rows left.
* **Plain Parquet** with chrom/start/end columns: auto-detected by
  name (see `--region-cols` below). Pruning uses Parquet's
  ByteArray statistics on chrom and Int statistics on Start/End;
  per-row filtering inside surviving row groups handles unsorted
  files correctly too. No `MaxEndSoFar` is needed.
* Both also use the Parquet **page index** when the file has one (LociSSD
  format 3 requires it; pyarrow writes it with `write_page_index=True`):
  pages whose `Start` minimum or `End` maximum puts them outside the
  window are dropped, and a window that fits in a few pages is decoded
  from those pages instead of its whole row group (flat columns; a list
  or struct column in the output reads the row group).
* **bigBed / bigWig** (`.bb`, `.bigBed`, `.bw`, `.bigWig`): native
  block-level overlap queries via the vendored libBigWig — no
  external index needed.
* **FASTA** with a `.fai` index (`samtools faidx ref.fa`; a bgzipped
  `.fa.gz` also needs its `.gzi`): one row per window — `name`,
  `start`, `end` (0-based half-open), `length`, `seq` — the bases
  `samtools faidx` prints for the same window. `-r chr1` is the whole
  sequence; a window past the end is truncated with a note on stderr.
  vv never writes the index itself; a plain-gzip FASTA cannot be
  indexed (use `bgzip`).

  ```sh
  $ vv -r chr17:7687490-7687540 --tsv hg38.fa
  name	start	end	length	seq
  chr17	7687490	7687540	50	AAGCTCAAAACTTTTAGCGCCAGTCTTGAGCACATGGGAGGGGAAAACCC
  ```

Plain `.parquet` with chrom/start/end columns works without a LociSSD
manifest; see `--region-cols` below if the auto-detection misses
your column names.

Coordinate convention: **UCSC** by default — 0-based, half-open intervals
(the convention introduced by Jim Kent's UCSC Genome Browser source tree
in 2000 and used by BED, bigBed, bigWig, BAM, and LociSSD). For
samtools / tabix / VCF / GFF style 1-based inclusive coordinates, pass
`--coords NCBI`. See [Coordinate convention](#coordinate-convention---coords).

An index that is not beside its BAM, CRAM or BCF file (one built elsewhere
because the file's directory is read-only) is given with `--index FILE`:

```sh
samtools index -o ~/idx/sample.crai /data/ro/sample.cram
vv -r chr1:1000000-1001000 --index ~/idx/sample.crai /data/ro/sample.cram
```

## Column names (`--region-cols`)

For plain Parquet, `vv` auto-detects the chrom / start / end columns
from the following priority list:

| Role  | Names tried (first match wins)                              |
|-------|-------------------------------------------------------------|
| chrom | `Chromosome`, `chromosome`, `Chrom`, `chrom`, `Chr`, `chr`, `CHROM`, `#CHROM`, `seqname`, `seqid`, `contig` |
| start | `Start`, `start`, `chromStart`, `POS`, `pos`, `Position`, `position`, `txStart`, `begin`, `Begin` |
| end   | `End`, `end`, `chromEnd`, `Stop`, `stop`, `chromStop`, `txEnd` |

When auto-detection picks the wrong column (or the schema uses
unusual names), override with:

```sh
$ vv -r chr1:1000-2000 --region-cols MyChr,MyStart,MyEnd file.parquet
```

Three comma-separated names, in that order. An unknown name produces
a clear error.

LociSSD files use their canonical names (`Chromosome`/`Start`/`End`)
regardless of override.

## Region syntax

| Form              | Meaning                                             |
|-------------------|-----------------------------------------------------|
| `chr1:100-200`    | range                                                |
| `chr1:`           | whole chromosome                                     |
| `chr1:78-`        | from 78 to end                                       |
| `chr1:-99`        | start to 99                                          |
| `chr1:100`        | one base (= `chr1:100-101`; with `--coords NCBI`, `chr1:100-100`), not samtools' "100 to end" |
| `chr1:100-200,chr2:0-1000` | multiple windows (a space after the comma is fine) |
| `chr1:1,000-2,000` | thousands separators                                |
| `HLA-A*01:01:100-200` | a contig name with colons: the last one starts the range |
| `{odd,name}:100-200` | braces around any contig name, as in samtools; needed for one with a comma |

A row that overlaps several windows is returned once, and rows come in the
order of the file, whatever the order of the windows. A contig the file does
not have is named on stderr and gives no rows; the exit code stays 0. Two
outputs have something for each window instead, in the order asked: a FASTA
(one row per window; an absent sequence is an error) and `--bins`.

## Many windows (`--regions-file`)

```sh
$ cat windows.bed
chr1	100	900
chr2	1400	1900

$ vv --tsv --no-header --regions-file windows.bed tests/data/tiny.lociss
chr1	100	200	peak_0	0.5	200
chr1	500	800	peak_1	0.7	800
chr2	1500	1800	peak_4	0.1	1800
```

Reads the first three columns of a BED, separated by tabs (or, in a line
without one, spaces); the file may be compressed. Comment / `track` /
`browser` lines are skipped; any other line that is no window is an error.
A file without windows gives no rows. Combines with `-r`; both lists are
taken.

## Pad each window (`--slop`)

```sh
$ vv --tsv --no-header -r chr1:1000-1100 --slop 500 tests/data/tiny.lociss
chr1	500	800	peak_1	0.7	800
chr1	1000	1200	peak_2	0.2	1200
```

`bedtools slop` inline: every window grows by N bp on each side.
`start` is clamped at 0; open bounds stay open. Applied after
`--regions-file`.

## Coordinate convention (`--coords`)

Two conventions coexist in bioinformatics file formats:

* **UCSC** — *0-based, half-open* intervals `[start, end)`. Introduced
  by Jim Kent's UCSC Genome Browser source tree in 2000 (Kent et al.,
  *Genome Research* 12:996, 2002). Used by BED, bigBed, bigWig,
  BAM, and LociSSD Parquet. Arithmetic-friendly: `length = end - start`,
  with no off-by-one.
* **NCBI** — *1-based, fully-closed* intervals `[start, end]`. The
  older convention, inherited from how positions were written by hand
  in pre-database biology and crystallised in the GenBank Feature
  Table (1982) and EMBL-Bank (1980). Used by VCF, GFF/GTF, tabix
  region strings, and the samtools / bcftools command line.

`vv -r` defaults to **UCSC** (matching BED). Switch to NCBI with
`--coords NCBI`:

```sh
$ vv -r chr1:100-200          file.parquet              # UCSC default
$ vv -r chr1:101-200 --coords NCBI file.parquet         # same window
$ vv -r chr1:101-200 --coords GenBank file.parquet      # alias
$ vv -r chr1:101-200 --coords tabix   file.parquet      # alias
```

All four commands above match the same rows: NCBI `[101, 200]`
inclusive == UCSC `[100, 200)`. Aliases accepted:

| Convention | Aliases                              |
|------------|--------------------------------------|
| UCSC       | `UCSC`, `Kent`, `0-based`, `bed`     |
| NCBI       | `NCBI`, `GenBank`, `1-based`, `tabix`|

`Kent` is accepted as an alias for `UCSC` in honour of Jim Kent, who
introduced the 0-based half-open convention with the UCSC Genome
Browser source tree in 2000.

`--regions-file` entries are always parsed as BED (UCSC) regardless
of `--coords`, per the BED spec.

# Remote files (`https://`, `s3://`, `gs://`)

A URL works wherever a file name does — in `vv`, in `vvg`, with `-r`:

```sh
$ vv -r 20:10000000-10000200 https://ftp.1000genomes.ebi.ac.uk/vol1/ftp/phase3/data/NA12878/alignment/NA12878.chrom20.ILLUMINA.bwa.CEU.low_coverage.20121211.bam
$ vv --count -r 22:16050000-16060000 https://ftp.1000genomes.ebi.ac.uk/vol1/ftp/release/20130502/ALL.chr22.phase3_shapeit2_mvncall_integrated_v5b.20130502.genotypes.vcf.gz
$ vv s3://my-bucket/cells.h5ad --tab obs
```

vv reads URLs through htslib, so what a build supports depends on its
htslib: one built with libcurl (the distributions', Homebrew's,
Bioconda's) reads `https://`, `http://`, `ftp://`, `s3://` and `gs://`.
`vv --formats` ends with the list. The static Linux binary and the
`.deb` built from it have no libcurl and say so when given a URL; fetch
the file first there (`curl -sL URL | vv -`).

How each format is read:

* **BAM / CRAM, VCF / BCF, tabix-indexed text, FASTA** — by htslib
  itself, as `samtools` and `tabix` do: `-r` fetches the index
  (`URL.bai`, `URL.tbi`, `URL.csi`, `URL.fai`) and then only the
  blocks that overlap the windows. Nothing is written to the working
  directory (vv reads the index in place rather than keeping htslib's
  local copy).
* **Parquet, Arrow / Feather, ORC, POD5, LociSSD** — byte ranges, as a
  local file: a preview reads the footer and the first row group.
* **TSV / CSV, BED, GFF, JSON, Markdown, plain text** (compressed too)
  — streamed: `-n 5` reads the first block only.
* **HDF5 / AnnData / Loom / Cooler, SQLite, DuckDB, xlsx / ods,
  `.npz` / `.npy`, `.zarr.zip`, bigWig / bigBed, 2bit** — their
  libraries open a local path, so the file is copied to a temporary
  file first (progress on stderr; removed when vv exits; `TMPDIR`
  picks the directory). A Zarr *directory* store cannot be read from
  a URL — zip it.

A server that does not accept range requests is read front to back:
formats that need to seek are then copied first as well, and `-r` on
such a server is an error. A pre-signed URL works as given; its
`?query` is ignored for format detection and is not printed in the
`File:` footer.

S3 and Google Cloud Storage credentials are read by htslib's plugins,
from the variables its manual pages (`htslib-s3-plugin(7)`) list:
`AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_SESSION_TOKEN`,
`AWS_DEFAULT_REGION`, `AWS_PROFILE` and `AWS_SHARED_CREDENTIALS_FILE`
(default `~/.aws/credentials`), `HTS_S3_HOST` and `HTS_S3_ADDRESS_STYLE`
for S3-compatible stores; `GCS_OAUTH_TOKEN` and
`GCS_REQUESTER_PAYS_PROJECT` for `gs://`.

# Data exploration

## `--schema`

```sh
$ vv --schema tests/data/tiny.lociss

Column       Type    Nullable
-----------  ------  --------
Chromosome   string  yes
Start        int32   yes
End          int32   yes
Name         string  yes
Score        double  yes
MaxEndSoFar  int32   yes

File: tests/data/tiny.lociss
Format: LociSSD  |  Rows: 5  |  Row groups: 3  |  Compressed: 1.7 KiB
Created by: parquet-cpp-arrow version 22.0.0
Metadata:
  lociSSD_manifest = {"format_version": 2, "writer_version": "vv tests/data/generate.py", …} (470 B)
```

Prints column names, Arrow types, nullability, and the file-info
footer; reads no data. `Metadata:` lists the key-value metadata a Parquet
or Arrow IPC writer stored beside the data (pandas' index description, an
assembly name, a manifest), one line per key, each value cut to about 80
characters. `--schema --json` gives the same as an object, with the full
values under `metadata`.

## `--describe`

```sh
$ vv --describe tests/data/tiny.lociss
Column      Type    Count  Nulls  Min     Max     Mean  Std       25%  50%  75%   Distinct
----------  ------  -----  -----  ------  ------  ----  --------  ---  ---  ----  --------
Chromosome  string      5      0  chr1    chr2                                    2       
Start       int32       5      0  100     1500    660   585.662   200  500  1000          
End         int32       5      0  200     1800    880   641.872   400  800  1200          
Name        string      5      0  peak_0  peak_4                                  5       
Score       double      5      0  0.1     0.9     0.48  0.334664  0.2  0.5  0.7           
```

Pandas-style per-column summary over every row (`-n N` limits it to the
first N). Numeric columns get min / max / mean, the standard deviation and
percentiles; string columns get the distinct count (capped at 16). Dates and
timestamps show their min / max / mean / percentiles as dates. Respects
`--select` and `--filter`. `--tsv` / `--csv` give the same as a table with a row
per column and every digit (`column`, `type`, `count`, `nulls`, `min`, `max`,
`mean`, `sum`, `std`, the percentiles, `percentiles_sampled`, `distinct`),
`--json` / `--ndjson` as an object per column (`percentiles: {"25%": …}`), and
`--md` as a Markdown table.

```console
$ vv --describe --tsv genes.parquet | vv - --sort nulls:desc
```

* **Std** divides by n − 1, as R's `sd()` and pandas' `std()`.
* **Percentiles** interpolate linearly between the two nearest values (R's
  quantile type 7, NumPy's and pandas' default). Nulls and NaN are left
  out. `--percentiles 5,50,95` picks others (`0` and `100` are min and max;
  `''` shows none).
* **Memory.** Percentiles need the values themselves: up to 16 million
  values in all are kept (128 MiB, shared by the numeric columns, at least
  1024 each). A column with more is summarised from a uniform random sample
  of that size, and its percentiles show as `~value` (`percentiles_sampled` is
  `true` in JSON and TSV). Count, nulls, min, max, mean and std never use the sample;
  min and max of an integer column show every digit.

## `--stats` (Parquet-only)

```sh
$ vv --stats tests/data/tiny.lociss
File:          tests/data/tiny.lociss
Format:        Parquet
Rows:          5
Row groups:    3
Compressed:    1.7 KiB
Uncompressed:  1.4 KiB  (ratio: 0.82x)
Created by:    parquet-cpp-arrow version 22.0.0

Column       Type    Codec  Compressed  Uncompressed   Ratio  Nulls
-----------  ------  -----  ----------  ------------  ------  -----
Chromosome   string  zstd        260 B         206 B  0.792x      0
Start        int32   zstd        284 B         230 B  0.809x      0
End          int32   zstd        284 B         230 B  0.809x      0
Name         string  zstd        290 B         236 B  0.813x      0
Score        double  zstd        352 B         298 B  0.846x      0
MaxEndSoFar  int32   zstd        284 B         230 B  0.809x      0
```

Reads no data — just the Parquet footer. Use it on inherited
multi-GB files to find out how they were written. The file's key-value
metadata, if any, follows `Created by:` as in `--schema`. A nested column (a
struct, list or map) is stored as several Parquet columns: its sizes are their
sum and its codecs all of theirs; its nulls are `?`, since the footer counts
them per stored column.

The text form ends with one row per row group — rows, first row,
compressed and uncompressed size (the first 50 row groups). `--select`
narrows the columns reported and adds each selected column's min / max per
row group, from the row-group statistics:

```sh
$ vv --stats --select Start tests/data/tiny.parquet
…
Group  Rows  First row  Compressed  Uncompressed  Start min  Start max
    0     5          0       521 B         520 B        100       4100
    1     5          5       525 B         520 B       5100       9100
```

`--stats --json` writes the same as one JSON object: `format`, `rows`,
`row_groups`, `compressed_bytes`, `uncompressed_bytes`, `created_by`,
`metadata`, and per column `name`, `type`, `codecs`, `compressed_bytes`,
`uncompressed_bytes` and `nulls` (null where the writer stored no null
count, and for a nested column), and `row_group_stats`: per row group `index`, `rows`, `first_row`,
sizes and each column's `nulls` / `min` / `max`. On a file that is not Parquet it is an error; `--schema --json`
gives that file's columns.

## `--info` (how a file is stored)

```sh
$ vv --info tests/data/tiny.parquet
File
  Path: tests/data/tiny.parquet
  Format: Parquet
  Size: 4_756 bytes (4.6 KiB)
  Rows: 20
  Columns: 5
  Created by: parquet-cpp-arrow version 22.0.0
Parquet
  Row groups: 4 (5 rows each)
  Compressed: 2.1 KiB
  Uncompressed: 2.0 KiB (0.99×)
  Codecs: snappy
  Data pages: v1
  Column index: none
  Offset index: none
  Bloom filters: none
Columns
  Chr: string · dictionary · snappy · 288 B
    Arrow type: string
    Physical type: BYTE_ARRAY
    Logical type: String
    Encoding: dictionary in all 4 row groups
    Page encodings: PLAIN, RLE, RLE_DICTIONARY
    Codec: snappy
    Compressed: 288 B
    Uncompressed: 272 B (0.94×)
    Nulls: 0
    Min: chr1
    Max: chr2
…
```

Reads no data: the file system, the footer and the header only.

**Every format** has the File section:
- size;
- compression (gzip, BGZF, zstd, bzip2, xz);
- index files found next to the file (`.tbi`, `.csi`, `.bai`, `.crai`, `.fai`, `.gzi`, `.idx`);
- rows, when the count is known without reading the data;
- columns and the writer.

**Metadata** follows: the key-value pairs the writer stored, cut to one line of 100 characters (`--json` holds them whole).

**Parquet** adds:
- *Parquet section:* the row groups, sizes, codecs, data page version, page index and bloom filter coverage, and the declared sort order.
- *Columns section:* one entry per column. Its line reads Arrow type · encoding · codec · compressed size. Its rows give the Parquet physical and logical type and the encoding over the row groups, e.g. `dictionary in all 4 row groups`, or `…, falls back to PLAIN in 2 of them` when the dictionary page outgrew its limit. Then the codec, sizes, null count, and min / max merged from the row-group statistics.
- *Dictionary encoding:* a column stored with a dictionary reads back as plain `string`, so `--info` is where that encoding shows.

**Other formats** add what their footer or header holds:
- *Arrow IPC / Feather v2:* the metadata version, record batches, rows and the file's own metadata.
- *ORC:* the file and writer versions, codec, stripes and user metadata.
- *AnnData / MuData:* the Storage section: each matrix's encoding, chunks, filters and bytes on disk.
- *VCF / BCF:* the header (file format, reference sequences, assembly, samples) and every INFO / FORMAT / FILTER definition (Number · Type · Description).
- *BAM / CRAM / SAM:* the header (version, sort order, reference sequences, assembly), each read group and program line, and a CRAM's reference (its UR and whether decoding needs `-f`).
- *FASTA with a `.fai`:* its sequence count, total and longest length.
- *bigWig / bigBed:* the version, zoom levels, compression, chromosomes, bases covered; a bigWig's min / max / mean / standard deviation; a bigBed's fields.
- *SQLite:* pages, text encoding, user version, and the tables and views by name. *DuckDB:* the tables and views.
- *CSV / TSV and other text tables:* the separator, the header row, preamble lines and malformed rows.

`--info --json` writes the same tree as nested objects. A row is `"key": "value"`. A row with rows of its own (a column) is an object, its line under `"value"`.

## `--seq-stats` (FASTA / FASTQ summary)

```sh
$ vv --seq-stats reads.fq.gz
$ vv --seq-stats --json proteins.faa
```

Reads a FASTA or FASTQ (plain or `.gz`) once and prints one row, like
`seqkit stats -a`:

| column | meaning |
| --- | --- |
| `format`, `type` | FASTA / FASTQ; DNA, RNA (U without T) or Protein (more than a tenth of the residues are not A/C/G/T/U/N) |
| `num_seqs`, `sum_len` | record count and total length |
| `min_len`, `avg_len`, `max_len`, `n50` | length summary; N50 is the length L such that records of length ≥ L hold half the bases |
| `gc_pct` | G+C over A/C/G/T/U, N excluded; null for protein |
| `q20_pct`, `q30_pct` | FASTQ: share of bases at Phred ≥ 20 / ≥ 30 (Phred+33); null for FASTA |

Lengths are kept as a histogram, so memory does not grow with the read
count. A malformed record (for example a quality string shorter than its
sequence) is an error. `-r` and `--filter` do not apply.

## `--contigs` (reference sequences & assembly)

```sh
$ vv --contigs reads.bam
$ vv --contigs --tsv reads.bam | sort -k2 -nr        # largest contigs first
$ vv --contigs --filter 'length > 40000000' calls.vcf.gz
```

For the alignment and variant formats — BAM / CRAM / SAM and VCF / BCF — and
Picard interval lists, `--contigs` lists the reference sequences named in the
file's header as a
two-column `name` / `length` table, and names the genome assembly:

```
$ vv --contigs reads.bam
╭───┬──────┬─────────────╮
│   │ name │ length      │
├───┼──────┼─────────────┤
│ 0 │ chr1 │ 248_956_422 │
│ 1 │ chr2 │ 242_193_529 │
│ … │ …    │ …           │
╰───┴──────┴─────────────╯
Reference sequences: 25  |  Assembly: GRCh38 / hg38 (Homo sapiens)
```

* **Index counts.** When the file has an index that counts records, the
  table adds them per sequence: `mapped` and `unmapped` reads for a BAM
  (`.bai` / `.csi` — the numbers `samtools idxstats` prints; the footer
  gives the unmapped reads without a position), or `records` for a BCF or
  bgzipped VCF (`.tbi` / `.csi`, as `bcftools index --stats`). A sequence
  with records but no `##contig` line is added with a null length. A CRAM
  index holds no counts, so CRAM keeps the two columns. The same totals make
  `--count` on such a file instant when nothing filters the rows.
* **Header only.** The contigs come from the `@SQ` lines of an alignment
  header or the `##contig` records of a variant header. No alignment or
  variant records are read, so it is instant even on a multi-GB BAM — a
  faster answer than `samtools view -H | grep @SQ`. A CRAM needs no reference
  FASTA for this (the `@SQ` lines are in the CRAM header itself).
* **Assembly detection.** The genome is identified by the length of `chr1`
  (or `1`), a value that is distinct across assemblies — GRCh38 / hg38,
  GRCh37 / hg19, NCBI36 / hg18, T2T-CHM13v2.0, GRCm39 / mm39, GRCm38 / mm10,
  mm9, rat rn6 / rn7, and zebrafish GRCz11. It is a best-effort label; an
  unknown or non-standard reference simply reports no assembly.
* **`length` is numeric.** VCF `##contig` records that omit `length=` show a
  null length. Because the column is `int64`, `--filter 'length > 1e7'`
  compares numbers, `--sort length:desc` orders by size, and `--describe`
  summarises.
* **Composes.** The result is an ordinary table, so `--tsv`, `--csv`,
  `--json` / `--ndjson`, `--select`, `--filter`, `--sort`, and the
  interactive viewer all work on it. `-r`, `--pileup`, `--tags`, and
  `--expand` — which read the file's records — are rejected in combination.

## `--check` (do files agree on the reference?)

```
$ vv --check aln.bam calls.vcf.gz peaks.bed hg19.fa
aln.bam       25 sequences from the header, chr1 naming, GRCh38 / hg38 (Homo sapiens)  (the reference)
calls.vcf.gz  25 sequences from the header, chr1 naming, GRCh38 / hg38 (Homo sapiens)  ok
peaks.bed     23 sequences from the data (column 'chrom'), 1 naming  MISMATCH
    naming: peaks.bed writes 1, aln.bam chr1
hg19.fa       25 sequences from the index (.fai), chr1 naming, GRCh37 / hg19 (Homo sapiens)  MISMATCH
    25 of another length: chr1 249250621 vs 248956422, …
    assembly: GRCh37 / hg19 (Homo sapiens), aln.bam GRCh38 / hg38 (Homo sapiens)
```

The first file is the reference. Each other file is checked for a naming
style (`chr1` / `1`) other than the reference's, sequences the reference does
not have (`chr1` and `1`, `chrM` and `MT` count as one), lengths that differ,
and another assembly. The names come from a header (BAM / CRAM / SAM, VCF /
BCF, bigWig / bigBed, 2bit), an index (a FASTA's `.fai`, a tabix index), or
else the file's chromosome column (BED, GFF, a CSV or Parquet table, which
is read whole). Exit 1 on any mismatch; `--json` gives the report as JSON.

## `--diff` (compare two tables)

```
$ vv --diff before.parquet after.csv
rows that differ: 1 of 20 compared (1 cells)
row	column	before.parquet	after.csv
2	Start	1100	1101
```

Two files of any formats, compared by value: the columns only one has, the
row counts, and the first `-n` differing cells (10 by default), row by row in
file order (`--key` below matches rows by value instead). Cells compare as the exporters
write them, so a CSV and the Parquet file made from it are the same; a
column of another type or the columns in another order are noted without
making the files differ. `--select`, `--filter`, `-r` and `--tab` apply to
both. Exit 0 when the tables are the same, 1 when they differ; `--json` gives
the counts and differences as JSON.

### `--key COL[,COL]` (match the rows by key)

```
$ vv --diff --key gene_id v1.parquet v2.tsv
note: the rows are in another order
rows only in v1.parquet: 1 of 4
gene_id
g2
rows only in v2.tsv: 1 of 4
gene_id
g9
rows that differ: 1 of the 3 with a key in both
gene_id	column	v1.parquet	v2.tsv
g3	score	0.5	0.7
```

Row by row, one inserted row makes every row after it differ. With `--key`,
rows are matched by the values of the named columns: the keys only one file
has, then the cells that differ under the same key. Rows in another order are
noted and do not make the files differ. `-n` limits each list. A key on two
rows of one file is an error that names it; add a column that tells the rows
apart (`--key Chr,Start,End`).

The first file is read into hashes, about 35 bytes a row at any row width (10
million rows: 0.7 GB in all, 3 s), and is read again for the rows printed. A
file from standard input is read once; the other one is then hashed.

## `--fingerprint` (a checksum of the values)

```
$ vv --fingerprint genes.csv genes.parquet
3d56d1a6b087714904b7aa99936130be23f827879de8a735e4aa3b2b2b9dc1e3  genes.csv
3d56d1a6b087714904b7aa99936130be23f827879de8a735e4aa3b2b2b9dc1e3  genes.parquet
```

For each file, the SHA-256 of the text `--tsv` writes with the same options
(`vv FILE --tsv | sha256sum` gives the same value). It depends on the column
names and the values as text, in file order, not on the format or the
compression, so a CSV and the Parquet file made from it agree. `--select`,
`--filter`, `-r`, `-n`, `--sort`, `--sample`, `--tail`, `--distinct` and
`--no-header` apply as they do to `--tsv`. A file that fails to read prints
no line and makes the exit status 1. A Markdown document, which holds several
tables, is refused.

With `--parquet OUT`, the value of the rows written is stored in OUT as
`vv.fingerprint` (`sha256:…`). Parquet holds second-resolution times and
timestamps in milliseconds and `date64` as `date32`; the value is taken from
the rows as stored, so it is what `vv --fingerprint OUT` computes. Given such
a file and none of the options above, `vv --fingerprint` compares the two and
reports `matches the vv.fingerprint it records` on stderr, or that it
differs, with exit status 1. Arrow output cannot take the key after its data
(the schema is written first), so `--fingerprint --arrow` is refused.

## JSON documents

A `.json` / `.ndjson` / `.jsonl` file — or GeoJSON, a Jupyter notebook
(`.ipynb`) or an HTTP archive (`.har`), or JSON piped in — is a document. On a
terminal it opens in a folding tree viewer:

```
 package.json  1.4 KiB
▾ {  9 keys
    name: "vv"
    version: "1.25.0"
  ▸ scripts: {…} 3 keys  {"build": "cmake --build build", "test": …
  ▾ keywords: [  4 items
      0: "parquet"
      1: "genomics"
 .keywords[1]  string · 10 B                        @ 214 (15%)  ✓ valid  H:help
```

One row per value: keys bare when they are identifiers, array elements
numbered, scalars exactly as the file writes them, a collapsed container
previewed on its row. Small files open fully expanded, larger ones to depth 2
or 1. The file is mapped, not loaded: only the containers on screen are
indexed (a page of 1024 children at a time, with a checkpoint per page), so a
multi-gigabyte file opens in about the time of one pass over it and `G` or a
search reaches its end in seconds. The status line shows the cursor's jq path,
type, size and byte offset, and whether the file is valid JSON (checked in the
background; a truncated file shows its valid part and an error row).

| Keys | |
|---|---|
| `j` `k` `↑` `↓`, `PgUp` `PgDn`, `^U` `^D`, `g` `G` | move |
| `h` `l` `←` `→` | collapse / expand (`h` on a leaf: to the parent; `l` on an open node: into it) |
| `Space`, `Enter` | toggle; `Enter` on a value opens it in full, strings decoded |
| `J` `K` | next / previous sibling |
| `e` `E` / `c` `C` | expand / collapse the node (capital: and everything inside) |
| `1`–`9`, `0` | fold the document to depth N / to the root |
| `/` `?` `n` `N` | search keys and values (case-insensitive, regex when the query uses regex syntax); any key cancels a long scan |
| `:` | go to a line (`:120`) or a path (`:.samples[3].id`, `:.["odd key"]`, `:.[0]`); `:q` quits |
| `!` | go to the first error |
| `m` `%` | line mode: the document as JSON text (quoted keys, commas, closing brackets on their own rows, folding kept); `%` jumps between a container's brackets |
| `T` | choose a colour theme (saved, as in the table viewer) |
| `y` `p` `Y` | copy the value / its jq path / its key (OSC 52) |
| `t` | table view of the records: the array of objects at or above the cursor (a GeoJSON `.features`, a notebook's `.cells`), else the whole document; `t` there returns |
| `H` `q` | help, quit |

`--no-tree` (or `json_view = table` in the config file) opens the table view
instead; `--tree` opens the viewer for a JSON file of any extension. JSON on
stdin opens in the viewer too when stdout is a terminal (keys are read from
the terminal).

On a pipe, `vv x.json` prints it re-indented — two spaces, scalars exactly as the
file writes them (`123456789012345678901234567890`, `1e400`), like `jq .` —
streaming, in constant memory whatever the size:

```sh
$ curl -s https://api.example.org/items | vv - | less
$ vv config.json.gz --pretty                # also on a terminal
```

`--json-paths` prints one `path = value` line per leaf (empty `{}` / `[]`
included), with jq paths, so grep keeps the full path of every match:

```sh
$ vv package.json --json-paths | grep -i license
.license = "MIT"
$ vv records.ndjson --json-paths | head -2   # NDJSON records are .[0], .[1], ...
.[0].id = 1
.[0].name = "alice"
```

Malformed JSON prints the valid part, then `invalid JSON at byte N (line L,
column C): …` on stderr, exit 1. A table flag — an export (`--tsv`,
`--parquet`, …), a report (`--count`, `--schema`, `--describe`), `--filter`,
`--select`, `-n`, `--table` or `--no-tree` — reads the file as a table of
records instead, as before.

## Sample columns (`--samples`)

A multi-sample VCF / BCF stores, per record, a `FORMAT` key list (`GT:AD:DP`)
and one packed value per sample (`0/1:5,6:11`). vv shows each sample as a
**struct** typed from the `##FORMAT` declarations — Integer / Float with
`Number=1` become `int64` / `double`, any other `Number` (`A`, `R`, `G`, `.`)
a list of them, String text:

```
CHROM  POS  …  INFO    S1                             S2
chr1   100  …  AF=0.5  {GT: 0/1, AD: [5, 6], DP: 11}  {GT: 1/1, AD: [0, 9], DP: 9}
```

A key a record lacks is null and left out of the shown struct; a sample that
is a lone `.` is null. `--flatten` turns the structs into `S1.GT`, `S1.AD`,
`S1.DP`, `S2.GT`, … columns (wide). `--samples long` gives one row per record
× sample instead — the record's columns, `sample`, then one typed column per
FORMAT key — so a filter reaches every sample:

```sh
$ vv cohort.vcf.gz --samples long --filter 'DP < 10 and GT != "./."'
$ vv cohort.bcf --samples long --select CHROM,POS,sample,GT,DP --parquet calls.parquet
$ vv cohort.vcf.gz --samples text        # FORMAT + the packed strings, as in the file
```

## `--gt-stats` (VCF/BCF genotype aggregates)

```sh
$ vv cohort.vcf.gz --gt-stats --select CHROM,POS,REF,ALT,AF,call_rate,n_het
$ vv cohort.bcf --gt-stats --filter 'AF > 0.05 and call_rate > 0.9' --count
$ vv cohort.vcf.gz --gt-stats --sort AC:desc -n 20        # the top carriers
```

For a multi-sample VCF / BCF, `--gt-stats` appends per-variant summary columns
computed over the sample `GT` fields. Expanding the genotypes fully would be
samples × FORMAT-fields columns — thousands for a cohort — so instead this adds
a **fixed** set that answers the usual questions:

| column | meaning |
|--------|---------|
| `n_called` | samples with a non-missing genotype (`n_hom_ref + n_het + n_hom_alt`) |
| `n_het` | heterozygous samples (`0/1`, and compound het `1/2`) |
| `n_hom_ref` | homozygous-reference samples (`0/0`) |
| `n_hom_alt` | homozygous-alternate samples (`1/1`, `2/2`, …) |
| `n_missing` | samples with a missing genotype (`./.`), or one with a missing allele (`./1`), as bcftools' `F_MISSING` counts them |
| `AC` | alternate-allele count (non-reference alleles across all samples, the called one of `./1` too) |
| `AN` | allele number (total called alleles; `2 × n_called` for diploid without `./1`) |
| `AF` | alternate-allele frequency, `AC / AN` (null when `AN = 0`) |
| `call_rate` | `n_called / samples` |

* **VCF and BCF alike.** Both read the `FORMAT` key list and one packed value
  per sample, named from the header; `--gt-stats` finds the `GT` sub-field and
  parses it the same way, and counts only the sample columns (not columns
  `--expand` appends after them). Diploid, haploid (`1` on chrY / mito), and
  multi-allelic (`1/2`) genotypes are all classified; a phased `1|0` counts the
  same as `1/0`.
* **Numeric and composable.** The appended columns are `int64` / `double`, so
  `--filter 'AF > 0.01 and n_missing == 0'`, `--sort call_rate`, `--describe`,
  and `--select` all work on them, and the raw records stay in the table
  alongside.
* **Streaming.** Computed one chunk at a time, so a cohort VCF far larger than
  memory still previews. Needs a VCF/BCF with a `FORMAT` column and at least one
  sample; a sites-only VCF or a non-variant file is a clean error.

## `--value-counts`

```sh
$ vv --value-counts Chromosome tests/data/tiny.lociss
Chromosome — 2 distinct value(s) (of 5)
  chr1       3  60.0%
  chr2       2  40.0%
$ vv tests/data/tiny.h5ad --tab obs --value-counts cluster --tsv
column	value	count	fraction
cluster	A	3	0.6
cluster	B	2	0.4
```

Each distinct value of a column with its count and share of the rows, most
frequent first (equal counts by value, numerically for a number column);
null is counted as a value of its own. Several columns are comma-separated.
Honours `--filter`, so the counts and the total are over the matching rows.
The text report lists the 50 most frequent values per column; `--tsv` /
`--csv` give every value as `column, value, count, fraction` rows (null as an
empty field) and `--json` / `--ndjson` one object per column (`rows`,
`distinct`, `values: [{value, count, fraction}]`; numbers as numbers, null as
`null`). `--unique` is an alias. In the viewer, `F` on a column shows the
same counts.

## `--distinct`

```sh
$ vv --distinct calls.parquet                       # drop exact duplicate rows
$ vv --distinct --select chrom calls.parquet         # the distinct chromosomes
$ vv --distinct --select sample,cell_type cells.parquet --count
$ vv --distinct --select chrom --sort chrom calls.vcf.gz
```

Drop duplicate rows, keeping the first occurrence of each — SQL `SELECT
DISTINCT`. Rows are compared over **the columns that would be shown**, so a
bare `--distinct` deduplicates whole displayed rows, while `--select chrom
--distinct` lists the distinct chromosomes and `--select chrom,strand
--distinct` the distinct pairs. The result carries only those columns.

* **Not `--value-counts`.** `--value-counts COL` prints a per-column value-frequency table
  (how many times each value appears); `--distinct` deduplicates whole rows and
  hands back a table of the surviving rows, so it composes with everything.
* **Composes.** Honours `--filter` (rows are filtered first, then
  deduplicated), and combines with `--sort` (sort the distinct set), `--count`
  (`--distinct --count` counts distinct rows — `--select chrom --distinct
  --count` is "how many chromosomes?"), `-n N`, and every export mode.
* **Nulls** are values like any other: two rows that are null in the same place
  collapse to one. Nested `list` / `struct` cells compare by their rendered
  form.
* **Memory.** Only the compared and filter columns are read. An export
  (`--tsv`, `--csv`, `--md`, `--json`, `--ndjson`, `--parquet`, `--arrow`)
  writes the rows as it reads them and holds a few dozen bytes per distinct row.
  With `--sort`, `--tail`, `--sample`, a table, a report or delimited text
  input (CSV, BED, GFF, VCF, …) the distinct rows themselves are held; convert
  such a file to Parquet first if they do not fit.
* Rows are compared by a 128-bit hash of their exact values. Two different rows
  among a billion share one with a probability of about 1e-21.

## `--sample N`

```sh
$ vv --tsv --no-header --sample 2 tests/data/tiny.lociss
chr2	200	400	peak_3	0.9	400
chr1	1000	1200	peak_2	0.2	1200
```

Reservoir sampling of N rows uniformly without replacement, from the rows
`--filter` keeps, shown in source order. Reads the whole source but holds
only the sampled rows. Combines with every view / export mode, and with the
reports: `--sample 1000 --describe` summarises those rows. `-n` then shows
the first rows of the sample.

## `--tail N`

```sh
$ vv --tail 3 --tsv --no-header tests/data/tiny.parquet
chr2	5100	5200	0.85	[]
chr2	6100	6200	0.9	[TF]
chr2	7100	7200	0.95	[promoter, TF]
```

The last N rows instead of the first N, through any active `--filter`.
`-n M` then shows the first M of them.
Combines with every view / export mode and with `--describe`, `--count` and
`--value-counts`, which then report on those rows. Parquet and ORC read only the
trailing row groups / stripes (and, to count the total, the rest — with
`--filter`, only the filter's columns); streaming sources (TSV, BAM, BCF,
FASTX, …) are read through, holding just the last chunks.

## `--sort COL[:desc]`

```sh
$ vv --sort Score:desc --tsv --no-header tests/data/tiny.parquet | head -3
chr2	7100	7200	0.95	[promoter, TF]
chr2	6100	6200	0.9	[TF]
chr2	5100	5200	0.85	[]
```

Order the rows by one column before any output. Ascending by default;
append `:desc` to reverse. Repeat `--sort` for more keys, each ordering
the ties of the ones before: `--sort chrom --sort score:desc` lists each
chromosome's rows by score. Numeric columns sort numerically (`9` before
`100`), dates and times by time, a categorical column by its values, others
by their text. In both directions NaN comes after every number and nulls
last; equal keys keep their input order (stable). It reads the whole source (honouring
`--filter`) into memory and then feeds the sorted result to every view /
export mode — including the interactive viewer, which opens on the sorted
rows. An export with `--select` holds only the selected columns and the
sort column. Where several columns have the name, the first is taken; `N-N`,
a 1-based position as in `--select`, names any of them (`--sort 3-3:desc`).
For ordering files too large to hold in memory, reach for a
query engine (`duckdb`, `datamash`).

## `--tags LIST` (BAM / CRAM / SAM aux tags)

```sh
$ vv --tags NM,AS,RG reads.bam
$ vv --tags NM --select QNAME,MAPQ,NM --filter 'NM <= 2' reads.bam
```

The 11 mandatory SAM columns (`QNAME` … `QUAL`) are always shown; a read's
optional fields (`NM:i:2`, `AS:i:100`, `RG:Z:grp`, `MD:Z:…`) are not. `--tags`
takes a comma-separated list of two-character SAM tags and adds one column
per tag. The column's type follows the tag's SAM type code — integer tags
(`i` and its width variants) become `int64`, `f` becomes `double`, and `A`
/ `Z` / `H` / `B` become strings — so `--filter 'NM <= 2'` compares numbers
rather than text, and `--describe NM` gives real min / max / mean. A read
that does not carry the tag is null. `B` arrays render as `subtype:v1,v2,…`.

The type is resolved from the first 4096 records (scanned once at open), so the
schema is known before streaming begins; the reader stays forward-only and
previews files larger than memory. A tag stored as an integer in some records
and as a float in others is `double`, any other mix is text. A later value the
column cannot hold stops the run with the option that reads it, e.g.
`--types XS:string`; a report such as `--describe` reads the file again with it. Tags compose with `-r`
region queries on an indexed BAM/CRAM. A plain `.sam` is normally read by the
delimited-text reader, but with `--tags` it is decoded through htslib so the
aux fields become typed columns too. A PAF (minimap2) takes `--tags` as
well: the optional `TAG:type:value` fields after its 12 mandatory columns
(`NM:i:5`, `tp:A:P`, `cg:Z:…`) become columns, typed from the first
1000 lines, null where a record lacks the tag.
`--tags` is rejected on other files and cannot be combined with `--pileup`
(whose rows are per-base counts, not alignment records).

## `--compute NAME=EXPR` (derived columns)

```
$ vv gencode.csv --compute 'len=end-start+1' --sort len:desc -n 3 --select gene_name,len --tsv
gene_name	len
RBFOX1	2473539
RBFOX1	2471657
CNTNAP2	2304997
$ vv cohort.vcf.gz --gt-stats --compute 'maf=min(AF, 1-AF)' --filter 'maf > 0.01'
$ vv reads.bam --compute 'qlen=len(SEQ)' --value-counts qlen
```

Each `--compute` appends one column, computed from the row; repeat it for
more. A later one may use an earlier one (`--compute 'len=end-start'
--compute 'kb=len/1000'`). The new columns work with `--filter`, `--sort`,
`--select`, `--value-counts` and every writer.

| | |
|---|---|
| Operands | numbers (`3`, `0.5`, `1e6`), columns (`` `End)` `` in backticks for a name with spaces or symbols, ` `` ` for a backtick) |
| Operators | `+ - * /`, unary `-`, parentheses |
| Functions | `len(col)` — text length in characters, list length; `abs(x)`, `log10(x)`, `log2(x)`; `round(x)`, `round(x, digits)` (half away from zero; negative digits round to tens, hundreds, …); `min(a, b, …)`, `max(a, b, …)` |

The result is `int64` when every operand is an integer — integer, date /
time and boolean columns, whole-number literals — and neither `/` nor a log
takes part; otherwise `float64`. A whole-number result that a `uint64` column
takes part in and that cannot be negative (`u + 1`, `max(u, 0)`) is `uint64`.
A null operand gives null, and so do a division by zero, the log of a number
<= 0, a whole number too large for the result and a non-finite result; `min`
and `max` of a NaN are NaN. A text column in arithmetic is an error (`len()` gives
its length), as are an unknown column (with a did-you-mean) and a name
already in use.

Computed columns come after `--expand`, `--gt-stats`, `--samples` and
`--flatten`, so an expression can use an `INFO` key, `AF` from
`--gt-stats` or a sample's `DP`; they apply to the `--contigs` and
`--seq-stats` tables too. On a CSV / TSV, a scripted run converts only the
columns it shows and the ones its expressions read.

## `--expand COL` (VCF `INFO`, GFF / GTF `attributes`)

```sh
$ vv variants.vcf --expand INFO --filter 'DP > 100 and AF > 0.05' --select CHROM,POS,DP,AF
$ vv gencode.gtf  --expand attributes --select feature,gene_name,gene_type
```

Unpacks a packed `key=value` column into one column per key, so the keys
work everywhere a column works (filter, select, sort, export). A key that a GTF
record repeats (`tag "basic"; tag "CCDS";`) gives `basic,CCDS`. VCF keys are
typed from the `##INFO` declarations: `Integer` and `Float` keys with
`Number=1` are numbers, those with any other `Number` (`A`, `R`, `G`, `.`: one
value per allele, …) lists of them, as FORMAT fields are. `--tsv` and `--csv`
print a list as `[0.1, 0.2]`, and a filter on one holds when any value matches.
Text keys (`CLNSIG`, `CSQ`) stay text. GFF / GTF declares nothing, so the keys
come from the first chunk — a `-n` preview and a full scan can differ in the
column set. The raw column is kept and existing column positions do not move.
The interactive viewer and vvg expand `INFO` by default.

### Transcript annotations: `--expand CSQ`, `ANN`, `BCSQ`, and `--per-transcript`

```sh
$ vv vep.vcf.gz --expand CSQ --select CHROM,POS,CSQ.SYMBOL,CSQ.Consequence
$ vv vep.vcf.gz --expand CSQ --per-transcript --filter 'CSQ.IMPACT == "HIGH"' --tsv
$ vv snpeff.vcf --expand INFO,ANN --list-columns
```

VEP (`CSQ`), SnpEff (`ANN`) and `bcftools csq` (`BCSQ`) pack one record per
transcript, with `|` between its subfields, into a single INFO key. Naming the
key gives a column per subfield, `CSQ.Consequence`, `CSQ.SYMBOL`, …, from the
list in its `##INFO` description; any other key whose description has such a
list works too, and `--expand INFO,CSQ` unpacks both levels.

A variant with several transcripts keeps one row: the values are joined with
`,` and a transcript without one holds `.`, as `bcftools +split-vep` prints
them. `--per-transcript` writes one row per transcript instead, the other
columns repeated; a variant without the annotation keeps its row. Its numeric
subfields are typed: `DISTANCE`, `STRAND`, `AF` and `*_AF`, … (the list of
`bcftools +split-vep --columns-types -`), when the first records agree.
`--types CSQ.gnomADe_AF:string` chooses a type; positions such as
`CSQ.Protein_position` are text, since they can be a range (`12-14`).

A subfield with spaces or a slash in its name is written in backticks in a
filter: ``--filter '`ANN.cDNA.pos / cDNA.length` is not null'``.

## `--tab NAME` (sheets, tables, components)

```sh
$ vv cells.h5ad --tab obs -n 20
$ vv workbook.xlsx --tab qc --tsv
$ vv lab.sqlite --tab runs --filter 'q30 > 90'
```

Files with several tables — workbook sheets, SQLite tables, HDF5 / AnnData
components (`obs`, `var`, `X`, `obsm[X_umap]`, …), NumPy arrays — open as tabs
in the interactive viewer; `--tab` picks one by its exact name for every other
mode (an unknown name lists the available tabs).

## `--heatmap` (numeric columns as an image)

```sh
$ vv --heatmap counts.parquet
$ vv --heatmap --image-mode ascii embedding.npy > grid.txt
```

Renders the numeric columns as a colour heatmap in the terminal (rows ×
numeric columns, normalised over the whole table, viridis palette) — a look at
the shape of a matrix. `--image-mode` picks the backend: `auto` (kitty
graphics in kitty, the iTerm2 protocol in iTerm2 and WezTerm, else Unicode
half-blocks), `kitty`, `iterm`, `sixel`, `halfblock` or `ascii`. When stdout is
not a terminal an ASCII intensity grid is written instead of escape sequences.
`NaN` / `Inf` cells are gaps.

## `--formats`

```sh
$ vv --formats
$ vv --formats --json | jq -r '.[] | select(.region) | .name'
```

The table of formats vv reads, with capability columns: gzip input, region
queries, tabs, streaming or random access, extensions. The shell completions
are checked against it in CI.

# Stdin

```sh
$ cat tests/data/tiny.tsv | vv -                 # interactive on TTY
$ zcat huge.tsv.gz | vv --tsv --no-header -      # plain text pipeline
```

* Bare `-` reads stdin; a pipe path — process substitution
  (`vv <(zcat foo.parquet.gz)`) or a FIFO — is read the same way.
* Text streams in. A binary format recognised by its magic bytes (Parquet,
  Arrow IPC, Feather, ORC, LociSSD, BAM, BCF, CRAM, SQLite, DuckDB, HDF5 /
  AnnData, zipped Zarr, NumPy, FCS, xlsx, ods, bigWig / bigBed, 2bit) needs
  random access, so it is
  copied to a temporary file in `$TMPDIR` (default `/tmp`) first; stderr
  names the file, and it is removed when vv exits or is interrupted. A
  bgzipped stream is identified by content (BAM, BCF, VCF, BED, FASTQ,
  FASTA).
* Auto-detects gzip, zstandard, bzip2 and xz via magic bytes. Genomics text is read
  by its format: FASTA (`>`), FASTQ (`@` with a `+` third line; both copied
  to a temporary file for the sequence reader), SAM (an `@HD` / `@SQ` / `@RG`
  / `@PG` / `@CO` header), VCF (`##fileformat=VCF`) and GFF
  (`##gff-version`). Other text is read as TSV / CSV; `--text` and `-d`
  keep their meaning.

# Directories and partitioned datasets

```sh
$ vv lake/events/                                # concatenate every part
$ vv lake/events/ --filter 'year == 2024' --count
$ vv lake/events/ --select year,month,user_id --tsv | head
```

Point `vv` at a directory and it reads the data files under it (recursively,
in filename order) as one table — the way Spark, Arrow, and DuckDB write a
dataset: many `part-*.parquet` files, often under Hive-style `key=value/`
directories.

* **Formats.** The columnar and delimited formats, where concatenation is
  meaningful: Parquet, Arrow / Feather, ORC, CSV / TSV, and JSON / NDJSON
  (optionally `.gz` / `.zst`). One format per directory — a directory that
  mixes, say, Parquet and CSV is an error. The genomics formats (BAM, VCF,
  BED, …), which carry per-file headers and indexes, are not treated as
  datasets.
* **What is skipped.** Files and directories whose name starts with `.` or
  `_` (Spark's `_SUCCESS` marker and `_temporary/` parts, `.crc` checksums,
  `.ipynb_checkpoints/`) and any non-data file (a `README`, a sidecar index)
  are ignored, so a real Spark/Hive output directory reads cleanly.
* **Delta Lake.** A directory with a `_delta_log/` is a Delta table, whose
  log decides which of its Parquet files hold the current rows; vv does not
  replay the log and says so, rather than concatenating every file. Export a
  snapshot first (DuckDB's `delta_scan`, Spark, `deltalake` in Python).
* **Partition columns.** Each `key=value` component of a file's path becomes a
  column, constant within that file. A key whose values are all canonical
  integers (`year=2024`) becomes an `int64` column, so `--filter 'year ==
  2024'` compares numbers; anything else (including a value with a leading
  zero like `month=01`, which would lose the zero as an integer) stays a
  string. Partition columns are appended after the data columns. The
  partition layout must be consistent across the directory.
* **Schema.** Every file must share one schema — the same column names and
  types (nullability may differ). Parquet / Arrow / ORC carry an explicit
  schema, so this always holds; for CSV / JSON, where the schema is inferred
  per file, a part that infers a different type (an empty part, or a column
  that is integer in one file and float in another) is reported as a
  mismatch. Convert such data to Parquet, or make the parts consistent.
* **Streaming.** Files are opened one at a time and their chunks streamed, so
  a dataset far larger than memory still previews, sorts (`--sort` loads into
  memory like always), and exports. `-r` region queries are not supported on a
  directory.

# Color themes (`--theme`)

```sh
$ vv --theme solarized-dark   peaks.lociss     # interactive
$ vv --theme light --color=always huge.parquet | less -R
```

| Theme              | Use case                                         |
|--------------------|--------------------------------------------------|
| `default`          | the original vv palette; works on most terminals |
| `dark`             | punchier accents; assumes a near-black bg        |
| `light`            | mid-saturation accents for light terminals; disables zebra stripes so the table reads cleanly on white |
| `solarized-dark`   | Solarized palette on a dark background           |
| `solarized-light`  | Solarized palette on a light background          |
| `colorblind`       | Okabe–Ito hues, distinct under the common colour-vision deficiencies; true / false are blue-green / vermillion, not green / red |
| `mono`             | no colour: bold headers, dim borders, indexes and nulls, grey search matches |

`--theme solarized` is accepted as a synonym for `solarized-dark`.
The flag affects both the non-interactive ASCII table (via ANSI
escapes) and the ncurses TUI. On terminals with fewer than 256
colors, each theme falls back to a 16-color twin. An unknown theme
name produces a clear error listing the available choices.

## Picking a theme interactively (`T` in the TUI)

Inside the interactive viewer, press `T` to open a theme-picker
overlay. `j` / `k` (or arrows) move the cursor; `[*]` marks the
currently-active theme; `Enter` applies the choice. The new colors
take effect on the next redraw and the choice is persisted to
`~/.config/vv/config` so future runs start with the same theme.
`Esc` / `q` / `T` close the overlay without changing anything.

## Multi-file tabs

`vv` accepts multiple positional arguments; each one becomes a tab in
the interactive viewer. Switch tabs with `Tab` (next) / `Shift+Tab`
(previous). Each tab keeps its own scroll position, sort, filter,
column-hide selection, search anchor, and chunk cache — switching
back is instant.

```sh
$ vv variants.vcf samples.tsv peaks.bed
```

The status bar shows `tab 1/3: variants.vcf` so you always know
which file is active.

Non-interactive output modes (`--tsv`, `--csv`, `--md`, `--json`,
`--parquet`, `--schema`, `--describe`, …) process only the **first**
positional argument. Multi-file is a TUI-only feature; for batch
conversion use a shell loop.

## User config file (`~/.config/vv/config`)

`vv` reads its config from `$XDG_CONFIG_HOME/vv/config` (default
`~/.config/vv/config`) at startup; on Windows with neither `XDG_CONFIG_HOME`
nor `HOME` set — a plain PowerShell or `cmd` session — from
`%APPDATA%\vv\config`. Format is plain INI-style
`key = value`; lines starting with `#` are comments. Unknown keys
are ignored, so a config written for a newer vv doesn't break an
older one.

```ini
# ~/.config/vv/config
theme = solarized-light
theme.border = 38;5;238 # one role of the theme, as an SGR code
theme.tui.zebra = -1    # the viewer's colours: 256-colour indexes
background = light      # what VV_BACKGROUND=light sets, permanently
max_col_width = 48      # like -w
threads = 4             # like -@
scrolloff = 5           # TUI: rows kept between cursor and edge
reference = /data/ref/hg38.fa   # for a CRAM whose own reference is missing
reference = /data/ref/mm39.fa   # (repeatable; the one whose contigs match)
```

Recognised keys:

| Key             | Values                                        | CLI/env equivalent |
|-----------------|-----------------------------------------------|--------------------|
| `theme`         | `default`, `dark`, `light`, `solarized-dark`, `solarized-light`, `colorblind`, `mono` | `--theme` |
| `theme.ROLE`    | an SGR code (`38;5;238`, `1;34`) for `border`, `header`, `row_index`, `null`, `number`, `true`, `false`, `ellipsis`, `type_int`, `type_float`, `type_string`, `type_time`, `type_bool`, `type_other`, `footer_key`; a 256-colour index (-1: the terminal's) for `tui.header`, `tui.row_index`, `tui.null`, `tui.number`, `tui.true`, `tui.false`, `tui.border`, `tui.search_fg`, `tui.search_bg`, `tui.zebra` | (config only) |
| `background`    | `dark`, `light`                               | `VV_BACKGROUND`    |
| `max_col_width` | integer ≥ 4                                   | `-w`               |
| `threads`       | integer ≥ 1                                   | `-@`               |
| `scrolloff`     | integer ≥ 0                                   | (config only)      |
| `reference`     | a FASTA with a `.fai`; repeatable             | `-f` (for a CRAM whose recorded reference is missing, the first whose contig names and lengths match; noted on stderr) |

The command line always wins over the config file, and the
`VV_BACKGROUND` environment variable wins over the `background` key.
Setting `background` also skips the OSC 11 terminal query, which is
exactly what you want on web consoles (JupyterLab, cloud shells) —
they answer that query too slowly for it to help.

The TUI theme picker (`T`) writes to this file. Edits are atomic
(`.tmp` + rename) and preserve any existing comments or unrelated
keys you've added by hand.

# Performance (`-@` / `--threads`)

```sh
$ vv -@ 4 -n 1000 alignments.bam            # multi-threaded BAM decode
```

| Source         | Threading                                            |
|----------------|------------------------------------------------------|
| Parquet        | parallel column decode (`use_threads = true`); 4 MiB buffered stream |
| CSV / TSV / VCF / GFF / SAM / BED | Arrow's streaming CSV reader: one core parses; types from the first 16 MiB, then 2 MiB blocks (or 16 × the longest line seen); `VV_CSV_BLOCK_MB` sets one size for all |
| BAM / CRAM     | `hts_set_threads(N)`                                 |
| FASTA / FASTQ  | `bgzf_mt(fp, N, 256)`                                |
| Arrow IPC      | lazy: footer only at open; batches decoded on demand |
| Arrow IPC stream | forward-only: one record batch per chunk, bounded window |

`--tsv`, `--csv`, `--json` and `--ndjson` exports format their text on
`--threads` threads, in jobs of about 256 Ki cells, and write it in row
order, so the output is the same for any thread count. The text of a column
whose cells nest a dictionary (a list of dictionary-encoded strings, say) is
formatted on one thread.

`--threads 0` (default) auto-picks `min(8, max(2, cores/2))`.

## `--decode-threads N`

Separate knob for Arrow's CPU thread pool, which handles Parquet column
decode and the parallel steps of a CSV / TSV scan (its parser runs on one
core). Defaults to `--threads`; raise it
when cold Parquet reads bottleneck on decompression and the rest of the
system has idle cores:

```sh
$ vv -@ 4 --decode-threads 16 -n 100 huge.parquet   # 4 I/O, 16 decode
```

Bounded at twice `hardware_concurrency()` so a typo doesn't wreck the
machine. Doesn't affect htslib's thread count (BAM/CRAM/BCF/FASTQ stay
on `--threads`).

# LociSSD specifics

LociSSD is a Parquet variant for sorted genomic intervals (its format
specification is not yet public).
`vv` detects it via the `lociSSD_manifest` key in the Parquet footer:

* Footer reads "Format: LociSSD".
* The derived `MaxEndSoFar` column is hidden from human-facing views
  (table, vh, TUI) but kept in `--tsv` / `--csv` / `--json` /
  `--parquet` output so the data round-trips losslessly.
* `-r chr1:78-99 file.lociss` uses the manifest + Parquet row-group
  statistics for pruning. No external index needed.

## `--validate`

Verify a LociSSD file is internally consistent — useful when integrating
a new writer or debugging a broken pipeline:

```sh
$ vv --validate peaks.lociss
Validating LociSSD invariants for peaks.lociss
  PASS  manifest present and parses (24 chromosomes)
  PASS  Chromosome column is string-like
  PASS  Start column is integer
  PASS  End column is integer
  PASS  MaxEndSoFar column is integer
  PASS  manifest covers all 1_245_318 rows contiguously
  PASS  rows are sorted by (Start, End) within each chromosome
  PASS  MaxEndSoFar matches running max(End) within each chromosome
  PASS  Chromosome labels match the manifest at every row

9 check(s) passed, 0 failed
```

Checks performed:

1. The Parquet file's `lociSSD_manifest` KV footer key exists and parses,
   with a `format_version` of 2, 3 or 5 (5 lists its chromosomes as a
   `chromosome_table`).
2. Required columns (`Chromosome`, `Start`, `End`, and in format 2
   `MaxEndSoFar`) exist with usable types (string / dict-of-string,
   integer). A format-3 or format-5 file must not have `MaxEndSoFar`.
3. Manifest per-chromosome `row_offset` values are contiguous from 0 and
   `sum(rows)` equals the Parquet `num_rows`.
4. Within each chromosome, rows are sorted lexicographically by
   `(Start, End)`.
5. Format 2: `MaxEndSoFar[i] == max(End[chrom_first..i])` (the spec's
   running max-end invariant; resets at each chromosome boundary).
6. The `Chromosome` label at each row matches the manifest's window
   for that row index.

Up to 5 violations per category are printed; any more are summarised
on the next line. Exit code is non-zero if any check failed, so
`--validate` is suitable as a CI gate after a writer change.

# bigBed / bigWig specifics

bigBed (`.bb`, `.bigBed`) and bigWig (`.bw`, `.bigWig`) are read via a
vendored copy of [libBigWig](https://github.com/dpryan79/libBigWig)
compiled into the binary — no external library dependency.

```sh
$ vv --schema tests/data/tiny.bb
Column       Type    Nullable
-----------  ------  --------
chrom        string  yes
start        uint32  yes
end          uint32  yes
name         string  yes
score        uint32  yes
strand       string  yes
signalValue  float   yes
pValue       float   yes
qValue       float   yes

File: tests/data/tiny.bb
Format: bigBed  |  Chromosomes: 2
```

For bigBed, the embedded **autoSql** definition is parsed into typed
Arrow columns. Common types map as follows:

| autoSql                          | Arrow                  |
|----------------------------------|------------------------|
| `byte` / `ubyte`                 | int8 / uint8           |
| `short` / `ushort`               | int16 / uint16         |
| `int` / `uint`                   | int32 / uint32         |
| `bigint`                         | int64                  |
| `float`                          | float                  |
| `double`                         | double                 |
| `char[N]` / `string` / `lstring` | string                 |
| `enum{...}` / `set{...}`         | string                 |
| `<type>[N]` / `<type>[field]`    | string (comma-list)    |

Range queries reuse `-r` and call `bbGetOverlappingEntries` /
`bwGetOverlappingIntervals` directly — no `.tbi`/`.csi` needed:

```sh
$ vv -r chr1:300-1100 tests/data/tiny.bb
$ vv --filter 'signalValue > 10' tests/data/tiny.bb
$ vv -r chr1:0-1000 tests/data/tiny.bw
```

bigWig schema is fixed: `chrom`, `start`, `end`, `value`.

`--bins N` summarises a bigWig instead of listing its intervals: each `-r`
window (or, without one, each chromosome) is split into N equal bins, and
each bin gets the `mean`, `min` and `max` of the bases that have a value and
`coverage`, the share of its bases that do (an empty bin: nulls). The values
come from the file's zoom levels when one is fine enough for the bin size,
so a genome-wide summary of a large track reads a few megabytes:

```sh
$ vv --bins 100 -r chr17:43000000-43200000 signal.bw --tsv
$ vv --bins 1 signal.bw --sort mean:desc        # one row per chromosome
```

# Examples by workflow

## Look at an inherited file first

```sh
vv --schema     huge.parquet         # what's in here?
vv --stats      huge.parquet         # row groups, codecs, sizes
vv --describe   huge.parquet         # min / max / nulls / distinct
vh             huge.parquet          # peek with the right shape for wide tables
```

## Quick region preview

```sh
vv -r chr1:1000000-1100000 variants.vcf.gz    # tabix VCF
vv -r chr1:78-99 peaks.lociss                  # LociSSD Parquet
vv -r chr1:78-99 calls.bcf                     # BCF with .csi
vv -r chr1:1000000-1100000 peaks.bb            # bigBed (no index needed)
vv -r chr1:0-1000 coverage.bw                  # bigWig
vv -r 'chr1:200,chr2:500-1500' regions.bed.gz  # multiple
vv -r chr1:1000-1100 --slop 500 peaks.lociss   # widen
vv --regions-file targets.bed peaks.lociss      # batch
```

## Convert formats

```sh
vv --parquet peaks.parquet                 peaks.bed.gz
vv --parquet vars.parquet --compression snappy   variants.vcf.gz
vv --tsv reads.fq.gz > reads.tsv
```

## Pipe through `jq`

```sh
vv --ndjson reads.fastq.gz \
    | jq 'select(.seq | length > 50) | .name'
```

## Filter + project + export

```sh
vv --parquet hot_peaks.parquet \
   --select Chromosome,Start,End,Score \
   --filter 'Score > 0.8' \
   peaks.lociss
```

## Random preview of huge file

```sh
vv --sample 100 huge.lociss      # 100 random rows in the TUI
vv --tsv --sample 1000 huge.parquet | head    # head of a random sample
```

## Diffs of data files in git

git shows a changed Parquet or BAM file as `Bin 4756 -> 5377 bytes`. A
textconv driver makes `git diff`, `git log -p` and `git show` compare the
rows instead. In the repository (or `~/.config/git/attributes` for every
repository):

```sh
printf '%s diff=vv\n' '*.parquet' '*.arrow' '*.bam' '*.h5ad' '*.sqlite' '*.xlsx' >> .gitattributes
git config diff.vv.textconv 'vv --tsv'
git config diff.vv.cachetextconv true      # convert each version once
```

`vv --tsv` writes the first tab of a file with several: for AnnData its
summary (matrix shape and encoding, obs / var sizes), for a database or
workbook its first table or sheet. With the driver set, `git diff --stat`
still counts the files as binary; `git diff` prints the changed rows.

## Data files in `less`

`less` runs an input filter set in `LESSOPEN`. A `~/.lessfilter` script
(lesspipe.sh and Debian's lesspipe run it first, and fall back to their own
handling when it prints nothing) can hand data files to vv:

```sh
#!/bin/sh
# ~/.lessfilter (chmod +x): data files as a vv table, the first 1000 rows
case "$1" in
    *.parquet|*.arrow|*.feather|*.orc|*.h5ad|*.h5|*.hdf5|*.loom|*.bam|*.cram|\
    *.bcf|*.bw|*.bigWig|*.bb|*.bigBed|*.sqlite|*.duckdb|*.xlsx|*.ods|*.npz|*.rds|*.RData|*.pod5)
        exec vv -t -n 1000 --color=always "$1" ;;
esac
exit 1
```

Without lesspipe, `export LESSOPEN='|~/.lessfilter %s'`. Add `-R` to
`LESS` for the colours. The bound matters: the table view lays out the rows
it prints, so `-n 0` (every row) holds the whole table in memory (5 GB for
2.2 million GENCODE rows, against 37 MB for `-n 100`). For the whole file
page `vv --tsv FILE | less -S`, which streams, or open it in `vv`'s
interactive viewer.

# Building and installing

See `INSTALL.md` for the complete matrix (`.deb`, `.rpm`, static binary,
macOS tarball, Windows `.msi`, the AUR, source build). The Windows
build has no interactive terminal viewer (`-i` is ignored with a note); `vvg`
takes its place there. On Arch Linux, `yay -S vv vv-gui` installs from the
AUR. vv is **not** published on Bioconda or Homebrew — those recipes exist in
`packaging/` but have not been submitted.
Quick start:

```sh
# Build from source
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
sudo cmake --install build

# Or install the portable static binary (release assets carry the version)
ver=1.41.1
curl -L https://github.com/balwierz/vv/releases/download/v$ver/vv-$ver-linux-x86_64.tar.gz | tar -xz
sudo install vv-$ver-linux-x86_64/vv /usr/local/bin/
```

# Where to look next

* [Project README](../README.md) — quick install + feature highlights.
* [`man vv`](../man/vv.1) — flag reference.
* [`CHANGELOG.md`](../CHANGELOG.md) — release notes.
* [`TODO.md`](../TODO.md) — the planned-feature backlog.

# Citing vv

`vv --cite` prints the citation for the installed version, as a line of
text and as a BibTeX entry:

```
$ vv --cite
Balwierz P. vv: universal genomic file viewer. Version <version>, <year>.
https://github.com/balwierz/vv
DOI: 10.5281/zenodo.23365944

@software{vv,
  author  = {Balwierz, Piotr},
  title   = {vv: universal genomic file viewer},
  version = {<version>},
  year    = {<year>},
  url     = {https://github.com/balwierz/vv},
  doi     = {10.5281/zenodo.23365944}
}
```

The DOI is Zenodo's concept DOI for vv: it resolves to the latest release,
and each release also has a DOI of its own on the Zenodo page. The same
record is in [`CITATION.cff`](../CITATION.cff), which GitHub offers as
"Cite this repository".

# Reporting bugs

Open an issue at <https://github.com/balwierz/vv/issues>. Include
`vv --version`, the OS / distribution, the command line, and (if
possible) a minimal input that reproduces the problem.

# License

MIT. See [`LICENSE`](../LICENSE).
