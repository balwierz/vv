// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Command line: the format registry, --formats, --help and parse_args().

#include "internal.hpp"

// ── Format registry ──────────────────────────────────────────────────────────
// format_table() (src/core/formats.cpp) is the one list of what vv reads.

// Defined with the other JSON helpers further down.

// `--formats` / `--formats --json`: print the registry. The JSON form is what
// the CI drift check and the completion generator consume.
void print_formats(bool as_json) {
    if (as_json) {
        std::printf("[");
        const auto& formats = format_table();
        for (size_t i = 0; i < formats.size(); ++i) {
            const FormatInfo& f = formats[i];
            if (i) std::printf(", ");
            std::printf("{\"name\": ");
            json_emit_string(f.name);
            std::printf(", \"family\": ");
            json_emit_string(f.family);
            std::printf(", \"reader\": ");
            json_emit_string(f.reader);
            std::printf(", \"extensions\": [");
            auto exts = format_extensions(f);
            for (size_t k = 0; k < exts.size(); ++k) {
                if (k) std::printf(", ");
                json_emit_string(exts[k]);
            }
            std::printf("], \"gz\": %s", f.gz ? "true" : "false");
            std::printf(", \"region\": %s", f.region ? "true" : "false");
            std::printf(", \"tabs\": %s", f.tabs ? "true" : "false");
            std::printf(", \"streaming\": %s", f.streaming ? "true" : "false");
            std::printf(", \"magic\": %s", f.magic ? "true" : "false");
            if (*f.region_note) {
                std::printf(", \"region_note\": ");
                json_emit_string(f.region_note);
            }
            std::printf("}");
        }
        std::printf("]\n");
        return;
    }
    size_t w = 4;
    for (const auto& f : format_table()) w = std::max(w, std::strlen(f.name));
    std::printf("%-*s  %-8s %-6s %-4s %-9s %s\n",
                (int)w, "Format", "gz", "region", "tabs", "streaming", "extensions");
    for (const auto& f : format_table()) {
        std::printf("%-*s  %-8s %-6s %-4s %-9s %s\n",
                    (int)w, f.name,
                    f.gz     ? "yes" : "-",
                    f.region ? "yes" : "-",
                    f.tabs   ? "yes" : "-",
                    f.streaming ? "stream" : "random",
                    f.exts);
    }
    std::printf(
        "\ngz: reads compressed input — gzip / bgzip, zstandard, bzip2 and xz\n"
        "(.gz .bgz .zst .bz2 .xz), detected by content. On compressed text, range\n"
        "queries (-r) need bgzip and an index (tabix; .fai + .gzi for FASTA).\n"
        "\nremote: URL schemes this build reads: %s\n"
        "(through htslib; HDF5, SQLite, DuckDB, spreadsheets, NumPy, .zarr.zip,\n"
        "bigWig / bigBed and 2bit files are copied to a temporary file first)\n",
        remote_schemes().c_str());
}

static void print_usage(const char* prog) {
    std::fprintf(stderr,
        "vv -- universal genomic file viewer\n"
        "\nUsage: %s [options] <file>\n"
        "\nSupported formats:\n"
        "  .parquet\n"
        "  .arrow  .feather          Arrow IPC / Feather (v1 and v2)\n"
        "  .arrows                   Arrow IPC stream (streamed; also on stdin / a pipe)\n"
        "  .lociss                     LociSSD sorted-interval — v3 Parquet (manifest\n"
        "                              in KV) or v4 \"colblock\" binary; dispatched by magic\n"
        "  .bam  .cram                  binary/compressed sequence alignments (htslib)\n"
        "  .sam  .sam.gz               text sequence alignments\n"
        "  .vcf  .vcf.gz               variant calls\n"
        "  .gff  .gff3  .gtf           genome annotations\n"
        "  .bed  .tsv  .csv            intervals, delimited tables\n"
        "  .pileup  .mpileup  .pile        samtools mpileup output (single- or multi-sample)\n"
        "  .narrowPeak  .broadPeak  .gappedPeak  .bedGraph  .bg  .tagAlign\n"
        "                              ENCODE peak / signal formats (BED+typed cols)\n"
        "  .bb  .bigBed                UCSC bigBed (libBigWig; autoSql columns)\n"
        "  .bw  .bigWig                UCSC bigWig (libBigWig)\n"
        "  .wig                        UCSC wiggle (fixedStep / variableStep → intervals)\n"
        "  .2bit                       UCSC 2bit (sequence index: name/length/blocks)\n"
        "  .sqlite  .sqlite3  .db      SQLite database (each table or view → one tab)\n"
        "  .duckdb  .ddb               DuckDB database, read-only (each table / view → one\n"
        "                              tab; a .db with DuckDB's header too; needs libduckdb)\n"
        "  .xlsx  .xlsm                Excel spreadsheet (each sheet → one TUI tab)\n"
        "  .ods  .fods                 OpenDocument spreadsheet, zipped or flat\n"
        "                              XML (each sheet → one TUI tab)\n"
        "  .h5ad                       AnnData (single-cell) — obs / var / X / obsm tabs\n"
        "  .h5  .hdf5  .loom           generic HDF5 — hierarchy tab + per-dataset tabs\n"
        "  .h5mu                       MuData — joint obs / var + each modality's AnnData tabs\n"
        "  .h5seurat  .fast5  .nc  .nc4  HDF5-based: h5Seurat, Nanopore FAST5, NetCDF-4\n"
        "  .zarr  .zarr.zip            Zarr store (directory or zip): AnnData / MuData as\n"
        "                              their .h5ad / .h5mu; others as hierarchy + arrays\n"
        "  .cool  .mcool  .scool       Cooler Hi-C matrix — summary / chroms / pixels\n"
        "                              (joined to bins, balanced) / bins; -r region;\n"
        "                              .scool: a cells tab, pixels of every cell\n"
        "  .pod5                       Oxford Nanopore POD5 — reads / signal (decoded\n"
        "                              VBZ samples) / run_info tabs\n"
        "  .npz                        NumPy archive — summary tab + per-array tabs (3-D+ scrubs via [/])\n"
        "  .npy                        NumPy single array\n"
        "  .rds  .RData  .rda          R data: data frames / vectors / matrices as tables;\n"
        "                              lists and S4 objects (Seurat, SingleCellExperiment,\n"
        "                              sparse Matrix) as a structure tab + a tab per table\n"
        "  .orc                        Apache ORC (columnar; one stripe → one chunk)\n"
        "  .md  .markdown  .mdown  .mkd\n"
        "                              CommonMark + GFM markdown (renders as ANSI;\n"
        "                              GFM tables routed through the table renderer)\n"
        "  .fa  .fasta  .fna  .faa  .ffn  .frn\n"
        "                              sequences (FASTA)\n"
        "  .fq  .fastq                 sequencing reads (FASTQ)\n"
        "  .gb  .gbk  .gbff  .genbank  .embl\n"
        "                              GenBank / EMBL flat files — features (qualifiers\n"
        "                              as columns) / records / sequences tabs\n"
        "  .sto  .stk  .stockholm  .aln  .clustal  .clw  .clustalw  .phy  .phylip\n"
        "  .nex  .nxs  .nexus  .msf  .a2m  .a3m  .afa  .afasta\n"
        "                              multiple sequence alignments (Stockholm,\n"
        "                              Clustal, PHYLIP, NEXUS, MSF, A2M / A3M, aligned\n"
        "                              FASTA; also a .fa whose records are aligned):\n"
        "                              a row per sequence, its gaps and identity\n"
        "  .bcf                        binary VCF (htslib)\n"
        "  .paf  .paf.gz               minimap2 pairwise alignments\n"
        "  .interval_list              Picard interval list (1-based, both ends included)\n"
        "  .psl  .pslx                 BLAT / UCSC alignments\n"
        "  .chain                      UCSC chains (liftOver): tabs chains and blocks\n"
        "  (any name)                  Picard / GATK metrics, by their first line: tabs\n"
        "                              metrics and histogram\n"
        "  .mtx  .mtx.gz               MatrixMarket sparse matrix (row, col, value; 0-based)\n"
        "  .bedpe  .pairs  .gct  .maf  BEDPE, 4DN pairs, GenePattern GCT, mutation MAF\n"
        "                              (TSV with their own headers); a .maf that\n"
        "                              starts with ##maf is a UCSC multiple alignment:\n"
        "                              a row per \"s\" line (block, score, src, start,\n"
        "                              size, strand, srcSize, text)\n"
        "  .m8  .blast6  .outfmt6      BLAST / DIAMOND tabular output (-outfmt 6;\n"
        "                              the 12 standard columns named)\n"
        "  .bed  (PLINK 1)             genotypes, with the .bim and .fam beside it, as a\n"
        "                              VCF: a GT per sample\n"
        "  .bim  .fam  .pvar  .psam    PLINK variant / sample tables (a PLINK 2 .pgen is\n"
        "                              refused, with the plink2 command that converts it)\n"
        "  .fcs                        flow cytometry (FCS 2.0 - 3.2): tabs events,\n"
        "                              parameters, keywords\n"
        "  .json  .ndjson  .jsonl      JSON documents (also on stdin;\n"
        "  .geojson  .ipynb  .har      GeoJSON, Jupyter notebooks, HTTP archives):\n"
        "                              a folding tree viewer on a terminal, printed\n"
        "                              re-indented on a pipe; a table of records with\n"
        "                              any table flag (see JSON below)\n"
        "  .txt  .text  .log           plain text (viewed like less -SN,\n"
        "                              not tabulated). The fallback for any file\n"
        "                              no other format claims. A .txt or an unknown\n"
        "                              extension with tab-separated columns opens as\n"
        "                              a table (--text: as text)\n"
        "  Text formats may be compressed: .gz / .bgz, .zst, .bz2, .xz (by content).\n"
        "  -                           read from stdin (decompressed as above). Text\n"
        "                              streams in; a binary format (Parquet, Arrow,\n"
        "                              BAM, …) is copied to a temporary file first.\n"
        "                              Process substitution works the same:\n"
        "                              vv <(zcat x.parquet.gz)\n"
        "  DIR/                        a directory: concatenate the data files under\n"
        "                              it (Parquet/Arrow/ORC/CSV/TSV/JSON). Hive\n"
        "                              key=value/ path parts become columns (a Zarr\n"
        "                              store or a 10x matrix directory is read as one)\n"
        "  (`vv --formats` prints this table with capability columns;\n"
        "   add --json for the machine-readable form)\n"
        "  (unknown extensions: identified by magic bytes, else sniffed as text;\n"
        "   binary files are refused — vv has no hex view)\n"
        "\nInteractive viewer (default when stdout is a terminal):\n"
        "  -i / --interactive  open the ncurses row browser; --filter, --select and\n"
        "                      --sort set its opening view (& / Esc / u change it)\n"
        "  --table / -t        force plain table output (also --no-interactive)\n"        "  --text              read the file as plain text whatever its extension\n"
        "  -d, --in-delimiter <sep>\n"
        "                      read the input with this field separator, overriding\n"
        "                      the extension (a single char or: tab, space, comma,\n"
        "                      semicolon, pipe). E.g. -d space for R write.table().\n"
        "  --header <mode>     is the CSV/TSV first row a header? auto (default,\n"
        "                      detects it from the data), on (force), off (no header;\n"
        "                      columns are auto-named f0, f1, …)\n"
        "  Keys: arrows/hjkl move the cell cursor, PgUp/PgDn, g/G, /:search,\n"
        "        S:column-stats, F:value counts (Enter filters to one),\n"
        "        s:sort by current column (u clears),\n"
        "        &:live filter, c:show/hide columns, y:copy cell (OSC52),\n"
        "        w:wrap long cells onto more lines,\n"
        "        T:pick a theme (saved to ~/.config/vv/config),\n"
        "        ::command line (:<N> jump, :q quit, :theme NAME),\n"
        "        Tab / Shift-Tab: switch files (with multiple positionals),\n"
        "        H/F1: in-app help, q quit\n"
        "\nJSON documents (.json / .ndjson / .jsonl, or JSON on stdin):\n"
        "  On a terminal a JSON file opens in a folding tree viewer; on a pipe\n"
        "  it prints re-indented, two spaces, scalars as written (like jq .).\n"
        "  A table flag (--tsv, --parquet, --filter, -n, --table, ...) reads it\n"
        "  as a table of records instead.\n"
        "  --tree              the tree viewer (also a JSON file of any extension)\n"
        "  --pretty            print the document re-indented (also on a terminal)\n"
        "  --json-paths        print one `path = value` line per leaf, with jq\n"
        "                      paths: .a.b[0] = 1, .[\"a b\"] = \"x\" (NDJSON: .[i])\n"
        "  --no-tree           read JSON as a table of records (config file:\n"
        "                      json_view = table makes that the default)\n"
        "  Tree keys: j/k move, h/l collapse/expand (h: to the parent), Space\n"
        "        toggle, J/K next/previous sibling, e/E c/C expand/collapse (the\n"
        "        node / everything inside), 1-9 0 fold to depth N, /:search,\n"
        "        y/p/Y copy the value / jq path / key, Enter: full value,\n"
        "        t: table view (t comes back), H: help, q quit\n"
        "\nTable options:\n"
        "  -n <rows>           rows to display  (default: 10, 0 = all)\n"
        "  --tail <N>          show the last N rows instead of the first N\n"
        "  --sort <col>[:desc]  order rows by a column before output (asc\n"
        "                      default; numeric columns sort numerically,\n"
        "                      others by text; nulls last). Repeat for more\n"
        "                      keys: --sort chrom --sort score:desc orders\n"
        "                      each chrom's rows by score. Loads the file\n"
        "                      into memory.\n"
        "  -w <width>          max cell width   (default: 32; an AnnData / Loom\n"
        "                      summary tab shows its cells whole unless -w is given)\n"
        "  -c <cols>           max columns to show (default: all)\n"
        "  --select <terms>    project columns. Comma-separated; output follows\n"
        "                      the given order, so it also reorders. Terms:\n"
        "                        Chr        an exact column name (always wins)\n"
        "                        chr*       a glob (* and ?)\n"
        "                        2-4, 5-    a 1-based inclusive index range\n"
        "                        @numeric   a type class: @numeric @string\n"
        "                                   @list @bool @temporal\n"
        "                        !TERM      exclude everything TERM matches\n"
        "                      e.g. --select 'chr*,!*_pct'  (quote it — the\n"
        "                      shell would otherwise expand * itself)\n"
        "  --filter <expr>     keep rows matching: <col> <op> <value>, joined by\n"
        "                      AND / OR, with NOT and ( ). Repeat --filter for\n"
        "                      several that must all hold. Operators:\n"
        "                        == != < <= > >=   compare with a value or another\n"
        "                                          column (end > start)\n"
        "                        ~  !~             regex (ECMAScript), unanchored\n"
        "                        contains startswith endswith\n"
        "                        in (a, b, c)      set membership; `not in` too\n"
        "                        in @ids.txt       members from a file, one per\n"
        "                                          line (first tab field; compressed too)\n"
        "                        is null / is not null\n"
        "                        has / lacks F,G   bits of an integer column:\n"
        "                                          all set / none set. SAM FLAG\n"
        "                                          names (UNMAP, SECONDARY, DUP,\n"
        "                                          PAIRED, READ1, …) or numbers\n"
        "                      a date / timestamp column takes a date:\n"
        "                        day > \"2024-01-01\", ts < \"2024-06-15 12:30Z\"\n"
        "                      a boolean column takes true / false; a float32\n"
        "                      column compares at float32 precision\n"
        "                      a list column matches when any of its values does\n"
        "                      a column name with spaces or symbols goes in\n"
        "                      backticks: `Sample ID` == \"S1\"  (`` for a `)\n"
        "                      e.g. --filter 'Score > 0.5'\n"
        "                           --filter 'FILTER is null OR Gene ~ \"^BRCA\"'\n"
        "                           --filter 'FLAG lacks UNMAP,SECONDARY,DUP'\n"
        "  --schema            print schema + file metadata and exit\n"
        "                      (with --json: machine-readable; `rows` is null\n"
        "                      when the file has not been fully scanned)\n"
        "  --compute <name=expr>  add a column computed from each row; repeat\n"
        "                      for more (a later one may use an earlier one).\n"
        "                      + - * / ( ), numbers, columns (`any name` in\n"
        "                      backticks), len(col) (text / list length),\n"
        "                      abs log10 log2 round(x[,digits]) min max.\n"
        "                      int64 when every operand is an integer and no\n"
        "                      / or log is used, else float64; a null operand,\n"
        "                      a division by zero or log of x <= 0 gives null\n"
        "                      e.g. --compute 'len=end-start' --sort len:desc\n"
        "                           --compute 'gc=round(GC/len(seq), 3)'\n"
        "  --on-bad-row <how>  a text row with the wrong number of fields:\n"
        "                      stop (default: an error naming its line), skip\n"
        "                      it, or null (pad a short row with empty fields,\n"
        "                      cut a long one); the viewer skips by default.\n"
        "                      A value a column cannot convert still stops\n"
        "                      (see --types).\n"
        "  --bad-rows <file>   write the skipped / padded rows there, one\n"
        "                      \"line<TAB>text\" per row\n"
        "  --types <col:type,…>  CSV / TSV column types instead of the ones\n"
        "                      inferred from the first 16 MiB: string, int or\n"
        "                      float; `*` is every column not named, e.g.\n"
        "                        --types CHR:string,P:float   --types '*:string'\n"
        "                      Repeatable. A name follows the header (f0, f1, …\n"
        "                      without one)\n"
        "  --expand <col>      unpack a packed key=value column into real\n"
        "                      columns, appended to the schema — VCF INFO,\n"
        "                      GFF/GTF attributes. The keys then work with\n"
        "                      --select / --filter / --parquet like any other\n"
        "                      column, e.g.\n"
        "                        vv v.vcf --expand INFO --filter \'AF > 0.05\'\n"
        "                      VCF types come from the ##INFO declarations; a\n"
        "                      key with a value per allele is a list.\n"
        "                      GFF/GTF declares nothing, so keys are taken\n"
        "                      from the first chunk: a -n preview and a full\n"
        "                      scan CAN disagree on the column set.\n"
        "                      CSQ (VEP), ANN (SnpEff), BCSQ (bcftools csq): a\n"
        "                      column per subfield, CSQ.Consequence, CSQ.SYMBOL,\n"
        "                      ..., the values of several transcripts joined\n"
        "                      with `,`. --expand INFO,CSQ does both\n"
        "  --per-transcript    with --expand CSQ / ANN / BCSQ: one row per\n"
        "                      transcript instead, its numbers typed, e.g.\n"
        "                        vv v.vcf --expand CSQ --per-transcript \\\n"
        "                          --filter \'CSQ.IMPACT == \"HIGH\"\'\n"
        "  --flatten           struct columns become one column per leaf, named\n"
        "                      by path (st.a, st.b.c); lists and maps are kept\n"
        "  --samples <how>     VCF/BCF sample columns: struct (default; one\n"
        "                      struct per sample typed from ##FORMAT, e.g.\n"
        "                      {GT: 0/1, AD: [5, 6], DP: 11}; --flatten gives\n"
        "                      S1.GT, S1.DP, ...), long (one row per record x\n"
        "                      sample: sample, GT, AD, DP, ...; --filter 'DP < 10'\n"
        "                      reaches every sample), text (the packed strings)\n"
        "  --matrix <how>      HDF5 / AnnData / Loom / Cell Ranger matrix tabs:\n"
        "                      wide (default; cells x genes) or long (one row per\n"
        "                      stored non-zero value: obs, var, value, named\n"
        "                      after the file's indexes), in the viewer and\n"
        "                      every export\n"
        "  --slice <N>         NumPy arrays of three or more axes: open slice N of\n"
        "                      the leading axis (0-based; default 0), for exports\n"
        "                      and reports too\n"
        "  --list-columns      column names, one per line\n"
        "  --list-tabs         component tab labels, one per line\n"
        "  --formats           the supported-format table (add --json)\n"
        "  --tab <name>        view a named component tab (AnnData obs/var/X,\n"
        "                      a workbook sheet, …) instead of the first; e.g.\n"
        "                      `vv cells.h5ad --tab obs -n 20`\n"
        "  --describe          per-column statistics and exit: count, nulls,\n"
        "                      min / max, mean, standard deviation and the 25th /\n"
        "                      50th / 75th percentiles (with --tsv, --csv, --json,\n"
        "                      --ndjson or --md in that form)\n"
        "  --percentiles <list>  --describe's percentiles, comma-separated in\n"
        "                      0-100 (default 25,50,75; '' for none). Exact up to\n"
        "                      16 M values in all; above that from a uniform\n"
        "                      sample, shown as ~value\n"
        "  --count             print the row count and exit (honours -r and\n"
        "                      --filter). An indexed BAM / BCF / VCF.gz is\n"
        "                      counted from its index when nothing filters\n"
        "  --stats             print Parquet metadata footer (row groups, codecs,\n"
        "                      per-column sizes, key-value metadata) without\n"
        "                      reading data; exit (add --json for JSON)\n"
        "  --info              how the file is stored, for any format: size,\n"
        "                      compression, index files, rows, the writer; for\n"
        "                      Parquet each column's physical / logical type,\n"
        "                      encoding (dictionary or not), codec and sizes;\n"
        "                      the key-value metadata. Reads no data; exit (add\n"
        "                      --json for JSON)\n"
        "  --contigs           BAM/CRAM/SAM, VCF/BCF, Picard interval lists: list\n"
        "                      the reference sequences\n"
        "                      (name, length) from the header and name the assembly\n"
        "                      (GRCh38, mm10, …). Reads no records; composes with\n"
        "                      --tsv / --json / --sort / --filter. With an index:\n"
        "                      mapped / unmapped reads (BAM) or records (VCF / BCF)\n"
        "                      per sequence, as samtools idxstats\n"
        "  --check A B …       do the files agree on their reference sequences? The\n"
        "                      first is the reference; each other file is checked\n"
        "                      for naming (chr1 vs 1), sequences the reference\n"
        "                      lacks, lengths and assembly. Names come from a\n"
        "                      header (BAM / CRAM / SAM, VCF / BCF, bigWig /\n"
        "                      bigBed, 2bit), an index (.fai, tabix) or the\n"
        "                      chromosome column (BED, GFF, a table). Exit 1 on a\n"
        "                      mismatch; --json for the machine-readable form\n"
        "  --diff A B          compare two tables in any formats: columns only in\n"
        "                      one, row counts, and the first -n differing cells\n"
        "                      (default 10), row by row in file order.\n"
        "                      Values compare as exported, so a CSV and its\n"
        "                      Parquet conversion are the same (type and column\n"
        "                      order changes are noted).\n"
        "                      --select / --filter / -r apply to both. Exit 1\n"
        "                      when they differ; --json for the machine form\n"
        "  --key <COL,...>     with --diff: match the rows by these columns, not\n"
        "                      by their place: the rows only one file has, and\n"
        "                      the cells that differ, named by key. A key on\n"
        "                      two rows of a file is an error\n"
        "  --bins <N>          bigWig: N bins per -r window (else per chromosome)\n"
        "                      with mean, min, max and coverage (the share of\n"
        "                      bases with a value), from the file's zoom levels\n"
        "                      when one suits; composes with --tsv / --json\n"
        "  --seq-stats         FASTA/FASTQ: one-row summary — record count, total /\n"
        "                      min / mean / max length, N50, GC %%, and for FASTQ\n"
        "                      Q20 / Q30 %%; composes with --tsv / --json\n"
        "  --gt-stats          VCF/BCF: add per-variant genotype summary columns\n"
        "                      over the samples — n_called/n_het/n_hom_ref/\n"
        "                      n_hom_alt/n_missing, AC/AN/AF, call_rate. A fixed\n"
        "                      set whatever the sample count; `--filter 'AF > 0.05'`\n"
        "                      and `--sort call_rate` work on them\n"
        "  --value-counts <cols>  comma-separated columns: each distinct value with\n"
        "                      its count and share of the rows, most frequent\n"
        "                      first (top 50; --tsv / --csv / --json list all).\n"
        "                      Honours --filter. Alias: --unique\n"
        "  --distinct          drop duplicate rows (SQL SELECT DISTINCT), keeping\n"
        "                      the first of each. Over the shown columns, so\n"
        "                      `--select chrom --distinct` lists distinct chroms;\n"
        "                      honours --filter, composes with --sort / --count\n"
        "  --sample <N>        reservoir-sample N rows uniformly instead of head-N\n"
        "  --validate          check LociSSD invariants (sort order, MaxEndSoFar,\n"
        "                      manifest vs. data); exit non-zero on failure\n"
        "  --pileup            BAM/CRAM only: emit mpileup-style per-base rows\n"
        "                      from the alignments via htslib's pileup engine\n"
        "                      (equivalent to `samtools mpileup`, no BAQ), with\n"
        "                      its default read / base filters, overridable:\n"
        "    --exclude-flags L (--ff) skip reads with any flag in L\n"
        "                      (default UNMAP,SECONDARY,QCFAIL,DUP; 0 = none)\n"
        "    --require-flags L (--rf) keep only reads with every flag in L\n"
        "    --min-mapq N      skip reads below mapping quality N (default 0)\n"
        "    --min-bq N        drop bases below base quality N (default 13)\n"
        "    --count-orphans   keep paired reads not properly paired (-A)\n"
        "    --ignore-overlaps no mate-overlap quality merging (-x)\n"
        "  -f, --fasta <ref>   reference FASTA (needs .fai). With --pileup it\n"
        "                      fills the ref column and renders matches as\n"
        "                      . / , like `samtools mpileup -f`; on a CRAM\n"
        "                      input it supplies the reference needed to\n"
        "                      decode the reads (otherwise htslib falls back\n"
        "                      to $REF_PATH / $REF_CACHE)\n"
        "  --decode-pileup     mpileup only: replace the packed bases/quals\n"
        "                      columns with typed per-allele counts\n"
        "                      (A, C, G, T, N, del, ins, fwd, rev, mean_qual)\n"
        "  --tags <list>       BAM/CRAM/SAM and PAF: add one column per named aux\n"
        "                      tag (comma-separated 2-char SAM tags, e.g.\n"
        "                      --tags NM,AS,RG). Column type follows the tag's\n"
        "                      SAM type (i->int, f->float, else string), so\n"
        "                      `--filter 'NM <= 2'` compares numbers; a read\n"
        "                      without the tag is null\n"
        "  --no-index          suppress the row-index column\n"
        "  --color[=WHEN]      colorize output: auto (default), always, never\n"
        "  --theme <name>      color palette: default, dark, light,\n"
        "                      solarized-dark, solarized-light, colorblind\n"
        "                      (Okabe-Ito hues), mono (no colour). The config\n"
        "                      file's theme.FIELD = SGR lines adjust one role\n"
        "  --box <style>       table frame: unicode (default) or ascii (+-| for a\n"
        "                      C locale, an ASCII-only pipe, or plain-text paste).\n"
        "                      Auto-selects ascii when the locale is not UTF-8\n"
        "  --vertical          transpose the preview so each field is a row;\n"
        "                      show as many records per line as fit. Implies\n"
        "                      --no-interactive. Default when the binary is\n"
        "                      invoked as `vh` (the viewer, horizontal).\n"
        "\nVisualization (replaces table view):\n"
        "  --heatmap           render the numeric columns as a colour heatmap in\n"
        "                      the terminal (rows x numeric-columns, globally\n"
        "                      normalised). Writes a plain ASCII grid when stdout\n"
        "                      is not a terminal.\n"
        "  --image-mode <how>  heatmap backend: auto (default: kitty graphics in\n"
        "                      kitty, iterm in iTerm2 / WezTerm, else halfblock),\n"
        "                      kitty, iterm, sixel, halfblock, ascii\n"
        "\nDelimited output (replaces table view):\n"
        "  --tsv               write tab-separated values to stdout\n"
        "  --csv               write comma-separated values to stdout\n"
        "  --json              write a JSON array of row objects to stdout\n"
        "  --ndjson            write one JSON object per line (JSON Lines)\n"
        "  --md / --markdown   write a GitHub-flavored markdown table\n"
        "  --delimiter <sep>   write with a custom single-character delimiter\n"
        "  --no-header         omit the header row\n"
        "  (-n defaults to all rows in this mode; -c still applies)\n"
        "\nParquet / Arrow output (replaces table view):\n"
        "  --parquet <file>    write a Parquet file at <file> (or `-` for stdout)\n"
        "  --arrow, --feather <file>\n"
        "                      write an Arrow IPC file (Feather v2) at <file>\n"
        "                      (or `-` for stdout)\n"
        "  --compression <c>   Parquet: zstd (default), snappy, gzip, lz4, none;\n"
        "                      Arrow/Feather: zstd (default), lz4, none\n"
        "  --no-provenance     write no vv.* metadata (vv.version, vv.source,\n"
        "                      vv.region, vv.filter, vv.select, vv.sort) into\n"
        "                      the Parquet / Arrow file\n"
        "  --fingerprint FILE...\n"
        "                      print the SHA-256 of the text --tsv writes for each\n"
        "                      FILE (same for the same values in any format);\n"
        "                      honours --select, --filter, -r, -n, --sort, ...;\n"
        "                      with --parquet, records it as vv.fingerprint\n"
        "\nRange queries:\n"
        "  -r / --region <REGION>   e.g. chr1:1000-2000  (multiple comma-separated;\n"
        "                           a row in several windows comes once;\n"
        "                           {name}:1-9 for a contig name with a comma)\n"
        "  --window <REGION>        alias of -r for LociSSD readers' muscle memory\n"
        "  --regions-file <BED>     read additional windows from a BED file's\n"
        "                           first three columns\n"
        "  --region-cols <names>    chrom/start/end column names for plain\n"
        "                           Parquet (3 comma-separated names; default:\n"
        "                           auto-detect Chromosome/Chrom/Chr + Start/POS\n"
        "                           + End/Stop)\n"
        "  --slop <N>               pad each window by N bp on both sides\n"
        "  --coords <kind>          coordinate convention for -r: UCSC\n"
        "                           (default; 0-based half-open, as in BED)\n"
        "                           or NCBI (1-based inclusive, as in GenBank,\n"
        "                           VCF, GFF, and the samtools/tabix CLI)\n"
        "  --index <file>           the BAM / CRAM / BCF index when it is not\n"
        "                           beside the file (a read-only directory)\n"
        "  Supported on indexed BAM/CRAM (.bai/.csi/.crai), tabix-indexed\n"
        "  VCF/BED/GFF/TSV, indexed BCF (.csi/.tbi), LociSSD (.lociss),\n"
        "  plain sorted Parquet with chrom/start/end columns,\n"
        "  bigBed/bigWig, Cooler (.cool / .mcool: the region x region\n"
        "  submatrix), PLINK 1 .bed, GenBank / EMBL features (read in\n"
        "  full) and FASTA\n"
        "  with a .fai index (one row per window: its sequence).\n"
        "  Unindexed BED/VCF/GFF/SAM/PAF/PSL/chain/interval list/mpileup text is\n"
        "  read in full and filtered, with a note on stderr; other formats\n"
        "  with no region index warn on stderr and show the whole file.\n"
        "  Coordinates follow the UCSC convention\n"
        "  (0-based half-open) by default; pass --coords NCBI for 1-based\n"
        "  inclusive (samtools/tabix style).\n"
        "\nPerformance:\n"
        "  -@ / --threads <N>  worker threads for I/O and decode (0 = auto)\n"
        "  --decode-threads <N>  Arrow CPU thread pool size for Parquet /\n"
        "                       CSV decode (0 = follow --threads; useful when\n"
        "                       cold reads bottleneck on column decompression)\n"
        "\n  -h / --help         show this help\n"
        "  -V / --version      print version and exit\n"
        "  --cite              print how to cite vv (text and BibTeX) and exit\n",
        prog);
}

// --cite: the same record as CITATION.cff, as a line of text and as BibTeX.
static void print_citation() {
    const bool doi = *kDoi != '\0';
    std::printf("Balwierz P. vv: universal genomic file viewer. Version %s, %s.\n"
                "https://github.com/balwierz/vv\n", kVersion, kReleaseYear);
    if (doi) std::printf("DOI: %s\n", kDoi);
    std::printf("\n@software{vv,\n"
                "  author  = {Balwierz, Piotr},\n"
                "  title   = {vv: universal genomic file viewer},\n"
                "  version = {%s},\n"
                "  year    = {%s},\n"
                "  url     = {https://github.com/balwierz/vv}%s\n",
                kVersion, kReleaseYear, doi ? "," : "");
    if (doi) std::printf("  doi     = {%s}\n", kDoi);
    std::printf("}\n");
}

// Case-insensitive suffix test; defined with the other path helpers below.



// A SAM flag list as samtools --ff / --rf take it: comma-separated names
// (any case) and / or numbers (4, 0x704), OR'ed together. Sets *err and returns
// 0 on an unknown member.
static int parse_sam_flag_list(const std::string& list, std::string* err) {
    int mask = 0;
    size_t p = 0;
    while (p <= list.size()) {
        size_t c = list.find(',', p);
        std::string t = list.substr(p, c == std::string::npos ? std::string::npos : c - p);
        while (!t.empty() && std::isspace((unsigned char)t.front())) t.erase(0, 1);
        while (!t.empty() && std::isspace((unsigned char)t.back()))  t.pop_back();
        if (t.empty()) { *err = "empty member in flag list '" + list + "'"; return 0; }
        int bit = -1;
        for (const auto& [nm, v] : kSamFlagNames)
            if (strcasecmp(t.c_str(), nm) == 0) { bit = v; break; }
        if (bit < 0) {
            char* end = nullptr;
            long v = std::strtol(t.c_str(), &end, 0);
            if (end && !*end && v >= 0 && v <= 0xffff) bit = (int)v;
        }
        if (bit < 0) {
            std::string names;
            for (const auto& [nm, v] : kSamFlagNames) names += std::string(names.empty() ? "" : " ") + nm;
            *err = "unknown flag '" + t + "' (a number, or one of: " + names + ")";
            return 0;
        }
        mask |= bit;
        if (c == std::string::npos) break;
        p = c + 1;
    }
    return mask;
}

// --percentiles: comma-separated numbers in [0, 100], returned ascending and
// without duplicates. An empty list is valid (no percentile columns).
static bool parse_percentiles(const std::string& list, std::vector<double>* out,
                              std::string* err) {
    out->clear();
    size_t p = 0;
    while (p < list.size()) {
        size_t c = list.find(',', p);
        std::string t = list.substr(p, c == std::string::npos ? std::string::npos : c - p);
        while (!t.empty() && std::isspace((unsigned char)t.front())) t.erase(0, 1);
        while (!t.empty() && std::isspace((unsigned char)t.back()))  t.pop_back();
        if (!t.empty() && t.back() == '%') t.pop_back();
        char* end = nullptr;
        double v = t.empty() ? -1 : std::strtod(t.c_str(), &end);
        if (t.empty() || *end || !(v >= 0 && v <= 100)) {
            *err = "'" + t + "' is not a percentile (a number from 0 to 100)";
            return false;
        }
        out->push_back(v);
        if (c == std::string::npos) break;
        p = c + 1;
    }
    std::sort(out->begin(), out->end());
    out->erase(std::unique(out->begin(), out->end()), out->end());
    return true;
}

// The value of an option that takes a whole number, at least `least`.
static int64_t number_arg(const char* option, const char* text, int64_t least, int64_t most = INT_MAX) {
    int64_t v = 0;
    const char* end = text + std::strlen(text);
    const auto [stop, ec] = std::from_chars(text, end, v);
    if (stop == text || stop != end || (ec == std::errc() && v < least)) {
        std::fprintf(stderr, "%s: '%s' is not a number of %lld or more\n", option, text, (long long)least);
        std::exit(2);
    }
    if (ec != std::errc() || v > most) {
        std::fprintf(stderr, "%s: '%s' is too large (at most %lld)\n", option, text, (long long)most);
        std::exit(2);
    }
    return v;
}

// A run gives one answer in one form. Two of them would drop one without a
// word. JSON is a form of most answers, a delimiter of some.
static void refuse_two_outputs(const Config& cfg) {
    std::vector<const char*> answers, forms;
    if (cfg.check)        answers.push_back("--check");
    if (!cfg.diff_key.empty() && !cfg.diff) {
        std::fprintf(stderr, "--key needs --diff\n");
        std::exit(2);
    }
    if (cfg.diff)         answers.push_back("--diff");
    if (cfg.validate)     answers.push_back("--validate");
    if (cfg.list_columns) answers.push_back("--list-columns");
    if (cfg.list_tabs)    answers.push_back("--list-tabs");
    if (cfg.schema_only)  answers.push_back("--schema");
    if (cfg.info)         answers.push_back("--info");
    if (cfg.stats_only)   answers.push_back("--stats");
    if (cfg.describe)     answers.push_back("--describe");
    if (cfg.count)        answers.push_back("--count");
    if (cfg.heatmap)      answers.push_back("--heatmap");
    if (!cfg.unique_cols.empty()) answers.push_back("--value-counts");
    const size_t n_answers = answers.size();
    if (cfg.delimiter)    forms.push_back(cfg.delimiter == '\t' ? "--tsv" : cfg.delimiter == ',' ? "--csv" : "--delimiter");
    if (cfg.json_array)   forms.push_back("--json");
    if (cfg.json_lines)   forms.push_back("--ndjson");
    if (cfg.md)           forms.push_back("--md");
    if (!cfg.parquet_out.empty()) forms.push_back("--parquet");
    if (!cfg.arrow_out.empty())   forms.push_back("--arrow");
    const char *a = nullptr, *b = nullptr;
    if (n_answers > 1)         { a = answers[0]; b = answers[1]; }
    else if (forms.size() > 1) { a = forms[0];   b = forms[1]; }
    else if (n_answers && (!cfg.parquet_out.empty() || !cfg.arrow_out.empty())) { a = answers[0]; b = forms[0]; }
    if (!a) return;
    std::fprintf(stderr, "vv: %s and %s are two outputs; a run gives one\n", a, b);
    std::exit(2);
}

Config parse_args(int argc, char** argv) {
    const char* pileup_opt = nullptr;   // a --pileup filter option, if given
    bool percentiles_set = false;
    Config cfg;
    // If invoked as `vh` (a symlink/copy of vv), default to the transposed preview:
    // a "head"-style preview transposed so wide tables fit without horizontal
    // scrolling. Implies --no-interactive.
    if (argc > 0) {
        const char* base = std::strrchr(argv[0], '/');
        base = base ? base + 1 : argv[0];
        if (std::strcmp(base, "vh") == 0) {
            cfg.vertical       = true;
            cfg.no_interactive = true;
            g_vertical_from_argv0 = true;
        }
    }
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-h") || !std::strcmp(argv[i], "--help")) {
            print_usage(argv[0]); std::exit(0);
        } else if (!std::strcmp(argv[i], "-V") || !std::strcmp(argv[i], "--version")) {
            std::printf("vv %s\n", kVersion); std::exit(0);
        } else if (!std::strcmp(argv[i], "--cite")) {
            print_citation(); std::exit(0);
        } else if (!std::strcmp(argv[i], "--no-index")) {
            cfg.no_index = true;
        } else if (!std::strcmp(argv[i], "--no-header")) {
            cfg.no_header = true;
        } else if (!std::strcmp(argv[i], "-i") || !std::strcmp(argv[i], "--interactive")) {
            cfg.interactive = true;
        } else if (!std::strcmp(argv[i], "--no-interactive") ||
                   !std::strcmp(argv[i], "--table") ||
                   !std::strcmp(argv[i], "-t")) {
            cfg.no_interactive = true;
        } else if (!std::strcmp(argv[i], "--vertical")) {
            cfg.vertical       = true;
            cfg.no_interactive = true;
        } else if (!std::strcmp(argv[i], "-n") && i + 1 < argc) {
            cfg.head_rows     = (int)number_arg("-n", argv[i + 1], 0); ++i;
            cfg.head_rows_set = true;
        } else if (!std::strcmp(argv[i], "-w") && i + 1 < argc) {
            cfg.max_col_w = std::max(4, (int)number_arg("-w", argv[i + 1], 0)); ++i;
            cfg.max_col_w_set = true;
        } else if (!std::strcmp(argv[i], "-c") && i + 1 < argc) {
            cfg.max_cols = (int)number_arg("-c", argv[i + 1], 0); ++i;
            cfg.max_cols_set = true;
        } else if ((!std::strcmp(argv[i], "-r") ||
                    !std::strcmp(argv[i], "--region") ||
                    !std::strcmp(argv[i], "--window")) && i + 1 < argc) {
            cfg.region = argv[++i];
        } else if (!std::strcmp(argv[i], "--regions-file") && i + 1 < argc) {
            cfg.regions_file = argv[++i];
        } else if (!std::strcmp(argv[i], "--region-cols") && i + 1 < argc) {
            cfg.region_cols = argv[++i];
        } else if (!std::strcmp(argv[i], "--slop") && i + 1 < argc) {
            cfg.slop = number_arg("--slop", argv[i + 1], 0, INT64_MAX / 4); ++i;
        } else if (!std::strcmp(argv[i], "--coords") && i + 1 < argc) {
            const char* v = argv[++i];
            // NCBI / GenBank / tabix / VCF / samtools: 1-based inclusive
            if (!std::strcmp(v, "ncbi") || !std::strcmp(v, "NCBI") ||
                !std::strcmp(v, "genbank") || !std::strcmp(v, "GenBank") ||
                !std::strcmp(v, "1-based") || !std::strcmp(v, "1based") ||
                !std::strcmp(v, "tabix"))
                cfg.coords_one_based = true;
            // UCSC / Kent / BED tools: 0-based half-open
            else if (!std::strcmp(v, "ucsc") || !std::strcmp(v, "UCSC") ||
                     !std::strcmp(v, "kent") || !std::strcmp(v, "Kent") ||
                     !std::strcmp(v, "0-based") || !std::strcmp(v, "0based") ||
                     !std::strcmp(v, "bed"))
                cfg.coords_one_based = false;
            else {
                std::fprintf(stderr,
                    "--coords: expected 'UCSC' (0-based half-open, default) "
                    "or 'NCBI' (1-based inclusive), got %s\n", v);
                std::exit(2);
            }
        } else if (!std::strcmp(argv[i], "--tail") && i + 1 < argc) {
            cfg.tail_rows     = (int)number_arg("--tail", argv[i + 1], 0); ++i;
            cfg.tail_rows_set = true;
        } else if (!std::strcmp(argv[i], "--sort") && i + 1 < argc) {
            // COL, or COL:asc / COL:desc. Only a trailing :asc/:desc is a
            // direction — a column name may itself contain a colon.
            // A repeated --sort adds a key that orders the ties of the ones before.
            std::string v = argv[++i];
            bool desc = false;
            auto colon = v.rfind(':');
            if (colon != std::string::npos) {
                std::string suf = v.substr(colon + 1);
                if      (suf == "desc") { desc = true;  v.resize(colon); }
                else if (suf == "asc")  { desc = false; v.resize(colon); }
            }
            if (cfg.sort_col.empty()) { cfg.sort_col = v; cfg.sort_desc = desc; }
            else cfg.sort_then.push_back({v, desc});
        } else if (!std::strcmp(argv[i], "--tags") && i + 1 < argc) {
            cfg.bam_tags = argv[++i];
        } else if ((!std::strcmp(argv[i], "-@") ||
                    !std::strcmp(argv[i], "--threads")) && i + 1 < argc) {
            cfg.threads = (int)number_arg("--threads", argv[i + 1], 0); ++i;
        } else if (!std::strcmp(argv[i], "--decode-threads") && i + 1 < argc) {
            cfg.decode_threads = (int)number_arg("--decode-threads", argv[i + 1], 0); ++i;
        } else if (!std::strcmp(argv[i], "--parquet") && i + 1 < argc) {
            cfg.parquet_out = argv[++i];
        } else if ((!std::strcmp(argv[i], "--arrow") ||
                    !std::strcmp(argv[i], "--feather")) && i + 1 < argc) {
            cfg.arrow_out = argv[++i];
        } else if (!std::strcmp(argv[i], "--compression") && i + 1 < argc) {
            cfg.compression = argv[++i];
        } else if (!std::strcmp(argv[i], "--expand") && i + 1 < argc) {
            cfg.expand_col = argv[++i];
        } else if (!std::strcmp(argv[i], "--per-transcript")) {
            cfg.per_transcript = true;
        } else if (!std::strcmp(argv[i], "--compute") && i + 1 < argc) {
            cfg.compute.push_back(argv[++i]);
        } else if (!std::strcmp(argv[i], "--on-bad-row") && i + 1 < argc) {
            cfg.on_bad_row = argv[++i];
        } else if (!std::strcmp(argv[i], "--bad-rows") && i + 1 < argc) {
            cfg.bad_rows_path = argv[++i];
        } else if (!std::strcmp(argv[i], "--types") && i + 1 < argc) {
            if (auto e = parse_col_types(argv[++i], &cfg.col_types); !e.empty()) {
                std::fprintf(stderr, "--types: %s\n", e.c_str());
                std::exit(2);
            }
        } else if (!std::strcmp(argv[i], "--list-columns")) {
            cfg.list_columns = true;
        } else if (!std::strcmp(argv[i], "--list-tabs")) {
            cfg.list_tabs = true;
        } else if (!std::strcmp(argv[i], "--formats")) {
            cfg.list_formats = true;
        } else if (!std::strcmp(argv[i], "--schema")) {
            cfg.schema_only = true;
        } else if (!std::strcmp(argv[i], "--describe")) {
            cfg.describe = true;
        } else if (!std::strcmp(argv[i], "--count")) {
            cfg.count = true;
        } else if (!std::strcmp(argv[i], "--stats")) {
            cfg.stats_only = true;
        } else if (!std::strcmp(argv[i], "--info")) {
            cfg.info = true;
        } else if (!std::strcmp(argv[i], "--contigs")) {
            cfg.contigs = true;
        } else if (!std::strcmp(argv[i], "--check")) {
            cfg.check = true;
        } else if (!std::strcmp(argv[i], "--diff")) {
            cfg.diff = true;
        } else if (!std::strcmp(argv[i], "--key") && i + 1 < argc) {
            cfg.diff_key = argv[++i];
        } else if (!std::strcmp(argv[i], "--no-provenance")) {
            cfg.no_provenance = true;
        } else if (!std::strcmp(argv[i], "--fingerprint")) {
            cfg.fingerprint = true;
        } else if (!std::strcmp(argv[i], "--bins") && i + 1 < argc) {
            char* end = nullptr;
            const long long n = std::strtoll(argv[++i], &end, 10);
            if (!end || *end || n < 1 || n > 10000000) {
                std::fprintf(stderr, "--bins: '%s' is not a number of bins (1 to 10000000)\n", argv[i]);
                std::exit(2);
            }
            cfg.bins = n;
        } else if (!std::strcmp(argv[i], "--seq-stats")) {
            cfg.seq_stats = true;
        } else if (!std::strcmp(argv[i], "--flatten")) {
            cfg.flatten = true;
        } else if (!std::strcmp(argv[i], "--gt-stats")) {
            cfg.gt_stats = true;
        } else if (!std::strcmp(argv[i], "--samples") && i + 1 < argc) {
            cfg.samples = argv[++i];
            if (cfg.samples != "struct" && cfg.samples != "long" && cfg.samples != "text") {
                std::fprintf(stderr, "--samples: unknown layout '%s' (use struct|long|text)\n",
                             cfg.samples.c_str());
                std::exit(2);
            }
        } else if (!std::strcmp(argv[i], "--matrix") && i + 1 < argc) {
            cfg.matrix = argv[++i];
            if (cfg.matrix != "wide" && cfg.matrix != "long") {
                std::fprintf(stderr, "--matrix: unknown layout '%s' (use wide|long)\n",
                             cfg.matrix.c_str());
                std::exit(2);
            }
        } else if (!std::strcmp(argv[i], "--slice") && i + 1 < argc) {
            cfg.slice = number_arg("--slice", argv[++i], 0, INT64_MAX);
        } else if (!std::strcmp(argv[i], "--distinct")) {
            cfg.distinct = true;
        } else if (!std::strcmp(argv[i], "--box") && i + 1 < argc) {
            cfg.box_style = argv[++i];
        } else if ((!std::strcmp(argv[i], "--value-counts") ||
                    !std::strcmp(argv[i], "--unique")) && i + 1 < argc) {
            cfg.unique_cols = argv[++i];
        } else if (!std::strcmp(argv[i], "--percentiles") && i + 1 < argc) {
            percentiles_set = true;
            std::string err;
            if (!parse_percentiles(argv[++i], &cfg.percentiles, &err)) {
                std::fprintf(stderr, "--percentiles: %s\n", err.c_str());
                std::exit(2);
            }
        } else if (!std::strcmp(argv[i], "--sample") && i + 1 < argc) {
            cfg.sample_n = (int)number_arg("--sample", argv[i + 1], 0); ++i;
        } else if (!std::strcmp(argv[i], "--filter") && i + 1 < argc) {
            cfg.filter_expr = filter_both(cfg.filter_expr, argv[++i]);   // several: all must hold
        } else if ((!std::strcmp(argv[i], "--select") ||
                    !std::strcmp(argv[i], "--cols")) && i + 1 < argc) {
            cfg.select_cols = argv[++i];
        } else if (!std::strcmp(argv[i], "--json")) {
            cfg.json_array = true;
        } else if (!std::strcmp(argv[i], "--ndjson")) {
            cfg.json_lines = true;
        } else if (!std::strcmp(argv[i], "--md") ||
                   !std::strcmp(argv[i], "--markdown")) {
            cfg.md = true;
        } else if (!std::strcmp(argv[i], "--tree")) {
            cfg.json_tree = true;
        } else if (!std::strcmp(argv[i], "--no-tree")) {
            cfg.json_no_tree = true;
        } else if (!std::strcmp(argv[i], "--pretty")) {
            cfg.json_pretty = true;
        } else if (!std::strcmp(argv[i], "--json-paths")) {
            cfg.json_paths = true;
        } else if (!std::strcmp(argv[i], "--text")) {
            cfg.force_text = true;
        } else if (!std::strcmp(argv[i], "--validate")) {
            cfg.validate = true;
        } else if (!std::strcmp(argv[i], "--decode-pileup")) {
            cfg.decode_pileup = true;
        } else if ((!std::strcmp(argv[i], "--exclude-flags") || !std::strcmp(argv[i], "--ff") ||
                    !std::strcmp(argv[i], "--require-flags") || !std::strcmp(argv[i], "--rf"))
                   && i + 1 < argc) {
            // A flag list: SAM FLAG names (UNMAP,SECONDARY,…) or numbers (0x704).
            const bool excl = argv[i][2] == 'e' || argv[i][2] == 'f';
            pileup_opt = argv[i];
            std::string err;
            int mask = parse_sam_flag_list(argv[++i], &err);
            if (!err.empty()) {
                std::fprintf(stderr, "vv: %s: %s\n", argv[i - 1], err.c_str());
                std::exit(2);
            }
            (excl ? cfg.pileup_excl_flags : cfg.pileup_incl_flags) = mask;
        } else if ((!std::strcmp(argv[i], "--min-mapq") || !std::strcmp(argv[i], "--min-bq"))
                   && i + 1 < argc) {
            const bool mq = argv[i][6] == 'm';
            pileup_opt = argv[i];
            char* end = nullptr;
            long v = std::strtol(argv[++i], &end, 10);
            if (!end || *end || v < 0 || v > 255) {
                std::fprintf(stderr, "vv: %s takes a number 0-255, got '%s'\n",
                             argv[i - 1], argv[i]);
                std::exit(2);
            }
            (mq ? cfg.pileup_min_mapq : cfg.pileup_min_bq) = (int)v;
        } else if (!std::strcmp(argv[i], "--count-orphans")) {
            cfg.pileup_count_orphans = true;
            pileup_opt = argv[i];
        } else if (!std::strcmp(argv[i], "--ignore-overlaps")) {
            cfg.pileup_ignore_overlaps = true;
            pileup_opt = argv[i];
        } else if (!std::strcmp(argv[i], "--pileup")) {
            cfg.pileup = true;
        } else if ((!std::strcmp(argv[i], "-f") ||
                    !std::strcmp(argv[i], "--fasta")) && i + 1 < argc) {
            cfg.pileup_ref = argv[++i];
        } else if (!std::strcmp(argv[i], "--index") && i + 1 < argc) {
            cfg.index_path = argv[++i];
        } else if (!std::strcmp(argv[i], "--heatmap")) {
            cfg.heatmap = true;
        } else if (!std::strcmp(argv[i], "--image-mode") && i + 1 < argc) {
            cfg.image_mode = argv[++i];
        } else if (!std::strcmp(argv[i], "--tab") && i + 1 < argc) {
            cfg.tab = argv[++i];
        } else if (!std::strcmp(argv[i], "--theme") && i + 1 < argc) {
            cfg.theme = argv[++i];
        } else if (!std::strcmp(argv[i], "--color=auto")) {
            cfg.color = ColorMode::Auto;
        } else if (!std::strcmp(argv[i], "--color=always")) {
            cfg.color = ColorMode::Always;
        } else if (!std::strcmp(argv[i], "--color=never")) {
            cfg.color = ColorMode::Never;
        } else if (!std::strcmp(argv[i], "--color")) {
            // Also accept the space-separated form "--color MODE" (GNU-style);
            // a bare "--color" with no mode (or a non-mode next token, e.g. a
            // filename) means auto.
            if (i + 1 < argc && (!std::strcmp(argv[i + 1], "auto") ||
                                 !std::strcmp(argv[i + 1], "always") ||
                                 !std::strcmp(argv[i + 1], "never"))) {
                const char* m = argv[++i];
                cfg.color = !std::strcmp(m, "always") ? ColorMode::Always
                          : !std::strcmp(m, "never")  ? ColorMode::Never
                                                      : ColorMode::Auto;
            } else {
                cfg.color = ColorMode::Auto;
            }
        } else if (!std::strcmp(argv[i], "--tsv")) {
            cfg.delimiter = '\t';
        } else if (!std::strcmp(argv[i], "--csv")) {
            cfg.delimiter = ',';
        } else if (!std::strcmp(argv[i], "--delimiter") && i + 1 < argc) {
            const char* sep = argv[++i];
            if (!std::strcmp(sep, "tab"))   cfg.delimiter = '\t';
            else if (!std::strcmp(sep, "comma")) cfg.delimiter = ',';
            else if (sep[0] && !sep[1])     cfg.delimiter = sep[0];
            else { std::fprintf(stderr, "delimiter must be a single character\n"); std::exit(1); }
        } else if ((!std::strcmp(argv[i], "--in-delimiter") ||
                    !std::strcmp(argv[i], "-d")) && i + 1 < argc) {
            // Input field separator: read the file as delimited text with this
            // character, overriding the extension (so a space-, semicolon- or
            // pipe-separated file — e.g. R's default write.table() .txt — opens
            // as a table). Distinct from --delimiter, which sets the OUTPUT sep.
            const char* sep = argv[++i];
            if      (!std::strcmp(sep, "tab")   || !std::strcmp(sep, "\\t")) cfg.in_delimiter = '\t';
            else if (!std::strcmp(sep, "space"))     cfg.in_delimiter = ' ';
            else if (!std::strcmp(sep, "comma"))     cfg.in_delimiter = ',';
            else if (!std::strcmp(sep, "semicolon")) cfg.in_delimiter = ';';
            else if (!std::strcmp(sep, "pipe"))      cfg.in_delimiter = '|';
            else if (sep[0] && !sep[1])              cfg.in_delimiter = sep[0];
            else { std::fprintf(stderr, "--in-delimiter must be a single character "
                                        "or one of: tab, space, comma, semicolon, pipe\n");
                   std::exit(1); }
        } else if (!std::strcmp(argv[i], "--header") && i + 1 < argc) {
            // Whether a CSV/TSV first row is a header. auto (default) detects it
            // by comparing row 0 against the types of the rows below; on/off
            // force the choice when the guess is wrong.
            const char* m = argv[++i];
            if      (!std::strcmp(m, "auto"))  cfg.header = HeaderMode::Auto;
            else if (!std::strcmp(m, "on")  || !std::strcmp(m, "yes") ||
                     !std::strcmp(m, "true"))  cfg.header = HeaderMode::On;
            else if (!std::strcmp(m, "off") || !std::strcmp(m, "no")  ||
                     !std::strcmp(m, "false") || !std::strcmp(m, "none"))
                                               cfg.header = HeaderMode::Off;
            else { std::fprintf(stderr, "--header must be one of: auto, on, off\n");
                   std::exit(1); }
        } else if (argv[i][0] != '-' || (argv[i][0] == '-' && argv[i][1] == 0)) {
            // Bare "-" means stdin; treat as a positional argument. Every
            // positional becomes a TUI tab; the first one keeps cfg.path
            // as the "primary" file for non-interactive output modes.
            if (positional++ == 0) cfg.path = argv[i];
            cfg.paths.push_back(argv[i]);
        } else {
            // A known flag that takes an argument falls through to here only
            // when it's the last token (its `i + 1 < argc` guard failed), so
            // report the missing argument specifically rather than the
            // misleading "Unknown option".
            static const std::set<std::string> needs_arg = {
                "-n", "-w", "-c", "-r", "--region", "--window",
                "--regions-file", "--region-cols", "--slop", "--coords",
                "--tail", "--sort", "--tags", "-@", "--threads", "--decode-threads", "--parquet",
                "--arrow", "--feather",
                "--compression", "--unique", "--value-counts", "--percentiles", "--sample", "--filter",
                "--select", "--cols", "--image-mode", "--tab", "--theme",
                "--expand", "--samples", "--matrix", "--slice", "--key", "--on-bad-row", "--bad-rows", "--compute", "--types",
                "--delimiter", "--in-delimiter", "-d", "--header", "--bins",
                "-f", "--fasta", "--box", "--index",
                "--exclude-flags", "--ff", "--require-flags", "--rf",
                "--min-mapq", "--min-bq",
            };
            if (needs_arg.count(argv[i])) {
                std::fprintf(stderr, "Option %s requires an argument.\n", argv[i]);
                std::exit(2);
            }
            std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]); std::exit(1);
        }
    }
    // --formats describes vv itself, so it takes no input file.
    if (cfg.list_formats) return cfg;
    if (percentiles_set && !cfg.describe) {
        std::fprintf(stderr, "--percentiles applies to --describe\n");
        std::exit(2);
    }
    if (cfg.path.empty()) { print_usage(argv[0]); std::exit(1); }
    // NO_COLOR (https://no-color.org): any non-empty value disables colour,
    // unless the user explicitly chose --color=always/never (those win, per the
    // spec). Resolving it into cfg.color here means every downstream consumer
    // (table, delimited, markdown, heatmap, TUI) honours it from one place.
    if (cfg.color == ColorMode::Auto) {
        if (const char* e = std::getenv("NO_COLOR"); e && e[0])
            cfg.color = ColorMode::Never;
    }
    if (!cfg.on_bad_row.empty() && cfg.on_bad_row != "stop" && cfg.on_bad_row != "skip" &&
        cfg.on_bad_row != "null") {
        std::fprintf(stderr, "--on-bad-row: unknown policy '%s' (use stop|skip|null)\n",
                     cfg.on_bad_row.c_str());
        std::exit(2);
    }
    if (!cfg.bad_rows_path.empty() && (cfg.on_bad_row.empty() || cfg.on_bad_row == "stop")) {
        std::fprintf(stderr, "--bad-rows needs --on-bad-row skip or null\n");
        std::exit(2);
    }
    // Validate --image-mode up front so a typo is reported rather than silently
    // ignored (the heatmap renderer also checks, but only when --heatmap runs).
    if (!cfg.image_mode.empty() && cfg.image_mode != "auto" &&
        cfg.image_mode != "kitty" && cfg.image_mode != "iterm" &&
        cfg.image_mode != "sixel" &&
        cfg.image_mode != "halfblock" && cfg.image_mode != "ascii") {
        std::fprintf(stderr, "--image-mode: unknown mode '%s' "
                     "(use auto|kitty|iterm|sixel|halfblock|ascii)\n",
                     cfg.image_mode.c_str());
        std::exit(2);
    }
    // -f/--fasta feeds two things: the reference-aware pileup, and CRAM
    // reference resolution (CRAM stores bases as differences from a
    // reference, so decoding one without $REF_PATH / $REF_CACHE needs it).
    // It adds nothing to a plain BAM read without --pileup, so that stays a
    // usage error rather than a silently ignored flag.
    if (!cfg.pileup_ref.empty() && !cfg.pileup && !fends_ci(cfg.path, ".cram")) {
        std::fprintf(stderr, "-f/--fasta applies to --pileup "
                     "(reference-aware pileup) or to a CRAM input "
                     "(reference resolution)\n");
        std::exit(2);
    }
    // The read / base filters shape --pileup's rows; on any other view they
    // would be silently ignored.
    if (pileup_opt && !cfg.pileup) {
        std::fprintf(stderr, "vv: %s applies to --pileup\n", pileup_opt);
        std::exit(2);
    }
    refuse_two_outputs(cfg);
    return cfg;
}
