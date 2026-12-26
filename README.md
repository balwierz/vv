# vv — universal genomic file viewer

[![CI](https://github.com/balwierz/vv/actions/workflows/ci.yml/badge.svg)](https://github.com/balwierz/vv/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Latest release](https://img.shields.io/github/v/release/balwierz/vv)](https://github.com/balwierz/vv/releases)
[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.23365944.svg)](https://doi.org/10.5281/zenodo.23365944)

**One command that opens every genomic and tabular file you have, and shows you the data.**

`vv file` — VCF, BAM, AnnData, Parquet, BED, FASTQ, JSON, Excel, SQLite and
[some forty more](#formats), plain or compressed. On a terminal it opens an
interactive viewer; in a pipe it prints text, TSV, JSON or Parquet. `vvg` is the
same reader in a desktop window. One static binary, no environment to activate.

![vv: a multi-sample VCF in the terminal viewer](docs/img/vv/vcf.svg)

![vvg: an AnnData obs table in the desktop viewer](docs/img/vvg/anndata.png)

More screenshots, one per format: **[docs/formats.md](docs/formats.md)**.

## Highlights

- **Any format, one command** — dispatched by extension or content; gzip, bgzip, zstd, bzip2 and xz on the fly; stdin and pipes; `https://`, `s3://` and `gs://` URLs ([remote files](docs/USAGE.md#remote-files-https-s3-gs)).
- **Terminal viewer** — scroll, search (`/`), filter (`&`), sort (`s`), column stats (`S`), record detail (`Enter`), tabs; a folding tree for JSON.
- **Desktop viewer** — [vvg](docs/vvg.md): the same views in a Qt6 window; table thumbnails in Dolphin, Nautilus, Nemo and Thunar; a Format page and Convert with vv in Dolphin.
- **Region queries** — `-r chr1:1000-2000` on indexed BAM / CRAM / VCF / BCF / BED / GFF / bigWig / FASTA (`.fai`), and Parquet with chrom / start / end columns.
- **Filter, select, sort, compute** — `--filter 'QUAL > 30 and (FILTER == "PASS" or FILTER is null)'`, `--select 'chr*,@numeric'`, `--sort POS:desc`, `--compute 'len=end-start'`.
- **Convert** — `--tsv`, `--csv`, `--json`, `--ndjson`, `--md`, `--parquet out.parquet`, `--arrow out.arrow`.
- **Large files** — reads only what the screen needs, so big Parquet, BAM and JSON files open without a full scan ([benchmarks](docs/BENCHMARKS.md)).
- **Summaries** — [`--info`](docs/USAGE.md#--info-how-a-file-is-stored) (how a file is stored: row groups, codecs, encodings, headers), `--schema`, `--describe`, `--seq-stats`, `--gt-stats`, `--contigs`, `--value-counts`.

## Formats

| Format | Extensions | |
|---|---|---|
| VCF / BCF | `.vcf` `.vcf.gz` `.bcf` | [screens](docs/formats.md#vcf--bcf) |
| BAM / CRAM / SAM, PAF | `.bam` `.cram` `.sam` `.paf` | [screens](docs/formats.md#bam--cram--sam--paf) |
| BED, ENCODE peaks, bedGraph | `.bed` `.narrowPeak` `.broadPeak` `.gappedPeak` `.bedGraph` `.bg` `.tagAlign` | [screens](docs/formats.md#bed-and-encode-peaks) |
| GFF / GTF | `.gff` `.gff3` `.gtf` | [screens](docs/formats.md#gff--gtf) |
| FASTA / FASTQ | `.fa` `.fasta` `.fna` `.faa` `.ffn` `.frn` `.fq` `.fastq` | [screens](docs/formats.md#fasta--fastq) |
| bigWig / bigBed / 2bit, wiggle | `.bw` `.bigWig` `.bb` `.bigBed` `.2bit` `.wig` | [screens](docs/formats.md#bigwig--bigbed--2bit--wig) |
| Picard interval lists and metrics | `.interval_list`, metrics files of any name | [screens](docs/formats.md#picard-interval-lists-and-metrics) |
| UCSC chain (liftOver), PSL | `.chain` `.psl` `.pslx` | [screens](docs/formats.md#chain-and-psl) |
| PLINK 1 genotypes | `.bed` with its `.bim` and `.fam` | [screens](docs/formats.md#plink-genotypes) |
| samtools mpileup | `.pileup` `.mpileup` `.pile` | [notes](docs/formats.md#mpileup) |
| BLAST / DIAMOND tabular | `.m8` `.blast6` `.outfmt6` | [notes](docs/formats.md#blast--diamond-tabular) |
| PLINK, BEDPE, pairs, GCT, MAF | `.bim` `.fam` `.pvar` `.psam` `.bedpe` `.pairs` `.gct` `.maf` | [notes](docs/formats.md#plink-and-tsv-layouts) |
| AnnData / MuData / HDF5 / Loom / 10x, FAST5, NetCDF-4 | `.h5ad` `.h5mu` `.h5` `.hdf5` `.loom` `.h5seurat` `.fast5` `.nc` `.nc4` | [screens](docs/formats.md#anndata--hdf5--loom--10x) |
| Zarr (AnnData / MuData, OME-Zarr, xarray) | `.zarr` `.zarr.zip` | [screens](docs/formats.md#zarr) |
| MatrixMarket | `.mtx` | [screens](docs/formats.md#matrixmarket) |
| NumPy | `.npz` `.npy` | [screens](docs/formats.md#numpy) |
| R data, incl. Seurat / SingleCellExperiment / sparse Matrix | `.rds` `.RData` `.rda` | [screens](docs/formats.md#r-data) |
| Cooler Hi-C, single-cell | `.cool` `.mcool` `.scool` | [screens](docs/formats.md#cooler-hi-c) |
| GenBank / EMBL | `.gb` `.gbk` `.gbff` `.genbank` `.embl` | [screens](docs/formats.md#genbank--embl) |
| Multiple sequence alignments: Stockholm, Clustal, PHYLIP, NEXUS, MSF, A2M / A3M, aligned FASTA, UCSC MAF (`.maf` starting with `##maf`) | `.sto` `.stk` `.stockholm` `.aln` `.clustal` `.clw` `.clustalw` `.phy` `.phylip` `.nex` `.nxs` `.nexus` `.msf` `.a2m` `.a3m` `.afa` `.afasta` | [screens](docs/formats.md#multiple-sequence-alignments) |
| Flow cytometry (FCS 2.0 - 3.2) | `.fcs` | [screens](docs/formats.md#flow-cytometry) |
| Nanopore POD5 | `.pod5` | [screens](docs/formats.md#nanopore-pod5) |
| Parquet, LociSSD | `.parquet` `.lociss` | [screens](docs/formats.md#parquet--arrow--orc) |
| Arrow IPC / Feather, ORC | `.arrow` `.arrows` `.feather` `.orc` | [screens](docs/formats.md#parquet--arrow--orc) |
| TSV / CSV | `.tsv` `.csv`, and a `.txt` or unknown extension with tab-separated columns | [screens](docs/formats.md#tsv--csv) |
| Excel / OpenDocument | `.xlsx` `.xlsm` `.ods` `.fods` | [screens](docs/formats.md#excel--ods--sqlite) |
| SQLite | `.sqlite` `.sqlite3` `.db` | [screens](docs/formats.md#excel--ods--sqlite) |
| DuckDB (optional, needs libduckdb) | `.duckdb` `.ddb` | [screens](docs/formats.md#duckdb) |
| JSON / NDJSON, GeoJSON, notebooks, HAR | `.json` `.ndjson` `.jsonl` `.geojson` `.ipynb` `.har` | [screens](docs/formats.md#json--ndjson) |
| Markdown | `.md` `.markdown` `.mdown` `.mkd` | [screens](docs/formats.md#markdown) |
| Plain text, logs | `.txt` `.text` `.log`, any other text file | [screens](docs/formats.md#plain-text-and-logs) |
| Directories, Hive datasets | `vv dir/` | [screens](docs/formats.md#directories-and-datasets) |

Text formats also read as `.gz` / `.bgz` / `.zst` / `.bz2` / `.xz`; `vv --formats` prints the
full capability table.

## Install

Linux packages for x86_64 and aarch64, a macOS tarball for Apple Silicon, and
for Windows an installer (`.msi`) and a portable `.zip` are on the
[releases page](https://github.com/balwierz/vv/releases/latest) (with `SHA256SUMS`):

```sh
# Debian / Ubuntu (arm64: replace amd64; vv-gui_*.deb adds vvg)
curl -LO https://github.com/balwierz/vv/releases/download/v1.41.0/vv_1.41.0-1_amd64.deb
sudo apt install ./vv_1.41.0-1_amd64.deb

# Fedora (vv-gui-*.rpm adds vvg)
sudo dnf install ./vv-*.rpm

# Any Linux, glibc ≥ 2.28: static binary
curl -L https://github.com/balwierz/vv/releases/download/v1.41.0/vv-1.41.0-linux-x86_64.tar.gz | tar -xz
sudo install vv-1.41.0-linux-x86_64/vv /usr/local/bin/

# Arch Linux: AUR (vv-gui adds vvg)
yay -S vv vv-gui
```

macOS tarball, Windows (installer or portable zip), the AUR without a helper, building from source and the GUI build:
[INSTALL.md](INSTALL.md).

## Quick start

```sh
vv calls.vcf.gz                                   # interactive viewer (q quits, H help)
vv -n 20 peaks.parquet                            # first 20 rows as a table
vv -r chr17:43044295-43125483 reads.bam           # region query
vv --tab obs --filter 'cell_type == "B"' pbmc.h5ad
vv --filter 'MAPQ >= 30' --select QNAME,POS,MAPQ --tsv reads.bam > hits.tsv
vv --parquet out.parquet table.csv.gz             # convert
vv --describe data.parquet                        # per-column statistics
zcat big.tsv.gz | vv -                            # from a pipe
```

## Documentation

- [Formats gallery](docs/formats.md) — what each format looks like in vv and vvg
- [User manual](docs/USAGE.md) — every mode and flag with examples (`man vv` once installed)
- [vvg](docs/vvg.md) — the desktop viewer and the KDE integration
- [INSTALL.md](INSTALL.md) · [CHANGELOG.md](CHANGELOG.md) · [CONTRIBUTING.md](CONTRIBUTING.md)

## Citation, license

Cite with `vv --cite` (text and BibTeX) or [`CITATION.cff`](CITATION.cff) ("Cite this repository" on GitHub).
MIT licensed ([LICENSE](LICENSE)); links Apache Arrow (Apache 2.0), htslib,
ncurses and compression libraries. Bug reports and pull requests
are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md), the
[Code of Conduct](CODE_OF_CONDUCT.md) and [SECURITY.md](SECURITY.md).
