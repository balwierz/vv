# Installing `vv`

Prebuilt packages cover most users; build-from-source is below.

## Prebuilt binaries

Every tagged release publishes, for **x86_64** and **aarch64**:

| Asset | What it is |
|---|---|
| `vv-<ver>-linux-<arch>.tar.gz` | static binary, no runtime dependencies |
| `vv_<ver>-1_<deb-arch>.deb` | Debian package (same static binary) |
| `vv-gui_<ver>-1+ubuntu24.04_<deb-arch>.deb` | Qt6 GUI (`vvg`) for Ubuntu 24.04 |
| `vv-gui_<ver>-1+debian13_<deb-arch>.deb` | Qt6 GUI for Debian 13 — **with the KF6 Dolphin plugins** |
| `vv-gui_<ver>-1+debianforky_<deb-arch>.deb` | Qt6 GUI for Debian testing/sid (rebuilt against current testing at every release; missing from a release whose testing build failed) |
| `vv-<ver>-1.fc<NN>.<arch>.rpm` | Fedora package — CLI, deps from the Fedora repos |
| `vv-gui-<ver>-1.fc<NN>.<arch>.rpm` | Fedora package — Qt6 GUI **with the KF6 Dolphin plugins** |
| `vv-<ver>-macos-arm64.tar.gz` | Apple Silicon `vv` + `vvg`; **not** static — needs the Homebrew deps |
| `vv-<ver>-windows-x86_64.msi` | Windows 10 / 11 installer: `vv` + `vvg` with their DLLs (from 1.29.0) |
| `vv-<ver>-windows-x86_64.zip` | the same files, portable: unzip and run, no installation (from 1.34.0) |
| `SHA256SUMS` | checksums for everything above |

Replace `1.39.0` below with the
[latest release](https://github.com/balwierz/vv/releases/latest) if newer.

### Debian / Ubuntu

```sh
curl -LO https://github.com/balwierz/vv/releases/download/v1.39.0/vv_1.39.0-1_amd64.deb
sudo apt install ./vv_1.39.0-1_amd64.deb        # use arm64 on ARM
```

The package installs `/usr/bin/vv`, the man page and the shell completions.

The Qt6 GUI ships as its own package, in three flavors — **Ubuntu 24.04**,
**Debian 13** and **Debian testing** (the `+ubuntu24.04` / `+debian13` /
`+debianforky` in the filename: a GUI links the distro's shared Qt6, so
unlike the CLI `.deb` it cannot be portable, and the distros' library
package names differ). Apache Arrow/Parquet and libxlsxio (which no archive
of theirs carries)
are bundled inside the package under `/usr/lib/vv-gui`; everything else
resolves from the standard archive, so **no third-party apt repository is
needed**:

```sh
curl -LO https://github.com/balwierz/vv/releases/download/v1.39.0/vv-gui_1.39.0-1+ubuntu24.04_amd64.deb
sudo apt install ./vv-gui_1.39.0-1+ubuntu24.04_amd64.deb   # use arm64 on ARM
```

On Debian:

```sh
curl -LO https://github.com/balwierz/vv/releases/download/v1.39.0/vv-gui_1.39.0-1+debian13_amd64.deb
sudo apt install ./vv-gui_1.39.0-1+debian13_amd64.deb      # use arm64 on ARM
```

Debian 13 packages KF6, so the Debian flavors — unlike the Ubuntu one, since
Ubuntu 24.04 has no KF6 — also carry the Dolphin thumbnailer /
KFileMetaData plugins.

On Debian **testing/sid**, the `+debian13` package does not install: the
bundled Arrow's transitive dependencies (`libthrift-*`, `libabsl*`,
`libxml2*`, `libicu*`) are pinned under stable's package names, which
testing renames on every soname bump. Use the `+debianforky` flavor
instead — it is rebuilt against whatever testing currently calls those
libraries:

```sh
curl -LO https://github.com/balwierz/vv/releases/download/v1.39.0/vv-gui_1.39.0-1+debianforky_amd64.deb
sudo apt install ./vv-gui_1.39.0-1+debianforky_amd64.deb   # use arm64 on ARM
```

vv 1.37.0, 1.38.0 and 1.39.0 have no `+debianforky` package, so the
command above returns 404 for them: on their release days Apache Arrow's
`libparquet2600` for testing depended on `libthrift-0.24.0`, which testing
did not carry, and the package could not be built.

Testing keeps moving between vv releases, so if apt objects, grab the
newest release or rebuild locally:

```sh
docker run --rm -v "$PWD:/mnt" -w /mnt debian:testing \
  bash packaging/debian/build-gui-deb-in-container.sh .
```

Every flavor installs `/usr/bin/vvg` plus the desktop entry, MIME types and
icon. If you want the Dolphin plugins on a distro whose flavor lacks them,
use the Fedora RPM (below), the Arch split package, or a source build with
`-DVV_BUILD_GUI=ON`.

### Fedora

Both RPMs install with their dependencies straight from the Fedora repos —
Fedora carries Arrow, Qt6, KF6, htslib and HDF5, so unlike the Ubuntu `.deb`
no private shared libraries ride along. (xlsxio, which no distro packages,
is built in statically — joining libBigWig and md4c, the statics
every vv build links.) Like the Debian 13 `.deb`, the `vv-gui` RPM carries
the Dolphin thumbnailer / KFileMetaData plugins. The `fc<NN>` in the
filename is the Fedora release the RPMs were built for; on another Fedora,
rebuild with `packaging/rpm/build-rpm.sh` instead. Grab both `.rpm`s from the
[latest release](https://github.com/balwierz/vv/releases/latest), then:

```sh
sudo dnf install ./vv-*.rpm        # CLI + GUI in one transaction
```

### Static binary (any modern Linux)

```sh
base=https://github.com/balwierz/vv/releases/download/v1.39.0
arch=x86_64    # aarch64 on ARM (AWS Graviton, Raspberry Pi 5, …)

curl -LO $base/vv-1.39.0-linux-$arch.tar.gz
curl -LO $base/SHA256SUMS
sha256sum --check --ignore-missing SHA256SUMS

tar -xzf vv-1.39.0-linux-$arch.tar.gz
sudo install vv-1.39.0-linux-$arch/vv /usr/local/bin/
```

Requires glibc ≥ 2.28 (RHEL/Rocky/AlmaLinux 8+, Debian 10+, Ubuntu 18.04+).
Arrow, Parquet, htslib, HDF5, SQLite, ncurses and the compression stack are
all linked statically. Its htslib has no libcurl, so this binary (and the
`.deb` built from it) does not read `https://` / `s3://` / `gs://` URLs; the
builds against a system htslib do (`vv --formats` shows which).

### Arch Linux

The [`vv`](https://aur.archlinux.org/pkgbase/vv) package base in the AUR is a
split package: `vv` (CLI/TUI) and `vv-gui` (the Qt6 desktop viewer plus the
Dolphin thumbnailer and metadata plugins). One build produces both. With an
AUR helper, which also builds the AUR-only dependencies `htslib` and `xlsxio`:

```sh
yay -S vv                      # CLI only
yay -S vv vv-gui               # CLI + GUI (paru -S works the same)
```

Without a helper, build the two dependencies first — `makepkg -s` resolves
dependencies with `pacman -S`, which never looks at the AUR — then `vv`:

```sh
for p in htslib xlsxio vv; do
  git clone https://aur.archlinux.org/$p.git
done
(cd htslib && makepkg -si) && (cd xlsxio && makepkg -si)
cd vv && makepkg -s                              # one build, both packages
sudo pacman -U vv-*.pkg.tar.zst                  # CLI only
sudo pacman -U vv-*.pkg.tar.zst vv-gui-*.pkg.tar.zst   # CLI + GUI
```

`makepkg -i` installs *every* member of a split package's `pkgname` array
and there is no flag to pick one, so install the built package files
directly if you only want the CLI.

The AUR name `vv` belonged to a terminal image viewer up to its 3.2-1; that
project is now `moderncore`. Upgrading from it prints a warning.

The AUR copy is `packaging/arch/PKGBUILD` from this repository. It builds the
**tagged release tarball it pins**, not your working tree. To package local
changes, bump `pkgver` there and re-run `updpkgsums` (from `pacman-contrib`),
or use the source build below.

### Windows

Run `vv-<ver>-windows-x86_64.msi`. It installs `vv` and `vvg` to
`C:\Program Files\vv`, adds that folder to the system `PATH` (open a new
terminal afterwards), and puts *vv Viewer* (`vvg`) in the Start menu;
uninstall from *Settings ▸ Apps*. Everything it needs is inside — no MSYS2,
Qt or Python. The package is **not code-signed**, so SmartScreen shows
"Windows protected your PC" on the first run: *More info ▸ Run anyway*. Check
it against `SHA256SUMS` first (`Get-FileHash vv-*.msi` in PowerShell).

The installer also lists *vv Viewer* under Explorer's *Open with* for the
file types vv reads (`.parquet`, `.h5ad`, `.bam`, `.vcf`, `.csv`, …). It
does not change any type's default program: a `.csv` still opens in Excel on
double-click. For a type no program owns, such as `.parquet`, Windows asks
once which program to use. Uninstalling removes the entries.

Without installing — no administrator rights, a locked-down machine, a USB
stick — use `vv-<ver>-windows-x86_64.zip` instead: unzip it anywhere and run
`vvg.exe` or `vv.exe` from the folder (add it to your user `PATH` to type
`vv` in any terminal). It holds the same files as the MSI. vvg keeps its
settings and cache where the installed one does (the registry,
`%LOCALAPPDATA%\vv`); to remove it, delete the folder. If Windows blocks the
unsigned files, *Properties ▸ Unblock* the zip before extracting it.

On Windows, vv prints tables and documents but has no interactive terminal
viewer (`-i` is ignored with a note); `vvg` is the interactive viewer. File
names may use any characters (vv runs with UTF-8 as its code page, Windows 10
1903 or later).

### Not currently published

`packaging/` also carries Bioconda and Homebrew recipes, but **no package
exists on those channels yet** — they are prepared, not published. Use the
`.deb`, the RPM, the static tarball, or a source build.

## Build from source

### Requirements

Every item below is a **hard** dependency — CMake aborts at configure time if
any is missing. There is no partial build.

- CMake ≥ 3.16
- GCC ≥ 10 or Clang ≥ 12 (C++20), and `pkg-config` (htslib is found only via it)
- Apache Arrow + Parquet development libraries (Arrow ≥ 20 recommended)
- htslib, ncurses, zlib, SQLite3
- HDF5, expat, minizip
- libxlsxio — **not packaged by any major distribution**; see below

libBigWig and md4c are vendored under `vendored/` and need no packages.
Optional and auto-detected: Arrow's ORC adapter, KF6 for the GUI plugins, and
libduckdb ≥ 1.5.6 for `.duckdb` files (`duckdb` on Arch and Homebrew; elsewhere
unpack DuckDB's `libduckdb-<os>-<arch>.zip` release and point
`CMAKE_PREFIX_PATH` at it; `-DVV_WITH_DUCKDB=OFF` skips the detection). The static
release binary and the AUR package are built without DuckDB.

### Debian / Ubuntu

Arrow and Parquet are **not** in Debian ≤ trixie or Ubuntu ≤ 25.04 — add
Apache's own repository first. (Skip that step on Debian forky/sid or
Ubuntu 26.04+, where the distro carries them.)

```sh
sudo apt-get install -y \
  cmake g++ git pkg-config \
  libncurses-dev libhts-dev libsqlite3-dev zlib1g-dev \
  libexpat1-dev libminizip-dev libhdf5-dev liblzma-dev libbz2-dev libblosc-dev

sudo apt-get install -y ca-certificates lsb-release wget
wget https://packages.apache.org/artifactory/arrow/$(lsb_release --id --short | tr 'A-Z' 'a-z')/apache-arrow-apt-source-latest-$(lsb_release --codename --short).deb
sudo apt-get install -y ./apache-arrow-apt-source-latest-$(lsb_release --codename --short).deb
sudo apt-get update
sudo apt-get install -y libarrow-dev libparquet-dev
```

> **Note** — `libhts-dev` depends on `libcurl4-gnutls-dev` while Apache's
> `libarrow-dev` depends on `libcurl4-openssl-dev`, and the two conflict.
> Install `libhts-dev` first on a clean system; if apt reports a conflict,
> `sudo apt-get remove libcurl4-openssl-dev` and retry.

### Fedora / RHEL / Rocky / AlmaLinux

Prebuilt RPMs for the current Fedora are published with each release (see
[Fedora](#fedora) above). To build from source instead:

```sh
# Fedora 43+
sudo dnf install cmake gcc-c++ git pkgconf-pkg-config \
    libarrow-devel parquet-libs-devel htslib-devel ncurses-devel \
    hdf5-devel sqlite-devel expat-devel zlib-devel minizip-ng-compat-devel xz-devel bzip2-devel blosc-devel

# Fedora 44+ additionally (Arrow ≥ 21 split the compute kernels out):
sudo dnf install libarrow-compute-devel
```

RHEL, AlmaLinux and Rocky need **EPEL and CRB** enabled first — Arrow,
Parquet, htslib, HDF5 and minizip come from EPEL, and EPEL's `libarrow-devel`
pulls `utf8proc-devel`, which lives only in CRB:

```sh
sudo dnf install epel-release dnf-plugins-core
sudo dnf config-manager --set-enabled crb     # EL8: --set-enabled powertools
sudo dnf install cmake gcc-c++ git pkgconf-pkg-config \
    libarrow-devel parquet-libs-devel htslib-devel ncurses-devel \
    hdf5-devel sqlite-devel expat-devel zlib-devel minizip-devel xz-devel bzip2-devel blosc-devel
```

On EL10 minizip is `minizip-ng-compat-devel` instead. **EL8 and EL9 are not
usable build targets**: EPEL carries Arrow 8.0.1 and 9.0.0 there, far older
than the Arrow 20–23 vv is developed against. Use the static tarball.

### Arch

See the Arch Linux section above — `htslib` and `xlsxio` come from the AUR.

```sh
sudo pacman -S --needed base-devel git cmake arrow ncurses zlib xz bzip2 blosc \
                        hdf5 sqlite expat minizip
paru -S htslib xlsxio
```

`arrow` supplies Parquet too (it `provides=parquet-cpp`).

### libxlsxio (every Linux distro)

`libxlsxio` is not packaged in Debian, Ubuntu, Fedora or EPEL under any name,
and it is a hard dependency. Build it from source:

```sh
curl -fsSL -o xlsxio.tar.gz https://github.com/brechtsanders/xlsxio/archive/refs/tags/0.2.36.tar.gz
tar xf xlsxio.tar.gz
cmake -S xlsxio-0.2.36 -B xlsxio-bld -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr/local -DBUILD_SHARED=ON -DBUILD_STATIC=OFF \
  -DBUILD_TOOLS=OFF -DBUILD_EXAMPLES=OFF -DBUILD_DOCUMENTATION=OFF \
  -DWITH_LIBZIP=OFF -DWITH_MINIZIP=ON
cmake --build xlsxio-bld -j$(nproc)
sudo cmake --install xlsxio-bld && sudo ldconfig
```

### Optional: Qt6 GUI (`-DVV_BUILD_GUI=ON`)

On Ubuntu 24.04 there is a prebuilt `vv-gui` `.deb` (see
[Debian / Ubuntu](#debian--ubuntu) above), and the macOS release tarball
ships `vvg` prebuilt; everywhere else, build it:

```sh
sudo apt-get install -y qt6-base-dev extra-cmake-modules            # Debian/Ubuntu
sudo pacman -S qt6-base extra-cmake-modules                          # Arch
brew install qt                                                      # macOS
```

The Dolphin thumbnailer, KFileMetaData and Properties-page plugins and the
KPart additionally need KF6, and are skipped with a status message if it is
absent. The KF6 dev packages need Debian 13 (trixie)+ or Ubuntu 25.10+ — they
are not in Ubuntu 24.04:

```sh
sudo apt-get install -y libkf6kio-dev libkf6coreaddons-dev libkf6filemetadata-dev libkf6parts-dev
sudo pacman -S kio kcoreaddons kfilemetadata kparts                   # Arch
```

### macOS

Apple Silicon binaries are published with each release (see the table at the
top) — the tarball carries both `vv` and the Qt6 GUI `vvg`, and neither is
static: install the Homebrew deps below, plus `qt` if you use `vvg`. The full
test suite (CLI and GUI, offscreen) runs on macOS in CI. To build from source:

```sh
brew install cmake apache-arrow htslib ncurses xlsxio expat minizip hdf5 xz c-blosc
```

Every one of those lives under its own prefix, so **each has to be named**.
Listing only some of them is the usual failure: `ncurses` in particular is
**keg-only**, so leaving it out silently resolves to Apple's bundled ncurses
5.7, which lacks `set_escdelay()` and `BUTTON5_PRESSED`. CMake now stops with
an explanation when that happens rather than emitting undefined-identifier
errors.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$(brew --prefix apache-arrow);$(brew --prefix htslib);\
$(brew --prefix ncurses);$(brew --prefix xlsxio);$(brew --prefix expat);\
$(brew --prefix minizip);$(brew --prefix hdf5)"
cmake --build build -j$(sysctl -n hw.ncpu)
```

Two platform limitations, both reported honestly at runtime rather than
silently:

- **ORC is unavailable.** Homebrew's `apache-arrow` is built without the ORC
  adapter, so `vv file.orc` says "compiled without Apache ORC support".
- **Intel Macs are not published.** `macos-latest` is Apple Silicon; an Intel
  Mac builds from source with the same commands.

Unlike the Linux tarball, the macOS one is **not** a static binary — it links
the Homebrew libraries above, so install them before running it.

### Windows (MSYS2)

To build from source: vv and vvg build natively with
[MSYS2](https://www.msys2.org/)'s UCRT64 environment (MinGW-w64 GCC; htslib
does not build with MSVC), and CI builds and tests them on every push. In the
*MSYS2 UCRT64* shell:

```sh
pacman -S --needed git mingw-w64-ucrt-x86_64-{toolchain,cmake,ninja,pkgconf} \
  mingw-w64-ucrt-x86_64-{arrow,htslib,hdf5,sqlite3,xlsxio,minizip,expat,zlib,xz,bzip2,blosc} \
  mingw-w64-ucrt-x86_64-{qt6-base,qt6-svg}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVV_BUILD_GUI=ON
cmake --build build
```

`build/vv.exe` and `build/gui/vvg.exe` link the MSYS2 DLLs, so run them from
that shell (or with `C:\msys64\ucrt64\bin` on `PATH`). To build the MSI as
CI does, stage the install tree and run [WiX](https://wixtoolset.org/) v5
(`dotnet tool install --global wix --version 5.0.2`):

```sh
packaging/windows/stage.sh build stage     # vv, vvg, their DLLs and Qt plugins
wix build packaging/windows/vv.wxs -arch x64 -d Version=1.39.0 \
  -d StageDir="$(cygpath -w "$PWD/stage")" -o vv.msi
```

On Windows:

- **No interactive terminal viewer.** vv prints the table / document output
  (`-i` is ignored with a note); vvg is the interactive viewer. The build sets
  `-DVV_WITH_TUI=OFF` by default, so ncurses is not needed.
- **No pager** for Markdown documents; they are written to the console.
- **Process substitution** (`<(…)`) hands vv a path Windows cannot open;
  pipe into stdin instead (`… | vv -`).

Under WSL the Linux packages and the static binary work as they are.

### Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

The binary lands at `build/vv`.

### System install

```sh
sudo cmake --install build
```

This installs `vv` to `${CMAKE_INSTALL_PREFIX}/bin/vv` (default `/usr/local/bin`),
the man page to `share/man/man1/`, and shell completions to the appropriate
distro paths (`bash-completion/completions`, `fish/vendor_completions.d`,
`zsh/site-functions`).

## Portable static binary (Docker, AlmaLinux 8)

A fully static binary (glibc ≥ 2.28) is built inside AlmaLinux 8 from pinned
upstream source tarballs. `docker-sources/` is **gitignored**, so a fresh
clone does not contain them — fetch them first:

```sh
bash scripts/fetch-docker-sources.sh    # ~300 MB downloaded, ~98 MB kept
docker build --network=host -f Dockerfile.almalinux8 -t vv_build .
mkdir -p dist && docker run --rm -v "$PWD/dist:/out" vv_build
# binary at ./dist/vv (plus a `vh` symlink)
```

`scripts/fetch-docker-sources.sh` needs `curl`, `tar` and **`cmake`** on the
host — it runs a real CMake install to harvest xsimd's generated config
files. It is idempotent: tarballs already present are kept, so re-running it
after a failed build is cheap. Most of the download is the Boost release
archive (~211 MB), from which only the headers are repacked.

The container build itself **does** need network access: the base layer
installs gcc-toolset-12 with `dnf`, and BuildKit pulls the `almalinux:8`
base image. What the bundled tarballs buy is that no *library source* is
fetched during the build, so dependency versions are fully pinned.

Bundled and linked statically: zlib, zstd, lz4, bzip2, xz, libdeflate,
brotli, snappy, utf8proc, abseil, re2, thrift, ncurses, htslib 1.21, SQLite,
expat, minizip-ng, xlsxio, HDF5 1.14.4, the Boost / RapidJSON /
xsimd headers, and Arrow 23.0.1. Parquet compression codecs (snappy, zstd,
lz4, brotli, bz2) are enabled; ORC is **not**, so the static binary reports
"compiled without ORC support" on `.orc` files. First build ~60–90 min cold;
subsequent app-only rebuilds are fast (the dependency layers cache).

## Shell completion (manual install)

If you build from source without `cmake --install`:

```sh
# Bash (per-user)
mkdir -p ~/.local/share/bash-completion/completions
cp completions/vv.bash ~/.local/share/bash-completion/completions/vv

# Fish
cp completions/vv.fish ~/.config/fish/completions/

# Zsh — copy `_vv` into any directory in $fpath, e.g.:
cp completions/_vv ~/.zsh/completions/   # ensure this dir is in fpath
```

## Notes

- The configure step downloads nothing: libBigWig and md4c are vendored
  under `vendored/`, everything else comes from the system.
- Arrow, Parquet, htslib, and ncurses are linked statically when the static
  AlmaLinux 8 build is used; the dynamic build uses whichever versions are
  on the system. A checkout next to `../static-libs` or `../arrow-install`
  links those; `-DVV_PREFER_STATIC=OFF` ignores them and links the system's
  shared libraries (a shared libhts brings its libcurl plugins, so remote
  URLs work).
