# vvg — the desktop viewer

`vvg` is a Qt6 window over the same reader as `vv`: it opens every format vv
does ([gallery](formats.md)), one tab per file, sheet, table or component.

![vvg: an AnnData obs table with the Row tab of the Details panel](img/vvg/anndata.png)

## Start

```sh
vvg data.parquet                    # or any supported file; several → one tab each
vvg --tab obs cells.h5ad            # vv's view flags open the same view
vvg --filter 'signal > 10' --sort signal:desc peaks.parquet
vvg -r chr17:43044295-43125483 calls.vcf.gz
```

vvg takes vv's view flags — `--filter`, `--select`, `--sort`, `--tab`,
`-r` / `--region` (with `--coords`, `--slop`), `--tags`, `--pileup`,
`--gt-stats`, `--contigs`, `--samples`, `--matrix`, `--expand`, `--per-transcript`, `--slice`, `--types`, `--text` — and *Edit ▸ Copy as vv
Command* goes the other way.

![vvg: a Parquet file filtered and sorted](img/vvg/parquet.png)

## The window

- **Toolbar** — one row: *Open* (its ▾ lists the recent files), *Open
  Directory*, *Copy* and *Copy Row*, the *Filter* and *Find* boxes, then on the right
  *Details* (*Ctrl+B*, the Row / Column / File panel), *Export…* (*Ctrl+E*; its ▾ has
  *Copy as vv Command* and *Open Export Directory*) and **≡**, the menu (*F10*, or
  right-click the toolbar): open, recent files, close, *Edit ▸*, *View ▸*,
  *Help ▸*, quit. The classic File / Edit / View / Help menu bar holds the
  same and is off unless *View ▸ Menu Bar* is checked (always on with a
  native macOS menu bar). Below 1150 px the buttons drop their labels.
- **Format options** — under the tab bar, a strip with the options the
  current tab's file offers, and nothing else; a tab with none (a CSV, an
  AnnData `obs`) has no strip. Each file keeps its own options: a change
  re-opens that file's tabs only, in place, and the other files keep their
  filters, sorts and columns.

  | File / tab | Options |
  |---|---|
  | BAM / CRAM | Region, *Pileup* (mpileup rows), *Tags* (`NM,AS,RG` → typed columns), *Contigs* |
  | SAM / PAF | Region, *Tags* (SAM also *Contigs*) |
  | VCF / BCF | Region, *Samples* struct / long / text and *GT stats* (with samples), *Expand INFO*, the transcript annotation (`CSQ`, `ANN`, …) as columns or as a row per transcript, *Contigs* |
  | `.txt` and unknown extensions read as a table by their content | *As text* (the lines of the file) |
  | GFF / GTF | Region, *Expand attributes* |
  | PLINK 1 `.bed` | Region, *Samples* struct / long / text and *GT stats* |
  | BED, bedGraph, wiggle, bigWig / bigBed, FASTA, Cooler, GenBank, PSL, chain, interval lists, mpileup | Region |
  | Parquet with chromosome / start / end columns | Region |
  | HDF5 / AnnData / Loom / 10x / Zarr / R sparse matrix tabs | *Matrix* wide / long |
  | AnnData / MuData `obsm` tabs | *Plot* |
  | NumPy arrays of 3+ axes | *Slice* ◀ ▶ (exports, statistics and the copied command are of the slice shown) |

  *Region* takes `chr1:1000-2000` (several, comma-separated; *Enter* or *Go*;
  *Ctrl+L* focuses it), 0- or 1-based coordinates and ± slop. A BAM / CRAM /
  BCF / FASTA without the index a region needs shows the box disabled with the
  command that builds the index; a text file without a tabix index notes that a
  region reads the whole file. Options that do not combine are greyed out
  instead of failing (*Contigs* turns off the record options, *Pileup* turns
  off *Tags*); an option the file cannot take (a malformed region) leaves the
  tabs as they were and says why in the strip. The strip wraps onto more lines
  in a narrow window.
- **Several files** — with two files or more open, each file's tabs are
  underlined in a colour of their own, the first tab of a file of several
  tabs names it (*adata.h5ad ▸ summary*, then *X*, *obs*, …), the strip starts
  with the file's name and colour, and the window title is the current tab's
  file. A tab's tooltip is its file's path. Right-click a tab for *Close File*
  (*Ctrl+Shift+W*), *Close Other Files* and *Copy Path*.
- **Session** — vvg started without files reopens the last window's files
  with their format options, and each tab's filter, sort, hidden and
  reordered columns and cursor; files no longer there are named in the
  status bar (*View ▸ Restore Session at Start* turns it off). *File ▸
  Reopen Closed Tab* (*Ctrl+Shift+T*, also in a tab's right-click menu)
  brings back the last closed tabs, one at a time, at their place and with
  their view.
- **Reload** — when an open file changes on disk, its strip says so with
  *Reload* and *Ignore*; *View ▸ Reload* (*F5*) reads it again at any time.
  The tabs keep their filter, sort, hidden and reordered columns and cursor.
  Changes are noticed by a file watcher and, for files on network storage
  (where it sees no changes made elsewhere), whenever the window is
  activated.
- **Large files** — a file read front to back (BAM / CRAM / SAM, FASTA /
  FASTQ, text and delimited files, …) is read as the table scrolls down, and
  every row read stays in memory, so scrolling back is instant. At 1 GiB of
  decoded rows vvg stops reading: the strip under the tab bar says how many
  rows are loaded, and *Load More* (*View ▸ Load More Rows*) reads another
  1 GiB. To see a place deep in an indexed BAM, CRAM or VCF, give a region
  instead: a BAM, CRAM or BCF without an index offers *Build Index* by the
  Region box (it reads the whole file once, as `samtools index` does, and
  writes the index beside it, or into vvg's cache when the directory is
  read-only; later opens find it there). A CRAM whose recorded reference
  FASTA is missing asks for it (*Reference Needed* ▸ Open); vvg remembers
  each FASTA chosen and, for a later CRAM, picks one whose contig names and
  lengths match by itself (the `reference =` lines of vv's config file count
  too). *Reference* in the strip under the tab bar shows it, *Choose…*
  changes it, × goes back to the recorded one. A FASTA without a `.fai` is
  indexed, beside it or, in a read-only folder, beside a link to it in vvg's
  cache. Parquet, Arrow, HDF5 and other
  formats that read any part of the file on demand have no such limit. A sort, filter or find reads every row,
  and on such a file keeps them in memory: above 10 million rows, or, while
  the rows are not counted yet, on a file over 1 GiB or a remote one, vvg
  asks before it starts (*Continue*, *Cancel*, *Change Limits…*). Canceling
  it lets go of the rows it had read. A restored session, Reload or Reopen
  Closed Tab does not sort or filter such a file again unasked. *Edit ▸
  Settings…* (Memory) sets the three numbers; the KDE part and Dolphin's Table
  page use the same ones and do not sort or filter above them.
- **Column types** — each header shows the column's type under its name, in
  a smaller, dimmer italic; *View ▸ Column Types* turns the line off.
- **Keys for tabs and columns** — *Ctrl+Tab* / *Ctrl+Shift+Tab* (or
  *Ctrl+PgDown* / *Ctrl+PgUp*) show the next / previous tab, *Alt+1* …
  *Alt+8* a tab by its number and *Alt+9* the last one. *View ▸ Cursor
  Column* holds what a header's right-click menu does, for the column the
  cursor is in: *Sort Ascending* / *Descending* (*Alt+Up* / *Alt+Down*; with
  *Shift*, as a further sort key), *Hide Column* (*Ctrl+H*), *Freeze Columns
  up to Here* (*Ctrl+P*; again on the last frozen column unfreezes), *Fit
  Column Width* (*Ctrl+Shift+A*: as wide as its widest cell read so far) and
  *Column Statistics* (*Ctrl+I*). *View ▸ Go to Column…* (*Ctrl+Shift+G*)
  takes a name or part of one and shows the column if it was hidden; *Show
  All Columns* and *Reset Column Widths* undo hiding and resizing. *Shift+F3*
  (or *Shift+Enter* in the Find box) is the previous match, *Esc* in a box
  gives the keys back to the table, *F11* is full screen and *Ctrl+R* reloads
  like *F5*.
- **Zoom** — *Ctrl++* (or *Ctrl+=*) and *Ctrl+-* make the text of the
  tables, their headers, the JSON tree and the Details panel larger or
  smaller, in a browser's steps from 50% to 300%; *Ctrl+0* is the desktop's
  size again, and *Ctrl*+wheel over a table zooms too (*View ▸ Zoom In* /
  *Zoom Out* / *Actual Size*). Rows and column widths follow the text;
  menus, the toolbar and the tab bar keep the desktop's font. The level
  applies to every tab and is kept for the next start.
- **Settings** — *Edit ▸ Settings…* (*Ctrl+,*) has vvg's preferences on one
  page; a change applies as it is made, and *Restore Defaults* (*Defaults*
  on KDE) undoes them all. *Appearance*: the font of the data views (the desktop's, its
  fixed-width one, or any family), the zoom level, the row spacing (compact,
  normal, roomy), the shading of every other row, the column types line, the
  menu bar and smooth scrolling. *Cells*: whole numbers as `1_000_000`,
  `1,000,000` or `1000000` (copy, export, filters and Find always use the
  digits alone), and the widest a column is made when its tab opens (50
  characters; *View ▸ Reset Column Widths* applies a new value to an open
  tab). *Files*: restoring the session at start, and reading a file again by
  itself when it changes on disk instead of offering *Reload*. *Memory*: the
  three limits above. The values are kept in vvg's settings file
  (`~/.config/vv/vvg.conf` on Linux).
- **Help** — *Field Reference* (*F1*): how to use vvg, the syntax of the
  Filter, Find and Region boxes, the column types, and what the columns and
  keys of AnnData, VCF (with GATK, dbSNP, ClinVar, gnomAD, VEP / SnpEff
  keys), BED-family, SAM / BAM, Cooler and FASTQ files mean, with a section
  list and a search box; a column header's right-click menu opens it at that
  column when it has an entry (*QUAL*, *FLAG*, *obsp*, …). *Keyboard
  Shortcuts* (*Ctrl+/*): every command with its keys and menu, filterable.
  *Find Action* (*Ctrl+Shift+P*): type part of a command's name, key or menu
  and press Enter to run it.
- The window's size and its docks are restored at the next start.

## What it does

- **Tabs** — files, workbook sheets, SQLite and DuckDB tables and views, HDF5 /
  Zarr / AnnData components, Cooler resolutions, GenBank sections, POD5 tables,
  FCS events and parameters, UCSC chains and their blocks, Picard metrics and
  histograms, R objects and NumPy arrays each get a tab. Open with *File ▸ Open* (its type
  list has every format vv reads, by family: alignments, variants, HDF5, …),
  *Open Directory* (a directory of parts as one dataset), *Open URL*
  (*Ctrl+Shift+O*: https, s3, gs, ftp — when vvg's htslib has libcurl;
  prefilled from the clipboard), drag-and-drop (files or URLs) or the
  recent-files list. A tab reads its file only when first shown, and reads
  in the background: it says *Loading…* until its columns are known, and a
  block of rows not read yet shows `…` until it arrives, so the window stays
  responsive on slow or network storage. A table of more than 256 columns
  (an expression matrix of every gene) reads only the columns on screen
  and a screen's width on either side; scrolling to others reads them, and
  the Row dock lists those columns with a line for the rest. A long cell (a
  vector of thousands of numbers, a long text) shows its first 512 bytes
  in the table and the Row dock, a list ending `, …)` or `, …]`, and its
  first 4,096 in the tooltip; *Ctrl+C*, filters, *Find* and exports use the
  whole value. Bases and qualities, and an AnnData summary tab, are shown
  whole.
- **Sort, filter, find** — click a header to sort (by type, not text) and
  put the cursor in that column; a second click sorts descending, a third
  restores the file's order (also *Clear Sort* in the header's right-click
  menu and *View ▸*). *Shift*+click adds a column as a further key, ordering
  the ties of the keys before it (again: descending, then removed; also
  *Then Sort Ascending / Descending* in the header menu); each key shows its
  rank and direction in the header (▲1, ▼2), and *Copy as vv Command* and
  *Export* repeat `--sort` per key. The Filter box (*Ctrl+Shift+F*) uses vv's `--filter`
  grammar (`score > 5 and chrom == "chr1"`); the Find box (*Ctrl+F*) takes a
  regex. On a matrix tab Find matches gene names first (moving to that
  column) and row labels when no gene matches; the numbers are not searched. All three run off the UI thread with a progress bar and *Cancel*, so
  multi-GB files stay responsive. The Filter box's clock lists the filters
  applied before to files of the same kind (alignments, variants, HDF5, …),
  the saved ones (*Save Current Filter…*, *Manage Saved Filters…*), and
  completes them as you type. Right-click a cell for *Filter to “value”*,
  *Exclude “value”* (with several cells of one column selected: `in (…)` /
  `not in (…)`; an empty cell: `is null`), added to the current filter, and
  *Column Statistics*.
- **Genome Goggles** — with gg, the genome browser, installed (on `PATH` or
  beside vvg), a cell's right-click menu offers *Open in Genome Goggles at
  chr1:…*: gg starts with the file as a track, at that row's position (BED,
  VCF, BAM / CRAM / SAM, GFF / GTF, bigBed / bigWig, LociSSD, Parquet with
  position columns; 1-based formats converted; a short feature centred in
  100 bp). A tab's right-click menu opens the file at its Region, and a FASTA
  or 2bit file becomes gg's genome.
- **Sequences** — the sequence of a BAM / CRAM / SAM read, a FASTA or FASTQ
  record and a VCF's REF / ALT show in a fixed-width font with each base in
  its colour (A green, C blue, G orange, T red, N grey); a quality string
  (SAM `QUAL`, FASTQ `qual`) shows each character on a red-to-green
  background by its Phred score. A multiple alignment (Stockholm, Clustal,
  PHYLIP, NEXUS, MSF, A3M, aligned FASTA, UCSC MAF) colours its aligned
  sequences the same way, a protein one by residue class (hydrophobic blue,
  K / R red, D / E magenta, N / Q / S / T green, G orange, P yellow, C pink,
  H / Y cyan), gaps grey and its annotation rows (`#=GC SS_cons`, Clustal's
  conservation line) plain; the column's header shows a ruler of positions
  (1, 10, 20, …) instead of its type, and it opens up to 120 characters
  wide. *Plain Bases* / *Plain Residues* / *Plain Qualities* in the header's
  menu turns it off for the column.
- **Frozen columns** — right-click a header for *Freeze Columns up to
  Here*: the visible columns up to that one stay at the left edge while the
  rest scrolls (row names, an index, chromosome and position); *Unfreeze
  Columns* undoes it. Frozen columns are kept by Reload and the session.
- **Copy and export a selection** — *Ctrl+C* copies the selected cells as
  tab-separated text, *Ctrl+Shift+C* whole rows; *Edit ▸ Copy As* adds a
  header row, as TSV, CSV (RFC 4180 quoting) or a Markdown table. Columns come
  in on-screen order, hidden ones left out. *Export Selection As…* (File, the
  *Export* button's ▾, or a cell's right-click menu) writes the selected rows
  — and columns, when the selection does not span all — to Parquet, Arrow,
  TSV, CSV or JSON, typed, in the view's order. A Parquet or Arrow export
  (of the view or of a selection) carries the `vv.*` keys the CLI's
  `--parquet` writes — source, filter, sort, shown columns — and
  `vv.selection: N rows` for a selection.
- **JSON tree** — a JSON document (`.json`, `.geojson`, `.ipynb`, `.har`, also
  compressed) opens as a tree: keys, values and types, children loaded as you
  expand, the jq path and validation in the status bar, the value in the detail
  dock. The Find bar searches keys and values (regex or plain text,
  case-insensitive), highlights matching rows and opens the tree to the next
  hit (F3 / Enter again for the next). Right-click → *Open … as Table* shows the array of objects at or above
  the row as a table tab; *Copy Value* / *Copy Path*. JSON Lines, or vv's table
  flags (`--filter`, `--select`, …), open as a table directly.
- **Expand** (on by default) — VCF `INFO` and GFF / GTF `attributes` are split
  into one column per key, sortable and filterable.
- **Samples / Matrix** — the layouts of VCF / BCF sample columns (struct,
  long: one row per record × sample, text) and of HDF5 / AnnData matrix tabs
  (wide, long: one row per stored value, the whole matrix), as vv's
  `--samples` / `--matrix`. A long matrix of more rows than the window can
  scroll (about 70–90 million, by row height) shows the first ones and says
  so; filter and export see them all.
- **Embedding plot** — an AnnData or MuData `obsm` tab (UMAP, t-SNE, PCA, …)
  has a *Plot* button in the strip (also *View ▸ Plot Embedding*): the cells as
  points in a tab of their own. *Axes* chooses two of the tab's columns.
  *Colour* takes a column of `obs`: text, booleans and whole numbers with few
  values give a colour per group, with a legend of names and cell counts and
  the names on the plot; other numbers a scale. *or gene* takes a gene by its
  identifier or, where `var` has one (`feature_name`, `gene_symbols`, …), its
  symbol, and reads its values from `X` (or `raw.X` without one). In a sparse
  matrix that reads the whole matrix once (100,000 cells: 3 s), in the
  background with *Cancel*. The scale ends at the 99.5th percentile (≥), and
  cells of high values are drawn on top. The wheel zooms, dragging moves,
  *Fit* shows every cell. Hovering names the cell; a click shows its `obs` row
  in the Details panel and moves the cursor there, a double click opens the
  `obs` tab at it. Click a group in the legend to show it alone in colour. The
  plot keeps its choices over a reload and in the session.
- **Details** (*Ctrl+B*) — the right panel's *Row* tab lists every field of the
  current row; its *Column* tab summarises the cursor's column, and its
  *File* tab says how the file is stored (both below).
  *View ▸ Columns* shows / hides columns; go to row (*Ctrl+G*,
  the number in the row header); *Ctrl+C* copies the selection as TSV. *View ▸ Smooth Scrolling* (on by default) scrolls by
  pixels; off, by whole rows and columns.
- **Selection summary** — select two or more cells and the status bar shows
  `Σ 13200.3 · mean 1100.025 · min 0 · max 3200 · 12 numbers` over the
  numeric cells among them (text, dates and hidden columns are skipped; up to
  1,000,000 cells). The numbers are plain, without digit grouping, and the
  text can be selected and copied.
- **Column tab** (*Details ▸ Column*) — the cursor column, tinted in the
  table, by name and position (*Column 7 of 120*); click the name, or
  *→ show in table* when the column is scrolled out of view, to bring it
  back into view. Its count, nulls,
  sum, mean, standard deviation, min, 25% / median / 75%, max and distinct
  count; for a numeric column a histogram of 32 equal-width bins from min
  to max (hover a bar for its interval and count); and its values with
  their counts and shares (the 50 most frequent;
  up to 10,000 distinct values are counted). Over the rows the filter keeps,
  and over the whole tab even where the table shows a preview: an AnnData
  `obs` of 300,000 cells is summarised in full, a matrix tab is labelled as
  the preview it is. It is computed in the background on a second copy of
  the tab, so the table stays usable while a large file is read (*Cancel*
  stops it); one pass covers every column, so moving the cursor afterwards
  is instant. A table of more than 10,000,000 rows (or, while a text
  file's rows are not yet counted, a file over 1 GiB, or a remote file) is
  summarised only on request, one column at a time: the tab shows the row
  count and *Compute Column Statistics*, which reads the cursor column
  alone. A tab read from a pipe is summarised on request (*Compute*).
  The values are plain numbers in ordinary cells: *Ctrl+C* copies the
  selected ones as TSV; right-click for *Copy All as TSV* and *Copy as vv
  Command* (`vv … --describe --select col`). Double-click a value to filter
  the table to it.
- **File tab** (*Details ▸ File*) — how the file is stored, as `vv --info`
  prints it, read from the file system and the footer or header only:
  - *File*: size, compression, index files beside it, rows, columns, the writer;
  - *Parquet*: row groups, sizes, codecs, page index, bloom filters, sort order;
  - *Columns*: one line per column (`string · dictionary · zstd · 1.2 MiB`); its rows give the physical and logical type, the encoding over the row groups (a dictionary, or one that falls back to PLAIN), codec, sizes, nulls and min / max;
  - *Metadata*: the key-value pairs the writer stored.

  *Ctrl+C* copies the selected rows; *Copy All* (right-click) copies the text `vv --info` prints. The Column tab shows the cursor column's *Storage* block, and a header's tooltip adds its storage line.
- **Copy as vv command** (*Ctrl+Alt+C*, or *Export… ▾*) — the `vv` command
  line that reproduces the tab: file, `--tab`, the file's format options,
  `--filter`, `--sort`, `--select`.
- **Export view** (*Ctrl+E*) — the tab's rows after filter / sort / column
  choice, to Parquet, Arrow, TSV, CSV, JSON or NDJSON, written by vv's own
  writers (every row, not only the visible ones), in the background with
  *Cancel*.

An AnnData / HDF5 / Zarr / Loom / Cell Ranger tab pages through every row and
column of a frame, a 1-D or 2-D array, or a matrix.

![vvg: the UMAP of an AnnData file coloured by cell type](img/vvg/embedding.png)

![vvg: the Column tab summarising an AnnData obs column](img/vvg/column-stats.png)

![vvg: Details ▸ File for a Parquet file](img/vvg/file-details.png)

![vvg: a VCF with INFO expanded](img/vvg/vcf.png)

![vvg: an SQLite database, one tab per table](img/vvg/sqlite.png)

![vvg: a JSON document as a tree](img/vvg/json-tree.png)

![vvg: a Stockholm protein family, residues coloured by class](img/vvg/msa.png)

## KDE Plasma

The `vv-gui` package also integrates with Dolphin:

- double-click / *Open With* opens files in vvg;
- **thumbnails** — a snapshot of the first rows in the icon view;
- **Information Panel** — row and column counts, schema, codec, writer; for
  BAM / SAM / VCF / BCF the reference count, assembly, sort order, read groups
  and samples;
- **Properties ▸ Format** — how the file is stored, the tree of
  Details ▸ File (above) and `vv --info`: compression, index files,
  Parquet row groups and each column's encoding and codec, a VCF / BAM
  header, AnnData storage. *Ctrl+C* copies the selected rows, the context
  menu's *Copy All* the `--info` text;
- **Properties ▸ Table** — the file as tables (every tab, a header click
  sorts). Both pages read the file when first selected;
- **Actions ▸ Convert with vv** — the right-click menu converts the
  selected files to Parquet, CSV or TSV, each written beside its input as
  `<name>.parquet` (`reads.vcf.gz` → `reads.parquet`; a taken name gets
  `-1`, `-2`). A file with several tabs converts its first. A file vv cannot
  read whole is reported and leaves nothing behind. The same script is the
  `vv-convert` command: `vv-convert parquet *.vcf.gz`;
- **in Konqueror and Ark** — a KPart shows the file as tables, with a
  Filter box, where the host embeds a viewer (Konqueror: *Settings ▸
  Configure ▸ File Types* or `embed-application` for `application/*`; Ark: a
  file inside an archive);
- MIME types for the genomic formats, so `.vcf` is not taken for a vCard,
  `.bam` for an archive nor `.gb` for a Game Boy ROM; also Cooler, Zarr zip,
  wiggle, BLAST tabular, GenBank / EMBL, multiple sequence alignments
  (Stockholm, Clustal, PHYLIP, NEXUS, MSF, A2M / A3M, aligned FASTA), PSL,
  chain, interval lists, FCS, POD5, DuckDB and R data.

![Dolphin thumbnails: Parquet, VCF, AnnData, BAM](img/vvg/kde-thumbnails.png)

![Dolphin Properties ▸ Format of a Parquet file](img/vvg/kde-properties.png)

CRAM and FASTA get no thumbnail or panel entry: a CRAM may fetch its reference
over the network, and a FASTA's first record can be a whole chromosome. Nor do
DuckDB files (opening one takes a lock that would block a writer while it is
indexed) or compressed GenBank / EMBL. Formats read whole at open get a
thumbnail only up to a size limit: xlsx 16 MB, ods 8 MB, npz 256 MB, R data
32 MB, GenBank / EMBL 96 MB, alignments 64 MB.

## GNOME, Xfce, Cinnamon, MATE

`vv-gui` also installs a freedesktop thumbnailer (`vv-thumbnailer`,
registered in `/usr/share/thumbnailers/vv.thumbnailer`). Nautilus, Nemo,
Caja and Thunar (through tumbler) show the same table thumbnails as
Dolphin, for the same file types and within the same size limits. It needs
no KDE libraries. A file manager keeps thumbnails it made before; to
redo them, remove `~/.cache/thumbnails` (and, for a file that had none,
`~/.cache/thumbnails/fail`).

## Install

Packages: `vv-gui` for Debian / Ubuntu, Fedora and Arch, the macOS tarball,
and the Windows installer (`vv-<ver>-windows-x86_64.msi`, which puts *vv
Viewer* in the Start menu) —
[INSTALL.md](../INSTALL.md#prebuilt-binaries). From source:
`cmake -DVV_BUILD_GUI=ON` ([details](../INSTALL.md#optional-qt6-gui--dvv_build_guion));
vvg needs Qt6, and the KF6 `kio`, `kcoreaddons`, `kfilemetadata` and `parts`
modules add the Dolphin plugins and the KPart when present.
