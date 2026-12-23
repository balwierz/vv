# RPM spec for vv (CLI/TUI) + vv-gui (Qt6/KDE desktop viewer).
#
# BuildRequires use Fedora package names (Fedora 43+). EL8/EL9 are not usable
# build targets — EPEL carries Arrow 8/9 there, far older than the Arrow 20-23
# vv is developed against; see INSTALL.md.
#
# xlsxio is a hard dependency that no distro packages (not Fedora, not EPEL,
# not Debian — see INSTALL.md). Source1 is built here as a PIC static archive
# and linked into vv and libvvcore, so neither binary RPM grows a runtime
# dependency no repository could satisfy. PIC is load-bearing, not habit: the
# KF6 plugins are shared objects and libvvcore (with xlsxio inside) links
# into them.
#
# The CI build overrides Version with the value in CMakeLists.txt (see
# packaging/rpm/build-rpm.sh); keep the Version below current anyway for
# standalone `rpmbuild` users — it is in CONTRIBUTING.md's version-bump table.
#
# Debug packages are disabled: the project's own Release rule strips vv at
# build time (POST_BUILD --strip-all), so debuginfo extraction would find
# nothing there and fail the build.
%global debug_package %{nil}
%global xlsxio_version 0.2.36

Name:           vv
Version:        1.39.1
Release:        1%{?dist}
Summary:        Universal data/genomic file viewer (Parquet, Arrow, HDF5, BAM, VCF, BED, …)
License:        MIT
URL:            https://github.com/balwierz/vv
Source0:        %{url}/archive/refs/tags/v%{version}.tar.gz#/%{name}-%{version}.tar.gz
Source1:        https://github.com/brechtsanders/xlsxio/archive/refs/tags/%{xlsxio_version}.tar.gz#/xlsxio-%{xlsxio_version}.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  cmake
BuildRequires:  pkgconf-pkg-config
BuildRequires:  libarrow-devel
BuildRequires:  parquet-libs-devel
%if 0%{?fedora} >= 44
# Arrow >= 21 split the compute kernels into their own package; without it
# the LociSSD region filter aborts at runtime with "No function registered".
BuildRequires:  libarrow-compute-devel
%endif
BuildRequires:  htslib-devel
BuildRequires:  ncurses-devel
BuildRequires:  hdf5-devel
BuildRequires:  sqlite-devel
BuildRequires:  expat-devel
BuildRequires:  zlib-devel
BuildRequires:  xz-devel
BuildRequires:  bzip2-devel
BuildRequires:  blosc-devel
BuildRequires:  minizip-ng-compat-devel
# GUI:
BuildRequires:  qt6-qtbase-devel
BuildRequires:  extra-cmake-modules
BuildRequires:  kf6-kio-devel
BuildRequires:  kf6-kcoreaddons-devel
BuildRequires:  kf6-kfilemetadata-devel
BuildRequires:  kf6-kparts-devel

Provides:       bundled(xlsxio) = %{xlsxio_version}

%description
vv opens Parquet, Arrow/Feather, HDF5/AnnData, NumPy .npz, spreadsheets,
SQLite, and the common genomic table formats from the terminal — a fast
table view with sort, filter, regex search, per-column stats, and a
chunk-lazy ncurses TUI.

%package gui
Summary:        Qt6/KDE desktop viewer for vv + Dolphin integration
Requires:       %{name}%{?_isa} = %{version}-%{release}
Provides:       bundled(xlsxio) = %{xlsxio_version}

%description gui
A windowed Qt6 viewer (vvg) backed by the same reader core as the CLI, plus
KF6 plugins giving Dolphin table-snapshot thumbnails and Information-Panel
metadata for the supported formats.

%prep
%autosetup
tar xf %{SOURCE1}

%build
# xlsxio first — static, PIC (see header), installed to a scratch prefix so
# the lib lands at a predictable lib/ vs lib64/ path either way.
# CMAKE_POLICY_VERSION_MINIMUM: xlsxio 0.2.36 declares
# cmake_minimum_required(VERSION 2.6), and Fedora 44+ ships CMake 4, which
# refuses to configure anything below 3.5 without this override.
cmake -S xlsxio-%{xlsxio_version} -B xlsxio-bld \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DCMAKE_INSTALL_PREFIX=$PWD/xlsxio-local \
    -DBUILD_STATIC=ON -DBUILD_SHARED=OFF \
    -DBUILD_TOOLS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOCUMENTATION=OFF \
    -DWITH_LIBZIP=OFF -DWITH_MINIZIP=ON
cmake --build xlsxio-bld %{?_smp_mflags}
cmake --install xlsxio-bld
XLSXIO_A="$(echo $PWD/xlsxio-local/lib*/libxlsxio_read.a)"

# Preseeding XLSXIO_STATIC / XLSXIO_INCLUDE_DIR short-circuits the project's
# find_library/find_path — the cache variables are honoured as-is.
%cmake -DVV_BUILD_GUI=ON \
    -DXLSXIO_STATIC:FILEPATH="$XLSXIO_A" \
    -DXLSXIO_INCLUDE_DIR:PATH=$PWD/xlsxio-local/include
%cmake_build

%install
# The project's CMake install rules cover everything, GUI included: vv, the
# vh symlink, man page, completions, vvg, the KF6 plugins and the
# desktop/MIME/AppStream/icon assets.
%cmake_install

%files
%license LICENSE
%{_bindir}/vv
%{_bindir}/vh
%{_mandir}/man1/vv.1*
%{_datadir}/bash-completion/completions/vv
%{_datadir}/fish/vendor_completions.d/vv.fish
%{_datadir}/zsh/site-functions/_vv

%files gui
%license LICENSE
%{_bindir}/vvg
%{_bindir}/vv-convert
%{_bindir}/vv-thumbnailer
%{_libdir}/qt6/plugins/kf6/thumbcreator/vvthumbnail.so
%{_libdir}/qt6/plugins/kf6/kfilemetadata/vvextractor.so
%{_libdir}/qt6/plugins/kf6/parts/vvpart.so
%{_libdir}/qt6/plugins/kf6/propertiesdialog/vvproperties.so
%{_datadir}/applications/org.vv.Viewer.desktop
%{_metainfodir}/org.vv.Viewer.metainfo.xml
%{_datadir}/mime/packages/vv-formats.xml
%{_datadir}/icons/hicolor/scalable/apps/vv.svg
%{_datadir}/kio/servicemenus/vv-convert.desktop
%{_datadir}/thumbnailers/vv.thumbnailer

%changelog
* Wed Dec 23 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.39.1-1
- Update to 1.39.1: fixes for wrong results in filters, sorting, regions,
  quoted text, AnnData, SQLite, R matrices and pileups, and for crashes of vvg
  and the terminal viewer.
* Mon Dec 07 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.39.0-1
- Update to 1.39.0: vvg zooms its data views (Ctrl++, Ctrl+-, Ctrl+0), has
  keys for tabs, the previous Find match and the cursor column, and a
  Settings dialog (Ctrl+,) for the font, row spacing, digit grouping, column
  widths, changed files and the memory limits.
* Fri Dec 04 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.38.0-1
- Update to 1.38.0: a long list, map or struct cell is formatted only as
  far as the table, the viewer or vvg shows it (a Parquet file of 1,920-float
  vectors opens in vvg in 0.08 s instead of 1.7 s and scrolls without lag);
  vvg keeps the text of the cells on screen between paints.
* Thu Dec 03 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.37.0-1
- Update to 1.37.0: wrapped rows in the viewer (w); region queries read
  by Parquet page index, LociSSD formats 3 and 5; AnnData CSC matrices
  show every row, wide transposes spill to a scratch file; .npz inflate
  checkpoints; -n exports written a block at a time; HDF5 chunk cache
  sized per dataset; Ctrl-C ends the viewer in the middle of a read;
  malformed ORC footers reported instead of aborting.
* Sun Nov 22 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.36.0-1
- Update to 1.36.0: vv.* provenance metadata in Parquet / Arrow output;
  --fingerprint, --check and --diff; --types for CSV / TSV columns;
  --bins for bigWig; viewer :w, :region, Y, Z, counts and marks;
  colorblind and mono themes; memory-bounded NumPy, ODS, Cooler,
  bigWig / bigBed and --samples long readers; Parquet fixed-size list
  fixes on Arrow <= 24.
* Wed Nov 04 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.35.0-1
- Update to 1.35.0: --info file details for every format (Parquet row
  groups, encodings, codecs; VCF / BAM headers; HDF5 storage; ...); vvg
  Details > File; Dolphin Properties Format page and Convert with vv
  service menu (vv-convert); vv-thumbnailer for GNOME, Nemo, Caja, Thunar.
* Tue Nov 03 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.34.0-1
- Update to 1.34.0: --compute row-wise columns; --on-bad-row and
  --bad-rows for text tables; matrix tabs (AnnData, Zarr, HDF5, Loom, 10x,
  R sparse) hold every row and column; vvg reads only the columns near the
  view on wide tables; Parquet footer row count; corrupt Parquet rejected.
* Sat Oct 24 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.33.0-1
- Update to 1.33.0: multiple sequence alignments (Stockholm, Clustal,
  PHYLIP, NEXUS, MSF, A2M / A3M, aligned FASTA, UCSC MAF); repeated --sort;
  --index and a CRAM's reference from the config; vvg: large-file memory
  limits, Build Index, CRAM reference, palette, cell filters, multi-key
  sort, Reload, sessions, frozen columns; KDE KPart and Properties page.
* Wed Oct 21 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.32.0-1
- Update to 1.32.0: delimited text parsed in small blocks on the -@ threads
  (sites-only VCF reads skip sample fields; VCF QUAL / sample types pinned);
  vvg reads tabs lazily and in the background; TUI marks and Markdown in the
  TUI; HDF5 / IPC / Parquet-directory reader fixes.

* Tue Oct 20 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.31.1-1
- Update to 1.31.1: vvg shows tables of more than ~93 M rows (row-header
  overflow) and summarises large tables' columns only on request; AnnData
  summary built lazily and sized without walking unfiltered chunk indexes;
  the TUI draws the column cut at the right edge; Threads linked on old
  glibc.

* Wed Oct 14 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.31.0-1
- Update to 1.31.0: remote input over https / s3 / gs through htslib,
  FASTA -r with a .fai index, --cite, a histogram in the TUI stats popup and
  vvg's Column tab; configure no longer fetches mimalloc; vvg opens on the
  first tab of the first file.

* Sat Oct 10 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.30.0-1
- Update to 1.30.0: faster exports on several threads (byte-identical
  output); --tail / --sample / --distinct hold only their result; filters
  evaluated on column arrays; HDF5 / Zarr float32 stays float32; fixes for
  blank rows in sorted TUI views, vvg sort / find on long streams, VCF / GFF
  with numeric chromosome names and GFF3 ### lines.

* Fri Oct 09 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.29.0-1
- Update to 1.29.0: Windows build (MSYS2) and MSI installer; vv -i with no
  terminal no longer spins; vvg moves the cursor to a clicked column header,
  keeps the cursor column across sort / filter / find, tints it and shows its
  position in the Column tab with a link back to it.

* Thu Oct 08 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.28.0-1
- Update to 1.28.0: --describe reports std and percentiles (--percentiles);
  --value-counts with shares and TSV / JSON output; vvg sums the selected
  cells in the status bar and summarises the cursor column in a Column tab
  computed in the background; HDF5 calls serialised across threads (vvg
  export crash).

* Wed Oct 07 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.27.0-1
- Update to 1.27.0: new formats — Zarr v2 / v3 stores, DuckDB (when built
  with libduckdb), Nanopore POD5, GenBank / EMBL, Cooler .cool / .mcool /
  .scool, R .rds / .RData including lists and S4 objects (Seurat,
  SingleCellExperiment, sparse Matrix), UCSC wiggle, MuData, BLAST tabular;
  bzip2 / xz input; NumPy string and datetime arrays; vvg JSON tree, Find
  and --samples / --matrix; MIME types and Dolphin plugins for the new
  formats; static binary finds the system terminfo.

* Fri Oct 02 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.26.1-1
- Update to 1.26.1: JSON tree strings no longer drawn black on black with
  the wide ncurses library; AnnData -n with --filter / --sort ranges over
  every row; an empty filter result prints the table header; the stats
  popup no longer truncates values; first-frame blank columns fixed.

* Fri Oct 02 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.26.0-1
- Update to 1.26.0: JSON documents open in a folding tree viewer on a
  terminal (jq paths, search, copy, previews, t for the table view); on a
  pipe they print re-indented, or as path = value lines with --json-paths;
  JSON on stdin is recognised by its content; JSON tables no longer open
  blank in the table viewer.

* Thu Oct 01 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.25.0-1
- Update to 1.25.0: multi-sample VCF / BCF samples as typed structs
  (--samples struct|long|text); --matrix long for HDF5 / AnnData / Loom /
  Cell Ranger matrices; whole-matrix exports instead of previews; .fods;
  .bgz; Arrow IPC streams; PLINK tables; BEDPE / pairs / GCT / MAF; --seq-stats;
  --flatten; per-row-group --stats; PAF --tags; heatmaps in iTerm2 / WezTerm;
  TUI line editing and value counts; read errors reported by every mode.

* Tue Sep 29 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.24.0-1
- Update to 1.24.0: Cell Ranger HDF5, 10x / STARsolo matrix directories,
  MatrixMarket .mtx, Loom and AnnData .raw / obsp / varp open as labelled
  tabs; --filter gains date literals, `in @file`, has / lacks bit flags and
  backtick-quoted names; --pileup applies samtools mpileup's default filters;
  --json writes nested values as JSON; the TUI opens with --filter / --select /
  --sort applied; floats export without rounding; vvg gains export, smooth
  scrolling and attribute expansion; KDE / freedesktop MIME types.
* Mon Sep 21 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.23.0-1
- Update to 1.23.0: LZF-compressed HDF5 / AnnData files (h5py compression="lzf")
  are read; an HDF5 dataset that cannot be decoded is reported with the
  missing filter named instead of being shown as zeros; AnnData layers, obsm
  and varm entries stored as CSR/CSC sparse matrices open.
* Thu Sep 04 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.22.0-1
- Update to 1.22.0: CSV/TSV files written by R's write.table()/write.csv() read
  correctly (unnamed row-names/index column, missing values as null); new
  -d/--in-delimiter sets the input field separator (space/semicolon/pipe, incl.
  R's default write.table() .txt); header detection for CSV/TSV without a header
  row, with --header auto|on|off; and a genuine trailing ellipsis in cell data
  is no longer dimmed as a truncation marker.
* Tue Sep 01 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.20.0-1
- Update to 1.20.0: shell completion now completes a file's columns and tabs
  (--select, --tab, --filter, ...); the Qt viewer gains a proper application
  icon and a Wayland-correct app id. Fixes: bigWig/bigBed reads no longer stop
  at 32768 intervals per chromosome; filtering a dictionary/categorical column
  works; headerless CSVs keep leading-zero IDs; several markdown rendering
  fixes; and a few smaller data-integrity fixes.
* Wed Aug 26 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.19.0-1
- Update to 1.19.0: the Qt viewer and the interactive TUI size table columns to
  their content at open; --schema and --no-interactive show every tab of a
  multi-tab file (AnnData / Excel / SQLite / HDF5 / NPZ) instead of only the
  first; -t / --table is a short alias for --no-interactive.

* Mon Aug 24 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.7-1
- Update to 1.18.7: memory-safety hardening across the HDF5, bigWig/bigBed,
  BAM pileup, Arrow IPC/ORC and LociSSD readers — crafted or unusual files that
  could crash, over-read a buffer or return a wrong answer are now handled or
  rejected cleanly; --validate reports a null/non-integer coordinate instead of
  aborting.

* Thu Aug 20 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.6-1
- Update to 1.18.6: AnnData files written before anndata 0.8 now show their
  categories instead of integer codes, and obs/var no longer cap --count,
  --unique or a --parquet/--arrow export at the 1000-row preview.

* Fri Aug 14 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.5-1
- Update to 1.18.5: the config file gains background / max_col_width /
  threads keys, and --theme no longer discards the rest of the config.

* Thu Aug 13 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.4-1
- Update to 1.18.4: a late terminal reply (OSC 11 background query answered
  slowly, e.g. by web consoles) no longer quits the TUI as a phantom Esc.

* Tue Aug 11 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.3-1
- Update to 1.18.3 (adds the Debian testing/sid flavor of the vv-gui .deb;
  the RPMs themselves are unchanged).

* Tue Aug 11 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.2-1
- Update to 1.18.2 (adds the Debian 13 flavor of the vv-gui .deb; the RPMs
  themselves are unchanged).

* Mon Aug 10 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.1-1
- Update to 1.18.1 — the first release that publishes these RPMs (alongside
  the Ubuntu vv-gui .deb and vvg in the macOS tarball).

* Mon Aug 10 2026 Piotr Balwierz <piotr.balwierz@genomika.ai> - 1.18.0-1
- Built and published from release CI (fedora:latest, x86_64 + aarch64).
- xlsxio bundled as a PIC static archive (no distro packages it); mimalloc
  bundled via FetchContent as always. Both declared with bundled() Provides.
- BuildRequires completed (expat, minizip-ng-compat, zlib, git, pkgconf;
  libarrow-compute-devel on Fedora 44+) — the spec had rotted at 1.9.0.
- Shell completions packaged; GUI files now come from the project's own
  CMake install rules instead of spec-side install commands.

* Mon Jun 02 2026 Piotr Balwierz <noreply@github.com> - 1.8.2-1
- Split CLI (vv) and Qt6/KDE GUI (vv-gui) packages.
