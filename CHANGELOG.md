# Changelog

All notable changes to `vv` are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/).

## [Unreleased]

## [1.41.1] - 2026-12-29

### Fixed
- The viewers took 6 s to show the first rows of a VCF with thousands of
  samples (1000 Genomes chr22: now 0.2 s). To number the file's lines for
  `--on-bad-row`, which they turn on, vv looked for the first record by its
  text, and one longer than 8 KB was never found. The line numbers of
  `--bad-rows` read 0 for such a file, and for a VCF with CRLF line ends.
- The first rows of a wide VCF in the table view, `-n` and `--schema` took
  twice as long as in 1.39: the block parsed for them grew with the number of
  samples. A preview now parses the rows it shows and few more: 20 records of
  that file in 0.12 s and 122 MB instead of 0.55 s and 390 MB, with
  `--select CHROM,POS` 0.10 s instead of 0.74 s.
- vvg offered a Region for 2bit files, whose reader has none and showed the
  whole file.
- Timestamps outside 1677 to 2262 were shown as other dates (`9999-12-31` as
  1816) in Parquet INT96 and ORC columns. Such a column is now read in
  microseconds. INT96 columns are, unless their values have nanosecond digits
  or Arrow wrote them and all fit; in a directory of Parquet files, always.
  ORC files written in UTC no longer need the system's time zone database to
  show timestamps (an error on Windows).
- `--stats` counted only the first stored column of a nested Parquet column, so
  the sizes did not add up to the file's. They are now the sum; the nulls of a
  nested column are shown as unknown rather than as those of one part.
- Arrow run-end-encoded and list-view columns were shown as Arrow's debug text,
  and `--filter` and `--parquet` failed on them. They are now plain
  values and lists. A record batch that would expand to more than 2^28 values
  or 1 GiB is refused.
- NDJSON and JSON arrays: a key first seen after the first 16 MiB, or a value of
  another type there (`1`, then `1.5`; a date, then text), stopped an export or a
  report with an error. Both, and the viewers for files up to 1 GiB, now take
  the columns from every record.
- CSV, TSV and BED files whose lines end in a lone CR (old Mac exports) were
  read as a single line.
- A cell of an R list column was cut at 200 characters, in exports too, and a
  longer string in one was dropped whole. It is now complete. Dates, times and
  64-bit integers in such a cell were shown as raw numbers, and a list or data
  frame as nothing: they now read `2024-02-29` and `{a: 1, b: [2, 3]}`.
- Zarr v2 arrays with filters were refused. delta, fixedscaleoffset, quantize,
  astype, bitround, packbits, shuffle, categorize, the checksums (crc32, crc32c,
  adler32, fletcher32) and a compressor used as a filter are now undone; an
  array with another one keeps its type in the hierarchy, and the error names it.
- NumPy arrays in big-endian byte order were refused, and so were structured
  (record) arrays, which now have a column per field.

## [1.41.0] - 2026-12-26

### Added
- `--filter` (and `&`, vvg's Filter box) takes parentheses and `not`, and
  compares two columns: `QUAL > 30 and not (end < start or FILTER == "q10")`.
  Several `--filter` options must all hold; the last one used to win.
- A filter on a list column holds when any of its values matches, as in
  bcftools: `AF > 0.05`, `AD == 0`. It was refused.
- A `.txt` file, or one with an unknown extension, opens as a table when every
  line has the same number of tabs (Kraken reports, featureCounts, Excel's
  Unicode text). `--text` and vvg's *As text* show the lines. `.log` stays text.
- `--describe --tsv` / `--csv` print a row per column with every digit, and
  `--describe --md` a Markdown table. The three printed the aligned table.
- SQLite views open as tabs after the tables.
- Picard interval lists (`.interval_list`) and the metrics files of Picard, GATK
  and fgbio, which are found by their first line whatever their name: tabs
  `metrics` and `histogram`.
- UCSC chain files (`.chain`): tabs `chains` and `blocks`, the blocks with their
  positions on both genomes. PSL alignments (`.psl`, `.pslx`).
- PLINK 1 genotypes: a `.bed` opens with the `.bim` and `.fam` beside it in the
  columns of a VCF, a `GT` per sample, so `--samples`, `--gt-stats`, `--filter`
  and `-r` work. It was refused.
- Flow cytometry files (`.fcs`, FCS 2.0 to 3.2): tabs `events`, `parameters` and
  `keywords`.
- `Y` in the viewer (copy as a vv command) includes `-d`, `--header` and
  `--text`.

### Changed
- `--expand INFO`: `Integer` and `Float` fields with several values
  (`Number=A`, `R`, `G`, `.`) are lists of numbers, as FORMAT fields are, and
  no longer text. `--tsv` prints `[0.1, 0.2]` for `0.1,0.2`.
- A filter with an unclosed quote is an error.
- A number padded with blanks in the first row of a CSV / TSV no longer makes
  that row the header.
- `--filter` patterns (`~`, `!~`) run with RE2: a search of GENCODE's
  attributes, 2.2 M rows, takes 0.6 s instead of 14 s, and one of a 300 kb
  sequence 0.01 s instead of minutes. The language is unchanged: lookahead,
  backreferences and rare escapes still run with the previous engine. RE2 is
  a new, optional build dependency (`-DVV_WITH_RE2=OFF` leaves it out).
- `--parquet` gathers small chunks into row groups of up to 1 M rows or 128 MB:
  GENCODE's GFF3 gives 9 row groups instead of 495, a bigWig 52 instead of
  1,642, and the files are 6 to 26 % smaller. A conversion holds up to one
  such group more in memory (GENCODE: 318 MB instead of 193).
- `--fingerprint` uses the processor's SHA-256 instructions (x86 SHA-NI,
  ARMv8): 1.1 s instead of 4.0 s for a 2.2 M-row table.
- `--distinct` compares rows by a 128-bit hash, and an export writes them as
  it reads: 2.2 M distinct rows of a Parquet file take 0.5 GB instead of
  6.2 GB and 2.0 s instead of 5.2 s. Delimited text input still holds the
  distinct rows (4.5 GB instead of 6.8).
- `--gt-stats` counts on several threads: 2,504 samples at 10,000 sites take
  0.3 s instead of 0.6 s.
- `--md` formats on several threads: 1.9 s instead of 6.4 s for 2.2 M rows.

### Fixed
- A bigBed file whose autoSql declares arrays (BED12, gene predictions) exports
  to Parquet and Arrow. The columns were declared as lists and held text, which
  the writers refused.
- macOS: a `~` pattern or a search that backtracks too far ended vv; the value
  counts as not matching, with a warning.
- An EMBL `ID` line without a name crashed vv, as did a bigWig / bigBed file
  whose chromosome list names one twice. Other damaged bigWig / bigBed files
  could read or free memory that is not theirs.

## [1.40.1] - 2026-12-25

### Fixed
- `--diff --key` on tables with categorical (dictionary) columns could crash:
  several threads built a column's dictionary at the same time.
- bigBed: a `float` or `double` value below the smallest one the type holds
  (a p-value of `1e-50`) crashed vv; it reads as 0. The colour of a BED9 file,
  declared `uint reserved`, is text: `255,0,0` was shown as `255`. A number
  that does not fit its declared type is null.
- vvg: closing a JSON tree tab, or quitting, while a table opened from it was
  still reading could crash.
- `-r` on a tabix-indexed TSV / CSV: with a header line that has no `#`, the
  whole file came back, or the first matching row became the header.
- `-r` on a VCF without an index: a `<DEL>`, `<DUP>`, `<INV>` or `<CNV>` with
  `SVLEN` and no `END` covers its length, and an `END` before `POS` is
  ignored, as with an index.
- A compressed text file is told by its first bytes: a bgzipped GFF or VCF
  without `.gz` in its name gave wrong rows or a parse error. ENCODE peak
  columns keep their names under `.bgz`, `.zst`, `.xz` and `.bz2`.
- PLINK `.bim` / `.pvar` / `.fam` / `.psam`: chromosomes, IDs and alleles are
  text (a file over 16 MiB failed at the first `X`), so a filter on them needs
  quotes: `CHROM == "1"`.
- A `.wig` of whole numbers with a later decimal failed with `not int64`.
- Whole real numbers below 1e15 are printed in digits: `300000`, not `3e+05`.
  This applies to every format; BED and GTF scores of files over 16 MiB were
  the case that showed it.
- UTF-16 tables with a byte-order mark are read, from files and pipes.
- `--on-bad-row` and `--bad-rows` work on stdin.
- A file of number pairs with an unknown extension could open as a PHYLIP
  alignment.
- `--filter` compares decimal columns digit by digit: `d == 12345678901234567891`
  matched its neighbours too.
- `--filter 'AF > 0.05'` on a text column no longer recommends the quoted form,
  which compares text; the `--expand INFO` example filters on `DP`.
- `--describe`: exact minimum and maximum for decimals, nanosecond timestamps,
  dates, times and durations; times of day as times; percentiles of a column
  with infinities (they were `nan`); `-` instead of `inf` / `-inf` for a column
  of `nan` only. The same in vvg's Column tab.
- `-n` with `--tail` or `--sample` shows the first rows of what they keep; it
  was ignored.
- Several columns with one name: `--diff` pairs them in order (a file differed
  from itself), and vvg's export and copied command and the terminal viewer's
  `:w` and `Y` keep each in its place. `--sort 3-3` names a column by position,
  as `--select` does.
- `--gt-stats` counts a genotype with one missing allele (`./1`) as missing, as
  bcftools does; its called allele stays in `AC` and `AN`.
- `--json` writes half floats as numbers. `--md` escapes `*`, backticks,
  backslashes, `_` at the edge of a word and the `<` of `<DEL>`.
- `--compute` reads `uint64` values above the `int64` range (they were null); a
  result that a `uint64` column takes part in and that cannot be negative is
  `uint64`. `min` and `max` give `nan` when any operand is `nan`, in any order.
- `--expand attributes` on a GTF joins the values of a repeated key
  (`tag "basic"; tag "CCDS"` gives `basic,CCDS`); only the first was shown.
- `--tags`: a tag stored as an integer in some records and as a float in others
  is a `double` column (the other kind was null). A later value the column
  cannot hold is an error naming the `--types` that reads it, which now applies
  to tag columns. The same mix in a PAF no longer stops the read.
- `--pileup` writes `~` for base qualities above 93 and for reads without
  qualities, as samtools does; `--decode-pileup` counts the `#` that
  `samtools mpileup --reverse-del` writes for a deletion on the reverse strand.
- `--pileup` works on a SAM file; it was ignored.
- xlsx / ODS: a column with a text cell that a number, boolean or time would
  not print back (`2310009E13`, `1.10`, `007`, `TRUE`, `10:30`, ids past 2^53)
  stays text, wherever in the sheet the cell is. `2310009E13` became
  `2.310009e+19`. Text such as `12` or `2024-01-05` is still typed.
- xlsx: number formats of conditional formatting no longer turn numbers into
  dates. ODS: a cell keeps its line breaks and repeated spaces, and a comment
  is not part of its text.
- R: matrix and data-frame columns of a data frame are shown as `z.1`, `z.2` or
  `z.name`, as R prints them; `table()` and `tapply()` results show their labels.
- HDF5 / Zarr: boolean matrices (AnnData `X`, `layers`, `obsm`) are read, and
  boolean values in `uns` show as `true` / `false`. AnnData without `X` shows
  the rows of `obs` and `var`, not 0. A `uint64` fill value above the `int64`
  range is kept.
- MuData: the joint `obsm`, `varm`, `obsp`, `varp` and `uns` get tabs, and
  `--matrix long` applies.
- NumPy: `float16` arrays are read.
- Terminal viewer: after `--sort` by several columns, `--distinct`, `--sample`
  or `--tail`, `:w` writes the rows shown, `Y` copies the options they were
  made with (it copied `'<sorted FILE>'`), and `:region` works.
- Terminal viewer: `:100` and `100G` go to the row numbered 100 under a sort or
  a filter too, or say that the filter hides it. `/` skips hidden columns.
- vvg: another slice of an array keeps the filter and the sort; the rows were
  unfiltered under a Filter box that showed the filter.
- vvg: *Filter to* / *Exclude* take up to 10,000 different values, and say so
  above that; values after the first 200 were left out.
- vvg: *Go to Row* takes the number in the row header, under a sort or a filter
  too. It went to the row numbered one less.
- vvg: *Reload* reads a JSON tree's file again. A find without a match and a
  canceled filter keep the cursor's row. Copied cells with a line break or a
  tab are quoted. Find skips hidden columns. The note that a file goes on is
  taken away once all of it is read, and the Row page is cleared when no row is
  left. A double click in a plot finds its cell while `obs` is being filtered.
- Windows: `vv FILE | head` exited with 1 and an error when the reader of the
  pipe stopped early.
- `--contigs` finds BAM, CRAM, SAM, VCF and BCF by content, whatever the name.

## [1.40.0] - 2026-12-24

Three changes can alter the output of existing commands: a row that overlaps
several `-r` windows comes once, a contig the file does not have gives a note
and no rows instead of an error, and AnnData `obs` / `var` columns come in the
data frame's order.

1.39.1 was tagged but never published. Its fixes are in this release; the
1.39.1 section of `CHANGELOG.md` lists them.

### Added
- `--slice N`: a NumPy array of three or more axes opens at slice N of its
  leading axis, for exports and reports too, which read slice 0 only. In both
  viewers the exports, the copied command, the column statistics and a reload
  are of the slice shown (`vvg --slice N` as well).
- `--expand CSQ`, `ANN`, `BCSQ`: the transcript annotations of VEP, SnpEff and
  `bcftools csq` as one column per subfield (`CSQ.SYMBOL`, `CSQ.Consequence`,
  …), values joined over transcripts as `bcftools +split-vep` joins them.
  `--per-transcript` gives one typed row per transcript. `--expand INFO,CSQ`
  unpacks both. vvg offers the same choice under its tab bar, and takes
  `--expand` and `--per-transcript`.
- vvg: *Plot* on an AnnData / MuData `obsm` tab draws the cells, coloured by a
  column of `obs` or by a gene. Zoom, pan, hover for the cell's name, click for
  its `obs` row.
- `--diff --key COL[,COL]`: match the rows of two tables by key instead of by
  place. Lists the keys only one of them has and the cells that differ under
  the same key; a repeated key is an error.

### Changed
- `-r`, `--regions-file` and vvg's Region: a row that overlaps several
  windows comes once in every format. Tabix text, BCF, Parquet, LociSSD,
  bigWig and bigBed gave it once per window. Rows come in the order of the
  file, whatever the order of the windows. A FASTA and `--bins` still answer
  each window by itself.
- A contig the file does not have is named on stderr (in vvg, in the options
  bar) and gives no rows, exit code 0, in every format. It was an error in tabix text, BCF, BAM and CRAM,
  which ended a query with other windows as well, and silent elsewhere. An
  absent FASTA sequence stays an error.
- `--heatmap` draws the rows `--filter` keeps and the columns `--select`
  names; both were ignored.
- Exports of wide VCF files: 30,000 records of 2,504 samples take 1.2 s
  instead of 7.4 s and 580 MB instead of 750 MB as TSV. `--expand` reads each
  packed cell once, not once per key (120 keys, 20,000 records: 4.5 s to
  0.1 s).
- `--sort` with `-n`, and in the table view, holds only the rows it shows, and
  of a Parquet file reads the other columns only for those: the last 10 rows
  by position of GENCODE (2.2 M rows, 26 columns) take 0.08 s and 0.2 GB instead of 1.7 s
  and 4.8 GB. `--tail` and `--sample` read only the columns `--select` names,
  and `--tail` of a VCF with 2,504 samples takes 0.35 s instead of 6.4 s.
- AnnData `obs` and `var` columns come in the data frame's own order
  (`column-order`), as anndata shows them, not by name.
- Loom `cells` / `genes` and Cell Ranger `features` / `barcodes` page through
  every row; the viewers stopped at 1,000. A two-dimensional Loom attribute
  (an embedding) is a column per dimension (`UMAP.1`, `UMAP.2`); it was left
  out.
- An HDF5 compound dataset (a PyTables / pandas table, a structured array,
  complex numbers) is a table with a column per field. It was one column of `?`.
- xlsxio is no longer a dependency: vv reads `.xlsx` itself, with the minizip
  and expat it uses for `.ods`.
- A run that prints and exits holds 4 batches of a file it reads front to
  back, not 64: `--tsv` of a 3.2 M-record BAM needs 210 MB instead of 990 MB.

### Fixed
- Windows: the Markdown viewer finds the pictures next to a file named by a
  path with backslashes, and `--diff` names such files without the directory.
- vvg: the tint of the cursor's column was missing on shaded rows in some
  styles and stayed on frozen columns after the cursor had left them; the
  status bar stayed empty after a short message; a long column name left the
  Details panel no room for the values.
- `--describe` and `--value-counts` printed a report over part of the rows
  before the full one when a file was read again with a wider column type.
- Terminal viewer: `:w` and `Y` after `vv --tab NAME` wrote and copied the
  file's first tab, not the one on screen.
- A CSV / TSV on standard input or a pipe is read as the file is: without a
  header its first row was taken for one, `--header off` had no effect, `007`
  became 7, and a table with R's row names was an error.
- `007` below the first 200 rows of a CSV / TSV became 7, as did numeric names
  in a BED; integers from 2^63 on lost digits (`18446744073709551615` was
  printed as `18446744073709551616`).
- CSV and TSV text in Latin-1 / Windows-1252 is converted; the column was
  binary, printed as hex. The other text formats stopped with an error.
- BED, peak, bedGraph and GFF files whose scores are whole numbers for the
  first 16 MiB and real, or `.`, later: the read stopped there.
- A binary file with an unknown extension opens by its content, as it did from
  a pipe; so do a VCF, GFF and SAM with a header. `.sam.gz` is read as SAM, it
  was shown as text. `--tags` reads a SAM from standard input.
- Excel: a cell formatted as a date or time is one (`2024-02-28`, it was the
  serial number `45350`), with both of Excel's date systems, and booleans are
  `true` / `false`, not 1 / 0. An empty first sheet no longer ends the run:
  the first sheet with a value opens, and empty sheets get no tab. Codes such
  as `007` stay text wherever in the sheet they are.
- vvg: a tab reloaded again before it was read, or closed and reopened as the
  only tab, keeps its filter, sort, hidden columns and cursor; a reload fits
  the columns of a filtered tab, and leaves text typed in the Filter box; the
  Cancel button stays while any tab works; Find matches a number typed
  without digit grouping; a position copied from a BED, VCF, GFF or BAM is
  plain digits.
- Terminal viewer: a text column right of the first screen is as wide as its
  cells, not as its header; the mouse wheel scrolls also when the cursor is at
  the edge of the screen; a click on a header puts the cursor on that column;
  a new filter shows its first row; the detail pane names the row number the
  table shows; `y` copies an integer without digit grouping, and reads only
  the cursor's cell.
- `-r` accepts thousands separators (`chr1:1,000-2,000`), a space after the
  comma between windows, contig names with colons (`HLA-A*01:01:1-100`) and,
  in braces as in samtools, any name (`{odd,name}:1-100`).
- HDF5 and Zarr: elements that vv does not read (opaque, references,
  variable-length arrays) are an error; they printed as `?`, exit code 0.
- HDF5 files with thousands of groups list them in one pass (8,000 at the
  root: 0.66 s to 0.11 s).
- `--regions-file` with many windows: unindexed text, GenBank and `--pileup`
  look up each row's windows by binary search (10,000 windows on a BED of
  500,000 lines: 4.2 s to 0.06 s).

## [1.39.1] - 2026-12-23

Fixes for results that were wrong without a message, and for crashes. Some
commands that ran are now errors: a filter that cannot match its column, two
outputs in one run, an option value or a `--regions-file` line that vv cannot
read.

### Fixed
- A double quote in SAM, VCF, GFF, BED, PAF, mpileup, pairs, BEDPE and BLAST
  text is an ordinary character. A field that began with one (a base quality
  of 1, for instance) was read as a quoted field: records were joined or lost
  characters, or the read failed. CSV, plain TSV, GCT and MAF keep quoted
  fields.
- CSV / TSV: a newline inside a quoted field no longer ends the row where the
  reader cuts its input into blocks (`Expected N columns, got M`), and
  `--on-bad-row skip` / `null`, the viewer's default, no longer drops such
  rows or, in TSV, rows with a quoted tab.
- `--filter` (and vvg's and the terminal viewer's filter): integers compare
  exactly. Those past 2^53 matched their neighbours in `in (…)` and against a
  fraction, and uint64 values past 2^63 could not be written. float16
  columns can be filtered.
- `--filter`: what cannot match is an error instead of 0 rows: a text
  operator on a column that is not text, a comparison on a list, struct or
  map, a value or `in (…)` member that is not wholly a number or date
  (`1.5abc` was read as 1.5, `day > 2024-01-01` as 2024), and a trailing
  `AND` / `OR`. An unquoted date and
  numbers below 2.2e-308 are accepted.
- `--expand INFO`: a value that only begins with a number (`12abc`) in an
  Integer or Float field is null instead of that number.
- Sorting (`--sort`, vvg, the terminal viewer) compares integers, uint64,
  timestamps and decimals exactly instead of as doubles, a categorical
  column of numbers by number instead of by text, and puts NaN after every
  number: a column with NaN came out in no order. The terminal viewer's `s`
  keeps the file's order among equal values, as `--sort` does.
- `--sort` with a `--select` of positions, ranges, exclusions or type classes
  (`2-3`, `!id`, `@numeric`) writes the columns the same `--select` gives
  without it. The sort dropped the other columns first and the positions were
  then counted among those left: `--sort c --select 2-3` wrote column `c` alone.
- AnnData (`.h5ad`, `.zarr`): nullable integer and boolean columns of obs and
  var are shown, with their missing values; they were left out without a
  message. A column in an encoding vv does not read is named on stderr.
- HDF5, Zarr: uint64 values past 2^63 are exact. HDF5 ones were cut to 2^63 - 1
  and Zarr ones came out negative; uint64 data is now typed `uint64`.
- `--diff`, `--distinct`, `--info` and `--heatmap` on a Loom or 10x cells /
  genes tab use every row; they used the first 1,000, so files that differed
  further down were reported as the same. `-n` above 1,000 shows that many
  rows, `-n 0` all.
- **R matrices stored as one triangle.** A symmetric `Matrix` object showed
  zeros in the half that is not stored, a unit-triangular one showed zeros on
  its diagonal, and packed matrices were not shown. All of them read as R
  prints them, also with `--matrix long`.
- **SQLite columns take their type from the values they hold.** Text in a
  column declared `INT` read as 0 and 3.5 as 3; both are kept now (the type is
  that of the first 100,000 rows; a later value that does not fit is an error
  naming the row). `NUMERIC` / `DECIMAL` columns that hold numbers are numbers,
  and undeclared columns that hold text are text. Generated columns are shown;
  before, they shifted the columns after them.
- **`--pileup`: insertions next to a deletion.** The inserted bases after a
  deletion were read one base too far, and a deletion right after an insertion
  was left out. The output matches `samtools mpileup`.
- **Files with a header and no records** (VCF, SAM, GFF / GTF, `.mtx`, BED) are
  empty tables; they were an error.
- **BED: `#`, `track` and `browser` lines anywhere** in the file are skipped;
  in the middle they were an error or became records.
- A cell that an AnnData or Cell Ranger sparse matrix stores twice is the sum
  of its entries, as in scipy and anndata; the last entry was shown.
- An export of a NumPy array with three or more axes says on stderr that it
  holds the first slice only.
- **`-r` on Parquet** works with integer, binary, string-view and dictionary
  chromosome columns and float positions, which gave 0 rows, and refuses
  columns that cannot hold them. `chr1` finds `1` and the reverse, as for the
  other formats; also in bigWig, bigBed and version 3 LociSSD files. `uint32`
  positions past 2^31 are found. A row without a position is in no bounded
  window.
- **`--regions-file`** may be compressed and separated by spaces. A line that
  is no window is an error naming it, and a file with no window gives no rows;
  all of these gave the whole file.
- A window of no bases (`chr1:0-0`) gives no rows; on an indexed file it gave
  the whole chromosome. An end before the start is an error.
- `-r` on a tabix-indexed file reports a damaged block instead of ending the
  output there with exit 0.
- **Output that cannot be written** (a full disk) is an error with exit 1; it
  was exit 0. A reader that closes the pipe early (`| head`) is not an error.
- `--tail`, `--sample` and `--distinct` apply before `--describe`, `--count`
  and `--value-counts`, which reported on the whole file.
- Two outputs in one run (`--tsv --parquet F`, `--count --describe`) are an
  error; one of them was dropped. So is an option value that is not wholly a
  number: `-n abc` showed every row.
- `-t`, `--vertical` and `--count -r` exit 1 when a part of the file cannot be
  read.
- `--describe` and vvg's column statistics show the minimum and maximum of an
  integer column with every digit.
- `--csv` of one column writes an empty value as `""`: CSV readers skip the
  blank line it was.
- **vvg: Filter or Find entered while a tab loads** is applied once it has
  loaded; the filter crashed vvg (and the file managers' preview), and the
  find reported no match. A find entered during a filter or sort follows it.
- vvg: a file that changes on disk while a context menu is open is read again
  after the menu closes; choosing from the menu crashed.
- vvg: frozen columns follow a column's resize, hide and move and the zoom.
- vvg: canceling a filter or sort leaves the previous one in the Filter box,
  the header, exports and *Copy Command*; they took the canceled one.
- **Terminal viewer: a number wider than its column** ends in `…`; it lost its
  first digits, so 9_182_736_455 in a narrowed column read as 6_455. Text is
  cut between characters, not inside one.
- Terminal viewer: windows of one to three columns no longer stop it.

## [1.39.0] - 2026-12-07

### Added
- vvg: zoom. *Ctrl++* / *Ctrl+=* and *Ctrl+-* change the text size of the
  tables, their headers, the JSON tree and the Details panel in steps from
  50% to 300%, *Ctrl+0* restores the desktop's size, and *Ctrl*+wheel over a
  table zooms as well. Row heights and column widths follow; menus, toolbar
  and tab bar keep the desktop's font. The level is saved.
- vvg: keys for tabs (*Ctrl+Tab* / *Ctrl+Shift+Tab*, *Ctrl+PgDown* /
  *Ctrl+PgUp*, *Alt+1* … *Alt+9*), for the previous Find match (*Shift+F3*,
  *Shift+Enter* in the box), *Esc* to leave a box for the table, *F11* for
  full screen and *Ctrl+R* for Reload.
- vvg: *View ▸ Cursor Column* runs a header's menu commands on the cursor's
  column from the keyboard: sort (*Alt+Up* / *Alt+Down*, with *Shift* as a
  further key), *Hide Column* (*Ctrl+H*), *Freeze Columns up to Here*
  (*Ctrl+P*), *Fit Column Width* (*Ctrl+Shift+A*), *Column Statistics*
  (*Ctrl+I*). New commands: *Go to Column…* (*Ctrl+Shift+G*), *Show All
  Columns*, *Reset Column Widths*.
- vvg: *Edit ▸ Settings…* (*Ctrl+,*), one page of preferences applied as
  they are changed: the font of the data views (the desktop's, its
  fixed-width one or any family), zoom, row spacing (compact, normal,
  roomy), row shading, whole numbers as `1_000_000`, `1,000,000` or
  `1000000`, the widest column when a tab opens (10 to 500 characters),
  reading a file again by itself when it changes on disk, and the toggles
  and memory limits that were in the View menu.
- libvvcore: `set_digit_separator()` sets the character `digits_with_sep()`
  and the cell formatters group integers with (0: no grouping). The `vv`
  command line does not change it.

### Changed
- vvg: *View ▸ Memory Limits…* moved to *Edit ▸ Settings…* (Memory).

## [1.38.0] - 2026-12-04

### Changed
- The table (`-n`, `--vertical`) and the viewer format a list, map or
  struct cell only as far as its column shows, instead of formatting every
  element and then cutting the text. A Parquet file of 256 rows with five
  1,920-float vector columns: `vv -n 256` 0.58 s -> 0.02 s, and a key in the
  viewer 37 ms -> 1.5 ms (median; slowest 164 ms -> 2.4 ms). Output
  unchanged; `y`, exports and filters still use the whole value.
- vvg formats a long cell only as far as the table can show it: 512 bytes
  in the table and the Row dock (a list ends `, …)`), 4,096 in its tooltip.
  The text of the cells on screen is kept between paints, and a search
  highlights a cell by its whole value, once. Column widths at open are
  measured on the first 128 bytes of each sampled cell (the whole cell only
  when that ends near the 50-character cap), with the same widths as before.
  The same 256 x 5 x 1,920-float file: open (headless, to widths planned)
  1.73 s -> 0.08 s; 80 full repaints while scrolling across it 27.5 s ->
  0.91 s. *Ctrl+C*, filters, *Find* and exports use the whole value; bases,
  qualities and AnnData summary tabs are shown whole. The KDE thumbnailer
  formats only the 256 bytes it draws of a cell.

## [1.37.0] - 2026-12-03

### Added
- **Wrapped rows in the viewer.** `w` lays a cell wider than its column
  out on up to 8 lines of the column's width: a list, tuple or map breaks
  after an element, other text at a space, and a cell that needs more
  ends in "…". A row is as tall as its tallest cell; numbers, booleans
  and a column cut by the screen edge stay on one line. The cursor's row
  is kept whole on screen, PgUp / PgDn / Ctrl-D / Ctrl-U move by the rows
  shown, and the status bar counts those rows. `w` again returns to one
  line a row; the setting is per tab.

### Changed
- `-n N` with `--tsv`, `--csv`, `--delimiter` or `--md` writes its rows a
  block at a time once they exceed 4 M cells (rows x columns), instead of
  reading all N rows into one table first. `--tab X -n 20000 --tsv` of a
  28,523-gene AnnData matrix: 63.6 s / 5.6 GB -> 15.1 s / 170 MB; `-n
  1000000 --tsv` of a 2.2 M-row Parquet file: 1.85 s / 1.35 GB -> 0.35 s /
  372 MB. Output unchanged.
- An AnnData CSC matrix (`X`, `raw.X`, layers) shows every row, not the
  first 1,000: the tab is `X`, no longer `X (preview)`. Each column the view
  reads is read once, as its stored (row, value) pairs sorted by row, and
  kept within 256 MiB, so a block of rows is a binary search per column; a
  read whose columns hold more (a full-width export) goes through the
  in-memory CSR transpose exports used before. 100,000 x 20,000 gzip CSC,
  2 % stored: a 20-column `--tsv` pass 1.55 s / 604 MB -> 0.06 s / 38 MB,
  one column 1.53 s -> 0.02 s; a full `--tsv` 29.6 s -> 28.8 s, output
  unchanged.
- HDF5 datasets get a raw chunk cache sized to one band of their chunks
  across the full width (2 to 64 MiB) instead of a fixed 2 MiB, so a
  compressed matrix whose chunks a row block cannot hold no longer
  decompresses the same chunks once per block. gzip 50,000 x 3,000 float
  matrix: in 1,024 x 1,024 chunks a 20-column pass 2.48 s -> 0.32 s and a
  full `--tsv` 8.01 s -> 2.91 s; in h5py's default 782 x 47 chunks a full
  `--tsv` 6.91 s -> 2.76 s. Output unchanged.
- A deflated `.npz` member (`np.savez_compressed`) is inflated from the
  mapped archive with checkpoints: the inflate state at a deflate block
  boundary, kept every 4 MiB of the member (1/1024 of a member over 4 GiB)
  the first time the stream passes. A range behind the stream restarts from
  the nearest one instead of from the member's start, so scrolling up or
  stepping back a slice no longer inflates the member again. 64 x 2000 x
  2000 int32 (1.0 GB inflated, 246 MB archive) in the viewer: to the last
  slice 1.61 s -> 1.02 s, each step back from it 1.2 s -> 0.02 s, to slice
  31 0.61 s -> 0.01 s; 3 MB more heap, and the archive's pages are mapped
  as they are read.
- A wide read of an AnnData CSC matrix (a full-width export, `--matrix
  long`) whose transposed entries exceed 2 GiB no longer holds them all in
  memory (12 bytes per stored value). The transpose writes them to a
  temporary file under `$TMPDIR` (16 bytes per stored value, removed when
  vv exits), grouped into bands of rows of at most 2 GiB, and reads one
  band back at a time. 4,000,000 x 2,000 CSC with 400 M stored values,
  `--matrix long --tsv`: 13.0 s / 5.1 GB peak RSS -> 13.5 s / 2.5 GB, and
  it completes under a 3 GiB memory limit; output unchanged.
- Region queries (`-r`, `--regions-file`) on LociSSD and plain Parquet do
  less work per window:
  - the overlap test compares the chromosome without building a string per
    row, its result is kept from the counting pass (a window with no rows is
    not decoded again), and windows are counted in row-group order;
  - a LociSSD file's row groups are also skipped by their `End` maximum, so
    a format-3 file (no `MaxEndSoFar`) no longer reads a chromosome from
    its first row group up to the window;
  - with a Parquet page index, the pages whose `Start` minimum is at or
    past the window's end or whose `End` maximum is at or before its start
    are dropped, and rows that fit in a few pages are decoded from those
    pages alone (flat columns), not from the whole row group.

  10 M intervals in 1 M-row groups, 1,000 windows of 10 kb in random order,
  `--regions-file w.bed --tsv`: with 16,000-row pages 42.4 s / 362 MB ->
  1.24 s / 231 MB (34 columns: 23.5 s / 934 MB -> 0.87 s / 172 MB); as the
  Loci writer on pyarrow 22 stores it (two pages of `Start` per row group)
  25.7 s -> 8.9 s, and 16.4 s -> 2.7 s with the windows sorted. One window:
  0.10 s -> 0.01 s with small pages, 0.04 s -> 0.03 s without. A window at
  the end of a 5 M-row chromosome: 0.27 s -> 0.07 s. Output unchanged.
- Ctrl-C (and SIGTERM / SIGHUP) ends the viewer at once when it is in the
  middle of a read, a sort or a `:w` export, with the terminal restored. The
  signals were blocked for the length of the call, so vv ended only when
  the call returned: 2.8 s after Ctrl-C during the first paint of an HDF5
  matrix stored as one 1.2 GB gzip chunk, 0.03 s now.

### Fixed
- A LociSSD file of format 5 (more than 1,024 chromosomes: the manifest
  lists them as a `chromosome_table`) answers `-r`; it stopped with "Cannot
  parse LociSSD manifest". A manifest of a `format_version` vv does not know
  is not interpreted: the region is read as from plain Parquet, with a note.
- `--validate` accepts LociSSD format 3 and 5, which have no `MaxEndSoFar`
  column; every such file failed with "schema missing one of Chromosome /
  Start / End / MaxEndSoFar". A `MaxEndSoFar` column in one is reported, and
  an unknown `format_version` fails the validation.
- A malformed ORC file no longer aborts vv (exit 134) when the ORC library's
  protobuf keeps its debug checks (Arch's `apache-orc`, so the AUR
  package): a footer or stripe footer whose compressed chunk runs past its
  section made protobuf abort in the message's destructor. vv now reads the
  postscript, the footer and each stripe footer first and reports a
  malformed one ("Not a valid ORC file: footer chunk 0 runs past the
  section"), exit 1. A DECIMAL type of precision over 38, which aborted in
  Arrow's `decimal128()` with any Arrow build, is reported the same way.

## [1.36.0] - 2026-11-22

### Added
- Parquet and Arrow files written with `--parquet` / `--arrow` carry what
  made them as key-value metadata: `vv.version`, `vv.source` (the input's
  file name), `vv.source_bytes`, and the `vv.tab`, `vv.region`,
  `vv.filter`, `vv.select`, `vv.sort` and `vv.types` given. `--info` lists
  them; `--no-provenance` writes none. The viewer's `:w` and vvg's Export
  write the same keys for the view (its filter, sort and shown columns).
  `vv.source_header` carries the input's own origin lines: a BAM / CRAM /
  SAM's `@PG`, a VCF / BCF's `##source`, `##reference` and `##…Command`
  lines, a GFF / GTF's `#!` / `##` pragmas, or a vv-written file's
  `vv.source_header` when it is converted again.
- `--fingerprint FILE...` prints the SHA-256 of the text `--tsv` writes for
  each file, with the same options: one value for the same table in CSV,
  Parquet, Arrow or any other format. With `--parquet` the file records it
  as `vv.fingerprint`, and `vv --fingerprint` on that file checks it (exit 1
  when it differs).
- `--bins N` for bigWig: each `-r` window (or chromosome) in N equal bins
  with the mean, min and max of the bases that have a value and their
  share (`coverage`), taken from the file's zoom levels when one suits the
  bin size. The result is an ordinary table.
- The table viewer's command line: `:w FILE` writes the view (filter, sort,
  shown columns) in the format of FILE's extension, as vvg's Export does
  (`:w!` replaces an existing file); `:region R` reads the tab's file again
  for another region, in NCBI coordinates after `--coords NCBI`. `Y` copies the `vv` command that reproduces the view.
- Viewer keys: a count before a move (`12j`, `5l`, `3` Space; `100G` goes
  to row 100), Ctrl-D / Ctrl-U for half a page, and Up / Down in the `/`,
  `&` and `:` bars for the lines entered there this session. `Z` freezes
  the columns through the cursor at the left (`z` freezes the first one),
  `<` / `>` move the cursor's column, `50%` goes half way down, `*`
  searches the cursor's value as a whole cell, and `J` / `K` step rows in
  the detail pane.
- Themes `colorblind` (the Okabe–Ito palette; true / false are blue-green /
  vermillion rather than green / red) and `mono` (bold, dim and grey only,
  no colour), in `--theme`, the config file and the viewer's picker.
- `theme.ROLE = VALUE` lines in `~/.config/vv/config` adjust one role of
  the chosen theme: an SGR code for the table output (`theme.border =
  38;5;238`; `header`, `null`, `number`, `true`, `false`, the type colours,
  …) or a 256-colour index for the viewer (`theme.tui.zebra = -1`). A role
  or value vv does not know is reported on stderr with the roles it does.
- `--check A B …`: do genomic files agree on their reference sequences? The
  first file is the reference; each other file is checked for its naming
  style (`chr1` / `1`), sequences the reference lacks (`chr1` and `1`,
  `chrM` and `MT` count as one), lengths and assembly. Names come from a
  header (BAM / CRAM / SAM, VCF / BCF, bigWig / bigBed, 2bit), an index
  (`.fai`, tabix) or the chromosome column (BED, GFF, a table). Exit 1 on a
  mismatch; `--json`.
- `--diff A B`: compare two tables of any formats by value — columns only
  one has, row counts, and the first `-n` differing cells, row by row in
  file order. Cells compare as exported, so a CSV and its Parquet
  conversion are the same; type and column-order changes are noted.
  `--select`, `--filter`, `-r`, `--tab` apply to both. Exit 1 when they
  differ; `--json`.
- `--types COL:TYPE[,…]`: a CSV / TSV column's type (`string`, `int`,
  `float`) instead of the one inferred from the first 16 MiB; `*` is every
  column not named. A file sorted by chromosome whose `CHR` column holds
  1 … 22 and then `X` stopped at the first `X`; `--types CHR:string` reads
  it. Works with `-d` and on standard input; vvg takes it on its command line
  and repeats it in *Copy as vv Command*. A column the file lacks, a type
  other than the three, or `--types` on a non-CSV / TSV input is an error.
- A local CSV / TSV whose value a column's inferred type cannot hold is read
  again with that column widened (whole numbers to float for a number, else
  to text) by the modes that write only at the end: `--parquet`, `--arrow`,
  `--count`, `--sort`, `--describe`, `--value-counts`, `--distinct`,
  `--sample`, `--tail`. A note on stderr names the line and the `--types`
  used; up to four columns. Streamed output and standard input stop with the
  error, as before.

### Changed
- Forward-only streams keep at most 1 GiB of decoded batches behind the
  current one (as well as at most 64 batches), and BCF batches end at
  64 MiB of record text as FASTX batches do. A whole-file pass over the
  1000 Genomes chr22 BCF (2,504 samples, `--select POS,INFO --tsv`) peaked
  above 12 GB before (64 batches of 32,768 records) and at 1.7 GB now,
  in 48 s instead of 103 s under a 12 GB memory cap. The TUI's backward
  scroll over a stream reaches back 1 GiB of batches at most.
- `--samples long` splits each batch of records into chunks of about 1 M
  rows (records × samples), so a pass holds one of them instead of the
  whole batch repeated per sample. A slice's size estimate now uses the
  bytes per record of the whole batch, not the shared buffers of the slice.
  1000 Genomes chr22 BCF (2,504 samples), `-r 22:16050000-17300000
  --samples long --select POS,sample,GT,INFO --tsv` (59.5 M rows): 39.8 s
  and 8.6 GB peak RSS before, 7.8 s and 1.1 GB after; output unchanged.
- An `.npz` reads each array when its tab is read, not every array at
  open: a stored member (`np.savez`) straight from the mapped archive, a
  deflated one (`np.savez_compressed`) inflated only as far as the rows or
  slice shown. A 1.0 GB `savez_compressed` archive of a 11140 × 4 × 32 × 667
  float32 array opens to its first slice in 0.06 s and 53 MB instead of
  7.8 s and 4.2 GB; the next slice takes 0.01 s, and jumping back (or to the
  last slice) inflates the member again from its start, 6.5 s at most. A
  member that cannot be read is now reported by its tab, not when the file
  is opened.
- NumPy array tabs read a block of rows and only the columns shown, and a
  `.npy` is memory-mapped instead of read whole. A 320 MB `.npy` (5 M × 8
  float64) shows its first rows in 0.00 s and 30 MB instead of 0.42 s and
  692 MB. Arrays up to 65,536 columns (4,096 before) are tables in full,
  so `--tsv` / `--parquet` export a 5,000-column array that was refused as
  a preview; a wider one shows its first 65,536 columns.
- ODS and flat ODS (`.fods`) workbooks are parsed as a stream and keep one
  sheet's text at a time: the first sheet at open, another when its tab is
  first read, from that sheet's own bytes of the document. On a 14 MB
  `.ods` with three 150,000-row sheets (288 MB of XML), peak memory is
  160-255 MB instead of 625 MB; the first sheet opens in the same 1.2 s,
  and each other sheet takes about 0.5 s more on first read. A table
  inside a cell is that cell's text, where it ended the sheet and lost its
  remaining rows; two sheets with the same name each show their own rows.
- Cooler files read a resolution's bins when one of its tabs first needs
  them, not every resolution's at open, and a pixels or bins tab reads only
  the datasets of the columns shown. On an hg38 `.mcool` (1 kb, 10 kb and
  100 kb; 20 M pixels at 1 kb), `--list-tabs` takes 0.00 s and 29 MB
  instead of 0.18 s and 125 MB, `--tab pixels@1kb --select count --tsv`
  0.23 s and 72 MB instead of 1.05 s and 303 MB, and `--tab bins@1kb
  --select weight --tsv` 0.09 s and 136 MB instead of 0.41 s and 308 MB.
  A bins dataset that cannot be read is now reported by the tab that
  reads it, not when the file is opened.
- bigWig and bigBed files are read a few data blocks at a time instead of a
  chromosome at a time. On a 336 MB bigWig (ENCFF247SXC), `--count` peaks
  at 110 MB instead of 200 MB and `--tsv` at 125 MB instead of 220 MB, in
  the same 2.3 s; `-n 5` takes 0.01 s and 26 MB instead of 0.15 s and
  85 MB. A block that fails to decode now ends its chromosome after the
  rows before it, where the whole chromosome was skipped.
- `--filter` on Parquet (a file or a directory of them) skips the row groups
  whose column statistics rule out every row, for `==`, `<`, `<=`, `>`,
  `>=`, `in (…)`, `is null` and `is not null` on number, text, date and
  timestamp columns and partition columns. GENCODE basic (62 row groups),
  `--filter 'start > 248000000' --tsv`: 0.29 s → 0.018 s. Results are
  unchanged; a corrupt row group ruled out this way is not read.
  `VV_NO_PUSHDOWN=1` reads every group. The same applies to `--count`,
  `--sort`, `--describe`, the table, the viewer's `&` filter and vvg.
- Exports with `--filter` (`--tsv`, `--csv`, `--json`, `--md`, `--parquet`,
  `--arrow`), the table and `--sort` / `--sample` / `--tail` / `--distinct`
  read a Parquet / ORC / HDF5 chunk's filter columns first and the other
  columns only when rows match. GENCODE basic `--filter 'gene_name ==
  "BRCA1"' --tsv`: 0.31 s → 0.056 s; a filter that matches in most row
  groups goes back to one read per chunk (within 5% of before).
- A value its column's type cannot hold names the column and, for a CSV /
  TSV column whose type was inferred, the `--types` that reads it: `line
  1320002: column 'CHR' holds 'X', which is not int64; the column types come
  from the first 16 MiB, and --types CHR:string reads it`. Arrow's text was
  `In CSV column #1: CSV conversion error to int64: invalid value 'X'`. The
  same text shows in the viewer's status line and vvg's footer.

### Fixed
- `--sort`, `--distinct` and `--tail` over a list column whose rows are all
  empty (an Arrow IPC file from pyarrow, `[[], []]` as `list<int64>`) no
  longer pass a null pointer to `memcpy`: the IPC reader gives such values a
  data buffer with no address, which the gather now replaces with an
  allocated zero-size one. The output was already correct; the ASan + UBSan
  build stopped with "null pointer passed as argument 2".
- A stored (`np.savez`) `.npz` member whose local-header offset is in a
  ZIP64 extra field now opens when vv is built against minizip 1.1 (Ubuntu
  22.04's `libminizip-dev` 1.1-8build1), which fails to open such members
  with `UNZ_BADZIPFILE` on 64-bit Linux. The member's `.npy` header is read
  from the mapped archive.
- `--parquet` (and the viewer's `:w`, vvg's export) with Arrow 24 and
  earlier failed on a list, large list or map whose null slots hold values,
  or a list under a null struct: "Lists with non-zero length null components
  are not supported". Such slots are now written with no values; the values
  read back are unchanged.
- Parquet files with null fixed-size list slots now read and write with
  Arrow 24 and earlier (the static release builds bundle 23.0.1). Reading
  failed with "Expected all lists to be of size=N but index I had size=0";
  writing a null slot ahead of a valid one, or a null struct over a
  fixed-size list, failed with "Lists with non-zero length null components
  are not supported". Such columns are now read as lists and rebuilt, and
  written as lists whose null slots hold no values; the stored Arrow schema
  keeps the fixed-size type. A file written from `tiny.jsonvals.arrow`
  reads back.
- A fixed-size list cell past the first slot of a sliced array showed the
  values of an earlier slot: `vv --tsv --filter 'id == 4' --select id,fl
  tests/data/tiny.jsonvals.arrow` printed `(3.5, ∅)` for `(4, 5)`. The
  text, table and delimited output now index the values from the slice's
  offset, as the JSON writer does.
- The viewer's `Y` and `:w` left out `--select` when every shown column was
  visible, so a run started with `--select id,score` copied `vv FILE` and
  wrote every column. They now write `--select` whenever the shown columns
  are not the file's own, in the file's order.
- The chromosome and name columns of BED, SAM, PAF and mpileup files (and of
  BEDPE, 4DN pairs, mutation MAF and BLAST tables) are read as text, as VCF
  `CHROM` and GFF `seqname` were. Typed from the first 16 MiB, a file
  sorted by chromosome whose first 16 MiB held only `1` … `22` stopped at
  the first `X` (`column 'Chr' holds 'X', which is not int64`), and
  `--types` does not reach these formats. SAM `QNAME`, `CIGAR`, `SEQ` and
  `QUAL` are text too: a quality string can be all digits. An all-numeric
  chromosome column is now text, sorted and compared as text.
- Arrow IPC files and streams are checked before vv reads their values. The
  IPC reader checks buffer sizes only, so a corrupt or crafted file whose
  list offsets ran backwards was read out of bounds by the cell formatters
  and writers. Each column is checked in full the first time a read asks
  for it (offsets, lengths, children, dictionary indices; not UTF-8 or
  out-of-range dates, which vv shows), each batch's length before its rows
  are counted (a stream batch claiming 2^63 rows overflowed the count), and
  the result is reported per column, exit 1. An IPC file with no record
  batches gets an empty batch of each column's own type (it was text for
  every column).
- `--filter` (and the viewer's `&` bar and vvg's Filter box): a literal
  compares in the column's kind. A bare number against a text column, as in
  `CHROM == 1` on a VCF, matched no row and `CHROM != 1` matched none either;
  `==` / `!=` now compare it as the text written, and an ordering asks for a
  quoted value. A quoted number against a number column (`POS == "100"`)
  compares as the number instead of matching nothing; other quoted text
  there is an error.
- `--distinct` reports a read that failed part-way (a value a column's type
  cannot hold, an I/O error) and exits 1. It printed the distinct rows read
  before the failure and exited 0.
- `--parquet FILE` / `--arrow FILE` leave no file when the read fails
  part-way. The rows before the error were written as a valid file and the
  `[N rows → FILE]` line printed before the error and exit 1. The output is
  now written as `FILE.part` and renamed once the input was read whole; an
  existing `FILE` is kept on failure, and `-` writes nothing to stdout. The
  input file named as the output is refused, as vvg's export already did.
- A CSV / TSV whose header names two columns alike (`a,a,b`) reads with each
  column's own type. Types are pinned by name after the type sample, so the
  second column took the first one's type and the read failed
  (`In CSV column #1: CSV conversion error to int64`).
- A dataset directory skips subdirectories named `_…` or `.…` as it skipped
  such files: a Spark job's `_temporary/` parts were read as rows (and a log
  file in them made the directory "mix" formats). A Delta Lake table
  (`_delta_log/`) is named as one instead of failing as "directory mixes
  json and parquet files"; its log, which says which files are live, is not
  read.
- `-d` / `--in-delimiter` honours `--on-bad-row skip|null` and `--bad-rows`;
  a malformed row stopped the read whatever the policy.

## [1.35.0] - 2026-11-04

### Added
- `--info`: how a file is stored, for every format, without reading its
  data. Lists size, compression (gzip / BGZF / zstd / bzip2 / xz), index
  files next to it, rows when known, columns, the writer and the key-value
  metadata. For Parquet it adds the row groups, codecs, data page version,
  page index, bloom filters and declared sort order. Per column it adds the
  physical / logical type, the encoding over the row groups (`dictionary in
  all 4 row groups`, `falls back to PLAIN in 2 of them`), codec, sizes,
  nulls and min / max. A dictionary-encoded column reads back as `string`,
  so this is where its encoding shows. `--info --json` writes it as nested
  objects.
- vvg: Details ▸ File shows the same tree for the active tab. Sections are
  expanded, each column's rows open on click, *Ctrl+C* copies the selected
  rows and *Copy All* copies the `--info` text. The Column tab shows the
  cursor column's Storage block (physical / logical type, encoding, codec,
  sizes), and a column header's tooltip adds its storage line
  (`dictionary · snappy · 288 B`).
- `--info` / Details ▸ File: an Arrow IPC / Feather v2 file's metadata
  version, record batches, their rows (from the batch headers) and the
  file's own metadata; an ORC file's file and writer versions, software,
  codec, compression block, stripes, row index stride and user metadata.
- `--info` / Details ▸ File: a VCF / BCF header (file format, reference
  sequences, assembly, samples) with its INFO / FORMAT / FILTER
  definitions; a BAM / CRAM / SAM header (version, sort order, reference
  sequences) with each read group and program line, and a CRAM's
  reference (UR, whether decoding needs one); a FASTA's .fai totals
  (sequences, total and longest length); a text table's separator,
  header row, preamble lines and malformed rows.
- `--info` / Details ▸ File: a bigWig / bigBed header (version, zoom
  levels, compression, chromosomes, bases covered; a bigWig's stored min /
  max / mean / standard deviation; a bigBed's fields), a SQLite database's
  pages, encoding, user version and tables / views, a DuckDB database's
  tables and views.
- Dolphin: a Format page in a data file's Properties dialog, before the
  Table page, shows the `--info` tree (as vvg's Details ▸ File). It is read
  on a worker thread when the page is first selected; *Ctrl+C* and the
  context menu copy rows or the whole text.
- Dolphin: *Actions ▸ Convert with vv ▸ To Parquet / To CSV / To TSV* on
  the files vvg opens. Each file is written beside its input as
  `<stem>.<format>` (compression and format suffixes dropped, `-1`, `-2`
  for a taken name) through a temporary file, so a failure leaves nothing;
  a read error vv reports as a warning fails the file. One notification
  lists the results. The script is also the `vv-convert` command.
- Table thumbnails in GNOME Files (Nautilus), Nemo, Caja and Thunar: a
  freedesktop thumbnailer, `vv-thumbnailer` with
  `/usr/share/thumbnailers/vv.thumbnailer`, renders the image Dolphin's
  plugin shows, for the same MIME types and size limits, without KDE
  libraries. It runs in GNOME's bubblewrap sandbox (no display).
- Windows: the MSI lists *vv Viewer* under Explorer's *Open with* for the
  108 extensions vv reads (one ProgId, `vv.DataFile`, in each extension's
  `OpenWithProgids` and in `vvg.exe`'s `SupportedTypes`). No extension's
  default program changes. Uninstalling removes the entries.

### Changed
- AnnData / MuData: the storage rows (each matrix's encoding, chunks,
  filters, sizes on disk; the file size) moved from the summary tab to
  `--info` and vvg's Details ▸ File, under Storage; MuData lists each
  modality's (`rna:X storage`). The summary tab keeps what the file holds.

### Docs
- Arch Linux: install `vv` and `vv-gui` from the AUR (`yay -S vv vv-gui`).
- USAGE: a git `textconv` driver (`vv --tsv`) for readable `git diff` of
  Parquet, BAM, h5ad, SQLite and xlsx files, and a `~/.lessfilter` that
  shows a data file as a table in `less`.

## [1.34.0] - 2026-11-03

### Added
- Windows: a portable zip, `vv-<ver>-windows-x86_64.zip`, next to the MSI:
  the same `vv.exe`, `vvg.exe` and DLLs, run from wherever it is unzipped,
  with no installation or administrator rights.
- `--compute 'name=expr'` (repeatable): a column computed from each row,
  with `+ - * /`, parentheses, `len`, `abs`, `log10`, `log2`, `round`,
  `min` and `max`; int64 when every operand is an integer, else float64;
  null for null operands, a division by zero or log of x <= 0. Works with
  `--filter`, `--sort`, `--select` and every writer, after `--expand`,
  `--gt-stats`, `--samples` and `--flatten`. On GENCODE's CSV (2.2 M rows)
  `--compute 'len=end-start+1' --sort len:desc -n 5` takes 1.1 s, converting
  3 of 28 columns.
- `--on-bad-row stop|skip|null` and `--bad-rows FILE`: a text table row
  (CSV / TSV, BED, GFF / GTF, VCF, SAM, PAF, mpileup) with the wrong number
  of fields stops the run (the default for scripted runs), is left out
  (the default in the TUI and vvg, with a footer count), or is padded / cut;
  `--bad-rows` lists such rows with their file line. On GENCODE's GFF3
  (2,223,367 records) with line 1,500,000 cut to three fields,
  `--on-bad-row skip --count` gives 2,223,366; the check adds 0.25 s per GB
  read.

### Fixed
- `--samples long` on a VCF / BCF with thousands of samples dropped whole
  chunks (their strings passed Arrow's 2 GB per array) with a warning and
  exit 0: on the 2,504-sample 1000 Genomes chr22 BCF a 23,766-record region
  wrote 0 of 59,510,064 rows. Long form is now built in slices and writes
  every row.
- A chunk that cannot be read no longer leaves a short output that looks
  complete: the run ends with the read error and exit 1 (exports, `--sort`,
  `--unique`, `--distinct`, `--describe`, `--count --filter`, the table).
- A row with the wrong number of fields, or a value its column's type
  cannot hold, is reported with its line in the file
  (`line 1500000: CSV parse error: Expected 9 columns, got 3: …`); before,
  the message carried the row text only.
- Corrupt Parquet files are rejected instead of read: a dictionary index
  past its dictionary (`--sort` read beyond the buffer and crashed), and a
  row group claiming more rows than its column chunks hold (an 8.6 kB file
  claiming 2.9e11 rows grew past 40 GB with Arrow 26).
- A Parquet column chunk whose metadata Arrow cannot decode (e.g.
  "Definition level histogram size mismatch") ended the process with exit
  134 at open, in `--stats` and in `-r` pruning; it now fails with "Not a
  valid Parquet file: <message>", exit 1.

### Changed
- Parquet: the footer (vvg's status bar, the TUI, the table view and
  `--schema`) gives the file's row count from its metadata:
  `Rows: 20  |  Row groups: 4  |  Compressed: 2.1 KiB`. It listed only the
  row groups and compressed size.
- CSV / TSV: a run that names its columns (`--select`, `--filter`,
  `--sort`, `--unique`, and `--count`, which needs none) converts only
  those. On the 28-column GENCODE CSV, `--select gene_name,start --tsv`
  takes 0.21 s / 166 MB instead of 0.33 s / 520 MB and `--count` 0.18 s /
  173 MB instead of 0.29 s / 499 MB. A `--count` no longer fails on a bad
  value in a column it does not read. `VV_NO_PROJECTION=1` converts every
  column as before.
- A VCF / BCF preview with sample columns (`-n`, the TUI's first screen)
  derives only the rows it shows: on the 2,504-sample 1000 Genomes chr22
  BCF, `-n 20 --samples long` takes 1.8 s / 0.87 GB instead of 313 s /
  26 GB, and `-n 20` 1.6 s instead of 3.4 s.
- vvg: a table of more than 256 columns reads only the columns near the
  view, not every column of each block of rows, and sizes the columns it
  shows instead of all of them. On a 2,000 x 62,711-column Parquet, opening
  and scrolling to the last column takes 0.66 s / 506 MB instead of 7.5 s /
  958 MB. The Row dock lists the columns near the view, View > Columns the
  first 500.
- AnnData / Zarr / HDF5 matrix tabs (dense and CSR `X`, `layers`, `raw.X`,
  generic 2-D datasets) hold every column instead of the first 200: the
  TUI and vvg read only the columns on screen, `--select`, `--filter`,
  `--sort` and `--value-counts` name any gene in every mode (past the 200th
  they were "unknown column" in the table view and the TUI), and a repeated
  gene name gets ` #<index>` so each one can be named. The table view and
  `--vertical` print the first 200 data columns and say how to choose
  others (`--select`, `-c`), with the first 24 in the schema footer
  (`--schema` lists all). A CSC matrix still shows its first 1,000 rows,
  labelled `X (preview)`; a CSR one is now `X`. Exports of dense and CSR
  matrices read through the same source.
- Loom and Cell Ranger HDF5 matrix tabs hold every row and column instead
  of the first 1,000 cells x 200 genes, read a block of cells and the
  columns asked for at a time (stored genes x cells, read as hyperslabs of
  the genes shown; CSR entries kept for the columns shown). The tabs are
  `matrix` (was `matrix (preview)`); exports are unchanged byte for byte.
- R sparse `Matrix` objects (dgCMatrix and the other kinds, Seurat / SCE
  assays) and dense matrices past 4,096 columns hold every row and column
  instead of the first 1,000 x 200 (dense: 4,096 columns), densifying a
  block of rows for the columns asked for; exports are unchanged byte for
  byte.
- Find on a matrix tab (vvg's Find box, the TUI's `/`) matches gene names
  (the column names) and moves to that column, then row labels; it no
  longer searches the numbers.
- vvg's filter reads only the columns it names: on a 20,000-row x
  2,001-column Parquet, `g1999 > 0.999` takes 0.30 s / 295 MB instead of
  0.59 s / 428 MB.
- TUI: on a tab of more than 256 columns the detail pane (Enter) reads only
  the columns it shows (titled "columns A–B of N"), and landing on a search
  match no longer reads the whole row.
- Release: a failed Debian testing build of the vv-gui `.deb` leaves the
  `+debianforky` package out of the release instead of stopping it.

## [1.33.0] - 2026-10-24

### Added
- `--sort` may be repeated: `vv --sort chrom --sort score:desc` sorts by
  several keys, each ordering the ties of the ones before.
- The AnnData / Loom / 10x summary tab has an `about` column saying what
  each component (obs, var, obsm, obsp, layers, …) holds.
- vvg: Find Action palette (Ctrl+Shift+P); Field Reference (F1) and
  Keyboard Shortcuts (Ctrl+/) dialogs; Open, Open Directory, Copy and Copy
  Row on the toolbar; File ▸ Open URL….
- vvg: Filter to / Exclude a cell's value; Shift+click a header to add a
  sort key; Copy As TSV / CSV / Markdown and Export Selection; recent and
  saved filters per kind of file; freeze the leading columns; coloured
  bases and quality strings; Open in Genome Goggles at a row's position.
- vvg: a file that changed on disk offers Reload (F5), keeping each tab's
  filter, sort and columns; the last session is restored at start, and
  Reopen Closed Tab (Ctrl+Shift+T) brings back a closed tab.
- KDE: the table as a KPart (Konqueror, Ark) and as a Table page in
  Dolphin's Properties dialog.
- Multiple sequence alignments: Stockholm, Clustal, PHYLIP (sequential or
  interleaved, strict or relaxed names), NEXUS, GCG MSF, A2M / A3M and
  aligned FASTA (`.afa`, or a `.fa` whose records have one length and
  gaps). One row per sequence with its name, description, start / end from
  `name/12-345`, length, gaps, identity to the first sequence and the
  aligned sequence; column annotations are rows under the sequences, and
  Stockholm's `#=GF` / `#=GS` lines an annotations tab.
- UCSC MAF: a `.maf` starting with `##maf` (shown as text until now) is
  read forward as a row per `s` line — block, score, src, start, size,
  strand, srcSize, text; a mutation annotation `.maf` stays a table.
- A CRAM whose recorded reference is missing is decoded with a
  `reference =` FASTA of `~/.config/vv/config` whose contig names and
  lengths match (repeatable); without one, the error names the recorded
  reference and suggests `-f`. `--pileup` on a CRAM decodes with `-f` too.
- `--index FILE`: the index of a BAM, CRAM or BCF kept elsewhere than
  beside the file (a read-only directory), for `-r` and `--contigs`.
- vvg: Build Index by the Region box of a BAM, CRAM or BCF without an index
  (beside the file, or in vvg's cache when the directory is read-only).
- vvg: a CRAM whose recorded reference is missing asks for the FASTA; vvg
  remembers it and picks a remembered one whose contigs match for later
  CRAMs (Reference ▸ Choose… under the tab bar).
- vvg: View ▸ Memory Limits…; a sort, filter or find over 10 million rows,
  or over a 1 GiB file whose rows are not counted yet, asks first.

### Changed
- vvg: one toolbar row with a ≡ menu (the menu bar is hidden by default),
  one Details dock with Row and Column tabs, a strip under the tab bar with
  each file's own format options, the column type in a dimmer line under
  each name (View ▸ Column Types), tabs of several files told apart, and
  the Open dialog listing file types by format family.

### Fixed
- KDE: the thumbnailer's MIME types sat where KF6 does not read them, so
  Dolphin showed no thumbnails.
- vvg: a sorted view re-read its chunks without end; a table of more than
  ~70 M rows froze under styles with tall rows (Breeze); toggling Column
  Types took seconds on a busy disk (settings are written on a thread).
- vvg: scrolling deep into a BAM / CRAM (past 64 batches of 32 768 reads)
  made every earlier row blank until Reload. A stream's rows now stay in
  memory up to 1 GiB, with Load More beyond it.
- vvg: after Go to Row the table jumped to an unrelated row on the next
  scroll (row 900 of 2 000 showed as 86).

## [1.32.0] - 2026-10-21

### Added
- A Markdown file on a terminal opens in the interactive viewer instead of
  `less`: its rendered prose as a text tab (scroll, `/` search) and each GFM
  table as a further tab. Images show their `[alt]` stub and links their
  URL there; a pipe or a scripted flag prints the document as before.
- TUI marks: `m` and a letter marks the cursor's row and column, `'` and
  the letter jumps back to it, `''` returns to where the last jump came
  from. Marks are per tab and stay on their row through a sort or filter;
  a row the filter hides is reported instead.

### Changed
- Delimited text (CSV, TSV, VCF, GFF, BED, …) reads faster and in far less
  memory. Column types still come from the first 16 MiB; the rest is parsed
  in small blocks, a full scan (an export, `--count`, `--describe`, a sort
  or filter) parses on the `-@` threads and decodes a bgzip file on them
  too, and a VCF read for its site columns only skips the sample fields.
  On the 1000 Genomes chr22 VCF (2,504 samples) sites to TSV takes 1.1 s /
  65 MB instead of 36 s / 3.4 GB (bcftools query: 2.0 s) and the first 20
  records 0.29 s / 0.22 GB instead of 2.0 s / 1.1 GB; the GENCODE CSV.gz
  `--count` 0.79 s / 0.45 GB instead of 1.40 s / 2.4 GB. `VV_CSV_BLOCK_MB`
  sets one block size for everything, `VV_CSV_SERIAL=1` the serial reader.
- vvg reads a tab's file only when the tab is first shown, and in the
  background: the window opens at once, a tab shows *Loading…* until its
  columns are known, and rows not read yet show `…` until they arrive. A
  6 GB AnnData file with four tabs opens with 59 reads (1.0 MB) instead of
  276 (16 MB).
- AnnData / HDF5 and Zarr component tables read projected blocks (8,192
  rows of a frame or 1-D array, 128 rows of a CSR matrix) instead of
  constructing a 1,000-row preview at tab activation. Frames,
  1-D arrays, dense matrices and CSR expose every row through existing
  navigation. Matrices still show at most 200 data columns; CSC keeps its
  1,000-row limit. Specialized Loom and Cell Ranger previews retain their
  existing limits. The TUI identifies capped views.
- HDF5 reuses up to 16 dataset handles with bounded raw chunk caches.
  Sparse reads use temporary segments of at most 65,536 entries and load
  row labels only for requested rows.
- Arrow IPC / Feather v2 metadata navigation no longer decodes a hidden
  batch prefix. Decoded file batches use a 64 MiB cache (one oversized
  current batch is allowed). POD5 reuses the most recently decoded batch.
- Parquet directories index row groups from child footers and preserve
  column projection. Workbook siblings defer XLSX sheet parsing and ODS
  Arrow conversion until activation; ODS XML parsing remains eager.
- Expanded attributes, flattened fields and genotype statistics preserve
  the inner reader's bounded head-read path. Decoded pileup now streams
  per input chunk rather than materializing the whole input.

### Fixed
- A text VCF's QUAL and sample columns took their type from the first
  16 MiB: whole-number QUALs or a haploid `GT` of `0` / `1` made them
  integers, and a later `.`, `30.5` or `./.` failed the read ("CSV
  conversion error to int64"); a `.` QUAL early on made QUAL text, so
  `--filter 'QUAL > 30'` matched nothing and `--sort QUAL` sorted as text.
  Every VCF column now has a fixed type: POS integer, QUAL a number with
  `.` as missing (shown empty, as for BCF), the rest text.
- vvg: starting a filter, sort or find while another ran left both reading
  the tab's source at once, and closing the tab could free it under the
  older job. Each file's tabs are now read on one owner thread, a new job
  cancels and queues behind the running one, and a closed tab's results
  are dropped.
- The TUI drew its box lines and `…` as `~T~@` when one locale category
  named a locale that is not installed (`LC_TIME=en_SE.UTF-8` without
  `en_SE` generated): `setlocale(LC_ALL, "")` then fails as a whole and
  left the C locale. The TUI now sets `LC_CTYPE` alone in that case.
- Empty TUI filters now show zero rows rather than the unfiltered source.
  Known-count streams such as SQLite are scanned through EOF for filters,
  sorts and statistics, and navigation/search reaches later batches.
  Read errors and partial results are visible; long passes check signals
  between chunks.
- Fortran-order NumPy arrays with three or more dimensions now slice the
  leading axis using the correct strides, including NPZ members.
- Decoded multi-batch pileup no longer silently omits later batches and
  reports read errors encountered after the first batch.
- Building against Arrow 26 warned that `arrow::ipc::feather::Reader` is
  deprecated, and GCC warned about an unchecked `fread`. A Feather V2 file
  (an Arrow IPC file) is now read as one, lazily, batch by batch, instead of
  whole through the Feather reader; only Feather V1 still uses it. The
  footer of a V1 file said "Feather v2"; it now says "Feather v1".

## [1.31.1] - 2026-10-20

### Fixed
- vvg opening a table of more than about 93 million rows (at the default
  font) showed nothing and kept a core busy: the model reported up to
  2,000,000,000 rows, and rows × row height overflowed the int pixel length
  of Qt's row header, which then repainted without end. The window now
  shows as many rows as fit in that range (93,368,853 at 23 px rows) and the
  status bar says so; exports and the Column tab still read every row.
- Opening an AnnData / HDF5 file with large chunked matrices read the whole
  chunk index of each one to show its size on disk in the summary tab: one
  B-tree node per 64 chunks, scattered through the file. For a matrix
  stored without compression the size now follows from the shape. On a
  6 GB `.h5ad` with 2 × 16,384 uncompressed chunks, `--list-tabs` makes 59
  reads instead of 644 (0.6 s instead of 6.4 s on an NFS share read cold
  from disk); the summary is unchanged. The summary tab is also built only
  when it is shown: its matrix profiles (which sample values) and storage
  rows are no longer read for `--list-tabs`, `--tab obs` or an export of
  another tab. `--list-tabs` on that file now makes 44 reads of 19.6 KB
  (was 644 of 2.2 MB).
- The TUI left blank space at the right edge when the next column did not
  fit whole, with nothing to say the table went on; it now draws that
  column cut at the edge, its header and cells ending in `…` (a `›` in the
  header when fewer than three cells are left). The alternating row stripe
  stopped at the screen edge rather than at the table's, so it ran on past
  the last column; it now ends with the table.
- Building against shared libraries on glibc older than 2.34 (Bioconda's
  2.17 sysroot) failed to link `vv` with an undefined `pthread_create`:
  `Threads::Threads` is now linked in every configuration.

### Changed
- vvg's Column tab no longer summarises a large table by itself: above
  10,000,000 rows (or, while a stream's rows are not counted, a file over
  1 GiB, or a remote file) it shows the row count and a *Compute Column
  Statistics* button, which summarises the cursor column alone in the
  background. Before, opening such a table started a scan of every column
  of the file (all 15 columns of a 3.4 G-row file, on five cores).

## [1.31.0] - 2026-10-14

### Added
- `--cite` prints how to cite vv: a line of text and a BibTeX entry with the
  version, the release year and, once the release has one, the DOI. The
  year and DOI are checked against `CITATION.cff` by the test suite.
- `-r` on a FASTA file with a `.fai` index (and `.gzi` when bgzipped): one row
  per window with `name`, `start`, `end` (0-based half-open), `length` and
  `seq`, the bases `samtools faidx` prints for the same window. `--coords`,
  `--slop` and `--regions-file` apply. A FASTA without an index is an error
  that names `samtools faidx`; vv does not write the index. Before, `-r` on a
  FASTA warned and showed every record.
- Remote input: a file argument may be an `https://`, `http://`, `ftp://`,
  `s3://` or `gs://` URL, in `vv` and `vvg`, read through htslib's hFILE
  layer when vv's htslib has libcurl (`vv --formats` lists the schemes). BAM /
  CRAM, VCF / BCF, tabix-indexed text and FASTA go through htslib, so `-r`
  fetches the remote index and only the overlapping blocks; Parquet, Arrow,
  ORC and POD5 read byte ranges; text formats stream; HDF5, SQLite, DuckDB,
  spreadsheets, NumPy, `.zarr.zip`, bigWig and 2bit are copied to a temporary
  file first. A server without range support is read through a copy. A
  URL's `?query` is ignored for format detection and left out of the `File:`
  footer. The static Linux binary has no libcurl and says so. CMake option
  `VV_PREFER_STATIC=OFF` links the system's shared libraries even next to
  `../static-libs` / `../arrow-install`.
- A histogram of numeric columns: in the TUI's `S` stats popup, a row of 32
  block glyphs (`▁`…`█`) over min .. max with the range under it; in vvg's
  Column tab, a bar chart with the interval and count of each bar on hover.
  Counted over the values kept for the percentiles (a uniform sample on long
  columns). `--describe` output is unchanged.
- `docs/BENCHMARKS.md`: vv against samtools, bcftools, UCSC tools, pyarrow,
  pandas, anndata and pyBigWig on public files (1000 Genomes VCF and BAM,
  GENCODE, hg38, ENCODE, CELLxGENE). `scripts/bench/fetch.sh` downloads the
  inputs with pinned checksums, `scripts/bench/run.sh` re-runs the table.
- `packaging/bioconda/`: a current Bioconda recipe — the conda-forge / Bioconda
  dependencies (Arrow, htslib, HDF5, SQLite, expat, minizip, ncurses, the
  compression libraries), xlsxio built statically from a pinned second
  source, DuckDB and the GUI off, and a test section that opens Parquet, VCF,
  BAM, tabix, FASTA `-r`, h5ad, xlsx, ods and SQLite fixtures.

### Changed
- Building vv no longer needs git or network access: the configure step
  fetched mimalloc, which nothing in vv calls (no `mi_*` symbol reaches the
  binary; Arrow brings its own allocator). Its install rules also put
  mimalloc's headers, static library and CMake files into the install
  prefix; `cmake --install` now installs only `vv`, `vh`, the man page and
  the shell completions.

### Fixed
- vvg opens a file with several tabs on its first tab, as `vv` does: the
  `summary` of an AnnData / MuData file, the first sheet of a workbook. It
  showed the last tab (`uns`, the last sheet).
- vvg opened with several files shows the first file's first tab, not the
  last file's. Re-running a region query returns to the first tab.

## [1.30.0] - 2026-10-10

### Changed
- `--tsv`, `--csv`, `--json` and `--ndjson` format cells several times
  faster and on `--threads` threads, writing in row order (the output is
  byte-identical to before). On a 12.2 M-row Parquet file: `--tsv` 6.8 s →
  1.7 s, `--json` 39.3 s → 3.5 s; AnnData `X`, dense 18,753 × 30,872:
  `--tsv` 50.4 s → 12.2 s; CSR 91,168 × 5,575: 28.0 s → 6.3 s (8 threads).
- `--tail`, `--sample` and `--distinct` hold only their result instead of the
  whole source: `--tail` on Parquet / ORC reads just the trailing row groups
  (and counts the rest), on a stream it keeps the last chunks; `--sample`
  keeps a copy of the sampled rows; `--distinct` reads only the compared and
  filter columns. `--sort` gathers straight from the chunks read and, in an
  export with `--select`, holds only the selected columns. On a 12.2 M-row
  Parquet file: `--tail 5` 1.7 GB → 0.26 GB, `--tail 5 --filter …`
  37 s / 10.2 GB → 4.7 s / 1.3 GB, `--sample 5` 1.7 GB → 0.39 GB,
  `--sort … --select guide` 4.9 GB → 1.7 GB, `--distinct --select library`
  2.1 GB → 0.07 GB.

- `--filter` evaluates each atom on the column's Arrow array directly (string
  tests on views, the regex compiled once per table) and `--count --filter`
  counts without building the matching rows. A filter keeping more than 64
  runs of rows copies them into one array per column instead of returning a
  table of one slice per run. 12.2 M-row Parquet, `ambient_mean > 1` (4.9 M
  rows in 2.1 M runs): `--count` 1.5 s → 0.18 s, `--tsv` 14.7 s / 1.8 GB →
  1.2 s / 0.64 GB, `--describe` 13.2 s → 2.8 s, `--tail 5` 29 s / 9.8 GB →
  0.24 s / 0.29 GB.

- The interactive viewer scrolls through a large first Parquet row group
  without re-reading its head in 10-row batches on every key: 2,000 PgDn
  into a 1 M-row row group took 168 s, now 0.8 s.

- vvg opens wide tabs faster: column widths are sized from about 40,000
  sampled cells (at most 2,000 rows) instead of 2,000 rows of every column,
  and painting a cell no longer asks the source (or takes the HDF5 lock) when
  the row is in the chunk of the cell before. Opening an AnnData file:
  0.52 s → 0.21 s (norman19, 44 obs columns).

- SAM, GFF and PAF input is split into lines with `memchr` and cut to its
  fixed fields without copying each line twice: 3 M SAM records, `--count`
  0.75 s → 0.47 s.

- HDF5 / AnnData / Loom / Cell Ranger and Zarr float32 data stays float32
  (it was widened to double): `--schema` / `--describe` say `float`, and
  exports write each value's shortest float32 text — `0.00091939373`, not
  `0.0009193937294185162` — which reads back as the stored value. A dense
  18,753 × 30,872 AnnData `X`: `--tsv` 13.1 s → 6.5 s, 12.8 GB → 7.7 GB of
  text.

- `--describe` and `--value-counts` summarise a table of 8 or more columns
  a column per thread (`--threads`; the result is the same for any count):
  a dense 18,753 × 30,872 AnnData `X` 12.4 s → 7.5 s, a 12-column Parquet
  file 3.4 s → 2.0 s. vvg's *Column* tab uses the same code.
- `--tail N` on plain text keeps its last N lines in a ring that drops the
  oldest in constant time: `--tail 100000` of a 3 M-line log took 268 s,
  now 0.05 s.

### Fixed
- A VCF or GFF whose first 16 MiB name chromosomes only by numbers (Ensembl:
  `1` … `22`) failed at the first other name (`X`, `GL000008.2`): the
  chromosome column was inferred as an integer. VCF `CHROM` and GFF `seqname`
  and `frame` are read as text.
- GFF3 `###` and `#` lines between records stopped the read ("Expected 9
  columns, got 1"); they are skipped, and `##FASTA` ends the records. The
  Ensembl GRCh38 GFF3 (10.7 M records) now opens.
- The config file's `threads` key now sizes Arrow's thread pool too (Parquet
  decode, CSV parsing); it was read after the pool was sized.
- vvg sorted a stream longer than its retained batches (the last 64, e.g. a
  FASTQ of long reads) wrongly — rows came out blank and out of order — and
  find missed matches in batches already freed. Sorting now reads only the
  sort column with the stream's batches kept, and find keeps them too.
- The interactive viewer drew blank rows in a sorted or filtered view whose
  screen showed rows of more than four chunks (row groups, batches); every
  chunk the screen draws from is now loaded and kept for the frame.
- `--distinct` on a file with an unreadable column printed nothing when that
  column was not among the compared ones; it now reads only the compared and
  filter columns, like `--select`.

## [1.29.0] - 2026-10-09

### Added
- **Windows build** with MSYS2 UCRT64 (MinGW-w64): vv without the ncurses
  viewers (`-DVV_WITH_TUI=OFF`, the default there; `-i` is ignored with a
  note) and vvg. Built and tested in CI (`.github/workflows/windows.yml`);
  build steps in INSTALL.md.
- **Windows installer** (`vv-<ver>-windows-x86_64.msi`, built with WiX):
  vv, vvg and their DLLs in `C:\Program Files\vv`, added to the system
  `PATH`, with a Start-menu entry for vvg. Not code-signed. Both programs
  carry a manifest that makes UTF-8 their code page, so file names in any
  script open; CI installs the MSI, runs it with only Windows on `PATH`
  (non-ASCII file names included) and uninstalls it.

### Changed
- vvg: clicking a column header sorts by it and puts the cursor in that
  column, so the *Column* tab summarises the column clicked. After a sort,
  filter or find the cursor stays in its column (on the top row) instead of
  being dropped.
- vvg: the cursor column is tinted in the table, and the *Column* tab shows
  its position (*Column 7 of 120*); the column name, and *→ show in table*
  when the column is scrolled out of view, scroll it into view and flash it.

### Fixed
- `vv -i` with no terminal (stdout a pipe or file, or keys from a closed
  stdin) spun at 100% CPU; it now falls back to the table output at once.
  With the data on stdin (`cat x | vv -i -`) keys come from the terminal.

## [1.28.0] - 2026-10-08

### Added
- `--describe` reports the standard deviation and the 25th / 50th / 75th
  percentiles of numeric columns (`std` and `percentiles` in `--json`, with
  the column's `sum`);
  `--percentiles 5,50,95` picks others. Percentiles are exact up to 16 M
  values and estimated from a uniform sample beyond, marked `~`.
- `--value-counts <cols>` (the new name of `--unique`, which stays as an
  alias): each value's share of the rows next to its count, and every value
  as `column, value, count, fraction` rows with `--tsv` / `--csv` or as JSON
  with `--json` / `--ndjson`.
- vvg: selecting two or more cells shows the sum, mean, min, max and count of
  the numeric ones in the status bar.
- vvg: a *Column* tab beside *Row* in the right dock (replacing the *Σ Stats*
  popup) summarises the cursor column — count, nulls, sum, mean, std,
  percentiles, distinct values and their counts — over the rows the filter
  keeps and over the whole tab (an AnnData `obs` beyond the table's
  1000-row preview included), computed in the background on a second copy
  of the tab; copyable cells, double-click a value to filter to it.

### Fixed
- vvg could crash when an export read an HDF5 / AnnData / Cooler file on its
  worker thread while the table read HDF5 too: libhdf5 as distributions
  build it is not thread-safe. Calls into it are now serialised.
- `--unique` counted a literal `(null)` string together with nulls, and
  summarised a stream that failed part-way as if it were complete.

## [1.27.0] - 2026-10-07

### Added
- **R lists and S4 objects** in `.rds` / `.RData`: a structure tab (every
  element and slot: R path, class, type, size, first values) and a tab per
  table-like part named by its path — Seurat (`@meta.data`, assay layers
  named from the assay's cell / feature maps, reductions, graphs),
  SingleCellExperiment (assays, `colData`, `rowData`, `reducedDims`), plain
  lists and environments. Bioconductor `DFrame`s and `GRanges` are tables;
  Matrix-package sparse matrices (C / T / R layouts; numeric, logical,
  pattern) preview 1000 × 200, export in full and give `row, col, value`
  rows with `--matrix long`; bit64 `integer64` reads as int64. R files are
  read by vv's own parser of R's serialization format (XDR, native and
  ASCII; ALTREP compact sequences and deferred strings).
- **Single-cell Cooler (`.scool`)**: summary, chroms, a cells tab (stored
  pixels and count sum per cell), one pixels tab over every cell with a
  leading `cell` column (`-r` applied per cell, through each cell's index)
  and the shared bins.
- **NumPy string and datetime arrays** in `.npy` / `.npz`: `<U` (UTF-32) and
  `|S` (bytes) as strings (binary when not UTF-8), `datetime64` as dates
  (`Y` / `M` / `W` / `D`) or timestamps (`h` … `ns`, multipliers like
  `[10s]`), `timedelta64` as durations; NaT is null.
- **vvg: `--samples` / `--matrix`** — toolbar combos and command-line flags
  for the VCF / BCF sample layout (struct / long / text) and the HDF5 /
  AnnData matrix layout (wide / long); *Copy as vv Command* and *Export View*
  carry a non-default choice.
- **Desktop integration for the new formats**: shared-mime-info types for
  Cooler, Zarr zip, wiggle, BLAST tabular, GenBank / EMBL (plain and gzip),
  POD5, DuckDB (also a `.db` with DuckDB's header) and R data, plus `.h5mu`,
  `.h5seurat` and `.fast5` as HDF5; vvg opens them and the Dolphin
  thumbnailer / Information Panel cover all but DuckDB and compressed
  GenBank / EMBL (R data up to 32 MB, GenBank / EMBL up to 96 MB).
- **DuckDB databases (`.duckdb`, `.ddb`)** when built with libduckdb ≥ 1.5.6
  (optional; not in the static binary): one tab per table and view, opened
  read-only with external file access off; pages fetched as viewed.
  `-DVV_WITH_DUCKDB=OFF` builds without it even when libduckdb is installed.
- **Zarr v2 and v3 stores (`.zarr` directories, `.zarr.zip`)**: AnnData and MuData
  written with `write_zarr` open with the same tabs as their `.h5ad` /
  `.h5mu`; other stores as a hierarchy plus per-array tabs. Blosc via c-blosc
  (optional, auto-detected), zstd, gzip, zlib, lz4, bz2; v3 transpose, bytes,
  vlen-utf8, crc32c and sharding.
- **Oxford Nanopore POD5 (`.pod5`)**: reads, signal (VBZ samples decoded to
  int16 lists) and run_info tabs; read_id shown as UUID text.
- **GenBank / EMBL flat files (`.gb`, `.gbk`, `.gbff`, `.genbank`, `.embl`)**:
  features (qualifiers as columns, 0-based start / end, strand, location),
  records and sequences tabs; `-r` filters features by record and span.
- **Cooler Hi-C matrices (`.cool`, `.mcool`)**: summary, chroms, pixels
  joined to bin coordinates (with `balanced` when the bins carry a weight)
  and bins, one pixels / bins tab per `.mcool` resolution; streamed in
  chunks; `-r` selects the region × region submatrix via the bin index.
- **R data (`.rds`, `.RData`, `.rda`)**:
  data frames, vectors and dense matrices, one tab per object; factors,
  `Date`, `POSIXct`, `NA` and row names mapped; gzip / bzip2 / xz files read.
- **UCSC wiggle (`.wig`)**: `fixedStep` / `variableStep` sections expanded on
  the fly into bedGraph rows (0-based half-open), so they filter, sort and
  export like a bedGraph; a malformed line is reported with its number.
- **MuData (`.h5mu`)**: a summary naming the modalities, the joint obs / var,
  and each modality's AnnData tabs as `name:tab` (matrices labelled by that
  modality's own obs / var). **`.h5seurat`, `.fast5`, `.nc` / `.nc4`** open as
  HDF5; a NetCDF-3 classic file is refused with the conversion command.
- **BLAST / DIAMOND tabular output** (`.m8`, `.blast6`, `.outfmt6`): the 12
  standard `-outfmt 6` columns named and typed (`pident`, `evalue`, `bitscore`
  always real); a custom layout keeps generic names.
- **bzip2 and xz input.** Every text reader — delimited and genomics text,
  FASTA / FASTQ, JSON, plain text, stdin, `in @file` lists — reads `.bz2` and
  `.xz` (and FASTA / FASTQ now `.zst` too), detected by content, including
  concatenated streams. Range queries still need bgzip + tabix.
- **vvg: Find in the JSON tree.** The Find bar searches a tree tab's keys
  and values (case-insensitive text, or a regex), highlights matching rows,
  and opens the tree to the next hit; F3 / Enter steps on, wrapping at the
  end. The scan runs off the UI thread with a progress bar and Cancel, so
  multi-GB documents stay responsive.
- **vvg: JSON tree.** A JSON document opens in vvg as a tree tab over the
  same lazy index as the terminal viewer (children loaded on expand; key,
  value and type columns; jq path and validation in the status bar; the
  value in the detail dock). The context menu opens the array of objects at
  or above a row as a table tab, and copies values and paths. JSON Lines and
  vv's table flags still open a table.
- **Decompression progress for compressed JSON.** Before the tree opens a
  `.json.gz` / `.zst` (or JSON piped in), the copy it maps is written with
  a progress line on stderr (`vv: decompressing x.json.gz: 1.2 GiB`).
- **JSON tree from the multi-file viewer.** With several files open, `t` on
  a JSON file's tab opens its tree view; `t` there on the document returns
  to the tabs, and the tree keeps its place between visits.
- **JSON tree: `t` on nested records.** `t` opens a table of the array of
  objects at or above the cursor — a GeoJSON `.features`, a notebook's
  `.cells`, a HAR's `.log.entries` — read in place from the mapped file;
  on the root it is the whole document as before.
- **JSON tree: line mode (`m`).** The document as JSON text — quoted keys,
  commas, closing brackets on their own rows — with folding kept; `%` jumps
  between a container's brackets.
- **JSON tree: theme picker (`T`)**, as in the table viewer; the choice is
  saved to the config file. The tree's overlays (help, value, theme) are
  framed like the table viewer's, in ASCII outside a UTF-8 locale.
- **JSON tree: go to a path, a line or the first error.** `:` takes a line
  number (`:120`) or a jq-style path (`:.samples[3].id`, `:.["odd key"]`);
  `!` jumps to the first error in an invalid document; `:q` quits.
- **GeoJSON, Jupyter notebooks and HTTP archives** (`.geojson`, `.ipynb`,
  `.har`, plus `.gz` / `.zst`) open as JSON documents: the tree viewer on a
  terminal, re-indented on a pipe, a table with a table flag.

### Fixed
- Integer Hive partition keys (`year=2024`) print without digit grouping
  (`2024`, not `2_024`) in the table view and TUI; they stay int64 for
  `--filter`.
- **Static binary: the interactive viewer starts under tmux, screen,
  kitty, alacritty, foot and other terminals.** ncurses in the static build
  searched only its build prefix for terminal descriptions, so any `TERM`
  but `xterm-256color` / `xterm` / `vt100` / `ansi` fell back to plain
  output. It now searches `/etc/terminfo`, `/lib/terminfo`,
  `/usr/share/terminfo` and `/usr/lib/terminfo` (after `$TERMINFO` and
  `~/.terminfo`), and compiles in tmux / screen / alacritty / foot / linux
  entries for systems with no database.
- The AnnData / MuData / Loom / 10x **summary tab shows its values whole**
  (table view and TUI) instead of eliding them at 32 / 50 characters; `-w`
  still caps when given. The TUI's **Enter detail pane wraps** a value wider
  than the pane onto continuation lines instead of cutting it with `…` (the
  byte-wise cut could also split a multi-byte character such as `×`).
- AnnData `obsm` / `varm` entries stored as pandas DataFrames (per-cell
  hashtag / antibody scores from CITE-seq and cell-hashing pipelines) open as
  tables like `obs`, instead of a tab reading "Cannot open dataset".
- **JSON tree viewer crash when the file shrinks.** A JSON file rewritten
  shorter while open made vv die with SIGBUS on the next read past its new
  end; those reads now see zeros (shown as an error in the tree) and the
  status line says the file changed on disk.

## [1.26.1] - 2026-10-02

### Added
- **Screenshots.** The README is now a short overview; `docs/formats.md`
  shows each format in vv and vvg, `docs/vvg.md` describes the desktop
  viewer. The AppStream metainfo lists vvg screenshots for software centres.

### Fixed
- **Empty table output.** A `--filter` that matched nothing, or a region
  with no records, printed nothing in the table view (exit 0); the header,
  the footer and "no rows match --filter" are now printed, as for an empty
  file.
- **AnnData `obs` / `var` with `-n` and `--filter` / `--sort`.** `-n N`
  limited the rows read, so the filter or sort saw only the first N rows
  (`-n 3 --filter 'cell_type == "B"'` found nothing when the first three
  cells were not B), and without `--filter` a sort covered only the
  1000-row preview. Both now range over every row; `-n` cuts the result.
- **vvg column headers.** A categorical column's header showed Arrow's
  `dictionary<values=string, indices=int32, ordered=0>` and was sized to it;
  it now reads `category[string]` as in vv, and nested types longer than 32
  characters are elided in the header (full type in the tooltip).
- **NumPy summary labels.** `.npz` arrays of fixed-width strings (`<U11`,
  `|S2`) or datetimes were labelled "pickled / object — skipped"; the label
  now names the dtype class ("strings — not supported", "datetime — not
  supported"); object arrays keep the pickled label.
- **Low-contrast JSON tree punctuation.** Fold markers, `:`, brackets, item
  counts and collapsed previews used the table's separator colour (dark grey
  238, dimmed); they now use the row-index colour, readable on dark and
  light themes.
- **`--select` table footer.** The table view printed "N more column(s) not
  shown (-c 0 to see all)" for the columns `--select` left out; `-c 0` does
  not bring those back, and the note is no longer printed with `--select`.
- **Truncated values in the column stats popup (`S`).** The popup is sized
  to its widest value, but the space for a value was computed one column
  short, so that value was always cut (`Max 144…`); the popup also had an
  empty last line.
- **Invisible strings in the JSON tree viewer.** String values were drawn
  black on black in builds linked against the wide ncurses library (all
  1.26.0 packages): it reports 65 536 colour pairs on `xterm-256color`, and
  the reserved string pair (the last one) is beyond what `COLOR_PAIR()`
  addresses. The table viewer's on-demand pairs (log levels, RGB swatches)
  stop at 255 for the same reason.
- **Blank right-hand columns on the table viewer's first frame.** A column
  that came into view only after the column widths were fitted (e.g. `AF` of
  a VCF split into INFO columns, on a 110-column terminal) was not loaded and
  painted empty until the first key press.

## [1.26.0] - 2026-10-02

### Added
- **JSON tree viewer.** On a terminal a JSON / NDJSON file (or JSON piped
  in) opens in a folding tree: keys and indices, scalars as written,
  previews of collapsed containers (`{…} 3 keys  {"id": 1, …}`), the jq path
  of the cursor, regex search that reveals hidden matches, copy of the value
  / path / key (OSC 52), folding to a depth, and `t` for the table view of
  the records (and back). The file is mapped and indexed lazily, a page of
  children at a time: a 281 MiB file with 3 million items opens in 0.7 s and
  `G` reaches its last item in 0.3 s. A strict validator runs in the
  background; a truncated file shows its valid part and an error row.
  `--tree` / `--no-tree`, config `json_view = tree|table`.
- **JSON documents: pretty print and paths.** `vv x.json` on a pipe prints
  the document re-indented (two spaces, numbers and strings exactly as in the
  file) from a streaming lexer, in constant memory; `--pretty` does the same
  on a terminal. `--json-paths` prints one `path = value` line per leaf with
  jq paths (`.a.b[0] = 1`, `.["a b"] = "x"`; NDJSON records `.[i]`).
  Malformed JSON prints the valid part and names the byte, line and column
  of the error (exit 1).

### Changed
- **`vv x.json` on a terminal opens the tree viewer** instead of the table
  viewer; `t` switches to the table, `--no-tree` / `json_view = table` keep
  the table as the default.
- **`vv x.json` on a pipe prints JSON.** It printed a 10-row table of the
  records, with nested values cut to 32 characters. `-t`, `-n`, `--no-tree`
  or any export / report flag still reads the file as a table.

### Fixed
- **Garbled glyphs in builds made on Debian / Ubuntu.** The build linked
  the narrow ncurses library there, which prints UTF-8 glyphs (the table's
  box lines, ellipses) as `M-bM-^TM-^@`. It now requires ncursesw.
- **JSON in the table viewer started blank.** The rows of a JSON file stayed
  empty until a key was pressed: the first frame read the first batch but
  loaded no columns from it.
- **JSON on stdin.** Piped JSON went to the TSV reader. It is now
  recognised by its content: `cat x.json | vv -` prints the document and
  `cat x.ndjson | vv - --tsv` gives the same table as the file.

## [1.25.0] - 2026-10-01

### Added
- **Typed VCF / BCF samples (`--samples`).** Each sample column of a
  multi-sample file is now a struct typed from the `##FORMAT` declarations
  (`{GT: 0/1, AD: [5, 6], DP: 11}`; `Number≠1` numeric keys are lists) and
  the FORMAT column is folded into them; `--flatten` makes them `S1.GT`,
  `S1.DP`, …. `--samples long` gives one row per record × sample with a
  `sample` column and one typed column per FORMAT key, so `--filter
  'DP < 10'` reaches every sample; `--samples text` keeps the previous
  packed strings. The viewer and every export take it; vvg shows the
  struct default.
- **Long matrix layout (`--matrix long`).** AnnData `X` / layers / obsm /
  varm, `raw.X`, Loom and Cell Ranger matrices and 2-D datasets can be shown
  and exported as one row per stored entry (sparse) or non-zero cell
  (dense): `obs`, `var`, `value` — or the file's own index names (`CellID`,
  `Gene`, `barcode`, `feature`; `dim` for an embedding) — with categorical
  labels. It covers the whole matrix, not the preview, in the viewer and in
  every export.
- **Heatmap images in iTerm2 and WezTerm.** `--heatmap` drew half-blocks
  there; the auto backend now sends a PNG with iTerm2's inline-image
  protocol (OSC 1337), which both terminals display, and `--image-mode
  iterm` selects it explicitly. Inside tmux / screen, which drop image
  escapes, auto uses half-blocks (as for the markdown viewer's images).
- **Flat OpenDocument (`.fods`).** A `.fods` is the `content.xml` of an
  `.ods` as a single XML file (LibreOffice's *Flat XML ODF Spreadsheet*); it
  was refused with a conversion hint and now opens like an `.ods` — one tab
  per sheet, same cell typing.
- **Whole-matrix export.** `--tab X --parquet` (or `--tsv`, `--csv`, `--json`,
  `--describe`, vvg's *Export*) on an AnnData / HDF5 matrix larger than the
  1000 × 200 preview exited 1; it now streams every row and column — dense
  datasets by hyperslab, CSR groups by `indptr` range, densified — in blocks
  of about 4 million cells, with the preview's labels (obs names, one column
  per gene or embedding dimension) and value types. Loom matrices and layers
  (stored genes × cells) and Cell Ranger matrices stream the same way, cells
  × genes; an AnnData CSC matrix is transposed to CSR in memory on the first
  read (about 12 bytes per stored value). A NumPy array past 4096 columns is
  still refused with its real shape.
- **`--flatten`.** Struct columns (Parquet / Arrow / JSON nesting) become one
  column per leaf, named by path — `st.a`, `st.b.c` — recursively; a null
  struct makes its leaves null, lists and maps keep their shape. The leaves
  work with `--select`, `--filter 'st.a > 3'`, `--sort` and the exports.
- **vvg takes vv's view flags.** `vvg --filter … --select … --sort … --tab …
  -r … file` opens the file in that view (region / session options, tab,
  columns in the given order, filter, sort), so a `vv` command line can be
  moved to the window; unknown options are an error and `--help` lists the
  flags. Previously every argument starting with `-` was ignored and a flag's
  value was taken as a file name. *Copy as vv Command* now records the
  columns' on-screen order.
- **`--tags` for PAF.** minimap2's optional `TAG:type:value` fields after
  PAF's 12 mandatory columns (`NM:i:5`, `tp:A:P`, `cg:Z:…`) were dropped;
  `--tags NM,tp,cg` now adds them as columns, typed from each tag's type
  (`i` → int64, `f` → double, else text), null where a record lacks the
  tag — so `--filter 'NM <= 2'` works on a PAF as on a BAM.
- **Per-row-group `--stats`.** `--stats` ends with a row-group table (rows,
  first row, compressed / uncompressed size); `--select` narrows the columns
  and adds their min / max per row group from the statistics — how well a
  file is laid out for range pruning. `--stats --json` gains
  `row_group_stats` with every row group's per-column nulls / min / max.
- **`.bgz` files.** bgzip's `.bgz` suffix (gnomAD ships `*.vcf.bgz`) was not
  recognised and the file was shown as plain text. It is now read like `.gz`
  — `x.vcf.bgz`, `x.bed.bgz`, `x.fq.bgz` open as VCF / BED / FASTQ, and `-r`
  uses the `.tbi` beside them. The KDE MIME type for compressed VCF lists
  `*.vcf.bgz`.
- **Line editing and UTF-8 in the TUI's `/ ? & :` bars.** The input bars
  took ASCII only (a UTF-8 character was dropped), appended at the end, and
  Backspace removed one byte. They now edit at a cursor in whole UTF-8
  characters — Left / Right (Ctrl-B / F), Home / End (Ctrl-A / E),
  Backspace, Delete (Ctrl-D), Ctrl-U / Ctrl-K to the start / end, Ctrl-W the
  previous word — so `name == "café"` can be typed and a typo fixed without
  retyping; text wider than the screen scrolls with the cursor.
- **AnnData storage layout in the summary tab.** How `X`, `raw.X` and each
  layer are stored, read from HDF5 metadata alone (milliseconds even on a
  network mount): file size; encoding and version, stored values per row,
  bytes on disk against raw size; for each of `data` / `indices` / `indptr`
  the dtype, chunk length and bytes (or contiguous) and the filter pipeline
  (`shuffle + gzip 5`, `lzf`, `zstd`, …); and for a sparse matrix how many
  rows one `data` chunk spans and the least any row slice decompresses,
  marked `(large chunks)` above 64 MiB. The rows follow the existing summary
  rows, so a preview of the summary still starts with the matrix and obs /
  var.
- **BEDPE, 4DN pairs, GCT and MAF files open as tables.** These tab-separated
  layouts were shown as plain text (unknown extension), and renamed to
  `.tsv` they lost rows or failed. `.bedpe` gets bedtools' column names (no
  header row); `.pairs` takes its names from the `#columns:` line; `.gct`
  (GenePattern 1.2 / 1.3) keeps the version, dimensions and 1.3
  column-metadata lines out of the data, so sample columns stay numeric;
  `.maf` (mutation annotation) skips its `#version` lines. A UCSC alignment
  `.maf` (`##maf`) is still shown as text. Plus `.gz` / `.zst`.
- **`--seq-stats` for FASTA / FASTQ.** One pass, one row, like `seqkit stats
  -a`: record count, total / min / mean / max length, N50, GC % (over
  A/C/G/T/U, N excluded) and, for FASTQ, the share of bases at Q20 and Q30;
  the type (DNA / RNA / Protein) is read from the residues. Composes with
  `--tsv` / `--json`. Lengths are kept as a histogram, so memory does not
  grow with the read count.
- **Index record counts in `--contigs` and `--count`.** An index that counts
  records now fills in per-sequence counts in `--contigs`: `mapped` and
  `unmapped` reads for a BAM (`.bai` / `.csi`, as `samtools idxstats`, with
  the unmapped reads without a position in the footer), `records` for a BCF
  or bgzipped VCF (`.tbi` / `.csi`, as `bcftools index --stats`; a sequence
  with records but no `##contig` line is added). `--count` on such a file,
  with no `--filter`, `-r` or `--distinct`, takes the total from the index
  instead of reading every record. A CRAM index holds no counts.
- **Arrow IPC stream format.** The footer-less stream format (`.arrows`, as
  written by `pyarrow.ipc.new_stream` or Arrow Flight dumps) was refused as a
  binary file. It is read front to back, one record batch per chunk, so it
  streams like the text readers and works from stdin or a pipe without a
  temporary copy (`producer | vv -`). A stream saved as `.arrow` or under an
  unknown extension is recognised by its leading 0xFFFFFFFF marker; a stream
  cut off mid-batch reports the error and exits 1.
- **PLINK files.** A PLINK 1 `.bed` genotype file was read as a BED with one
  column of hex bytes. It is recognised by its magic bytes (`6c 1b`) and
  refused, as is a PLINK 2 `.pgen`, with the command that exports the
  genotypes to a VCF (`plink2 --bfile NAME --export vcf bgz --out NAME`). The
  variant and sample tables, shown as plain text before, open as tables with
  PLINK 2's column names: `.bim` (`CHROM ID CM POS ALT REF`) and `.fam`
  (`FID IID PAT MAT SEX PHENO1`, space- or tab-separated) without a header
  row, `.pvar` / `.psam` from their `#` header line (or in `.bim` / `.fam`
  order without one).
- **TUI value counts (`F`).** `F` lists how often each value of the
  cursor's column occurs among the rows the live filter keeps, most frequent
  first with its share; Enter narrows the filter to that value (`col ==
  value`, or `is null`), added to every OR branch of the current filter.
  Lists, structs, maps, binary and extension columns are counted but not
  filtered, with the reason shown. Past 200,000 distinct values, rows holding
  a new value are counted only in the total, and the sheet says how many.
- **`-r` on text files without an index.** `-r` on an unindexed BED, VCF,
  GFF / GTF, SAM, PAF or mpileup file failed with "No tabix index", after
  htslib's own `[E::idx_find_and_load]` line. vv now reads the whole file and
  keeps the lines a tabix query would return, by tabix's span rules (VCF
  `POS` plus the `REF` length or `INFO` `END=`, SAM `POS` plus the `CIGAR`'s
  reference length, a zero-length BED interval as 1 bp), with a note on
  stderr. Plain and gzipped files alike; the UCSC / Ensembl chromosome alias
  applies. A CSV / TSV still needs an index, and its error now says so and
  points to `--filter`; the htslib line no longer appears.

- **Key-value metadata and `--stats --json`.** The metadata a Parquet or
  Arrow IPC writer stores beside the data (pandas' index description, an
  assembly name, a LociSSD manifest) was not shown anywhere. `--schema`,
  `--stats` and the table footer now list it one key per line, each value cut
  to about 80 characters with its size; `--schema --json` carries the full
  values under `metadata` (`{}` when there are none). `--stats --json` writes
  the footer rollup as one object — file totals, `metadata`, and per column
  `type`, `codecs`, compressed / uncompressed bytes and `nulls` — where it
  printed the text table; on a non-Parquet file it exits 1.

### Changed
- **Multi-sample VCF / BCF samples are typed structs by default.** The
  sample columns were the packed FORMAT strings (`0/1:5,6:11`) next to a
  FORMAT column; they are now one struct per sample (see `--samples` above)
  and FORMAT is folded into them. `--samples text` gives the previous
  columns.
- **Struct cells read `{a: 1, b: x}`.** Struct values (Parquet, Arrow, ORC,
  JSON nesting) were shown with Arrow's typed form, `{a:int64 = 1, b:string
  = x}`; null fields are now left out.

### Fixed
- **`--gt-stats` with `--expand`.** The genotype counts took every column
  after FORMAT for a sample, including the INFO keys `--expand` appends, so
  `--expand INFO --gt-stats` counted an extra "sample" (n_called 3, AN 5 on
  a two-sample file). It now counts the sample columns only.
- **Read errors in `--describe`, `--sort`, `--tail`, `--sample`.** A
  malformed record or truncated file part-way through was summarised,
  sorted or sampled as if the rows before it were the whole file (exit 0);
  these modes now report the error and exit 1, as the exports do. vvg's
  status bar shows a read error instead of presenting the rows before it
  as the file.
- **FASTQ / FASTA and SQLite previews read only the rows shown.** `-n 3`
  (and thumbnails) read a whole 4096-record batch first — up to 64 MiB of
  long reads; they now read three records, and a malformed record after
  them no longer fails the preview (the whole-file modes still report it).
- **BCF sample columns are named.** A BCF packed FORMAT and every sample into
  one tab-joined `FORMAT_SAMPLES` column, where the same data as a text VCF
  had `FORMAT` and one column per sample. A BCF now has those columns too,
  named from the header, so `--select S2` and per-sample views work on either.
- **FASTA / FASTQ / SAM / VCF / GFF on stdin.** Piped genomics text was read
  as TSV — a FASTQ came out as four-line text rows, a VCF lost its `##`
  header handling. The first lines now pick the reader: FASTA (`>`), FASTQ
  (`@` with a `+` third line), SAM (an `@HD` / `@SQ` / … header), VCF
  (`##fileformat=VCF`), GFF (`##gff-version`); plain or gzipped. FASTA /
  FASTQ are copied to a temporary file for the sequence reader. `--text`
  and `-d` still apply.
- **TUI: rows left blank on a stream with small batches.** A FASTQ batch
  closes early on a byte budget, so with long reads it can hold fewer
  records than the screen has rows. The viewer read one more batch per
  redraw and loaded only the top and bottom chunks, leaving the rows between
  blank while the status bar claimed them ("Row 1-20/?"). It now reads on
  until the viewport is filled; while the total is unknown, the status range
  ends at the rows loaded.
- **Delimited records longer than 16 MiB.** A line longer than the reader's
  16 MiB block (a long sequence field) failed with Arrow's "straddling object
  straddles two block boundaries". Opening now retries with 4× larger blocks
  (up to 1 GiB), and a long record later in the file is reported with the new
  `VV_CSV_BLOCK_MB` setting named, which sets the block size (also for JSON).
- **AnnData bool and categorical columns keep their types.** A bool `obs` /
  `var` column (h5py's HDF5 enum `{FALSE, TRUE}`) was read as the text
  `TRUE` / `FALSE`, and every categorical was decoded to plain strings, so
  `--schema` showed `string` for a bool, a categorical of bools and a
  categorical of strings alike. A bool column is now `bool` (`== true`
  filters it); a categorical is a dictionary column typed by its categories.
  Everywhere vv names a type (`--schema`, `--describe`, `--stats`, the TUI,
  vvg), a dictionary column reads `category[string]`, `category[bool]`,
  `category[string, ordered]` instead of Arrow's
  `dictionary<values=…, indices=…, ordered=…>`.
- **Binary files on stdin and through process substitution.** Stdin refused
  Parquet, Arrow IPC, Feather and BAM / BCF ("requires a seekable file; ...
  use process substitution"), and process substitution failed for every
  format, text included (`vv <(cat x.tsv)`: "/dev/fd/63: lseek failed"). A
  pipe path (process substitution, a FIFO) is now read like stdin: text
  streams in, and a binary format recognised by its magic bytes (Parquet,
  Arrow, Feather, ORC, LociSSD, BAM, BCF, CRAM, SQLite, HDF5 / AnnData,
  NumPy, xlsx, ods, bigWig / bigBed, 2bit) is copied to a temporary file in
  `$TMPDIR` and opened from there; stderr names the file, which is removed
  at exit and on SIGINT / SIGTERM / SIGHUP. A bgzipped stream is identified
  by content (BAM, BCF, VCF, BED, FASTQ, FASTA).
- **`--filter` `==` on float32, decimal and boolean columns.** A float32 cell
  was compared with the literal as a double: the column holds 0.05f
  (0.0500000007…), so `Score == 0.05` matched nothing, `Score in (0.05, 0.1)`
  matched nothing and `Score > 0.05` included the row showing 0.05. The
  literal is now rounded to float32 first (as NumPy 2 compares a Python float
  with a float32 array). A decimal was converted to a double with rounding
  error (99.99 at scale 2 became 99.99000000000001, so `dec == 99.99` matched
  nothing); it is now the double nearest its text. A boolean column never
  equalled any literal (`b == "true"` matched nothing, `b == true` was "bad
  number"); it now takes `true` / `false`, bare or quoted.
- **`--schema --json` names Parquet.** `format` was `""` for a plain Parquet
  file; it is `"Parquet"`. The non-Parquet `--stats` note names the format
  (`this file is a BAM source`) instead of repeating the whole footer.
- **vvg: Ctrl+C copies the selection.** Ctrl+C was bound both to Edit ▸ Copy
  and to a separate window shortcut. Qt treats a key with two window
  shortcuts as ambiguous and runs neither, so Ctrl+C copied nothing; the
  right-click Copy worked. The duplicate is removed. Find Next is now an Edit
  menu action on F3 only: the platform Find Next binding also includes
  Ctrl+G on GNOME and generic Qt themes, which made Go to Row (Ctrl+G) and
  Find Next both unresponsive there.

## [1.24.0] - 2026-09-29

### Added
- **Nested values in `--json` / `--ndjson` are JSON.** List, struct, map and
  fixed-size-list cells were written as a quoted string of their display form
  (`"Tags": "[enhancer, open]"`), which a consumer had to re-parse and which
  lost the element types. They are now written recursively: a list or
  fixed-size list is an array, a struct an object, a map an object keyed by
  the map key as text (`{"1": "one"}` for an integer key), and a dictionary
  cell its decoded value; elements are typed like top-level cells (numbers,
  booleans, null). Dates, decimals, binary and extension columns remain
  strings.
- **Date and timestamp literals in `--filter`; dates in `--describe`.** A
  quoted date against a date or timestamp column compared the column's raw
  day / millisecond count as text and matched nothing (`d > "2024-01-01"`
  gave 0 rows). The literal is now a point in time in the column's own unit:
  `YYYY-MM-DD`, optionally ` HH:MM[:SS[.fraction]]` (or `T`) and a zone (`Z`,
  `±HH:MM`; converted to UTC); a date alone is midnight. Temporal columns are
  compared as exact integers (a nanosecond timestamp keeps its precision).
  A literal that is not a date, or is out of the unit's range, is an error.
  `--describe` shows a date / timestamp column's min / max / mean as dates
  (`2023-12-31`, `2024-06-15 12:30:00.000Z`) instead of epoch counts; the
  `--json` form keeps the counts.
- **vvg scrolls smoothly.** The grid scrolled one whole column horizontally
  and one row vertically per step, so the leftmost visible column stayed
  aligned to the window edge (except when scrolled fully right). It now
  scrolls by pixels in both directions. View ▸ Smooth Scrolling turns it off
  for the per-item stepping; the choice is saved (`smoothScroll` in
  `~/.config/vv/vvg.conf`).
- **The TUI opens with `--filter`, `--select` and `--sort` applied.** On a
  terminal the interactive viewer ignored `--filter` and `--select`, and
  `--sort` was baked into a materialised copy it could not undo (no sort
  indicator, `u` did nothing). They now set the viewer's opening state: the
  live `&` filter (Esc clears it), the visible columns in `--select` order
  (`c` changes them) and the `s` sort (`u` clears it). A bad `--filter` or
  `--select` is reported before the viewer starts. A `--sort` column that
  `--select` leaves out is still applied to the rows before the viewer opens.
- **`col in @file` in `--filter`.** The members of an `in` set can come from
  a file — `--filter 'gene_id in @genes.txt'`, `not in @…`, or `in @"path
  with spaces"` — one value per line (the line's first tab-separated field,
  trimmed; blank lines skipped; gzip / zstd decompressed). Every `in` set is
  now hashed once at parse time, so a row costs one lookup rather than a
  scan of the members (and, on a numeric column, a number parse per
  member): a 100,000-member set filters 20M rows in 1.25 s. Applies to
  `--filter`, the TUI `&` filter and vvg's filter bar.
- **`--pileup` applies samtools mpileup's default filters.** vv's pileup
  used every read and every base, so it matched `samtools mpileup --ff 0
  -Q 0 -A -x`, not plain `samtools mpileup`: duplicates, secondary, QC-fail
  and unmapped reads, bases below quality 13 and anomalous pairs were all
  counted, and overlapping mates counted twice. It now skips reads with
  `UNMAP,SECONDARY,QCFAIL,DUP` set and paired reads that are not properly
  paired, drops bases below quality 13 (the depth column counts what is
  shown; a fully filtered position prints depth 0 and `*`), and merges
  overlapping mates' qualities. Each is overridable: `--exclude-flags` /
  `--ff`, `--require-flags` / `--rf` (flag names or numbers), `--min-mapq`,
  `--min-bq`, `--count-orphans`, `--ignore-overlaps`. Output is
  byte-identical to samtools 1.24 under each default and override. The
  options without `--pileup` are an error. As before, there is no `-d`
  depth cap.
- **`has` / `lacks` bit-flag operators in `--filter`.** `FLAG lacks
  UNMAP,SECONDARY,DUP` keeps rows with none of those bits set (samtools
  `view -F 0x504`), `FLAG has PAIRED,READ1` rows with all of them. Members
  are the SAM FLAG names as samtools spells them (any case) or numbers
  (`FLAG lacks 0x904`); an unknown name is a parse error that lists the
  valid ones, and the operators refuse a non-integer column. Bits could only
  be tested before by arithmetic the grammar does not have. Applies to
  `--filter`, the TUI `&` filter and vvg's filter bar.
- **Backtick-quoted column names in `--filter`.** A column whose name has a
  space or operator characters could not be filtered: `Sample ID == "S1"`
  split into two tokens and `End) > 100` lexed `)` as punctuation. Such a
  name is now written in backticks — `` `Sample ID` == "S1" ``,
  `` `End)` > 100 `` — with a doubled backtick for a literal one, as in SQL
  and pandas `query()`. An unknown bare word that starts a longer column name
  suggests the backticked form; an unterminated backtick, or a backticked
  name in value position, is an error. Applies to `--filter`, the TUI `&`
  filter and vvg's filter bar.
- **AnnData matrix profiles in the summary.** The summary tab gains a
  `X profile`, `layers[…] profile` and `raw.X profile` row: the dtype, how
  much of a sparse matrix is stored (`2962007 stored of 787 × 36601
  (10.3%)`), and over a labelled sample — the first 100,000 stored values, or
  a dense matrix's leading rows — the max, the zero share (dense) and
  whether the values are whole numbers ("all non-negative whole numbers
  (looks like raw counts)" / "not whole numbers (e.g. 2.5)" / "all zero").
  Raw counts and normalised or log values can be told apart without opening
  the matrix. The sample is one read per matrix; opening a 787 × 36,601
  AnnData with three matrices takes the same ~0.1 s as before.
- **AnnData `obsp` / `varp` graphs as edge lists.** Each sparse (CSR / CSC)
  pairwise graph — scanpy's neighbour `connectivities` and `distances`, a
  `varp` gene graph — opens as a tab with one row per stored edge: `i`, `j`,
  their obs (or var) names, and `weight`. It is streamed in 1M-edge chunks
  straight from `indices` / `data`, never densified, so counts, filters,
  sorts and exports cover every edge (a 3M-edge kNN graph: `--count` 0.04 s,
  full TSV 1.2 s, 143 MB). The summary lists the graphs; a dense entry is
  listed as not shown. `obsp` / `varp` were skipped without mention.
- **vvg unpacks GFF/GTF attributes and VCF INFO.** A new **Expand**
  toolbar toggle, on by default, opens GFF/GTF files with their `attributes`
  column and VCF/BCF files with their `INFO` column unpacked into one column
  per key, as the CLI's `--expand` does (a GENCODE v50 GFF3 opens with 19
  attribute columns — `gene_id`, `gene_name`, `transcript_type`, `tag`, … —
  beside the original 9). The expanded columns can be sorted and filtered;
  Copy as vv Command and Export View As… include `--expand`. The column
  comes from the new `packed_column_for()` in `vvcore.hpp`. `--expand` was
  CLI-only: vvg had no way to set it.
- **AnnData `.raw` tabs.** A file that keeps `.raw` (scanpy's raw counts
  over every gene beside a normalised, gene-subset `X`) opens with a
  `raw.X` tab — cells × raw genes, labelled by obs and by `raw/var`'s index
  rather than `var`'s — and a `raw.var` table; CSR, CSC and dense `raw/X`
  are read. The summary lists both. `raw/` was skipped without mention.
- **vvg: File → Export View As…** (Ctrl+E). Writes the active tab's view —
  filter, sort, visible columns, and the session's region / pileup / tags /
  GT-stats / contigs options — to Parquet, Arrow IPC, TSV, CSV, JSON or
  NDJSON by extension. The export runs through the CLI's writers via a new
  `export_view()` in `vvcore.hpp`, which opens its own source, so the file is
  identical to `vv <copied options> --parquet/--arrow/--tsv/…` output. It runs
  on a worker thread with a live row count and Cancel, writes to
  `<file>.part` and renames on success (removing it on error or cancel, so an
  existing file is left as it was), and refuses to write over the input file
  or into an input dataset directory.
- **vvg: Copy as vv command** (Edit menu, table right-click menu,
  Ctrl+Alt+C). Copies the shell-quoted `vv` command line that reproduces the
  active tab: the file (absolute path), `--tab` for a sheet / dataset other
  than the first, the session's region options (`-r`, `--coords NCBI`,
  `--slop`), `--pileup`, `--tags`, `--gt-stats`, `--contigs`, the applied
  `--filter`, the `--sort` column and direction, and `--select` with the
  visible columns when any are hidden. A column name that `--select` cannot
  take literally (containing a comma, or with leading / trailing spaces) is
  given by its position. The NPZ slice position has no CLI equivalent and is
  not included.
- **Header summary for alignment and variant files.** `--contigs` now also
  reports the sort order (`@HD SO`), the number of read groups, the distinct
  samples (`@RG SM`, or the VCF sample columns) and the distinct programs that
  produced the file (`@PG` name and version, or VCF `##source`), still from the
  header alone. Dolphin's Information panel shows the same summary for BAM,
  SAM, VCF and BCF files as their description, and the programs as the
  generator, in place of their fixed column list.
- **Genomic file types for KDE / freedesktop desktops.** Without them,
  `.vcf` files opened as vCards, `.bam` / `.bcf` / `.vcf.gz` in an archive
  tool, `.sam` as a Lotus AmiPro document, and `.bed`, `.gtf`, `.fa`,
  `.fastq` and the rest had no type at all. `vv-formats.xml` now defines 27
  types: BAM, CRAM, SAM, VCF, BCF, BED (with the ENCODE peak formats),
  bedGraph, GFF, GTF, bigWig, bigBed, FASTA, FASTQ, 2bit, PAF, pileup and
  Matrix Market, plus a compressed type for each `.gz` text format. VCF and
  SAM are identified by content where their extensions collide, so real
  vCards stay `text/vcard`. `vvg` is registered for all of them. The Dolphin
  thumbnailer and the Information-Panel extractor handle all except CRAM and
  FASTA.
- **Loom files open as labelled tabs.** vv listed `.loom` as supported but
  showed it as a generic HDF5 file: the expression matrix and layers had no
  tab and each cell / gene attribute was its own one-column tab. Loom files
  (loompy, velocyto, SCope) now open as `summary` (spec version, shape, layers,
  attributes, graphs), `matrix (preview)` and one `layers[…]` tab per layer —
  stored genes × cells, shown cells × genes, labelled by `CellID` / `Gene` or
  the other writers' names (`obs_names` / `var_names`, …) — and `cells` /
  `genes` attribute tables. Integer layers stay integer-typed.
- **Cell Ranger HDF5 (`filtered_feature_bc_matrix.h5`) opens as labelled
  tabs.** vv showed these files as a generic hierarchy with one tab per raw
  dataset (`/matrix/data`, `/matrix/indices`, …). v3 files (the `/matrix`
  group) and v2 files (one group per genome) now open as `summary` (shape,
  stored entries, counts per `feature_type`, chemistry), a `matrix` preview
  shown cells × features and labelled by barcode and feature name (a repeated
  name gets its id appended), `features` (`id`, `name`, `feature_type`,
  `genome`, …) and `barcodes`.
- **10x Genomics / STARsolo matrix directories open as labelled tabs.** A
  directory holding `matrix.mtx(.gz)`, `barcodes.tsv(.gz)` and `features.tsv(.gz)`
  (or v2 `genes.tsv`) — `filtered_feature_bc_matrix/`, `Solo.out/Gene/filtered/`
  — failed as a dataset (the three files' schemas differ). It now opens as
  `matrix`, `features` and `barcodes` tabs: the matrix entries stream with
  `feature_id`, `feature_name`, `feature_type` and `barcode` columns appended,
  so `--filter 'feature_name == "CD74"'` or `barcode == "…"` work. A matrix
  written barcodes × features is recognised by its shape; a matrix whose shape
  fits neither sidecar is an error rather than mislabelled. vvg's
  *Open Folder…* gets the same tabs.
- **MatrixMarket `.mtx` / `.mtx.gz` files open as tables.** The sparse matrix
  format written by Cell Ranger and STARsolo (`matrix.mtx.gz`),
  `scipy.io.mmwrite` and R `Matrix::writeMM` was shown as plain text. A
  `coordinate` file is now listed one stored entry per row as `row`, `col`,
  `value` (no `value` for a `pattern` matrix), with 0-based indices like
  `scipy.io.mmread`, typed from the banner (integer → int64, real → double) and
  streamed, so `--filter`, `--sort`, `--describe` and `--parquet` work on it. The
  footer shows the shape and entry count. Symmetric files (one triangle stored)
  and dense `array` files are refused rather than listed misleadingly, and an
  index outside the declared shape or an entry count that disagrees with the
  size line is an error.

### Fixed
- **Binary and Arrow extension columns render, sort and deduplicate.**
  - BINARY / LARGE_BINARY showed only `<binary 4B>`, so distinct blobs of
    one length looked the same and `--distinct` merged them; FIXED_SIZE_BINARY
    wrote its raw bytes (control characters, NULs) into the table and the
    terminal. Binary now renders as its text when it is printable UTF-8 (older
    Parquet writers store strings as BINARY) and as `0x` + hex otherwise.
  - Extension columns fell back to Arrow's multi-line `ToString`, splitting
    table rows: `arrow.uuid` now renders as `8-4-4-4-12`, `arrow.json` as its
    text, `arrow.bool8` as `true` / `false` (a JSON boolean in `--json`), any
    other extension type as its storage.
  - `--sort` and `--distinct` built their output with an Arrow builder, which
    Arrow cannot make for an extension type, so sorting any table with an
    extension column failed ("cannot construct builder for type
    extension<arrow.uuid>"). They now gather the storage and re-wrap it; the
    extension type is kept in `--parquet` / `--arrow` output.
- **An integer literal in `--filter` compares correctly against a float
  column.** The float cell was truncated to an integer first, so on a column
  of 0, 0.05, …, 0.95 `Score > 0` matched 0 rows (not 19), `Score == 0`
  matched all 20 (not 1) and `Score != 0` matched none; `Score > 0.0` was
  right. Float cells are now compared as doubles whatever the literal looks
  like. Applies to `--filter`, the TUI `&` filter and vvg's filter bar.
- **Floats are exported without rounding.** `--tsv` / `--csv` / `--json` /
  `--ndjson` / `--md` (and vvg's Export View) wrote every float with 6
  significant digits: 1234567.891 and 1234567.892 both came out as
  `1.23457e+06`, and `--distinct` / `--unique` merged them into one value. They
  now write the shortest text that reads back as the same number
  (`1234567.891`; a float32 as the float it is, `16777216`). The table view,
  TUI and vvg grid keep 6 digits. `--json` / `--ndjson` write NaN and ±Inf as
  `null` (they wrote `nan` / `inf`, which is not JSON). A 20M-row TSV export
  with a double column takes 2.5 s (was 3.4 s).
- **BAM `--tags` columns of SAM type `f` are float32.** The single-precision
  value was widened into a float64 column, so an exact export printed 0.9 as
  `0.8999999761581421`; it prints `0.9`. htslib's `d` type stays float64.
- **TUI: `/` search, `n` / `N` and `:N` reach rows past the first screen.**
  They moved only the viewport; the next redraw scrolled back to the cell
  cursor, so a match or a row off the first screen was never shown and the
  keys appeared to do nothing. They now move the cursor: onto the matching
  row, and onto a matching cell of it (so `y` copies the match), or onto row
  N. `n` / `N` continue from the cursor. The help overlay no longer says `y`
  copies "the top-left visible cell", that Enter opens "the top-visible row",
  that a click scrolls a row to the top, or that `?` toggles help (`?` is
  backward search; help is `H` / F1).
- **Matrix previews are no longer exported as if they were the whole
  matrix.** HDF5 / AnnData / Loom / 10x matrices (`X`, layers, 2-D datasets)
  are read as a 1000-row × 200-column preview, and a NumPy array as its first
  4096 columns. `--tsv` / `--csv` / `--json` / `--ndjson` / `--md` /
  `--parquet` / `--arrow`, `--describe`, `--unique`, `--sample` and `--tail`
  on such a tab wrote or summarised the preview and exited 0 — `--tab X --tsv`
  of a 787 × 36,601 AnnData wrote 200 genes. They now exit 1 naming the real
  shape (`tab 'X (preview)' is a 787 × 200 preview of a 787 × 36601 … matrix`).
  `--count` still answers when every row is in the preview, and `-n N` with
  N within the preview's rows is allowed for a matrix capped only in rows.
  Generic 1-D HDF5 datasets are now read in full by those modes, like obs /
  var columns (a 1,500-element dataset exported 1,000 rows). vvg's Export
  View As… applies the same rules, and exports an obs / var tab in full
  (it wrote the 1,000-row preview).
- **vvg shows no rows for a filter that matches nothing.** The table model
  used an empty row order to mean "unfiltered", so a filter with no matching
  rows displayed the whole table (`Score > 1` on a file whose scores are all
  below 1 showed 20 of 20 rows; the CLI returns 0), and Find searched those
  rows. The view now shows zero rows, and the status bar reports `0 / 20`.
- **The Dolphin thumbnailer and the metadata extractor stay within about a
  second per file.** Each thumbnail cell was laid out in full before being
  elided, so the cost grew with the longest string in the first rows (a long
  read's SEQ / QUAL, a large JSON text field): a 244 MB cell took 10.8 s and
  8.9 GB. Cells are now cut to 256 bytes first (0.18 s). Workbooks and NumPy archives are parsed or inflated whole at open,
  so their cost grows with the file (a 36 MB `.xlsx` took 2.3 s and 700 MB
  per plugin call); the plugins now skip `.xlsx`/`.xlsm` above 16 MiB, `.ods`
  above 8 MiB and `.npz` above 256 MiB, and Dolphin shows the file-type icon
  for them. Opening such files in `vv` or `vvg` is unchanged.
- **vvg, the Dolphin thumbnailer and the metadata extractor no longer hang or
  crash on exit after previewing a large text file.** Opening a delimited or
  JSON file (SAM, GFF, PAF, BED, VCF, TSV, NDJSON, …) larger than a few CSV
  blocks and reading only its first rows left Arrow's read-ahead running. At
  process exit, Arrow's CPU thread pool was destroyed before the IO pool and
  the default memory pool was destroyed while blocks were still being parsed,
  so the process hung in `exit()` or crashed (for example, an 82 MB GFF hung or
  segfaulted 20 of 20 runs). The CPU pool is now created before any reader, and
  closing a source stops its input stream and drains the reader. The `vv` CLI
  was not affected.
- **Wide 2-D datasets in generic HDF5 files get a tab.** A 2-D dataset with
  more than 32 columns was left out of the tab list without a note, so a
  Loom file's expression matrix, for example, could not be viewed at all. Every
  2-D dataset now gets a tab with the usual first 1000 rows × 200 columns
  preview, and the footer says when the preview is capped.
- **10x Genomics `barcodes.tsv`, `features.tsv` and `genes.tsv` keep their
  first row.** These Cell Ranger / STARsolo sidecar files have no header row
  and hold only text, so header detection kept row 0 as the header: the first
  barcode or feature became the column name and dropped out of the data
  (`--count` one short). Files with these basenames (plus `.gz` / `.zst`) are
  now read headerless with named columns — `barcode`; `id`, `name`,
  `feature_type` (plus `chrom`, `start`, `end` for multiome); `id`, `name` for
  v2 `genes.tsv` — and the footer says so. `--header on` still overrides.

## [1.23.0] - 2026-09-21

### Added
- **LZF-compressed HDF5 and AnnData files are read.** h5py's
  `compression="lzf"` — used by `write_h5ad(compression="lzf")` and common in
  published single-cell datasets — stores chunks with LZF, HDF5 filter 32000,
  which h5py registers in its own process and libhdf5 does not include. `vv`
  now registers its own LZF decoder at startup (unless an HDF5 plugin already
  provides filter 32000), so these files show their real `X`, `obs`, `var`,
  `obsm` and `layers` values in the CLI, TUI, the Qt viewer and the KDE
  plugins. A corrupt LZF chunk is reported as a read error.

### Fixed
- **An HDF5 / AnnData dataset that cannot be decoded is reported instead of
  shown as zeros.** The status of every HDF5 dataset read was ignored, so a
  dataset compressed with a filter the linked libhdf5 lacks (e.g. LZF, which
  h5py registers in its own process) left the reader's zero-filled buffer in
  place: numeric `obs` columns read as `0`, cell/gene names as empty, `X` as
  all zeros, and categorical columns as their first category — all with exit
  0. A failed read now fails the tab with the dataset and the missing filter
  named (`'/obs/_index': cannot read HDF5 dataset: compression filter 'lzf'
  (HDF5 filter id 32000) is not available in this build`); a scripted export
  of that tab (`--tab obs --tsv`) prints nothing and exits 1. An unreadable
  `uns` entry shows the reason in its value cell.
- **AnnData `layers` stored as sparse matrices open.** A `layers` (or `obsm` /
  `varm`) entry stored as a CSR/CSC group — how scanpy writes the layers of a
  sparse `X` — was opened as a dense dataset, so its tab showed only `Cannot
  open dataset /layers/<name>`. Such entries now read like a sparse `X`, with
  cell row labels and gene columns; a sparse `obsm`/`varm` entry is labelled by
  its own axes (`X_sp1`, `X_sp2`, …) rather than by gene names.

## [1.22.0] - 2026-09-04

### Added
- **Header detection for CSV/TSV without a header row.** When a delimited file
  has no explicit header, the first row is no longer assumed to be column names:
  `vv` infers each column's type from the rows below row 0, then keeps row 0 as
  a header only if it looks like one. A value that fits a numeric or boolean
  column is data, a label over such a column is a header — so `chr1 1000 2000`
  is read as data (columns auto-named `f0, f1, …`) while `gene count value` stays
  a header. All-text data keeps the header (no signal to overturn the default),
  and the previous all-numeric special case still reads as headerless. The table
  footer notes when columns were auto-named. New `--header auto|on|off` forces
  the choice (`auto` is the default). File inputs only — a piped stream cannot
  be re-read, so its first row is always taken as the header.
- **`-d` / `--in-delimiter <sep>` sets the input field separator.** Reads a file
  as delimited text with the given separator, overriding the extension, so
  space-, semicolon- and pipe-separated data that no extension identifies opens
  as a table — including R's default `write.table()` output (`vv -d space
  out.txt`). `<sep>` is a single character or one of `tab`, `space`, `comma`,
  `semicolon`, `pipe`. Distinct from `--delimiter`, which sets the *output*
  separator; the two are independent. Works on files and stdin.
- **The Qt viewer (`vvg`) reaches the new open-time features.** *File → Open
  Folder…* opens a directory as one dataset (concatenated parts, Hive
  `key=value/` partitions become columns). The session toolbar gains a **tags**
  box (BAM/CRAM/SAM: add a typed column per aux tag, e.g. `NM,AS,RG`), a **GT
  stats** toggle (VCF/BCF: per-variant genotype summary columns), and a
  **Contigs** toggle (BAM/CRAM/SAM, VCF/BCF: the header's reference sequences as
  a `name` / `length` table with the detected assembly), applied through the
  same reopen path as the region/pileup controls. `--contigs` moved into
  `open_source()` so every caller — CLI, GUI, KDE plugins — reaches it.

### Fixed
- **A table cell whose data genuinely ends in `…` is no longer greyed as a
  truncation marker.** The table renderer dimmed any cell ending in the ellipsis
  glyph, on the assumption it was the marker `truncate()` appends — so a real
  value like `Loading…` had its `…` shown dim. A value is now treated as
  truncated only when it also fills the column-width cap (which is exactly what a
  truncated cell does), so genuine trailing ellipses render in the normal colour.
- **Missing values in CSV/TSV string columns read as null.** Arrow keeps a bare
  `NA` / `NULL` / empty cell in a string column as that literal text unless told
  otherwise, so a value R or pandas wrote as *missing* showed up as the string
  `"NA"`. An unquoted null token (`NA`, `NULL`, `NaN`, empty, …) in a string
  column now becomes null, while a quoted `"NA"` stays the literal string — so a
  column whose real value is `NA` (e.g. Namibia's country code) survives as long
  as it is quoted, matching how R and pandas write it. Numeric/boolean columns
  are unchanged (they already read `NA` as null); the fixed-schema genomics
  formats (BED/VCF/GFF/SAM/PAF) keep their own missing conventions.
- **CSV/TSV files written by R's `write.table()` / `write.csv()` are read
  instead of rejected.** These write an index (row-names) column with no
  matching header field, so the header row has one fewer field than the data
  ("`x\ty\tz`" over "`row1\t1\t2\t3`"). Arrow's CSV reader took the short row as
  the column list and rejected every wider data row ("Expected 3 columns, got
  4"), making the file unreadable. That leading column is now named `index`, and
  the `write.csv()` variant — which writes the same column with an empty header
  (`"","x",…`) — gets the same label instead of a blank one.
- **The Qt viewer (`vvg`) sorts the rows when a column header is clicked.** It
  toggled the sort-direction indicator but left the rows in place: the sort went
  through `arrow::compute`'s `sort_indices`, whose kernel is not registered in
  the GUI's Arrow linkage (the same reason the CLI's `--sort` never used compute),
  so the call failed and the model fell back to the unsorted order. Sorting now
  uses the reader core's hand-rolled `stable_sort_order` — shared with `--sort`,
  so numeric columns sort numerically, others by text, and nulls sort last.
- **The Qt viewer (`vvg`) opens a markdown `.md` file as its tables, not as raw
  text.** The CLI renders markdown in `main()` before it reaches
  `open_source()`, but the GUI (and the KDE plugins) go through `open_source()`,
  where a `.md` fell to the plain-text reader and showed as a single `line`
  column. `open_source()` now surfaces the file's GFM tables — each as a tab —
  and a markdown file with no table still falls back to showing its source text.

## [1.21.0] - 2026-09-02

### Added
- **`--sort COL[:asc|:desc]`** orders rows by one column before any output mode.
  Numeric columns sort numerically, others by their rendered text; nulls sort
  last and equal keys keep input order (stable). Materialises in memory.
- **Zstandard input.** `.zst` / `.zstd`-compressed files are decompressed on the
  fly for the delimited-text (VCF, GFF/GTF, BED and peak family, TSV/CSV,
  mpileup, PAF), JSON, and plain-text readers, and for stdin. Detected by content
  (magic bytes) for text and stdin, by suffix otherwise. FASTA/FASTQ and tabix
  range queries remain gzip-only (htslib bgzf).
- **JSON and NDJSON input** (`.json`, `.ndjson`, `.jsonl`, plus `.gz` / `.zst`).
  A top-level array of objects or newline-delimited objects parses into a table;
  records need not share a schema (fields are unioned, gaps filled with nulls),
  and nested objects / arrays become struct / list columns.
- **`--tags LIST`** (BAM/CRAM/SAM) adds one typed column per named aux tag
  (`--tags NM,AS,RG`). The column type follows the tag's SAM type code, so
  `--filter 'NM <= 2'` compares numbers; a read without the tag is null.
- **Directory / partitioned-dataset input.** `vv DIR/` concatenates the data
  files under a directory (recursively, one format: Parquet / Arrow / ORC /
  CSV / TSV / JSON), skipping `_SUCCESS` / `.crc` / hidden files. Hive-style
  `key=value/` path components become columns (an all-integer key is `int64`, so
  it filters numerically). Streaming.
- **`--contigs`** (BAM/CRAM/SAM, VCF/BCF) lists the reference sequences named in
  the header as a `name` / `length` table — reading no records — and names the
  genome assembly by the length of `chr1` (GRCh38, GRCh37, T2T-CHM13, mm39,
  mm10, and others). Composes with `--tsv` / `--json` / `--sort` / `--filter`.
- **`--distinct`** drops duplicate rows (SQL `SELECT DISTINCT`) over the shown
  columns: `--select chrom --distinct` lists the distinct chromosomes,
  `--distinct --count` counts distinct rows. Honours `--filter`.
- **`--box <style>`** picks the non-interactive table frame: `unicode` (default)
  or `ascii` (`+ - |`, with `...` truncation). Auto-selects `ascii` when the
  locale is not UTF-8, so `LC_ALL=C vv file` no longer renders the box-drawing
  characters as mojibake.
- **`--gt-stats`** (VCF/BCF) appends per-variant genotype summary columns over
  the samples — `n_called`, `n_het`, `n_hom_ref`, `n_hom_alt`, `n_missing`,
  `AC`, `AN`, `AF`, `call_rate` — a fixed set regardless of sample count.
  Diploid, haploid, and multi-allelic calls are classified; the columns are
  numeric, so `--filter 'AF > 0.05'` and `--sort AC:desc` work. Streaming.

## [1.20.0] - 2026-09-01

### Added
- **Shell completion now completes a file's columns and tabs.** In bash, zsh and
  fish, `--select` / `--cols` / `--filter` / `--expand` / `--region-cols`
  complete the real column names of the file on the command line, and `--tab`
  completes its component tabs (AnnData obs/var/X, spreadsheet sheets, NumPy
  arrays, …). Flag, value and file-extension completion are unchanged.
- **The Qt viewer (`vvg`) has a proper application icon.** It also declares its
  desktop-file identity, so on Wayland the taskbar/dock shows the icon instead
  of a generic placeholder.
- **The Qt viewer (`vvg`) can copy from the grid by right-click.** Right-click a
  cell for a menu with *Copy* (the selected cells, or the cell under the cursor)
  and *Copy Row* (every column of the row, as one tab-separated line); *Copy Row*
  is also `Ctrl+Shift+C`. A copy now takes the raw value — a big integer is
  copied as `11200`, not the grouped `11_200` shown in the grid — so it pastes
  cleanly into a spreadsheet or code.

### Fixed
- **bigWig / bigBed reads no longer stop at 32,768 intervals per chromosome.** A
  chromosome with more intervals than that was silently truncated with exit 0;
  every interval is now read.
- **Filtering a dictionary-encoded (categorical) column works.** A `--filter` on
  such a column previously matched nothing — or every row for `!=` / `not in` —
  because the value was never decoded; it now compares the decoded value, and
  `--describe` reads these columns too.
- **Headerless CSV/TSV keep leading-zero IDs.** A file with no header whose first
  column looks like `007` no longer has the zeros dropped (read as the integer
  7); the header case already preserved them.
- **Markdown rendering fixes.** Over-long words are hard-cut to the wrap width
  instead of overflowing; an unclosed inline HTML tag (`<b>` with no `</b>`) no
  longer leaks its style into the rest of the document; text after inline code
  inside a link keeps the link colour; and a hrefless `<a>` no longer emits a
  stray hyperlink escape.
- Also: NumPy `.npz` archives with duplicate member names now resolve to the
  same array `np.load` would; merged (column-spanned) ODS cells keep the later
  columns aligned; `--decode-pileup` mean quality ignores deletions and
  reference skips; malformed bigWig/bigBed data blocks are bounded against an
  out-of-bounds read; and the auto-launched TUI notes on stderr when it falls
  back to non-interactive output.

### Performance
- `--unique` on a high-cardinality column, narrow rendering of very wide list
  cells, and multi-window region queries on Parquet are all faster, with
  identical output.

## [1.19.0] - 2026-08-26

### Added
- **`-t` / `--table` is a short name for `--no-interactive`** (force the printed
  table instead of the TUI). `--no-interactive` still works.
- **The Qt viewer (`vvg`) sizes columns to their content at open.** Each column
  is fitted to the 95th percentile of its values, so identifiers that were a
  little wider than the old fixed default now show in full while the occasional
  long value still elides; a prose column is capped (50 characters) so it can't
  push the rest off-screen. Columns you resize by hand are left alone. The width
  heuristic (`plan_column_widths`) lives in the shared core, shared with the TUI.
- **The interactive terminal viewer (`vv -i`) does the same.** A string column
  is sized once to the 95th percentile of a sample of its cells (default cap
  raised to 50 characters, still overridable with `-w`), so identifiers show in
  full instead of being cut at the old 32-character default, and the width is
  stable while you scroll rather than jumping to the widest value on screen.
  Integer columns keep tracking the digits currently visible, and `,`/`.`
  resizes now stick.

### Changed
- **`--schema` and `--no-interactive` on a multi-tab file now cover every tab.**
  An AnnData `.h5ad`, an Excel workbook, a SQLite database, an HDF5 file or an
  `.npz` archive used to show only its first tab (for AnnData, the near-empty
  key/value *summary*) and hide the rest behind `+N more tab(s)`. `--schema` now
  prints each tab's schema and lists them all; `--no-interactive` previews each
  tab (a bounded number of rows). A matrix-like tab such as an AnnData `X` is
  shown with only its first columns and rows, never a full-width dump, so a file
  with tens of thousands of genes stays readable. Selecting one tab with `--tab`,
  and single-tab files, are unchanged.

## [1.18.7] - 2026-08-24

### Fixed
- **Crashes reachable from an untrusted file.** A round of hardening closed
  several ways a crafted or merely unusual file could crash `vv`, read past a
  buffer, or return a wrong answer:
  - An HDF5/AnnData enum column whose base integer type is wider than 8 bytes
    wrote past a fixed stack slot when decoded (`H5Tget_member_value`); the
    buffer is now sized from the datatype.
  - A bigWig or bigBed whose chromosome B-tree names a chromosome ID outside
    the count the file declares corrupted the heap at open; the ID is now
    bounds-checked (also fixed upstream in the vendored libBigWig).
  - `--pileup` read the base at a CIGAR-derived offset with no length bound, so
    a record with `SEQ=*` and a full CIGAR — legal SAM — over-read the sequence
    array (garbage bases, then a fault); the read is now bounded and a missing
    base renders `N`.
  - A partly-decodable Arrow IPC or ORC file crashed when the table view paged
    past a batch that failed to decode; `chunk_meta()` is now bounded, and a
    truncated ORC reports the error instead of silently dropping rows.
  - `--validate` aborted (rather than reporting) on a LociSSD file with a null
    or non-integer coordinate; it now reports it as a validation failure.
  - A LociSSD v4 file declaring its `Start`/`End` column as a non-integer type
    read past the decoded buffer; such a file is now rejected at open.

### Internal
- The test suite no longer creates a golden file from the binary under test
  when one is missing (a missing golden now fails), skipped test blocks are
  announced and counted, and the Linux CI job installs `samtools` / `tmux` so
  the pileup cross-checks and TUI checks actually run there.

## [1.18.6] - 2026-08-20

### Fixed
- **AnnData files written before anndata 0.8 showed integer codes instead of
  categories.** That encoding stores a categorical column as a plain integer
  array whose `categories` attribute is an HDF5 object reference into a
  `__categories` group beside the columns — not the modern
  `{codes, categories}` sub-group vv already understood. On a Perturb-seq
  dataset that meant `gene` read `1_157`, `gene_id` `1_542` and `strand` `0`
  instead of `NAF1`, `ENSG00000145414` and `+`; the digit-grouping formatter
  made the codes look like measurements. Both encodings now share one decoder,
  so the two files verified against each other are byte-identical across all
  310,385 obs rows and 8,563 var rows.
- **`__categories` was counted as a column.** The reserved-child skip tested
  the name `__categories__`, which anndata has never written, so `--tab
  summary` reported one column more than the file has (13 vs 12 for the same
  data in the newer encoding).
- **The obs/var preview cap applied to every mode, not just the preview.**
  `kDataFrameRowCap` (1000) exists so opening a 10 GB `.h5ad` in the TUI does
  not read 310k rows up front, but only `--tsv`/`--csv` escaped it. So
  `vv f.h5ad --tab obs --count` answered **1000** for a 310,385-row obs,
  `--unique` reported "of 1000", and — worst — `--tab var --parquet out.parquet`
  wrote **1000 of 8,563 rows**, silently truncating a format conversion.
  Every mode that produces a complete answer now reads all rows; the table and
  TUI previews stay capped, and still say so in the footer.

## [1.18.5] - 2026-08-14

### Added
- **The config file learned the terminal preferences.**
  `~/.config/vv/config` (there since 1.10, written by the TUI theme picker)
  recognised only `theme` and `scrolloff`; now also `background`
  (dark/light — what `VV_BACKGROUND` sets, permanently; it also skips the
  OSC 11 terminal query, which web consoles answer too slowly to be
  useful), `max_col_width` (the `-w` default) and `threads` (the `-@`
  default). The command line wins over the file, `VV_BACKGROUND` wins over
  `background`, and unknown keys are ignored so a config written for a
  newer vv doesn't break an older one.

### Fixed
- **Naming `--theme` on the command line silently discarded the rest of the
  config file.** The loader only ran when no theme was given, so
  `scrolloff` (and now every new key) vanished the moment a theme was
  named. The file is now always read; each key still loses to its own CLI
  flag.

## [1.18.4] - 2026-08-13

### Fixed
- **The TUI quit "by itself" in jupyter-lab web consoles**, leaving
  `11;rgb:ffff/ffff/ffff` on the shell prompt. vv queries the terminal
  background (OSC 11) before ncurses starts and waits ~80 ms for the
  answer; an xterm.js terminal proxied through a kubernetes API server
  replies slower than that, so the reply landed in the input queue after
  the TUI was up. ncurses handed its leading ESC to the Esc-quits binding —
  a clean, instant, message-less exit that looks exactly like a crash —
  and the unread tail drained to the shell (minus the `ESC]` ncurses had
  already consumed, which is why the stray text was missing its prefix).
  The key read now recognises a terminal-response introducer after a bare
  ESC (the OSC/DCS/APC/SOS/PM string sequences, and CSI replies) and
  swallows the sequence through its terminator; a real Esc, double-Esc and
  Alt+key are pushed back and behave exactly as before. Regression-tested
  by delivering that exact reply, byte for byte, into a live tmux TUI.
  On builds without the fix, `VV_BACKGROUND=dark` (or `light`) skips the
  query entirely and avoids the problem.

## [1.18.3] - 2026-08-11

Distribution release: the program is unchanged.

### Added
- **A Debian testing/sid flavor of the vv-gui `.deb`** —
  `vv-gui_<ver>-1+debianforky_<deb-arch>.deb`, built inside a
  `debian:testing` container (the suffix follows testing's codename via
  `/etc/os-release`, so it renames itself when forky releases). This
  corrects a false claim shipped in 1.18.2: the `+debian13` package does
  **not** install on forky/sid — the Qt6/KF6 names match, but the bundled
  Arrow's transitive dependencies do not. A stable-built deb pins
  `libthrift-0.19.0t64`, `libabsl20240722`, `libicu76` and `libxml2`, and
  testing has since moved to `libthrift-0.23.0`, `libabsl20260107`,
  `libicu78` and `libxml2-16` — package names that churn on every soname
  bump, which is why testing gets its own build, refreshed against current
  names at every release, rather than a promise that stable's happens to
  fit. CI builds and pristine-container install-tests both Debian flavors
  on every push.

## [1.18.2] - 2026-08-11

Distribution release: the program is unchanged.

### Added
- **A Debian 13 flavor of the vv-gui `.deb`.** The Ubuntu 24.04 package
  declares noble's shared-library names (`libqt6gui6t64`, …) in its Depends,
  which Debian does not have — Ubuntu-only by construction, and labelled so.
  Releases now also attach `vv-gui_<ver>-1+debian13_<deb-arch>.deb` for amd64
  and arm64, produced by the same distro-agnostic `build-gui-deb.sh` running
  inside a `debian:13` container (GitHub has no Debian runners; same pattern
  as the Fedora RPMs). Debian 13 packages KF6, so this flavor is the first
  `.deb` to carry the Dolphin thumbnailer / KFileMetaData plugins — and the
  only build anywhere that exercises the script's plugin-packaging path. The
  Arrow apt-repo install dance moved from the composite action into
  `scripts/setup-linux-build-deps.sh` (the action now calls it) so container
  and runner builds share one copy; along the way the dep list swapped
  `libncursesw5-dev` for `libncurses-dev`, because the transitional name was
  removed in Debian 13 — the exact trap the 1.17.0 changelog records
  INSTALL.md falling into. CI builds and pristine-container install-tests
  the Debian flavor on every push; the package also installs on current
  forky/sid, where the library package names still match.

## [1.18.1] - 2026-08-10

Distribution release: the program is unchanged; every artifact channel grew.

### Added
- **The Qt6 GUI ships as a Debian package.** Until now `vvg` existed only as
  an Arch split package or a source build; releases now attach
  `vv-gui_<ver>-1+ubuntu24.04_<arch>.deb` for amd64 and arm64. It cannot ride
  in the static CLI `.deb` — a GUI has to link the distro's shared Qt6 — so
  the package targets the release named in its version suffix. The two
  libraries Ubuntu 24.04's archive does not carry (Apache Arrow/Parquet,
  libxlsxio) are bundled privately under `/usr/lib/vv-gui` and found via
  `DT_RPATH`; every other dependency is computed from the ldd closure at
  build time, so `apt install ./vv-gui_….deb` works without any third-party
  repository. CI builds the same package on every push and install-tests it
  in a pristine `ubuntu:24.04` container — the release job is not a tag-only
  code path — and the KF6 Dolphin/KFileMetaData plugins are picked up
  automatically once the builder distro packages KF6 (Ubuntu 25.10+). The
  Arrow apt-repo install dance moved from `ci.yml` into a composite action
  (`.github/actions/setup-linux-deps`) so CI and the release job share one
  copy.
- **Fedora RPMs, CLI + GUI.** `packaging/rpm/vv.spec` had rotted at 1.9.0 —
  never built anywhere, missing half its BuildRequires (expat, minizip, zlib,
  git, pkgconf), missing the shell completions, and silent on xlsxio, which
  no distro packages. Rewritten: xlsxio is built inside `%build` as a PIC
  static archive (PIC is load-bearing — libvvcore links into the KF6 plugin
  `.so` files), and releases now attach `vv-<ver>-1.fc<NN>.<arch>.rpm` plus
  `vv-gui-<ver>-1.fc<NN>.<arch>.rpm` for x86_64 and aarch64, built by
  `packaging/rpm/build-rpm.sh` in a `fedora:latest` container. Fedora's repos
  carry Arrow, Qt6, KF6, htslib and HDF5, so unlike the Ubuntu `.deb` the
  RPMs ship no private shared libraries — xlsxio simply joins mimalloc,
  libBigWig and md4c among the statics every vv build links — and `vv-gui`
  is the first prebuilt artifact with the Dolphin thumbnailer /
  KFileMetaData plugins. CI builds and pristine-container install-tests the
  same packages on every push, and the spec's `Version:` is overridden from
  `CMakeLists.txt` at build time (and joined the release checklist) so it
  cannot rot unnoticed again.
- **`vvg` ships in the macOS tarball.** `vv-<ver>-macos-arm64.tar.gz` now
  carries the Qt6 GUI next to the CLI. Like `vv` it links the Homebrew
  libraries it was built against, so it additionally needs `brew install qt`.
  The macOS CI leg builds with `-DVV_BUILD_GUI=ON` and runs the same offscreen
  GUI checks as Linux (thumbnail/metadata cores, selftest, window path, tabix
  region re-open, background filter and find) — the GUI cannot silently rot
  on the one platform that ships it inside the main tarball.

## [1.18.0] - 2026-08-02

### Fixed
- **AnnData `obsm` / `varm` tabs were labelled with gene names.** A UMAP
  embedding rendered as `gene0 | gene1`, which reads as expression data rather
  than coordinates. The labelling helper was written for `X` — its own comment
  said so — but was called for every dense 2-D tab, and the shapes differ:
  `X` and `layers/*` are (n_obs × n_var), but `obsm/*` is (n_obs × d) and
  `varm/*` is (n_var × d), where `d` is an embedding width unrelated to the
  number of genes. `obsm[X_umap]` now shows `X_umap1` / `X_umap2`, `varm[PCs]`
  shows `PCs1…PCs3` with **gene** row labels (its rows were wrong too — they
  carried cell barcodes), and `X` / `layers/*` keep gene columns as before.
  The test fixture gained a `varm` and a `layers` entry; it had only `obsm`, so
  two of the three shapes had no test at all.
- **TUI columns other than integers never resized to their contents.** Integer
  columns were fitted to the visible rows, but everything else kept the guess
  made at setup — string 12, float 8, list 14 — regardless of the data. A
  `name` column holding two-character values sat at 12 and a `val` column of
  `0.5` at 8; on a three-column file that is 40 screen columns where 32 will
  do, and the waste scales with the number of columns. Widths now follow the
  visible rows for every type, floored by the source's `min_col_width()` and
  the type name (so `int64` does not render as `i…`) and still capped by `-w`.
  Table (`--no-interactive`) output is unchanged.

### Added
- **macOS is a tested, published target.** The "Build (macOS)" CI job had been
  green for 15+ consecutive runs, but it only ran `cmake --build` plus
  `vv --version && vv --help` — no fixtures, no tests, so not one reader was
  ever exercised there. The suite now runs on macOS in CI (691 of the Linux
  709; the rest gate themselves on tools absent from the runner), and each
  release publishes `vv-<ver>-macos-arm64.tar.gz`. Unlike the Linux tarball it
  is **not** static: it links the Homebrew libraries it was built against.

### Fixed
- **The documented macOS build command and the Homebrew formula both failed.**
  `find_package(Curses REQUIRED)` set no version floor, and Homebrew's ncurses
  is keg-only — so anything that did not name its prefix explicitly resolved to
  Apple's bundled ncurses 5.7, which lacks `set_escdelay()` (≥ 5.9) and
  `BUTTON5_PRESSED` (mouse version ≥ 2). CI worked only because it happened to
  list every prefix. CMake now stops at configure with the fix in the message,
  and `INSTALL.md` lists all seven prefixes.
- **`packaging/homebrew/vv.rb` could not have installed anything.** It was
  pinned to v1.4.0 with a placeholder all-zeros `sha256`, declared
  `pkg-config` (a 404 in current Homebrew — it is `pkgconf` now), and omitted
  `xlsxio`, `expat`, `minizip` and `hdf5`, every one a hard `FATAL_ERROR`
  dependency. Rewritten, and its URL is now covered by the version-coherence
  check so it cannot silently go stale again.
- **`setenv()` was called between `fork()` and `exec()`** in the pager path
  while Arrow's thread pool was live. It takes a libc lock and is not
  async-signal-safe, so it can deadlock on a lock another thread held at fork
  time — a hazard Apple's libc hits far more readily than glibc, presenting as
  an intermittent hang. Moved before the fork.
- **`STATIC_RUNTIME` on macOS** now errors at configure instead of failing at
  link (AppleClang has neither `-static-libstdc++` nor `-static-libgcc`), the
  unconditional `-L../static-libs/lib` no longer makes ld64 warn on every
  link, `libminizip-ng.dylib` was missing from the minizip search names, and
  the four freedesktop assets (`.desktop`, MIME XML, AppStream metainfo,
  hicolor SVG) are no longer installed on macOS, where they mean nothing.

## [1.17.0] - 2026-08-01

### Added
- **Plain-text viewing.** `vv notes.txt`, `vv server.log`, `vv README` — and
  any file no other format claims whose content sniffs as text. Previously all
  of these were the same error at exit 1 ("unrecognised file extension"), which
  made a `.txt`, a shell script, an extension-less `README` and 4 KiB of
  `/dev/urandom` indistinguishable to the user; the error's own advice
  (`cat foo.txt | vv -`) rendered prose as a one-column table with line 1
  promoted to a column header.
  - In the TUI it reads like `less -SN`: a line-number gutter, long lines
    **chopped** at the screen edge with `h`/`l` scrolling sideways and `0`
    returning home, no column header, no 32-character truncation. `/` search,
    `&` filter, `y`, `Enter`, themes and multi-file tabs all work, because a
    text file is modelled internally as one `utf8` column named `line`. The tab
    bar hides itself when only one file is open. `s`/`S`/`c`/`z` say why they
    do not apply instead of doing nothing.
  - In a pipe it is written back **verbatim**: `vv f.log > copy` is byte-for-byte
    identical, CRLF and a missing final newline included. On screen the line is
    sanitised instead — SGR colour is honoured, so a coloured log looks like
    one, but every other escape (cursor moves, OSC window-title sets) is
    dropped whole rather than executed or shown as literal `]0;…` garbage.
  - `-n N` (`0` = all), `--tail N`, `--count`, `--filter 'line contains "ERROR"'`
    and `--list-columns` work naturally; `--tail` streams through a bounded ring
    rather than slurping, so `vv --tail 100 /var/log/syslog` stays cheap. The
    column-shaped flags exit 1 with a message.
  - gzip is detected by magic, not suffix, so `syslog.1.gz` works as well as
    `notes.txt.gz`.
- **`--text`** forces text mode whatever the extension says — the escape hatch
  for reading a `.md` source or a `.csv` raw. The content is still sniffed.
- **`--expand COL`: packed `key=value` columns become real columns.** VCF
  `INFO` and GFF/GTF `attributes` carry the actual payload of those formats as
  one opaque string, so `vv variants.vcf --tsv` emitted `AF=0.5` and there was
  no `AF` column for `--filter`, `--select`, `--unique`, `--parquet` or the Qt
  GUI to see. GFF/GTF `attributes` was expanded nowhere at all — not even in
  the TUI.

  ```sh
  vv variants.vcf --expand INFO --filter 'AF > 0.05' --select CHROM,POS,AF
  vv gencode.gtf  --expand attributes --select feature,gene_name,gene_type
  ```

  Implemented as an `ExpandedSource` decorator, so every format and every
  consumer inherits it — the wrap happens once in `open_source()` rather than
  at each of its ~25 success paths. The expanded columns are appended and the
  raw column is kept, so existing column indices don't move.

  For VCF the keys and types come from the `##INFO=<...>` declarations, with
  no data scan. `Number=A/R/G/.` keys (`AD`, `PL`, …) hold one value per allele
  or genotype and deliberately stay text — typing them numeric would make
  every value null. GFF/GTF declares nothing, so keys come from the first
  chunk in first-seen order, capped at 256, with a repeated key (gencode
  repeats `tag`) yielding one column: consequently a `-n` preview and a full
  scan can legitimately disagree on the column set for the same GTF, which is
  documented rather than papered over.

  A column that does not look like a key=value list is refused, instead of
  manufacturing one column per distinct value — `parse_kv_list` treats a bare
  token as a flag, so `--expand Name` on a BED would otherwise have produced
  twenty junk columns.

  The three parsing helpers moved above the `VV_CORE_LIB` guard, where they
  belonged: they had been trapped inside the ncurses frontend, which is why
  the TUI could show INFO while nothing else could. The TUI's display-only
  expansion now stands down when the source is already expanded, so keys are
  not shown twice.


### Changed
- **Binary files are refused rather than dumped.** `vv /bin/ls` and
  `cat foo.bin | vv -` both exit 1 with an explanation and an empty stdout.
  Piped binary used to reach Arrow's CSV reader, which echoed the raw bytes
  back inside a parse error — control characters and all, straight at the
  terminal. Deliberately unlike `less`, which offers to show it anyway; a hex
  view is out of scope. UTF-16/32 gets its own message naming `iconv`, since a
  NUL-heavy Windows export is not what "binary file" means to whoever made it.
- **Install documentation now matches reality.** `README.md` and `INSTALL.md`
  advertised Bioconda, Homebrew and AUR channels that vv has never been
  published to, and the from-source dependency lists could not configure:
  Debian's line named the removed `libncursesw5-dev` and omitted five hard
  dependencies, Fedora's named `arrow-devel` / `parquet-devel` which exist in
  no Fedora or EPEL repository, and neither mentioned that `libxlsxio` is not
  packaged by any distribution. Arrow and Parquet need Apache's own apt
  repository on every current Debian stable and Ubuntu LTS. The Arch section
  now says `htslib` and `xlsxio` are AUR-only — `makepkg -s` resolves with
  `pacman`, which never looks at the AUR — and the Docker section says that
  `docker-sources/` is gitignored, so a fresh clone must run
  `scripts/fetch-docker-sources.sh` first.
- **Flat OpenDocument (`.fods`) is no longer advertised.** It is a single XML
  document, not a zipped `.ods`, so the reader could never open it — the
  registry, `--help` and the README claimed it anyway and the failure was an
  unhelpful "Cannot open as ODS (zip)". It now names the conversion command.
- **Markdown now rejects the flags it used to ignore.** A markdown file returns
  early in `main()`, before the tabular pipeline, so `--count`, `--schema`,
  `--describe`, `--stats`, `--list-tabs`, `--heatmap`, `--unique`, `--sample`,
  `--tail`, `--tab`, `--expand`, `--parquet`, `--arrow`, `--json` and
  `--pileup` never applied — but they were **silently ignored**:
  `vv --count foo.md` rendered the document and exited 0. Each is now a clean
  error, matching the exit-code work in 1.16.0. `--tsv` / `--csv` / `--select` /
  `--filter` deliberately keep working, since a markdown file can embed GFM
  tables and those flags genuinely drive them. A `--vertical` typed by the user
  is rejected; the one `vh` implies from `argv[0]` is not.

### Fixed
- **`--arrow` wrote unreadable files for most NumPy dtypes and every VCF `Flag`
  key.** `arrow_type_for_id()` mapped only `INT64`/`DOUBLE`/`BINARY` and fell
  through to `utf8()` for everything else, so the declared schema said `string`
  while the chunk carried the real array. Arrow does not check that on the write
  path: `--parquet` failed loudly, but `--arrow` exited **0** and produced an IPC
  file that neither vv nor pyarrow could read back (`buffer_index out of range`).
  This hit 7 of the 9 NumPy dtypes (`int8`/`int16`/`int32`/`uint8`/`uint16`/
  `uint32`/`uint64`/`float32`/`bool` — only `int64` and `float64` worked) and,
  through `--expand`, every VCF `Flag` INFO key: `DB`, `SOMATIC`, `IMPRECISE`,
  `VALIDATED` are `Flag` in essentially every real callset. The TUI and
  `--schema` also reported those columns as `string`.
- **`--text` was a silent no-op on markdown files.** `vv --text notes.md` — the
  literal example in the man page, `docs/USAGE.md` and the README — rendered the
  document instead of showing its source, because `main()` intercepts markdown
  before `open_source()` ever sees the flag.
- **`--text` was a silent no-op on stdin.** `cat server.log | vv --text -` still
  went to the CSV reader, which promotes line 1 to a column header and drops it
  from the data. It now matches `vv server.log` byte for byte, gzip included.
- **`--expand` did not refuse a non-`key=value` column on VCF.** The shape gate
  lived only in the key-discovery branch, and a VCF takes the declared-keys
  branch — so `--expand REF` or `--expand FILTER` appended every declared INFO
  key as an all-null column at exit 0, contrary to the man page's promise that
  such a column is refused. The `##INFO` declarations now apply only to the
  column they describe.
- **`--md` escaped the document flag gate.** On a text file it produced exactly
  the one-column `line` table the plain-text feature exists to remove; on a
  markdown file it was ignored, so `vv README.md --md > tables.md` wrote the
  rendered prose instead of the embedded tables. It is now rejected for text and
  emits the tables for markdown, like `--tsv`.
- **`vv a.md b.md` no longer shows only the first file.** On a terminal the
  multi-positional guard let markdown through to its early return, which reads
  `cfg.path` alone — so the second file was dropped silently, exit 0.
- **`vv x.md --tsv` no longer writes the rendered document into a scripted
  stream.** It emitted the prose and a caption ahead of the embedded table's
  TSV, so `--tsv > out.tsv` produced an unparseable file.


## [1.16.0] - 2026-07-27

### Added
- **`--formats`: one authoritative list of what vv reads.** The same
  information was restated in seven places — `--help`, README, `docs/USAGE.md`,
  the man page, three shell completions and four KDE manifests — and they had
  drifted. `vv --formats` prints a table with capability columns (gz variants,
  region queries, component tabs, streaming vs random access); `--formats
  --json` is the machine-readable form, and `tests/run_tests.sh` now diffs the
  completions against it, so the next divergence fails CI instead of shipping.
  A second check asserts every extension the registry claims actually has a
  dispatch branch.
- **`--schema --json` and `--count --json`.** Both flags were parsed and then
  silently ignored: `--schema` printed the human table and `--count` a bare
  number. The only structured shape was `--describe --json`, which scans every
  row — so automation reached for the most expensive mode just to learn the
  column names. `rows` is **null** when the source has not been fully scanned;
  draining a stream to produce a number would defeat the point of a cheap
  metadata mode, and `--count` is there when the number is what you want.
  Hidden columns (LociSSD's derived `MaxEndSoFar`) are reported and flagged.
- **`--list-columns` and `--list-tabs`.** One name per line, for completions
  and pipelines. `--list-tabs` is the enumerator the `--tab` error already
  printed, promoted from an error path to a success path.
- **`.npy` files open.** README has documented `.npy` since the NumPy viewer
  landed, but no dispatch branch ever existed — `vv x.npy` answered
  "unrecognised file extension". Building the registry surfaced it. A bare
  `.npy` is now wrapped as a one-entry archive and read through the same
  (fuzz-hardened) parser as an in-archive member.
- **A cell cursor in the TUI.** There wasn't one. `top_row_`/`left_col_` were
  the whole story, so every per-cell action read the top-left corner: the
  stats popup (`S`), sort (`s`), yank (`y`), the detail pane (`Enter`) and the
  width keys (`,`/`.`) all operated on whatever happened to be in that corner,
  and the help text had to say "the leftmost visible column". `h j k l` /
  arrows now move a highlighted cell and the viewport follows it, with a
  vim-style `scrolloff` (3 rows by default, settable in
  `~/.config/vv/config`). A mouse click puts the cursor on the clicked cell
  instead of scrolling that row to the top — the old behaviour shipped as a
  comment describing itself as a workaround. The cursor is per-tab, so it
  survives `Tab` switching.
- **`--filter` gained regex, substring, set and null operators.** The grammar
  was six ordering comparisons over one literal, so `--describe` could report
  a column's null count but no mode in vv could *select* those rows, and
  `FILTER != PASS` was expressible while `Chr in (chr1, chrX)` was not. Added:

  | Operator | Meaning |
  |---|---|
  | `~` `!~` | ECMAScript regex, unanchored |
  | `contains` `startswith` `endswith` | substring tests |
  | `in (a, b, c)`, `not in (…)` | set membership; numeric columns compare numerically |
  | `is null`, `is not null` | the column's actual nulls |

  One parser edit reaches all three frontends — the CLI, the TUI `&` bar and
  the Qt filter box. The word operators are operators only in *operator
  position*, so a column genuinely named `in`, `is` or `contains` stays
  filterable. A malformed regex is a parse error rather than a silently-empty
  result: in a CLI a silent degrade is worse than a hard failure. Compiled
  patterns are cached (evaluation runs per row), and `is null` is verified
  against `--describe`'s own null count as an in-tree oracle.
- **`--select` gained a pattern language.** Projection was one exact name per
  comma-separated token; on a 380-column AnnData `obs` table or a bigBed with
  autoSql extras that is a typing exercise, and there was no way to say
  "everything except". Each term can now be:

  | Term | Meaning |
  |---|---|
  | `Chromosome` | an exact column name — **always wins** over pattern interpretation |
  | `chr*`, `?_pct` | a glob (`fnmatch(3)`; `*` and `?`) |
  | `2-4`, `5-` | a 1-based inclusive index range |
  | `@numeric` | a type class: `@numeric`, `@string`, `@list`, `@bool`, `@temporal` |
  | `!TERM` | exclusion — remove everything `TERM` matches |

  Output follows the order given, so `--select End,Start` also reorders;
  duplicates collapse to their first occurrence. All six consumers inherit it,
  including `--parquet` and `--arrow`, so it is a converter feature and not
  just a viewer one. Two rules keep it from surprising anyone: an exact column
  name always wins (so `log2-ratio`, `2-4` and `!flag` stay addressable), and
  on a file whose own headers are range-shaped — binned matrices, Hi-C bins —
  a bare `N-M` is *not* reinterpreted positionally. A pattern that matches
  nothing is an error, reported separately from an unknown name: a
  silently-empty `!pct_*` typo would otherwise quietly drop columns from a
  conversion.
- **`-r` / `--region` on BAM and CRAM.** A region query used to be a silent
  no-op on alignment files: `vv reads.bam -r chr1:1000-2000` ignored the flag,
  printed the whole file and exited 0 — even when the requested contig wasn't
  in the file at all. `BamSource` now loads the index and walks htslib's
  multi-region iterator, so several comma-separated windows are covered in one
  pass, and `chr1`/`1` aliasing applies as it already did elsewhere. Verified
  byte-for-byte against `samtools view` at the window boundaries (a read
  starting on the last base is in; one ending before the first is out) and
  under `--coords ncbi`. Without an index vv now fails cleanly instead of
  quietly falling back to a full scan, and a plain `.sam` — which has no index
  — is rejected with a pointer to `samtools view -b`.
- **CRAM reference resolution via `-f` / `--fasta`.** CRAM stores bases as
  differences from a reference, so decoding needs one; htslib otherwise falls
  back to `$REF_PATH` / `$REF_CACHE`, which may be unset or a network fetch.
  `-f` now applies to a CRAM input as well as to `--pileup`. (It still errors
  on a plain BAM without `--pileup`, where it would mean nothing.) New fixture
  `tiny.cram`, encoded against the committed `tiny.pileup.fa`.
- **A warning wherever `-r` cannot be honoured.** Formats with no region index
  (Arrow IPC, ORC, FASTA, SQLite, spreadsheets, ...) print a note to stderr and
  show the whole file, instead of returning an unfiltered result that looks
  like a region query. Backed by a new `TabularSource::region_applied()`, which
  reports whether the source actually restricted its scan.
- **UCSC↔Ensembl chromosome-name aliasing for `-r`.** A `-r chr1:…` query against
  a file that names the contig `1` (or vice versa) used to silently return zero
  rows. vv now retries with the alias when the queried name isn't present but its
  counterpart is, noting the swap on stderr. Limited to **human/mouse** standard
  chromosomes (autosomes 1–22, X, Y, and the mitochondrion **`chrM`↔`MT`** — never
  `M`); scaffolds/patches/alt-contigs are never remapped. Applies to tabix
  (`.vcf.gz`/`.bed.gz`/`.gff.gz`), BCF, BAM `--pileup`, and LociSSD v4. (Generic
  Parquet and bigWig region paths are a follow-up.)

### Changed
- **Failures that used to exit 0 now exit 1.** This is a deliberate
  compatibility break: several requests vv could not honour were reported on
  stderr (or not at all) while the process still exited successfully, so a
  pipeline had no way to tell a typo or a truncated read from a clean run.
  Specifically:
  - An unknown `--select` column or an unparseable `--filter` expression now
    fails in **every** output mode. Previously only `--json`/`--ndjson`
    surfaced it; `--tsv`, `--csv`, `--delimiter`, `--md`, the ASCII table, the
    vertical head, `--parquet` and `--arrow` printed the message and exited 0.
    The message also suggests the intended column now — `unknown column(s) in
    --select: Scoree (did you mean 'Score'?)`.
  - A mid-file read error under `--json`/`--ndjson`/`--md`/`--parquet`/
    `--arrow` is reported instead of silently yielding a truncated result.
    (`--tsv`/`--csv` and the table view already did this.)
  - Passing more than one input file to a non-interactive mode is an error.
    Extra positionals become tabs in the interactive viewer; every other mode
    read only the first file and dropped the rest without a word, so
    `vv --count a.bed b.bed` answered about `a.bed` alone.
  - `--validate` is a LociSSD **v3** (Parquet) check and now says so. It used
    to run its Parquet reader against any path, so `vv x.bed --validate`
    reported "Not a valid Parquet file" — and exited 0 — while a v4
    "colblock" `.lociss` (the writer's current default, and not Parquet at
    all) got the same misleading message.
- **LociSSD v4 region queries faster.** A `-r` query decoded each candidate
  block's coordinate columns twice — once in the open-time row-count pass, then
  again when the rows were read for display/export. In region mode vv now
  memoises decoded column arrays per block, so each is decoded once. ~50% less
  time on a wide `-r … --tsv` over a 1 M-row file; output byte-identical. The
  cache is region-mode only, so a sequential full scan is unaffected.
- **Tabix range queries reuse the line buffer.** `TabixInputStream` allocated and
  freed an htslib `kstring` per record; it now keeps one buffer for the whole
  scan (htslib reallocs only when a line outgrows it). Output unchanged.

### Fixed
- **`--help` listed neither `.arrow` nor `.feather`** — two first-class
  formats, dispatched since they were added and documented everywhere else.
  Also adds the missing `.fods`, `.ffn` and `.frn`.
- **The completions were missing `.npz` and `.fods`** in all three shells;
  they had been copy-pasted once and frozen at a pre-`.npz` revision.
- **The KDE desktop entry claimed `.xls`.** vv has never supported the legacy
  binary Excel format — the man page says so explicitly — so Dolphin was
  offering `vvg` for files it cannot open. Claim removed.
- **NumPy shape sub-product overflow (found by fuzzing).** A `.npy` header can
  declare an empty array — any dimension zero — while its other dimensions are
  astronomically large. One zero makes the total element count zero, so the
  declared-size check passes for free and every later overflow guard in that
  loop becomes vacuous. But the readers still multiply *sub-ranges* of the
  shape to compute strides and slice sizes: the 3-D+ path collapses the
  trailing dimensions into one, and `(1, 1, 392361265078550784, 29, 0)` made
  that product overflow `int64` — undefined behaviour, reachable just by
  opening a crafted `.npz`, not only through the fuzz harness. The validator
  now also bounds the product of the non-zero dimensions; every sub-product
  divides it, so bounding it bounds them all. Legitimate empty arrays
  (`(0, 3)`) and ordinary 3-D arrays are unaffected. New fixture
  `tiny.shapeovf.npz`; clean over 1.24 M fuzz iterations seeded with the repro.
- **A `--select` that resolves to no columns is an error.** Every output path
  used to write an empty, zero-column result and exit 0 — `--parquet` even
  announced `[20 rows → out.parquet]` over a 0×0 file. Reachable before this
  release via `--select ','`; the pattern syntax makes it easy to hit by
  accident (`--select 'Chr,!C*'`), so it now fails and writes nothing.
- **BAM/CRAM read errors are no longer swallowed.** `BamSource` had no
  `read_status()` override, so the `ret < -1` check in its read loop was
  discarded by `ensure()` — a truncated or corrupt file produced a partial
  result with exit 0. The status is now sticky and surfaces to the CLI.
- **NumPy `.npy` zero-row Fortran-order array (found by fuzzing).** The
  per-column gather in `build_2d_table` sized its scratch buffer to
  `rows * item_size`, so an array declaring zero rows left the buffer empty and
  its `data()` null — and the Fortran-order branch then called
  `memcpy(nullptr, ..., 0)`. A zero length does not make a null argument legal
  (both parameters are declared non-null), so this is undefined behaviour, and
  UBSan traps it. Reachable from a crafted `.npz`, and from a legitimate one:
  `np.savez(f, a=np.asfortranarray(np.zeros((0, 3))))` is a valid archive.
  Guarded at `rows > 0`; new fixture `tiny.zerorow.npz` covers both memory
  orders so the ASan/UBSan CI job catches a regression without depending on the
  fuzzer reaching the same input again. Clean over 1.48 M fuzz iterations.
- **Partial full-file results are marked in the TUI.** Forward-only streaming
  sources keep only a bounded window of decoded batches, so a search, sort,
  filter or column-stats pass started after the window had already released
  batches could only see part of the file — and presented that answer as if it
  were complete. `evicted_any()` was added for exactly this case and had no
  callers anywhere. The status bar now carries `[PARTIAL]` and the column-stats
  popup gains a `Scope: PARTIAL (batches released)` row once such a pass runs.
- **`--parquet -` / `--arrow -` honour `$TMPDIR`.** Both spool through a temp
  file (the formats need seekable writes) and hardcoded `/tmp`, which fails on
  containers whose `/tmp` is tiny or read-only.
- **NumPy `.npy` parser hardening (found by fuzzing).** A new libFuzzer harness
  over the `.npy` parse-and-build path surfaced two undefined-behaviour bugs
  reachable via a crafted `.npz`: a dtype with a zero declared item size (e.g.
  `|b0`) skipped the shape-fits check and read out of bounds, and the numeric
  slab reader loaded values via an unaligned typed pointer (harmless on x86 but
  faults on aarch64). Both fixed — item size is pinned to the Arrow type's real
  element size for the bounds check, and elements are read with `memcpy`. Clean
  over 1.4 M fuzz iterations under ASan+UBSan; legitimate `.npz` reads unchanged.
- **LociSSD v4 decoder hardening (found by fuzzing).** A new libFuzzer harness
  over `decode_colblock` surfaced two undefined-behaviour bugs reachable via a
  crafted file: an empty block (`n_rows = 0`) passed a null pointer to `memcpy`
  through Arrow's builder, and the DELTA/LENGTH coordinate cumsum could overflow
  `int64` on adversarial deltas. Both are fixed (skip the zero-length append;
  accumulate in unsigned). Legitimate output is unchanged; the decoder now runs
  clean for tens of millions of fuzz iterations under ASan+UBSan.
- **A single column wider than the terminal no longer blanks the TUI.** When the
  first (or only) column was wider than the screen, the column-fitting loop broke
  immediately and drew nothing — an empty browser for a perfectly valid file. It
  now force-renders that column clamped to the available width.
- **bigWig/bigBed misaligned read (aarch64 correctness).** libBigWig read each
  interval's `chrom/start/end` via a `(uint32_t*)` cast on a pointer that advances
  by a variable-length string every iteration — an unaligned load, which is
  undefined behaviour (harmless on x86 but can fault on aarch64, which vv ships a
  static binary for). Now read via `memcpy`. Surfaced by the new ASan/UBSan CI
  gate, which rebuilds vv with AddressSanitizer + UndefinedBehaviorSanitizer and
  reruns the smoke suite — catching the out-of-bounds / misaligned class the
  binary-format parsers are prone to (verified to catch a reintroduced LociSSD v4
  DICT overflow).
- **AnnData ≥ 0.13 string columns.** anndata 0.13 changed string `obs`/`var`
  columns and the DataFrame `_index` from a plain `string-array` dataset to a
  `nullable-string-array` group (`values` + boolean `mask`). vv skipped the group
  form, so obs/var string columns, the index labels, and the X-preview cell/gene
  labels came up empty on files written by current anndata. vv now decodes it
  (applying the `mask` as nulls) while still reading the legacy dataset form.
  Covered by a version-independent hand-written fixture (`tiny.nullstr.h5ad`).

## [1.15.0] - 2026-07-02

### Fixed
- **TUI zebra stripe readable on light terminals.** The default theme's
  alternating-row background is a near-black grey that only reads as a subtle
  stripe on a dark terminal; on a light-background terminal (e.g. JupyterLab's
  web terminal) it became a hard black band that swallowed the default-foreground
  text. vv now detects the terminal background (OSC 11 query, then `COLORFGBG`,
  overridable with `VV_BACKGROUND=light|dark`) and, on a light terminal, uses a
  subtle light-grey stripe instead. Dark terminals are unchanged; detection
  failure falls back to the previous behaviour.

### Added
- **`--arrow` / `--feather` output** — write an Arrow IPC file (Feather v2), the
  zero-copy interchange format for pandas / polars / R `arrow`. Same column
  projection / `--filter` / `-` (stdout) handling as `--parquet`; streams
  chunk-by-chunk. `--compression` accepts `zstd` (default), `lz4`, or `none`
  (Arrow IPC body compression). Round-trips through vv and is read by pyarrow.
- **`--count`** — print the row count and exit. Instant on formats that carry a
  count in metadata (Parquet, LociSSD); reflects a `-r` region and, with
  `--filter`, counts only matching rows. A `wc -l` for any supported format.
- **`--describe --json` / `--describe --ndjson`** — machine-readable per-column
  statistics (the same count/nulls/min/max/mean/distinct as the text table) as a
  JSON array or one object per line, for reproducible QC in pipelines. Integers
  are exact (not `%.6g`-rounded), floats round-trippable, strings JSON-escaped;
  numeric columns omit `distinct`, all-null columns report `null` min/max/mean.
- **Reference-aware pileup — `vv x.bam --pileup -f ref.fa`.** With a reference
  FASTA (needs a `.fai`), the `--pileup` output fills the `ref` column from the
  reference and renders read bases matching it as `.` (forward) / `,` (reverse),
  byte-for-byte like `samtools mpileup -f` (vv applies no BAQ, i.e. `-B`); deleted
  bases are filled from the reference too. Without `-f` the previous behaviour is
  unchanged (ref `N`, literal bases). The current contig is fetched once and
  cached. Verified byte-identical against `samtools mpileup -B -f` (matches,
  mismatches, deletions, ref-column case). `-f` without `--pileup` is a clean
  usage error.

### Changed
- **LociSSD v4 reads faster.** The colblock `read_chunk` decoded the `Start`
  column twice whenever `End` was also present (once for the LENGTH/mask input,
  once as an output column) — the universal case for these interval files. Start
  is now decoded once and the array reused. ~40% less time on both a full
  `--tsv` scan and a `-r` region query over a 1 M-row file; output byte-identical.

### Fixed
- **LociSSD v4 reader hardening (memory safety).** The colblock decoders trusted
  on-disk offsets from the (untrusted) file: the DICT and ARENA string codecs did
  `assign(blob + o0, o1 - o0)` with no `o0 ≤ o1 ≤ blob_len` check (a non-monotone
  offset underflowed the length to ~4 GiB → out-of-bounds read), `n_dict + 1` was
  computed in 32-bit (wrap at `UINT32_MAX`), a `-r` region query on a file lacking
  Start/End indexed columns out of range, and `zstd_inflate` had no output ceiling
  (a tiny chunk could inflate to gigabytes). All now validate and reject with a
  clean error (non-zero exit), never an OOB read or OOM. Crafted-input fixtures
  (`tiny.v4.baddict/badarena/nocoord/zbomb.lociss`) guard each path.

## [1.14.0] - 2026-06-25

### Added
- **LociSSD v4.1 single-file layout.** The colblock reader now also reads v4.1
  files, where the `LSI1` index is stored **inline** in one self-contained file
  (no sidecar `.idx`), located via a 24-byte `LSIX` trailer at EOF — the writer's
  new default. Legacy v4 sidecar files still read; detection is by the trailer
  magic. Verified byte-for-byte against the Python reference reader on a real
  `write_colblock` file.
- **LociSSD v4 ("colblock") reader.** vv now reads the v4 custom binary columnar
  container (data magic `LSB1` + a sidecar `.idx` zone-map index; per-block
  zstd-compressed column chunks with the DELTA / LENGTH / DICT / FRONTCODE /
  ARENA / RAW / BOOL codecs), alongside the existing v3 Parquet `.lociss` —
  dispatched by magic. Site-level reading (TUI + non-interactive + `--tsv`/etc.),
  the assembly/species/element-count banner, and **`-r` region queries** pruned
  via the index zone-map. The optional genotype matrix is not read (a site-level
  reader is spec-conformant). Validated byte-for-byte against the Python
  reference reader.
- **LociSSD top banner.** The viewer shows a banner above the table with the
  genome assembly and species — derived from the assembly (e.g. `hg38` →
  *Homo sapiens*) when the manifest's `species` is null — and the total element
  count, e.g. `LociSSD • hg38 (Homo sapiens) • 633_678 elements`. Appears in both
  the interactive TUI (a reserved top row) and non-interactive table output.

## [1.13.0] - 2026-06-22

A focused follow-up that makes AnnData `obs` / `var` actually dumpable as text.

### Added
- **Full obs/var text dump.** `vv file.h5ad --tab obs --tsv` (and `--tab var`)
  now exports the *complete* DataFrame instead of the 1000-row interactive
  preview — previously the dump was silently truncated at 1000 rows. `-n N`
  limits it; the TUI and plain table view keep the bounded preview. The sparse /
  dense `X` matrix stays capped (a full text dump of X is intentionally not
  enabled).

### Fixed
- **High-cardinality categorical obs/var columns now decode** to their string
  labels instead of integer codes. The category-dictionary cap was 65536, which
  wrongly showed real columns like CRISPR perturbation guides / targets
  (hundreds of thousands of categories) as raw codes; the default is now
  1,000,000, overridable with `VV_CATEGORY_DICT_CAP`.
- **Boolean obs/var columns** (stored as HDF5 enums — e.g. `highly_variable`,
  `mt`) render their values (`FALSE` / `TRUE`) instead of `?`.

## [1.12.0] - 2026-06-22

AnnData depth (CSC sparse, `uns`, labelled `X`), data-correctness fixes across
the CSV / display / numeric paths, security hardening, and broad RAM/throughput
work on the streaming and TUI paths.

### Added
- **AnnData `uns` decoding** — a new key/value tab surfaces the unstructured
  annotations: scalars, strings and short arrays show their values, nested dicts
  flatten with dotted keys (`pca.variance_ratio`), and an encoded sub-object
  (dataframe / categorical) shows its `encoding-type`. Previously skipped.
- **AnnData CSC sparse `X` preview** — `csc_matrix` matrices now densify to a
  rows × columns preview just like CSR (the compressed axis is columns, not
  rows); they previously showed only a "not implemented" note.
- **Labelled AnnData `X` preview** — the sparse / dense `X` preview names its
  value columns by the `var` index (gene names) and prepends the `obs` index
  (cell barcodes) as a row-label column, instead of generic `col0` / row numbers.

### Fixed
- **Leading-zero IDs in CSV/TSV** (and spreadsheet / markdown / HTML tables) are
  preserved — a column of values like `007` is read as text instead of being
  inferred as the integer `7`. Scientific notation stays numeric.
- **Wide and combining characters align.** `display_width` now measures terminal
  columns (CJK / fullwidth / emoji = 2, combining / zero-width = 0) instead of
  counting codepoints, so tables with such data no longer skew; truncation cuts
  on a column boundary.
- **Hostile / malformed files are handled gracefully** — AnnData sparse `shape`
  and DataFrame column lengths are validated against the real dataset extents
  (no out-of-bounds read).
- **Date / timestamp / decimal columns** are read as numeric values, so
  `--describe` min/max/mean and `--heatmap` work on them; `--describe` now
  summarises the whole table rather than the first chunk.
- **Genomic / format correctness** — Parquet region pruning indexes column
  statistics by Parquet leaf (not Arrow field); pileup honours reference skips
  (CIGAR `N`) like samtools; mid-stream htslib read errors in pileup / BCF
  region mode are surfaced instead of silently truncating; region mode reports
  exact post-filter row counts; CSV headers of `nan` / `inf` / hex are no longer
  mistaken for headerless numeric data.
- **TUI / terminal robustness** — the terminal is restored on
  SIGINT/SIGTERM/SIGHUP via an async-signal-safe handler; markdown rendering
  strips terminal control bytes; `truncate` never splits a multibyte codepoint;
  a missing flag argument reports the specific flag instead of "Unknown option".

### Performance
- **Bounded RAM on streaming sources** — DelimitedSource and the other streaming
  readers evict old chunks behind a retention window instead of retaining every
  decoded batch; SQLite computes `COUNT(*)` lazily (not at open); generic HDF5
  1-D datasets and wide NPZ arrays preview a capped head; delimited preamble
  stripping is buffered. TUI redraws format each visible cell once and reuse the
  LRU chunk cache during sorted search.

### Security
- **SQLite identifier quoting** escapes embedded double quotes, so a table named
  `a"b` no longer produces malformed / injectable SQL.
- **NPZ allocation hint** — the zip central-directory `uncompressed_size` (which
  is attacker-controllable) is no longer passed straight to `reserve()`, so a
  tiny crafted entry can't force a multi-GB allocation.

### Build / CI
- KDE plugins stop including `KDEInstallDirs`, silencing the ECM directory
  warning in the GUI build.

## [1.11.0] - 2026-06-15

Large-AnnData usability, a Debian package, and build/CI maintenance.

### Added
- **`--tab <name>`** — view a named component tab (AnnData `obs` / `var` / `X`,
  a workbook sheet, …) straight from the CLI, e.g.
  `vv cells.h5ad --tab obs -n 20`. Case-insensitive; an unknown name lists the
  available tabs. The data components were previously only reachable in the
  interactive TUI.
- **Debian package** — `packaging/debian/build-deb.sh` wraps the static
  AlmaLinux 8 binary into a self-contained `.deb` (`Depends: libc6` only), and
  the release workflow now publishes a `vv_<version>_<arch>.deb` for x86_64 and
  aarch64 alongside the tarballs.

### Fixed
- **Large AnnData components no longer stall.** Opening a multi-GB `.h5ad`
  (e.g. a 100M-cell atlas plate with a 4.7M-row `obs`) used to hang for minutes:
  the TUI eagerly materialised every component and read `obs`/`var` in full.
  Now each component tab is built lazily (only when viewed), and `obs`/`var`/`X`
  are read as a bounded first-rows preview (footer notes the true size). A
  high-cardinality categorical (e.g. a per-cell barcode with millions of
  categories) is shown as integer codes instead of reading its whole dictionary.
- **Arrow deprecation warnings** in the Parquet read paths silenced by moving to
  the `arrow::Result` overloads of `ReadRowGroups` / `GetRecordBatchReader`
  (version-guarded so the Arrow 23.0.1 static build still compiles).

### Build / CI
- ncurses is fetched from the GNU mirror (`ftp.gnu.org`) instead of
  `invisible-mirror.net`, which intermittently WAF-blocked CI runners and broke
  a release.
- GitHub Actions bumped to their Node 24 runtimes ahead of the forced migration.

## [1.10.0] - 2026-06-14

A feature and robustness release: a new terminal **heatmap** view, a major
upgrade to the Qt6 desktop GUI (`vvg`), and the remaining high-severity
correctness/OOM fixes from the code audit.

### Added
- **`--heatmap`** — render the numeric columns as a colour heatmap in the
  terminal (rows × numeric-columns, globally normalised, viridis palette).
  `--image-mode` selects the backend: `auto` (kitty graphics if supported, else
  half-block), `kitty`, `sixel`, `halfblock`, or `ascii`. When stdout is not a
  terminal a plain ASCII intensity grid is written instead of raw escape
  sequences.
- **Qt6 GUI (`vvg`)** — a real desktop application: menu bar, File▸Open
  (multi-file → tabs), drag-and-drop, recent files, and error dialogs; a
  **genomic region/tabix query bar** with a pileup toggle (re-opens BAM/VCF/BED
  over a region); a View menu (column show/hide, go-to-row, shortcuts help).
  Filtering, sorting and find now run **off the UI thread** with a progress bar
  and a Cancel button, so the window stays responsive on large files.

### Fixed
- **HDF5 / AnnData** — a dense `X` matrix tab is previewed (first 1000 rows ×
  200 columns) instead of densifying the entire matrix into RAM, which could
  OOM/abort the reader on a real dataset.
- **Workbooks (XLSX & ODS)** — a row wider than the header no longer makes
  Arrow reject the whole sheet; every row is padded to the widest and the
  overflow header columns are named `colN`.
- **ODS** — `table:number-rows-repeated` on a non-empty row now expands to N
  rows (capped) instead of silently dropping the duplicates.
- **TUI** — sort / filter / stats / search drain a streaming source to EOF
  first, so they cover the whole file instead of only the chunks scrolled
  through so far.
- **`--heatmap`** — `Inf`/`NaN` cells no longer poison normalization (they're
  treated as gaps); the scan buffer is bounded; non-TTY output is guarded.
- **KDE plugins** — the Dolphin thumbnailer and KFileMetaData extractor handle
  malformed input gracefully (empty result, no worker abort).

### Performance
- **GUI** — row→chunk mapping is `O(log chunks)` via a cumulative-offset binary
  search (was `O(chunks)` per cell); find navigates a precomputed match list in
  `O(log matches)` and uses an Arrow `match_substring` prefilter for literals.

### Docs
- Documented `--heatmap` / `--image-mode`, NumPy `.npz` / `.npy`, and `.fods`
  across `--help`, the man page, the README, and the bash/fish/zsh completions;
  clarified that the KF6 GUI plugins are optional.

## [1.9.1] - 2026-06-14

A correctness- and robustness-focused patch release: it fixes a class of
silently-wrong results, several crash/hang/OOM paths on malformed input found
in a code audit, and the release/CI pipeline. No user-facing feature changes.

### Fixed
- **Region coordinates** — every htslib-backed range query (tabix BED/VCF/GFF,
  BAM `--pileup -r`, BCF) fed vv's canonical UCSC 0-based half-open coordinates
  to htslib's 1-based-inclusive region parsers, shifting every query one base
  and disagreeing with the Parquet path for the same `-r`. Coordinates are now
  converted at the htslib boundary so all formats agree.
- **Parquet region queries** now handle every integer coordinate width
  (UInt32/Int16/…, and dictionary-encoded ints), not just Int32/Int64 — a
  UInt32 `Start`/`End` column previously made region queries return nothing.
- **SQLite** `NUMERIC`/`DATE`/`DATETIME`/`BOOLEAN` columns are preserved
  verbatim instead of being coerced through `double` (which turned dates into
  their year and rounded 64-bit integers beyond 2^53).
- **BCF** keeps the `FORMAT` field (e.g. `GT:AD:DP`) in the `FORMAT_SAMPLES`
  column instead of dropping it.
- **Delimited streaming** surfaces a mid-file parse error (a malformed row
  beyond the first 16 MiB block) as a non-zero exit instead of silently
  truncating output with status 0.
- **Streaming sources** (Arrow IPC, FASTA/FASTQ, SQLite) no longer spin or
  silently truncate when a read error occurs past the first batch.
- **Empty tabix region** (a window overlapping no records) returns an empty
  result with exit 0, matching the Parquet/BCF/BAM paths, instead of erroring.

### Security
Memory-safety fixes for malformed/untrusted input (reachable in-process via
the KDE thumbnailer / KFileMetaData extractor):
- **HDF5** — array-valued attributes no longer overflow fixed-size buffers in
  `H5Aread` (a crafted `shape`/string attribute could smash the stack — verified
  segfault, now rejected).
- **NumPy `.npz`** — the declared array shape is validated against the stored
  data (rejecting negative dimensions, overflowing products, and shapes larger
  than the buffer) instead of driving an out-of-bounds read.
- **2bit** — the header `seqCount` is bounded against the file size before
  reserving (a crafted value requested ~170 GB and aborted the process); the
  N-block table skip is computed in 64-bit.

### Build / CI
- The KF6 Dolphin/KFileMetaData GUI plugins are now optional in CI so the
  Ubuntu 24.04 job (which lacks the KF6 dev packages) builds the Qt GUI without
  them rather than failing.
- The static-binary release fetch step retries on transfer timeouts
  (`--retry-all-errors`, connect timeout), fixing the flaky-download failure
  that blocked the 1.9.0 release.

## [1.9.0] - 2026-06-02

### Added
- **Qt6/KDE graphical mode (`vvg`)** — a desktop viewer with the same
  capabilities as the terminal version: multi-tab navigation of
  multi-sheet / multi-dataset files (xlsx/ods sheets, SQLite tables,
  HDF5/AnnData components), typed click-to-sort, a live `--filter`-DSL
  bar, regex find with match highlighting, per-column statistics, a
  row-detail dock, copy-as-TSV, NPZ 3-D slice stepping, and a two-line
  name+type column header. Lazy chunk paging with an LRU cache keeps
  large files responsive. Built with `-DVV_BUILD_GUI=ON` (Qt6 Widgets).
- **Shared reader core (`libvvcore`)** — the file-format readers, Arrow
  plumbing, filter engine, and formatters are now exposed via
  `include/vv/vvcore.hpp` and compiled into a reusable static library
  (the same `main.cpp` built with `-DVV_CORE_LIB`, minus `main()` and the
  ncurses TUI). The CLI is byte-identical; the GUI and KDE plugins link
  this core in-process.
- **KDE Plasma integration** — a `KIO::ThumbnailCreator` plugin renders
  table-snapshot thumbnails in Dolphin, and a `KFileMetaData` extractor
  surfaces row/column counts, schema, codec, and generator in the
  Information Panel. Ships shared-mime-info definitions (Parquet, Arrow/
  Feather, HDF5/AnnData, NumPy `.npz`), a `.desktop` entry, AppStream
  metainfo, and an icon. Packaged as a separate `vv-gui` (Arch split
  package + RPM subpackage); the lean CLI `vv` is unchanged.

### Fixed
- CMake: use the non-deprecated `SQLite3::SQLite3` target when available
  (silences the deprecation warning on recent Arch / CMake).

## [1.8.2] - 2026-05-23

### Fixed
- Static-binary build: the vendored libhdf5 was configured with
  `--disable-deprecated-symbols`, but main.cpp uses
  `H5Dvlen_reclaim` to free variable-length strings (its 1.12+
  replacement `H5Treclaim` doesn't exist on Ubuntu 22.04's libhdf5
  1.10, so the deprecated name is the portable choice). Dropped
  the flag from the AlmaLinux 8 build so the static binary
  compiles. Packaging-only release; no source changes.

## [1.8.1] - 2026-05-23

### Fixed
- Static-binary build: the HDF Group moved the HDF5 1.14.4 tarball
  out of `support.hdfgroup.org`, breaking the AlmaLinux 8 fetch
  step in the v1.8.0 release workflow. Switched to the GitHub
  Releases mirror (`hdf5_1.14.4.3`) so the static x86_64 / aarch64
  binaries build again. No source changes vs 1.8.0; this is purely
  a packaging fix.

## [1.8.0] - 2026-05-23

### Added
- **AnnData / HDF5 viewer (`.h5ad`, `.h5`, `.hdf5`, `.loom`)** — opens
  HDF5 containers via libhdf5. AnnData files (`.h5ad`) are detected
  via the root `encoding-type="anndata"` attribute (or the modern
  `/obs` + `/var` + `X` heuristic) and decode into a multi-tab view:
  tab 0 is a summary (shape, X encoding, layer count), siblings are
  `obs`, `var`, `X` (densified first-1000-row preview for CSR sparse),
  and one tab per `obsm` / `varm` / `layers` entry. Categoricals
  (`encoding-type="categorical"` groups with `codes` + `categories`
  children) decode back to string columns. Generic HDF5 files
  (`.h5`, `.hdf5`, `.loom`) get a hierarchy table listing every
  group / dataset with `path`, `kind`, `shape`, `dtype`, `n_attrs`,
  plus a tab for every 1-D / 2-D dataset (capped at 32 datasets / 32
  columns so a chunky file doesn't explode the tab bar). 12 new
  smoke tests, 190/190 pass. CSC sparse preview and `uns`
  (unstructured) decoding are deferred to follow-ups.
- **Markdown viewer auto-pager** — `vv README.md` on a TTY now pipes
  through `less -R -F -X --tabs=4` so the user gets scroll / search
  without us building a markdown-specific ncurses TUI. `-F` makes
  short READMEs quit-on-fit; the user's own keybindings (`/`, `n`,
  `g`, `G`, `q`, …) come along for free. Falls back to direct stdout
  when less isn't on `$PATH`. Bypassed for scripted invocations
  (`--no-interactive`, `--tsv`, `--csv`, `-n N`, `--schema`,
  `--describe`, `--stats`, `--parquet OUT`) and when stdout is piped.
- **Markdown viewer (`.md`, `.markdown`, `.mdown`, `.mkd`)** — renders
  CommonMark + GFM via the vendored md4c parser. The prose body is
  written to stdout as ANSI (headings, bold / italic / strike / code,
  lists, block quotes, fenced code blocks, horizontal rules, link text
  + URLs), word-wrapped to the terminal width. GFM `|`-tables are
  extracted from the prose stream and rendered through vv's normal
  table renderer, complete with column-type inference (so a benchmark
  column of `121.7` / `1240.3` becomes `double` and `--filter` works
  against it). Local PNG/JPEG/GIF images are rendered inline on
  kitty / iTerm2 / WezTerm terminals via their graphics protocols;
  remote URLs, SVGs, and graphics-blind terminals fall back to a
  `🖼 [alt-text]` stub. Targets the "outdated Linux without root" use
  case — `scp vv user@server:` and pipe READMEs through `less -R`.
- **samtools mpileup (`.pileup`, `.mpileup`, `.pile`, plus `.gz`)** —
  per-base pileup output. The file is routed through a new
  `DelimKind::Mpileup` variant of the existing `DelimitedSource`,
  which counts tabs on the first row to derive sample-aware column
  names (`chrom`, `pos`, `ref`, then `depth` / `bases` / `quals`
  triplets — unsuffixed for single-sample files, `_1` / `_2` / … for
  multi-sample). Range queries work on bgzipped + tabix-indexed
  files (`tabix -s 1 -b 2 -e 2`).
- **`--pileup` on BAM / CRAM** — `vv x.bam --pileup` walks the
  alignments through htslib's `bam_plp_auto` engine and emits
  mpileup-style per-base rows directly, with no `samtools mpileup`
  intermediate. The output schema matches the file-based mpileup
  reader (`chrom`, `pos`, `ref`, `depth`, `bases`, `quals`) and is
  byte-identical to `samtools mpileup x.bam`. Range queries via
  `-r chrom:start-end` need a BAM index (`.bai` / `.csi`) or CRAM
  index (`.crai`); positions are trimmed to the requested span the
  same way `samtools mpileup -r` does. Composes with
  `--decode-pileup`. No reference FASTA support yet — ref is `N`,
  bases render as their literal letter case-by-strand.
- **`--decode-pileup`** — explodes the packed `bases` / `quals`
  columns into typed per-allele counts: `A`, `C`, `G`, `T`, `N`,
  `del_placeholder`, `ins`, `del`, `fwd`, `rev`, `mean_qual`. The
  decoder walks each `bases` string with a small state machine that
  handles `.` `,` `[ACGTNacgtn]` `*` `^X` `$` `+N<seq>` `-N<seq>`;
  matches roll up against the reference allele (case-insensitive),
  mismatches against their literal base, indel markers bump the
  ins/del counts without consuming a quality character. Multi-sample
  files emit the same set of counts per sample (`A_1`, `A_2`, …).
  Lets `--filter 'A >= 5 and mean_qual >= 30'` work directly on the
  parsed pileup.
- **OpenDocument Spreadsheet (`.ods`)** — hand-rolled reader on top of
  minizip + expat: `content.xml` is inflated and SAX-parsed, with each
  sheet routed through the existing `WorkbookSource` framework (one
  sheet per TUI tab, shared in-memory CSV → Arrow CSV reader pipeline
  with the Excel path). Honours `office:value-type` so numeric / date /
  boolean cells use their canonical typed attribute instead of the
  display text (which avoids locale-formatted thousands separators
  poisoning type inference). Recognises `table:number-columns-repeated`
  and trims trailing empty cells so ODS's "rest of the row" sentinel
  doesn't balloon the in-memory CSV.
- A reusable `csv_buffer_to_table` helper drops out of the xlsx
  refactor: both `XlsxSource` and `OdsSource` route their per-sheet
  CSV bytes through it.
- **Apache ORC (`.orc`)** — columnar storage (Hadoop / Hive / Spark)
  opens via Arrow's ORC adapter. One ORC stripe is one chunk in vv's
  pipeline, so multi-GB files stream lazily. Read-only. Footer shows
  stripe count, file size, and codec (`Format: ORC | Stripes: N |
  Compressed: K KiB | Codec: zstd`). Requires Arrow built with
  `-DARROW_ORC=ON`, which the Apache Arrow apt repo, Homebrew
  `apache-arrow`, and the conda-forge `pyarrow` wheel all default to.
  CMake auto-detects the adapter; without it the .orc dispatch
  reports "compiled without ORC support". The AlmaLinux 8 static
  binary currently ships without ORC (TODO: add liborc + libprotobuf
  static-build stages).
- **Excel (`.xlsx`, `.xlsm`)** — Office Open XML workbooks open natively
  via `libxlsxio`; each sheet becomes a TUI tab (`Tab` / `Shift+Tab`
  cycle). Cell text streams through Arrow's CSV reader for column-type
  inference (int / float / bool / ISO 8601 date / string), so an `int64`
  column declared in Excel survives the round-trip and `--filter
  'score > 5.0'` works as expected. Non-interactive output modes
  (`--tsv`, `--parquet`, …) process the first sheet only; the footer
  notes how many more exist (`Format: Excel | Sheet: peaks | +1 more
  sheet(s)`). The legacy binary `.xls` format is **not** supported.
  Builds against the system `libxlsxio` (Arch `xlsxio` AUR, Debian
  `libxlsxio-dev`, Homebrew `xlsxio`); the AlmaLinux 8 static binary
  builds xlsxio + its expat / minizip-ng deps from source via the
  fetch-docker-sources script.
- A new internal `WorkbookSource` base class (extending
  `MemoryTableSource`) captures the "one source per sheet, plus a list
  of sibling sheet names" pattern shared between Excel and the
  upcoming OpenDocument Spreadsheet (`.ods`) support. The
  format-specific subclass only needs to list sheet names, stream one
  sheet's rows into a CSV byte buffer, and build sibling sources that
  share the underlying library handle.
- **SQLite (`.sqlite`, `.sqlite3`, `.db`)** — single-file databases now
  open natively; each user table becomes a TUI tab (`Tab` / `Shift+Tab`
  cycle). Column types follow SQLite's type affinity: TEXT → string,
  INTEGER → int64, REAL → double, BLOB → binary; `NOT NULL` is
  preserved in the Arrow schema. The shared `sqlite3*` handle is
  refcounted across the sibling sources so a single open serves the
  whole file. Non-interactive output modes (`--tsv`, `--parquet`, …)
  process the first table only; the footer notes how many more
  exist (`Format: SQLite | Table: peaks | Rows: 3 | +1 more table(s)`).
  Local builds link against the system `libsqlite3`; the AlmaLinux 8
  static binary compiles the upstream amalgamation into a static
  `libsqlite3.a` (`SQLITE_OMIT_LOAD_EXTENSION`, no external deps).
- **ENCODE peak / signal formats** (`.narrowPeak`, `.broadPeak`,
  `.gappedPeak`, `.bedGraph` / `.bg`, `.tagAlign`, plus `.gz`
  variants). These are read as BED-family files with variant-aware
  column naming:
  - **narrowPeak** (BED6+4): `signalValue`, `pValue`, `qValue`, `peak`.
  - **broadPeak** (BED6+3): `signalValue`, `pValue`, `qValue`.
  - **gappedPeak** (BED12+3): BED12 + `signalValue`, `pValue`, `qValue`.
  - **bedGraph** (BED4): `value` (float).
  - **tagAlign** (BED6 with col-3 named `sequence`).

  Arrow types are inferred from the data, so `--filter` /
  `--describe` work directly on `signalValue > 5`, `pValue < 0.01`,
  etc. The footer reports the specific format
  (`Format: narrowPeak (BED6+4)`) and the file's preamble lines
  (`track`, `browser`) are preserved above the table just like
  vanilla BED. `vv -r` regional queries work on tabix-indexed
  `.narrowPeak.gz` etc.

  bigBed-flavored peak files (`.bb` with `narrowPeak` autoSql)
  already worked via the libBigWig path shipped in v1.5; this
  closes the gap for the plaintext variants.

### Changed
- AnnData files in the pre-0.7 layout (root has no `encoding-type`,
  `obs` / `var` stored as compound HDF5 datasets, `X` keyed by
  `h5sparse_format` instead of `encoding-type`) now refuse to open
  with a clear migration hint, instead of rendering an almost-empty
  summary. Re-save with a recent anndata to use the file with vv.

## [1.7.0] - 2026-05-16

Interactive-viewer focus on top of 1.6.0. Major additions to the
ncurses TUI: mouse clicks, an in-place theme picker with XDG-spec
persistence, a vim-style `:` command line, and multi-file tabs.

### Added
- **TUI multi-file tabs** — `vv a.vcf b.bed c.parquet` opens each
  file as a tab. `Tab` / `Shift+Tab` cycle. Each tab keeps its own
  scroll position, sort, filter, column-visibility set, search
  anchor, and chunk cache; switching back is instant. Status bar
  shows `tab N/M: basename` when more than one file is open.
  Non-interactive output modes (`--tsv`, `--parquet`, …) still
  process only the first positional — multi-file is TUI-only.
- **TUI command line (`:` key)** — vim/less-style typed-command
  prompt at the bottom of the screen. First verbs:
  - `:<N>` — jump to row N (matches the row-index column;
    out-of-range clamps to the last page). Closes the "scroll
    through millions of rows by hand" pain point.
  - `:q` / `:quit` — quit (vim muscle memory).
  - `:theme NAME` — text-driven theme switch (alt to the `T`
    overlay), with the same name set as `--theme`. Persisted to
    `~/.config/vv/config` via the standard XDG path.
  Errors stay in the input bar so the line can be edited; `Esc`
  cancels. Extensible — future verbs (`:reload`, `:w FILE`, …)
  slot in without new key bindings.
- **TUI theme picker (`T` key)** — overlay listing every built-in
  theme; `[*]` marks the currently-active one, `j`/`k` move the
  cursor, `Enter` applies the choice. The new theme takes effect
  immediately (ncurses color pairs re-initialised in place) and
  the choice is persisted to `~/.config/vv/config`
  (`$XDG_CONFIG_HOME/vv/config` if set) so future runs start with
  the same theme. `Esc` closes the overlay without changing.
- **XDG-spec user config** — `vv` now reads
  `$XDG_CONFIG_HOME/vv/config` (default `~/.config/vv/config`)
  at startup. Format is plain INI-style `key = value`; lines
  starting with `#` are comments. Today only `theme` is read;
  the format is extensible — future preferences (default
  `--threads`, `--decode-threads`, etc.) slot in without breaking
  existing files. Writes are atomic (`.tmp` + rename) and preserve
  any comments / other keys in place. CLI flags always win over
  the config file.
- **TUI mouse clicks** — three additive bindings on top of the
  existing wheel-scroll: click a column header to sort by that
  column (toggle asc/desc on repeat; updates the active column
  for `S` / `y`); click a data row to scroll it to the top;
  double-click a data row to open the detail pane (same as
  `Enter`). Shift+drag continues to work as the universal escape
  hatch for native terminal text selection.

## [1.6.0] - 2026-05-14

A broad feature release on top of 1.5.0. Highlights: bigBed / bigWig
and 2bit support via a vendored libBigWig and a hand-rolled 2bit
reader; full TUI exploration suite (column stats, sort, show/hide,
live filter, copy cell); generic Parquet range queries with column
auto-detection; markdown output and LociSSD validation; coordinate-
convention selector with UCSC and NCBI labels; color themes; LTO +
ccache static builds; and ARM64 release artifacts.

### Changed
- **Smarter inline truncation for `list` / `map` cells.** The
  truncator now walks every top-level comma and picks the largest
  leading-element prefix that fits the column. Previous behavior
  always dropped to `[first, …]` after the first comma, even when
  `[first, second]` would have fit. Most visible on VCF INFO
  expansions, BAM tags, and other multi-element list cells common
  in real data. Falls back to char-truncation only when even one
  element + ellipsis doesn't fit.

### Added
- **TUI copy cell (`y` key)** — copies the top-left visible cell to
  the system clipboard via OSC52. Works through SSH and tmux 3.3+
  with no `xclip` / `pbcopy` helper required (modern terminal
  emulators intercept the escape directly). Status bar flashes
  `copied: <preview>` until the next key; auto-clears.
- **UCSC 2bit (`.2bit`)** — sequence container used for genome
  references (hg38.2bit, mm10.2bit). vv exposes the sequence index
  rather than decoded bases (chromosome-scale strings are too large
  to materialise): `name`, `length`, `n_blocks` (unknown-base runs),
  `mask_blocks` (soft-masked-region runs). Endianness is detected
  from the signature; long-offset 64-bit 2bit is rejected with a
  clear message (use `twoBitToFa` for that variant).
- **`--theme <name>`** — color palette selector. Built-in themes:
  `default`, `dark`, `light`, `solarized-dark`, `solarized-light`
  (`solarized` accepted as a synonym for `solarized-dark`). Affects
  both the non-interactive ASCII table (ANSI escapes) and the
  ncurses TUI. Each theme provides a 256-color palette and a
  16-color fallback for older terminals; the `light` theme also
  suppresses zebra stripes so the table reads cleanly on a bright
  background. Unknown theme names produce a clear error listing the
  available choices.
- **TUI live filter (`&` key)** — long-requested. Opens a
  `&<expression>` input bar; expression grammar matches the
  `--filter` CLI flag. Rows not matching the predicate are hidden
  from the display; status bar shows `filter:<expr>  N/M` (rows
  kept / total). Composes with sort (`s`): one full-file pass
  rebuilds the combined view via the existing `source_row(display)`
  indirection. Empty input or `Esc` (in normal mode) clears.

  Internals: a new `rebuild_display_order()` orchestrates both
  sort and filter into the single `sort_order_` permutation. When
  both are active, rows that pass the filter are collected with
  their sort keys in one pass and sorted at the end.
- **`--decode-threads N`** — separately size Arrow's CPU thread pool
  (Parquet column decode and CSV / TSV parallel parsing) without
  touching htslib's thread count. Defaults to `--threads`; useful
  when cold reads bottleneck on column decompression. Bounded at
  `2 × hardware_concurrency()`.

### Changed
- **Release pipeline**: now builds both **x86_64** and **aarch64**
  (ARM64) static Linux binaries on every tag. The release workflow
  matrices over `ubuntu-latest` and the new GitHub-hosted
  `ubuntu-22.04-arm` runner — native builds on each architecture,
  no QEMU emulation. Tarballs are named
  `vv-<ver>-linux-<arch>.tar.gz`; a merged `SHA256SUMS` covers both.
- **AlmaLinux 8 Docker build**: dropped the `-march=x86-64`
  baseline flag from the build-app CMake invocation so the same
  Dockerfile builds on aarch64. (`-march=x86-64` is the default
  target on x86_64 gcc anyway, so the change is a no-op there.)
- **AlmaLinux 8 Docker build**: rebuild every static dep + vv itself
  with `-flto=auto`. gcc-ar / gcc-ranlib preserve LTO IR in archives
  so the final link can drop unused code across library boundaries
  (not just within each `.a`). Significant text-segment shrink vs
  the previous non-LTO 15 MB static binary.
- **AlmaLinux 8 Docker build**: install `ccache` (via EPEL) and put
  its compiler-symlink dir ahead of gcc-toolset-12 on `PATH`. A
  BuildKit cache mount (`id=vv-ccache`) persists the compile cache
  across docker builds. Requires Docker BuildKit + buildx.

### Added
- **TUI interactive-exploration batch** — three new keybindings turn
  the ncurses viewer into a real exploration tool:
  - **`S`** opens a per-column stats popup (count, nulls, min, max,
    mean, distinct count) for the leftmost visible column. Full-file
    scan with progress in the status line.
  - **`s`** sorts by the leftmost visible column. Repeated `s` on the
    same column toggles ascending / descending; `s` on a different
    column re-sorts ascending; `u` clears the sort. Numeric types
    sort by raw value, others lexicographically; nulls last. Search
    and the detail pane follow the sorted display order via a single
    `source_row(display)` indirection that routes all cache lookups
    through the sort permutation when active.
  - **`c`** opens a column show/hide picker overlay; `Space` toggles
    the column under the cursor, hidden columns drop from the
    layout, and the status bar shows a `hidden:N` indicator.
- **`--tail N`** — show the last N rows instead of the first N.
  Mirrors `-n` but operates on the tail. Reuses the
  `MemoryTableSource` adapter: every chunk is read (through any
  active `--filter`) and the last N rows are sliced off, so the
  result renders identically through every view / export mode
  (table, TUI, TSV, CSV, JSON, Markdown, Parquet).
- **`--coords UCSC|NCBI`** — pick the coordinate convention for
  `-r`. **UCSC** (default; aliases `0-based`, `bed`) means 0-based
  half-open as in BED, bigBed, bigWig, BAM and LociSSD — the
  convention introduced by Jim Kent's UCSC Genome Browser source
  tree in 2000. **NCBI** (aliases `GenBank`, `1-based`, `tabix`)
  means 1-based inclusive as in GenBank (1982), VCF, GFF, and the
  samtools / bcftools / tabix command lines. `vv -r chr1:101-200
  --coords NCBI file` matches the same rows as the UCSC default
  `vv -r chr1:100-200 file`. Conversion happens once in
  `apply_region_modifiers`; downstream sources see normalized
  UCSC. `--regions-file` is always BED (UCSC) per the spec.
- **`--parquet -`** — write Parquet to stdout. Parquet's
  footer-at-end requires seekable writes, so the data is spooled
  to an `mkstemps` temp file under `/tmp`, then streamed to stdout
  and unlinked. Bit-identical to writing to a file path. Enables
  `vv ... --parquet - | tool` pipelines.
- **Generic Parquet range queries** — `-r chr1:1000-2000 file.parquet`
  now works on any Parquet file with chrom/start/end columns, not just
  LociSSD. Chromosome / Start / End column names are auto-detected
  (common variants: `Chromosome`/`Chrom`/`Chr`, `Start`/`POS`/
  `chromStart`, `End`/`Stop`/`chromEnd`). When auto-detection isn't
  clear (or your columns have unusual names) use
  `--region-cols Chr,Start,End`. Row-group pruning uses Parquet
  ByteArray statistics on chrom plus Int statistics on Start/End;
  per-row filtering inside surviving row groups is correct for
  unsorted files too, just less efficient. Dictionary-encoded chrom
  columns are handled transparently.
- **`--validate`** — LociSSD invariants checker. Verifies the
  `lociSSD_manifest` footer parses, the required columns
  (Chromosome / Start / End / MaxEndSoFar) have the right types,
  the manifest's per-chromosome row ranges cover every row
  contiguously, rows are sorted by `(Start, End)` within each
  chromosome, `MaxEndSoFar[i]` matches `max(End[chrom_first..i])`,
  and every row's `Chromosome` label agrees with the manifest's
  window. Prints `PASS` / `FAIL` per check, caps repeat violations
  at 5 lines per category, exits non-zero on any failure.
- **`--md` / `--markdown`** — write a GitHub-flavored markdown table
  to stdout. Useful for pasting query results into issues, READMEs,
  and reports. Cells escape `|` as `\|` and turn embedded newlines
  into `<br>`. Honours `--select`, `--filter`, `-n`, `--no-header`,
  `-r`, `--sample`. Numbers keep their `_` thousands separators
  so the rendered table stays readable.
- **bigBed / bigWig support** via a vendored copy of
  [libBigWig](https://github.com/dpryan79/libBigWig) (0.4.8, MIT-licensed,
  compiled with `-DNOCURL` so only zlib is required). Source lives
  under `vendored/libBigWig/`; CMake compiles it as a private static
  library (`libbigwig.a`) and links it into `vv`. The static AlmaLinux 8
  Docker build picks it up automatically — no new external dependency
  for any distribution channel.
- bigBed: the embedded **autoSql** definition is parsed into typed
  Arrow columns (`signalValue`, `pValue`, `qValue`, …). A small
  ~150-LOC hand-rolled parser handles primitives, `char[N]` fixed-
  width strings, `enum{…}` / `set{…}` (as strings), and arrays
  (`int[N]` / `int[fieldName]` → Arrow `list<int>`).
- bigWig: rendered as four columns (`chrom`, `start`, `end`, `value`).
- Range queries (`-r chr1:78-99`) use libBigWig's overlap APIs
  (`bbGetOverlappingEntries` / `bwGetOverlappingIntervals`); no
  external index needed.
- **User manual** at `docs/USAGE.md`, with worked examples for every
  flag, every output mode, the LociSSD / tabix / BCF range-query
  flows, and a "by-workflow" cookbook section. `docs/build_docs.sh`
  renders it to self-contained HTML and PDF via pandoc (with a
  texlive → chromium-via-HTML fallback).
- **BCF range queries** — `-r chr1:100-200 file.bcf` now works, using
  `bcf_itr_querys` over an existing `.csi` / `.tbi` index. Missing
  index produces a clear hint pointing at `bcftools index`.
- **`--regions-file <BED>`** — read additional windows from a BED file's
  first three columns. Combines with explicit `-r`; both are taken.
- **`--slop N`** — pad every window by N bp on each side (start clamped
  at 0). Equivalent to `bedtools slop` inline.
- **`--stats`** — Parquet metadata dump (row groups, codecs, per-column
  compressed / uncompressed sizes, null counts) without reading any
  data. Falls back to `--schema` for non-Parquet sources.
- **`--unique COL[,COL,...]`** — distinct value counts per column.
  Top-50 values per column with overflow indicator. Honours `--filter`.
- **`--sample N`** — reservoir-sample N rows uniformly instead of
  head-N. Honours `--filter` (filter first, then sample). Combines
  with every view / export mode through a new in-memory
  `MemoryTableSource` adapter that wraps the sampled Arrow Table and
  routes it through the normal rendering pipeline.
- **`--schema`** — print the schema + file metadata footer and exit.
  Cheap, useful for inherited files.
- **`--describe`** — per-column statistics: count, nulls, min, max,
  mean (numeric), distinct count (string, capped at 16). Respects
  `--select` and `--filter`.
- **Column projection by name** — `--select Chromosome,Start,Score`.
  Unknown names produce a clear error. Works across the ASCII table,
  vertical-head, TSV, CSV, JSON, and Parquet output paths. Display
  modes still hide format-derived columns (e.g. LociSSD's
  `MaxEndSoFar`); export modes preserve the user's explicit list.
- **`--filter <expr>`** — value-predicate filter: `<col> <op> <value>`
  joined by `AND` / `OR`. Ops: `== != < <= > >=`. Values: integer,
  float, single- or double-quoted string. Evaluated per row.
- **JSON / NDJSON output** — `--json` writes a JSON array, `--ndjson`
  writes one JSON object per row. Streams chunk-by-chunk.
- **LociSSD range queries**: `-r chr1:78-99 file.lociss` (also
  `--window`). Pruning uses the embedded manifest to locate the
  chromosome's row range, Parquet column statistics on `Start` and
  `MaxEndSoFar` to skip row groups outside the window, and a per-row
  predicate (`Start < end AND End > start`) inside surviving row
  groups. Open-ended forms (`chr1:`, `chr1:78-`, `chr1:-99`) and
  comma-separated multi-windows supported. Plain Parquet without a
  LociSSD manifest is rejected with a hint.
- TUI: **help overlay** (`H` or `F1`) — centred panel listing every
  keybinding. Any key dismisses it.
- TUI: **frozen first column** (`z` toggle) — pin column 0 at the left
  edge while scrolling sideways. Useful for wide tables where the key
  column (`CHROM`, `Name`, ...) should stay visible.
- TUI: **mouse-wheel scrolling** — scroll three rows per wheel notch.
- **LociSSD support** — Parquet files carrying a `lociSSD_manifest` key
  in their footer (see the LociSSD format specification) are detected
  automatically. The derived `MaxEndSoFar` technical column is hidden
  from the ASCII table, the vertical-head view, and the interactive TUI;
  it remains intact in `--tsv`, `--csv`, and `--parquet` output so the
  data round-trips losslessly. New virtual `hidden_for_display()` hook
  on `TabularSource` provides the mechanism.


## [1.5.0] - 2026-05-05

### Added
- **BCF (binary VCF)** support via htslib (`.bcf`). Schema mirrors VCF text
  output; the existing TUI INFO-field expansion works unchanged.
- **PAF (minimap2 pairwise alignments)** support (`.paf`, `.paf.gz`). 12
  fixed columns; trailing `tag:type:value` tokens are dropped.
- **Stdin support**: `vv -` reads text formats from stdin (auto-detects
  gzip via magic bytes). Binary formats (Parquet, Arrow IPC, BAM, BCF)
  are rejected with a clear "requires seekable file" error pointing at
  process substitution as the workaround.
- **Parquet output**: `--parquet OUT` converts any supported input
  (BED/TSV/CSV/VCF/BCF/FASTA/FASTQ/BAM/…) into a Parquet file. Streams
  chunk-by-chunk so multi-GB conversions don't need to fit in RAM.
  Compression selectable via `--compression {zstd,snappy,gzip,lz4,none}`,
  default zstd.
- New `FdInputStream` helper for raw-fd InputStream wrapping (avoids
  `arrow::io::StdinStream`'s `std::cin` buffering conflicts).

## [1.4.0] - 2026-05-04

### Added
- **FASTA / FASTQ** support via htslib `kseq.h` (`.fa`, `.fasta`, `.fna`, `.faa`,
  `.ffn`, `.frn`, `.fq`, `.fastq`, plus `.gz` variants).
- **Tabix-indexed range queries** — `-r` / `--region <REGION>` filters
  `.vcf.gz`, `.bed.gz`, `.gff.gz`, and any tabix-indexed TSV/CSV. Multiple
  comma-separated regions accepted.
- **Threading** — new `-@` / `--threads <N>` flag (samtools convention).
  Auto-detects worker count when unset. Drives Arrow's CPU pool plus
  `hts_set_threads` (BAM/CRAM) and `bgzf_mt` (FASTA/FASTQ).
- **Lazy Arrow IPC loading** — `.arrow` files now load only the footer at
  open time; record batches decoded on demand. Opening a 10 GB file drops
  from minutes to milliseconds.
- **Parquet column-decode threading** + buffered-stream tuning (4 MiB
  window) for cold reads.
- **CSV / TSV block_size = 16 MiB** with `use_threads = true` for parallel
  parsing on multi-GB delimited files.
- `write_delimited` Parquet fast path: `--tsv -n N` now uses
  `read_first()` to fetch only the row groups needed for `N` rows.

### Changed
- **List, fixed-size list, and map rendering** now use Python-style brackets:
  `[v1, v2, ...]`, `(v1, v2, ...)`, `{key: value, ...}` — no more verbose
  `list<element: double>[...]` Arrow type prefix.
- **Smart truncation**: collections that don't fit in a column are rendered
  as `<open>first, …<close>` so the first element is always visible.
- **Float formatting**: `%.6g` (6 significant digits) for compact ~8-char
  output instead of `0.090418812` (11 chars).
- **Adaptive integer column widths** — TUI integer columns size to fit the
  rows currently visible, growing/shrinking on scroll.
- **Smarter initial column widths** — float columns floor at 8 chars, list/
  map columns at 14 chars (room for `[first, …]`), strings at 12 chars
  (11 chars + ellipsis on overflow).
- **Digit grouping in TUI status bar and row index column** — large row
  numbers display with `_` separators (e.g. `1_234_567`).
- TUI column-width keys changed from `<` / `>` to `,` / `.` (no Shift).
- Help-text header now reads `vv -- universal genomic file viewer`.

### Fixed
- **Crash on Parquet files with nested types** (struct/list/map). Parquet's
  `ReadRowGroups` takes leaf column indices, not Arrow field indices —
  the fix walks the schema manifest to expand them.
- **CSV/TSV with `#` comment lines** (e.g. CADD-format TSVs) no longer
  crash the reader.

## [1.3.x]

Patch releases preceding 1.4. See `git log` for details.

## [1.3.0] - 2026-04-30
### Added
- Fast partial read for non-interactive Parquet table view (`-n` previews
  no longer decode whole row groups).

## [1.2.0] - 2026-04-21
### Added
- AlmaLinux 8 Docker build for portable static binary.
- TUI polish: zebra rows, 256-color palette, rounded box glyphs, VCF INFO
  expansion.
- `--version` / `-V` flag.
- Lazy per-column loading in TUI for large Parquet files.
- Prettier, shorter error messages for bad input paths.
