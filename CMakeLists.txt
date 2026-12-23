cmake_minimum_required(VERSION 3.16)
project(vv
    VERSION 1.39.1
    DESCRIPTION "Universal genomic file viewer"
    HOMEPAGE_URL "https://github.com/balwierz/vv"
    LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Optional Qt6/KDE graphical frontend. Declared early so the in-tree static
# deps (bigwig, md4c) below are built position-independent — the KF6
# plugins are shared objects and every archive they pull in must be PIC.
# (The full GUI target wiring lives further down, after the vv target.)
option(VV_BUILD_GUI "Build the Qt6/KDE graphical frontend (vvg) + KF6 plugins" OFF)
if(VV_BUILD_GUI)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# The ncurses viewers (table viewer, JSON tree). Off on Windows, where vv is
# the table / document output and vvg the interactive viewer; the CLI is then
# built with VV_NO_TUI and needs no curses library.
if(WIN32)
  set(_vv_tui_default OFF)
else()
  set(_vv_tui_default ON)
endif()
option(VV_WITH_TUI "Build vv's ncurses viewers (needs ncurses >= 6)" ${_vv_tui_default})

# `-march=x86-64` would force the baseline-x86_64 ABI — fine on x86 (it's the
# default for 64-bit gcc anyway) but fatal on aarch64 / arm64 where gcc
# rejects the value. Let gcc pick the host-appropriate default; the static
# release CI matrix runs natively on each architecture.
add_compile_options(-O2 -ffunction-sections -fdata-sections)


# ── Arrow / Parquet ───────────────────────────────────────────────────────────
# Prefer a locally-built static Arrow at ../arrow-install/ (the developer's
# local Arrow build); otherwise fall back to whatever Arrow is on the
# system search path (Ubuntu apt, Homebrew, etc.). The hint-based lookups
# are QUIET — they may legitimately not find anything (e.g. on CI), in
# which case the REQUIRED fallback below has to succeed.
#
# VV_PREFER_STATIC=OFF ignores ../arrow-install and ../static-libs and links
# the system's shared libraries — e.g. a shared libhts, whose libcurl
# plugins give remote https:// / s3:// / gs:// input.
option(VV_PREFER_STATIC "Use ../arrow-install and ../static-libs when present" ON)
set(_arrow_hint   "${CMAKE_CURRENT_SOURCE_DIR}/../arrow-install/lib/cmake/Arrow")
set(_parquet_hint "${CMAKE_CURRENT_SOURCE_DIR}/../arrow-install/lib/cmake/Parquet")
set(_compute_hint "${CMAKE_CURRENT_SOURCE_DIR}/../arrow-install/lib/cmake/ArrowCompute")
if(VV_PREFER_STATIC)
  find_package(Arrow        QUIET PATHS "${_arrow_hint}"   NO_DEFAULT_PATH)
  find_package(Parquet      QUIET PATHS "${_parquet_hint}" NO_DEFAULT_PATH)
  find_package(ArrowCompute QUIET PATHS "${_compute_hint}" NO_DEFAULT_PATH)
endif()

if(NOT TARGET Arrow::arrow_static AND NOT TARGET Arrow::arrow_shared)
  find_package(Arrow        REQUIRED)
  find_package(Parquet      REQUIRED)
  find_package(ArrowCompute QUIET)
endif()

# Prefer Arrow's static targets only when the AlmaLinux 8 build's
# `../static-libs/` is present (which supplies every transitive .a we
# need — bz2, snappy, brotli, abseil, thrift, …). On plain Ubuntu / Mac
# the system / brew packages ship libarrow.a too, but lack the static
# transitive deps, so the link line would miss BZ2_*, ZSTD_*, etc.
set(_static_libs_dir "${CMAKE_CURRENT_SOURCE_DIR}/../static-libs/lib")
set(_prefer_static FALSE)
if(VV_PREFER_STATIC AND IS_DIRECTORY "${_static_libs_dir}")
  set(_prefer_static TRUE)
endif()

if(_prefer_static AND TARGET Arrow::arrow_static)
  set(ARROW_TARGET Arrow::arrow_static)
else()
  set(ARROW_TARGET Arrow::arrow_shared)
endif()

if(_prefer_static AND TARGET Parquet::parquet_static)
  set(PARQUET_TARGET Parquet::parquet_static)
else()
  set(PARQUET_TARGET Parquet::parquet_shared)
endif()

# ORC adapter detection — Arrow ships `arrow/adapters/orc/adapter.h` only
# when built with `-DARROW_ORC=ON`. We detect the header in Arrow's
# include tree and (after `add_executable(vv …)` below) define VV_HAVE_ORC
# for the sources. Without it the OrcSource class is excluded and the .orc
# dispatch returns a "compiled without ORC" error. The Apache Arrow apt
# repo, Homebrew's apache-arrow, and our AlmaLinux 8 arrow-build stage
# all enable ORC.
get_target_property(_arrow_iface_includes ${ARROW_TARGET}
    INTERFACE_INCLUDE_DIRECTORIES)
find_path(ARROW_ORC_HEADER arrow/adapters/orc/adapter.h
    HINTS ${_arrow_iface_includes})
if(ARROW_ORC_HEADER)
  message(STATUS "Arrow ORC adapter: ${ARROW_ORC_HEADER}/arrow/adapters/orc/adapter.h")
else()
  message(STATUS "Arrow ORC adapter: not found (vv will not read .orc; "
                 "rebuild Arrow with -DARROW_ORC=ON to enable)")
endif()

# Arrow Compute kernels — separate static archive when building from
# arrow-install. vv calls no compute function itself (the LociSSD and Parquet
# region filters walk rows); the archive is linked whole so that any compute
# call Arrow makes internally finds its kernel registered.
if(_prefer_static AND TARGET ArrowCompute::arrow_compute_static)
  set(ARROW_COMPUTE_TARGET ArrowCompute::arrow_compute_static)
elseif(TARGET ArrowCompute::arrow_compute_shared)
  set(ARROW_COMPUTE_TARGET ArrowCompute::arrow_compute_shared)
else()
  set(ARROW_COMPUTE_TARGET "")
endif()

get_target_property(ARROW_INCLUDE_DIRS   ${ARROW_TARGET}   INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(PARQUET_INCLUDE_DIRS ${PARQUET_TARGET} INTERFACE_INCLUDE_DIRECTORIES)

# ── Strip shared-lib paths for libs we link statically ───────────────────────
# Arrow's imported targets inject explicit /usr/lib/libXXX.so paths into
# INTERFACE_LINK_LIBRARIES. Remove the ones we supply as static .a files so
# the linker doesn't add them to the binary's NEEDED list.
foreach(_t ${ARROW_TARGET} ${PARQUET_TARGET} Arrow::arrow_bundled_dependencies)
  if(NOT TARGET ${_t})
    continue()
  endif()
  get_target_property(_iface ${_t} INTERFACE_LINK_LIBRARIES)
  if(_iface)
    list(FILTER _iface EXCLUDE REGEX ".*(zstd|[Ll][Zz]4|[Bb][Zz]ip2?|[Ll][Zz][Mm][Aa]|liblzma|libxz|deflate|[Bb]rotli|utf8proc|re2|thrift|[Ss]nappy|ZLIB|libz\\.|absl|[Nn]curses|tinfo|atomic).*")
    set_target_properties(${_t} PROPERTIES INTERFACE_LINK_LIBRARIES "${_iface}")
  endif()
endforeach()

# ── ncurses ───────────────────────────────────────────────────────────────────
# Demand ncurses specifically (not a BSD curses that merely provides curses.h),
# and demand version 6. The TUI calls set_escdelay() (ncurses >= 5.9) and uses
# BUTTON5_PRESSED, which curses.h only defines under NCURSES_MOUSE_VERSION >= 2
# (ncurses 6.0+). macOS ships ncurses 5.7 with mouse version 1, so a build that
# picks up the system curses fails with two undefined identifiers and no
# explanation.
#
# Checked here rather than #ifdef'd at the call sites on purpose: guarding them
# would build, then silently drop scroll-wheel-down — the class of silent
# degradation removed in #86 / #100. Better to fail at configure with the fix
# in the message.
if(VV_WITH_TUI)
set(CURSES_NEED_NCURSES TRUE)
# The wide-character library (ncursesw). The narrow libncurses that FindCurses
# picks by default on Debian / Ubuntu prints every byte of a UTF-8 glyph
# (box lines, ellipses, tree markers) in meta notation ("M-bM-^TM-^@").
set(CURSES_NEED_WIDE TRUE)
find_package(Curses REQUIRED)

include(CheckCXXSourceCompiles)
# Include the PARENT of each curses include dir as well. A widec ncurses
# installs into <prefix>/include/ncursesw/, and its own ncurses.h includes
# <ncursesw/ncurses_dll.h> — a parent-relative path — so a probe given only
# the ncursesw/ dir cannot even open the header. That is exactly what happened
# in the static AlmaLinux 8 build: the header was present and the real compile
# of the sources worked (it gets the parent via CMAKE_PREFIX_PATH), but the probe
# could not see it.
set(_vv_curses_probe_inc ${CURSES_INCLUDE_DIRS})
foreach(_d IN LISTS CURSES_INCLUDE_DIRS)
  get_filename_component(_p "${_d}" DIRECTORY)
  if(_p)
    list(APPEND _vv_curses_probe_inc "${_p}")
  endif()
endforeach()
set(CMAKE_REQUIRED_INCLUDES "${_vv_curses_probe_inc}")
check_cxx_source_compiles("
#include <ncurses.h>
#if !defined(NCURSES_VERSION_MAJOR) || NCURSES_VERSION_MAJOR < 6
#error ncurses 6 required
#endif
#if !defined(NCURSES_MOUSE_VERSION) || NCURSES_MOUSE_VERSION < 2
#error ncurses mouse version 2 required
#endif
#if !defined(BUTTON5_PRESSED)
#error BUTTON5_PRESSED missing
#endif
int main() { return 0; }
" VV_NCURSES6_OK)
if(NOT VV_NCURSES6_OK)
  # Distinguish "this ncurses is genuinely too old" from "the probe could not
  # run here". Only the first is worth blocking on.
  #
  # This matters: the first version of this check had no such distinction and
  # broke the static AlmaLinux 8 release build, which is the one configuration
  # CI never exercises (it runs only on a tag). A convenience check must not be
  # able to fail a build that would otherwise succeed — if we cannot positively
  # prove the ncurses is too old, get out of the way and let the real compile
  # of the sources speak for itself.
  check_cxx_source_compiles("
#include <ncurses.h>
int main() { return 0; }
" VV_NCURSES_HEADER_OK)
  if(VV_NCURSES_HEADER_OK)
    message(FATAL_ERROR
        "ncurses >= 6 is required (found headers in '${CURSES_INCLUDE_DIRS}').\n"
        "  The TUI uses set_escdelay() (ncurses >= 5.9) and BUTTON5_PRESSED, "
        "which curses.h\n"
        "  defines only under NCURSES_MOUSE_VERSION >= 2. macOS ships ncurses "
        "5.7.\n"
        "  Install a current one and point CMake at it -- note that Homebrew's "
        "ncurses is\n"
        "  keg-only, so it is NOT on the default search path:\n"
        "      brew install ncurses\n"
        "      cmake -S . -B build "
        "-DCMAKE_PREFIX_PATH=\"$(brew --prefix ncurses)\"\n"
        "  On Linux install libncurses-dev (Debian/Ubuntu) or ncurses (Arch).")
  else()
    message(STATUS
        "ncurses    : version probe inconclusive in this configuration "
        "(headers: '${CURSES_INCLUDE_DIRS}') -- continuing")
  endif()
endif()
unset(CMAKE_REQUIRED_INCLUDES)
unset(_vv_curses_probe_inc)
else()
  set(CURSES_INCLUDE_DIRS "")
  set(CURSES_LIBRARIES "")
  message(STATUS "ncurses    : not used (VV_WITH_TUI=OFF)")
endif()

# ── htslib (BAM support) ─────────────────────────────────────────────────────
find_package(PkgConfig REQUIRED)
pkg_check_modules(HTSLIB REQUIRED htslib)

# ── libBigWig (bigBed / bigWig support, vendored) ────────────────────────────
# libBigWig includes <zlib.h> in its public header, so we need zlib's headers
# on the include path. Locally that's /usr/include; the static Docker build
# resolves it via CMAKE_PREFIX_PATH pointing at static-libs/.
find_package(ZLIB REQUIRED)
file(GLOB LIBBIGWIG_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/vendored/libBigWig/*.c")
add_library(bigwig STATIC ${LIBBIGWIG_SRCS})
# NOCURL: local files only — drops the optional libcurl dependency. Must
# be PUBLIC so the consumer of bigWig.h (src/) sees it too — the
# header conditionally pulls in <curl/curl.h>.
target_compile_definitions(bigwig PUBLIC NOCURL)
target_compile_options(bigwig PRIVATE -O2 -ffunction-sections -fdata-sections -w)
target_include_directories(bigwig
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendored/libBigWig"
           ${ZLIB_INCLUDE_DIRS})
# Static library — propagate zlib link to consumers (vv) so `compress`,
# `uncompress`, `compressBound` resolve.
target_link_libraries(bigwig PUBLIC ZLIB::ZLIB)

# ── md4c (markdown viewer, vendored) ─────────────────────────────────────────
# Vendored under vendored/md4c/ (md4c.c + entity.c, plus headers). MIT.
# We use only the SAX parser; md4c's optional HTML renderer is not vendored.
file(GLOB MD4C_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/vendored/md4c/*.c")
add_library(md4c STATIC ${MD4C_SRCS})
# md4c builds clean at high warning levels but third-party C in vv's CMake
# inherits aggressive flags; quiet them so warnings in vendored code don't
# break the build. `-O2 -ff/data-sections` matches libBigWig for consistency.
target_compile_options(md4c PRIVATE -O2 -ffunction-sections -fdata-sections -w)
target_include_directories(md4c
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendored/md4c")

# ── SQLite (for .sqlite / .db / .sqlite3 source) ─────────────────────────────
# Local builds use the system libsqlite3 (every distro ships it). The
# AlmaLinux 8 static build compiles a libsqlite3.a from the upstream
# amalgamation and installs it under static-libs/lib — the explicit
# SQLITE_STATIC_LIB lookup below picks it up.
find_package(SQLite3 REQUIRED)
# Newer SQLite CMake configs export SQLite3::SQLite3 and deprecate the old
# SQLite::SQLite3 alias; prefer the new name, fall back for older CMake.
if(TARGET SQLite3::SQLite3)
  set(SQLITE3_TARGET SQLite3::SQLite3)
else()
  set(SQLITE3_TARGET SQLite::SQLite3)
endif()

# ── xlsxio (for .xlsx / .xlsm spreadsheet source) ────────────────────────────
# Two artefacts: libxlsxio_read (the reader; small wrapper around expat +
# minizip-ng) and its single public header xlsxio_read.h. No pkg-config
# file on Arch / AlmaLinux, so we use plain find_path / find_library and
# fall back to the static archive in `../static-libs/` for the Docker build.
find_path(XLSXIO_INCLUDE_DIR  xlsxio_read.h)
find_library(XLSXIO_STATIC    NAMES libxlsxio_read.a   PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../static-libs/lib" NO_DEFAULT_PATH)
find_library(XLSXIO_SHARED    NAMES xlsxio_read libxlsxio_read.so libxlsxio_read.dylib)
if(NOT XLSXIO_INCLUDE_DIR OR (NOT XLSXIO_STATIC AND NOT XLSXIO_SHARED))
  message(FATAL_ERROR
      "libxlsxio_read not found. Install `xlsxio` (AUR) on Arch, "
      "`libxlsxio-dev` on Debian/Ubuntu, or `brew install xlsxio` on macOS.")
endif()
# Static-link prefers the .a; shared-link picks the .so/.dylib.
set(XLSXIO_LIB $<IF:$<BOOL:${XLSXIO_STATIC}>,${XLSXIO_STATIC},${XLSXIO_SHARED}>)

# ── expat + minizip (for .ods + xlsxio's static archive) ─────────────────────
# minizip's `<minizip/unzip.h>` and expat's `<expat.h>` are headers vv
# itself includes (OdsSource). The shared-link path already brings them
# in transitively via libxlsxio_read.so on most distros, but on systems
# where libxlsxio_read.a is statically linked we have to pull them
# explicitly on the link line. We also need the headers on the vv
# include path so the dev build can compile.
find_path(EXPAT_INCLUDE_DIR    expat.h)
# minizip (zlib contrib fork) installs to <prefix>/include/minizip/unzip.h;
# minizip-ng installs to <prefix>/include/minizip-ng/unzip.h. Use
# PATH_SUFFIXES so MINIZIP_INCLUDE_DIR points at whichever subdir holds
# unzip.h on this system — then a plain `#include <unzip.h>` resolves on
# either layout (Arch, Ubuntu, Brew use the legacy fork; the AlmaLinux 8
# static build vendors minizip-ng).
find_path(MINIZIP_INCLUDE_DIR  unzip.h PATH_SUFFIXES minizip minizip-ng)
find_library(EXPAT_SHARED      NAMES expat libexpat.so libexpat.dylib)
find_library(MINIZIP_SHARED    NAMES minizip libminizip.so libminizip.dylib
                                     minizip-ng libminizip-ng.so libminizip-ng.dylib)
if(NOT EXPAT_INCLUDE_DIR OR NOT EXPAT_SHARED)
  message(FATAL_ERROR
      "libexpat not found. Install `expat` (Arch), "
      "`libexpat1-dev` on Debian/Ubuntu, or `brew install expat` on macOS.")
endif()
if(NOT MINIZIP_INCLUDE_DIR OR NOT MINIZIP_SHARED)
  message(FATAL_ERROR
      "libminizip not found. Install `minizip` (Arch), "
      "`libminizip-dev` on Debian/Ubuntu, or `brew install minizip` on macOS.")
endif()
message(STATUS "xlsxio header: ${XLSXIO_INCLUDE_DIR}")
if(XLSXIO_STATIC)
  message(STATUS "xlsxio static: ${XLSXIO_STATIC}")
else()
  message(STATUS "xlsxio shared: ${XLSXIO_SHARED}")
endif()

# ── HDF5 (for .h5ad / .h5 / .hdf5 / .loom — AnnData + generic) ───────────────
# Local builds use the system libhdf5 (every distro ships it as
# libhdf5-dev / hdf5 / brew hdf5). The AlmaLinux 8 static build vendors
# HDF5 1.14.4 under static-libs/ — see the `build-hdf5` Dockerfile
# stage. We disable the high-level / cxx / fortran / tools bindings so
# the static archive is ~5 MB rather than 30 MB.
# Ubuntu's libhdf5-dev tucks hdf5.h under `<prefix>/include/hdf5/serial/`
# (alongside an `hdf5_serial.so` rename of the library). `PATH_SUFFIXES`
# makes find_path land on whichever layout the local system uses.
find_path(HDF5_INCLUDE_DIR  hdf5.h
          PATH_SUFFIXES hdf5/serial hdf5)
find_library(HDF5_STATIC    NAMES libhdf5.a libhdf5_serial.a
             PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../static-libs/lib"
             NO_DEFAULT_PATH)
find_library(HDF5_SHARED    NAMES hdf5 libhdf5.so libhdf5.dylib
                                   hdf5_serial libhdf5_serial.so
             PATH_SUFFIXES hdf5/serial)
if(NOT HDF5_INCLUDE_DIR OR (NOT HDF5_STATIC AND NOT HDF5_SHARED))
  message(FATAL_ERROR
      "libhdf5 not found. Install `hdf5` (Arch), `libhdf5-dev` on "
      "Debian/Ubuntu, or `brew install hdf5` on macOS.")
endif()
set(HDF5_LIB $<IF:$<BOOL:${HDF5_STATIC}>,${HDF5_STATIC},${HDF5_SHARED}>)
message(STATUS "hdf5 header: ${HDF5_INCLUDE_DIR}")
if(HDF5_STATIC)
  message(STATUS "hdf5 static: ${HDF5_STATIC}")
else()
  message(STATUS "hdf5 shared: ${HDF5_SHARED}")
endif()

# ── Static runtime (libstdc++, libgcc) ───────────────────────────────────────
option(STATIC_RUNTIME "Link libstdc++ and libgcc statically" OFF)
if(STATIC_RUNTIME)
  if(APPLE)
    # AppleClang supports neither flag, and macOS has no static libSystem.
    message(FATAL_ERROR "STATIC_RUNTIME is not supported on macOS.")
  endif()
  add_link_options(-static-libstdc++ -static-libgcc)
endif()

# ── Static htslib / ncurses when arrow is static ─────────────────────────────
# Only enable the static-link branch when there's a `../static-libs/` dir
# next to the source — that's the AlmaLinux 8 Docker build's vendored
# deps directory, which contains every transitive .a we need (htscodecs,
# abseil, thrift, …). On a plain Ubuntu CI box that dir is absent: even
# though /usr/lib/x86_64-linux-gnu/libhts.a is present, it requires
# libhtscodecs.a for CRAM symbols, and Ubuntu doesn't ship that as a
# static archive. Fall through to the shared-link else branch there.
# Look up *.a archives only — `NAMES hts` would also match libhts.so.
if(_prefer_static AND TARGET Arrow::arrow_static)
  pkg_check_modules(HTSLIB_STATIC QUIET htslib)
  find_library(HTSLIB_STATIC_LIB NAMES libhts.a)
  find_library(NCURSES_STATIC_LIB NAMES libncursesw.a libncurses.a libncursesw_g.a libncurses_g.a
               PATHS "${_static_libs_dir}")
  find_library(NCURSES_STATIC_TINFO NAMES libtinfow.a libtinfo.a
               PATHS "${_static_libs_dir}")
endif()

# ── Targets ───────────────────────────────────────────────────────────────────
# The reader core (src/core, src/formats, src/render, src/output) is compiled
# once into an object library and linked into vv, libvvcore (GUI / KDE
# plugins) and the fuzz harnesses. The CLI adds the argument parser, main()
# and the ncurses viewers.
set(VV_CORE_SOURCES
    src/core/common.cpp   src/core/compress.cpp src/core/compute.cpp
    src/core/derived.cpp  src/core/details.cpp
    src/core/features.cpp
    src/core/formats.cpp
    src/core/filter.cpp   src/core/format_fast.cpp
    src/core/io.cpp       src/core/modes.cpp    src/core/open.cpp
    src/core/platform.cpp src/core/remote.cpp
    src/core/region.cpp   src/core/rows.cpp     src/core/source.cpp   src/core/summary.cpp
    src/core/sha256.cpp
    src/formats/arrow.cpp     src/formats/cooler.cpp    src/formats/delimited.cpp
    src/formats/duckdb.cpp
    src/formats/genbank.cpp   src/formats/hdf5.cpp
    src/formats/htslib.cpp    src/formats/json.cpp      src/formats/lociss.cpp
    src/formats/maf.cpp       src/formats/msa.cpp
    src/formats/npz.cpp       src/formats/parquet.cpp   src/formats/pod5.cpp
    src/formats/rdata.cpp     src/formats/rserial.cpp
    src/formats/sqlite.cpp
    src/formats/text.cpp      src/formats/ucsc.cpp      src/formats/wig.cpp
    src/formats/zarr.cpp
    src/formats/workbook.cpp
    src/output/compare.cpp
    src/output/reports.cpp    src/output/table.cpp      src/output/writers.cpp
    src/render/image.cpp      src/render/markdown.cpp
)
set(VV_CLI_SOURCES src/cli/main.cpp src/cli/args.cpp
    src/tui/tui.cpp src/tui/terminal.cpp src/tui/json_tree.cpp)

add_executable(vv ${VV_CLI_SOURCES} $<TARGET_OBJECTS:vvcore_obj>)

target_include_directories(vv PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${ARROW_INCLUDE_DIRS}
    ${PARQUET_INCLUDE_DIRS}
    ${CURSES_INCLUDE_DIRS}
    ${HTSLIB_INCLUDE_DIRS}
    ${XLSXIO_INCLUDE_DIR}
    ${EXPAT_INCLUDE_DIR}
    ${MINIZIP_INCLUDE_DIR}
    ${HDF5_INCLUDE_DIR}
)
if(ARROW_ORC_HEADER)
  target_compile_definitions(vv PRIVATE VV_HAVE_ORC=1)
endif()
if(NOT VV_WITH_TUI)
  target_compile_definitions(vv PRIVATE VV_NO_TUI=1)
endif()
# Windows: the application manifest (UTF-8 process code page), icon and
# version block, shared with vvg.
if(WIN32)
  set(VV_WIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows")
  configure_file(packaging/windows/vv.rc.in "${CMAKE_CURRENT_BINARY_DIR}/vv.rc" @ONLY)
  set(VV_WIN_RC "${CMAKE_CURRENT_BINARY_DIR}/vv.rc")
  target_sources(vv PRIVATE "${VV_WIN_RC}")
endif()
# xz and bzip2 input (src/core/compress.cpp), when liblzma / libbz2 are found;
# without them those files are refused with "built without xz support".
find_package(LibLZMA)
find_package(BZip2)
if(LIBLZMA_FOUND)
  target_compile_definitions(vv PRIVATE VV_HAVE_LZMA=1)
  target_include_directories(vv PRIVATE ${LIBLZMA_INCLUDE_DIRS})
endif()
if(BZIP2_FOUND)
  target_compile_definitions(vv PRIVATE VV_HAVE_BZ2=1)
  target_include_directories(vv PRIVATE ${BZIP2_INCLUDE_DIRS})
endif()
message(STATUS "xz / bzip2 : ${LIBLZMA_FOUND} / ${BZIP2_FOUND}")
# Blosc-compressed Zarr chunks (src/formats/zarr.cpp), when c-blosc 1.x is
# found (the static build compiles it against the static lz4 / zstd / zlib);
# without it a Blosc chunk is refused with "built without Blosc".
find_path(BLOSC_INCLUDE_DIR blosc.h)
find_library(BLOSC_LIBRARY NAMES blosc)
if(BLOSC_INCLUDE_DIR AND BLOSC_LIBRARY)
  set(BLOSC_FOUND TRUE)
  target_compile_definitions(vv PRIVATE VV_HAVE_BLOSC=1)
  target_include_directories(vv PRIVATE ${BLOSC_INCLUDE_DIR})
else()
  set(BLOSC_FOUND FALSE)
endif()
message(STATUS "blosc      : ${BLOSC_FOUND} ${BLOSC_LIBRARY}")
# DuckDB databases (src/formats/duckdb.cpp), when libduckdb >= 1.5.6 (its
# stable Arrow export: duckdb_data_chunk_to_arrow) is found. Not part of the
# static build. Without it .duckdb files are refused with "built without
# DuckDB support". VV_WITH_DUCKDB=OFF skips the detection, so a package
# build does not pick up a libduckdb that happens to be installed.
option(VV_WITH_DUCKDB "Link libduckdb (>= 1.5.6) when it is found" ON)
set(DUCKDB_FOUND FALSE)
if(VV_WITH_DUCKDB)
  find_path(DUCKDB_INCLUDE_DIR duckdb.h)
  find_library(DUCKDB_LIBRARY NAMES duckdb)
endif()
if(VV_WITH_DUCKDB AND DUCKDB_INCLUDE_DIR AND DUCKDB_LIBRARY)
  file(STRINGS "${DUCKDB_INCLUDE_DIR}/duckdb.h" _duckdb_arrow REGEX "duckdb_data_chunk_to_arrow")
  if(_duckdb_arrow)
    set(DUCKDB_FOUND TRUE)
    target_compile_definitions(vv PRIVATE VV_HAVE_DUCKDB=1)
    target_include_directories(vv PRIVATE ${DUCKDB_INCLUDE_DIR})
  else()
    message(STATUS "duckdb.h lacks duckdb_data_chunk_to_arrow (DuckDB < 1.5.6): DuckDB support off")
  endif()
endif()
if(VV_WITH_DUCKDB)
  message(STATUS "duckdb     : ${DUCKDB_FOUND} ${DUCKDB_LIBRARY}")
else()
  message(STATUS "duckdb     : off (VV_WITH_DUCKDB=OFF)")
endif()


# Collect all static libs built into static-libs/
find_library(ZSTD_STATIC         NAMES libzstd.a         PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(LZ4_STATIC          NAMES liblz4.a          PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(BZ2_STATIC          NAMES libbz2.a          PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(LZMA_STATIC         NAMES liblzma.a         PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(DEFLATE_STATIC      NAMES libdeflate.a      PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(BROTLIENC_STATIC    NAMES libbrotlienc.a    PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(BROTLIDEC_STATIC    NAMES libbrotlidec.a    PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(BROTLICOMMON_STATIC NAMES libbrotlicommon.a PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(UTF8PROC_STATIC     NAMES libutf8proc.a     PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(RE2_STATIC          NAMES libre2.a          PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(THRIFT_STATIC       NAMES libthrift.a       PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(SNAPPY_STATIC       NAMES libsnappy.a       PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(ZLIB_STATIC         NAMES libz.a            PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(SQLITE_STATIC       NAMES libsqlite3.a      PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
# Transitive deps of libxlsxio_read.a — only needed in the AlmaLinux 8
# static build; in shared mode they come along with libxlsxio_read.so.
find_library(EXPAT_STATIC        NAMES libexpat.a        PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)
find_library(MINIZIP_STATIC      NAMES libminizip.a libminizip-ng.a PATHS "${_static_libs_dir}" NO_DEFAULT_PATH)

# Collect every libabsl_*.a from static-libs/
file(GLOB ABSL_STATIC_LIBS "${_static_libs_dir}/libabsl_*.a")

foreach(_lib ZSTD_STATIC LZ4_STATIC BZ2_STATIC LZMA_STATIC DEFLATE_STATIC
             BROTLIENC_STATIC BROTLIDEC_STATIC BROTLICOMMON_STATIC
             UTF8PROC_STATIC RE2_STATIC THRIFT_STATIC SNAPPY_STATIC ZLIB_STATIC)
  if(${_lib})
    message(STATUS "Static ${_lib}: ${${_lib}}")
  endif()
endforeach()
list(LENGTH ABSL_STATIC_LIBS _nabsl)
message(STATUS "Static absl libs found: ${_nabsl}")

find_library(ATOMIC_STATIC NAMES libatomic.a)

if(TARGET Arrow::arrow_static AND HTSLIB_STATIC_LIB AND (NCURSES_STATIC_LIB OR NOT VV_WITH_TUI))
  message(STATUS "Static linking: htslib=${HTSLIB_STATIC_LIB}  ncurses=${NCURSES_STATIC_LIB}")
  set(_tinfo_lib "")
  if(NCURSES_STATIC_TINFO)
    set(_tinfo_lib ${NCURSES_STATIC_TINFO})
  endif()

  set(_zstd         $<IF:$<BOOL:${ZSTD_STATIC}>,${ZSTD_STATIC},-lzstd>)
  set(_lz4          $<IF:$<BOOL:${LZ4_STATIC}>,${LZ4_STATIC},-llz4>)
  set(_bz2          $<IF:$<BOOL:${BZ2_STATIC}>,${BZ2_STATIC},-lbz2>)
  set(_lzma         $<IF:$<BOOL:${LZMA_STATIC}>,${LZMA_STATIC},-llzma>)
  set(_deflate      $<IF:$<BOOL:${DEFLATE_STATIC}>,${DEFLATE_STATIC},-ldeflate>)
  set(_brotlienc    $<IF:$<BOOL:${BROTLIENC_STATIC}>,${BROTLIENC_STATIC},-lbrotlienc>)
  set(_brotlidec    $<IF:$<BOOL:${BROTLIDEC_STATIC}>,${BROTLIDEC_STATIC},-lbrotlidec>)
  set(_brotlicommon $<IF:$<BOOL:${BROTLICOMMON_STATIC}>,${BROTLICOMMON_STATIC},-lbrotlicommon>)
  set(_utf8proc     $<IF:$<BOOL:${UTF8PROC_STATIC}>,${UTF8PROC_STATIC},-lutf8proc>)
  set(_re2          $<IF:$<BOOL:${RE2_STATIC}>,${RE2_STATIC},-lre2>)
  set(_thrift       $<IF:$<BOOL:${THRIFT_STATIC}>,${THRIFT_STATIC},-lthrift>)
  set(_snappy       $<IF:$<BOOL:${SNAPPY_STATIC}>,${SNAPPY_STATIC},-lsnappy>)
  set(_zlib         $<IF:$<BOOL:${ZLIB_STATIC}>,${ZLIB_STATIC},-lz>)
  set(_sqlite       $<IF:$<BOOL:${SQLITE_STATIC}>,${SQLITE_STATIC},-lsqlite3>)
  set(_xlsxio       $<IF:$<BOOL:${XLSXIO_STATIC}>,${XLSXIO_STATIC},-lxlsxio_read>)
  set(_expat        $<IF:$<BOOL:${EXPAT_STATIC}>,${EXPAT_STATIC},-lexpat>)
  set(_minizip      $<IF:$<BOOL:${MINIZIP_STATIC}>,${MINIZIP_STATIC},-lminizip>)
  set(_hdf5         $<IF:$<BOOL:${HDF5_STATIC}>,${HDF5_STATIC},-lhdf5>)

  # Split into the common reader-dep list (shared with libvvcore / the GUI)
  # and the ncurses bits, which only the CLI/TUI needs. libvvcore reuses
  # _vv_link_common verbatim so the GUI links exactly what the CLI links.
  set(_vv_curses "")
  if(VV_WITH_TUI)
    set(_vv_curses ${NCURSES_STATIC_LIB} ${_tinfo_lib})
  endif()
  set(_vv_link_common
      ${PARQUET_TARGET}
      # arrow_compute kernels live in a separate archive; wrap in
      # --whole-archive so the static-initialisers that register
      # equal/less/greater/filter actually run.
      $<$<BOOL:${ARROW_COMPUTE_TARGET}>:-Wl,--whole-archive>
      ${ARROW_COMPUTE_TARGET}
      $<$<BOOL:${ARROW_COMPUTE_TARGET}>:-Wl,--no-whole-archive>
      ${ARROW_TARGET}
      ${HTSLIB_STATIC_LIB}
      bigwig
      md4c
      ${_sqlite}
      # xlsxio + its transitive deps (expat for XML, minizip for ZIP).
      # Order matters for static linking: xlsxio uses expat/minizip
      # symbols, so they have to follow it.
      ${_xlsxio} ${_expat} ${_minizip}
      ${_hdf5}
      $<$<BOOL:${BLOSC_FOUND}>:${BLOSC_LIBRARY}>
      $<$<BOOL:${DUCKDB_FOUND}>:${DUCKDB_LIBRARY}>
      ${_deflate} ${_zlib} ${_bz2} ${_lzma} ${_lz4} ${_zstd}
      ${_brotlienc} ${_brotlidec} ${_brotlicommon}
      ${_snappy} ${_utf8proc} ${_re2} ${_thrift}
      # absl: use --start-group/--end-group to handle circular refs
      -Wl,--start-group ${ABSL_STATIC_LIBS} -Wl,--end-group
      $<$<BOOL:${ATOMIC_STATIC}>:${ATOMIC_STATIC}>
      -lm -pthread
  )
else()
  # `--whole-archive` is GNU ld syntax; macOS ld64 uses `-force_load`.
  # For a shared Arrow build (else-branch on macOS / Linux) the compute
  # kernels' static initialisers are already pulled by the .dylib /
  # .so symbols, so we don't need either flag — Arrow's compute
  # registry runs at .so init time, not at vv link time.
  set(_vv_curses ${CURSES_LIBRARIES})
  set(_vv_link_common
      ${PARQUET_TARGET}
      ${ARROW_COMPUTE_TARGET}
      ${ARROW_TARGET}
      ${HTSLIB_LINK_LIBRARIES}
      $<$<BOOL:${LIBLZMA_FOUND}>:${LIBLZMA_LIBRARIES}>
      $<$<BOOL:${BZIP2_FOUND}>:${BZIP2_LIBRARIES}>
      $<$<BOOL:${BLOSC_FOUND}>:${BLOSC_LIBRARY}>
      $<$<BOOL:${DUCKDB_FOUND}>:${DUCKDB_LIBRARY}>
      bigwig
      md4c
      ${SQLITE3_TARGET}
      ${XLSXIO_LIB}
      ${HDF5_LIB}
      ${EXPAT_SHARED}
      ${MINIZIP_SHARED}
  )
endif()
# std::thread needs libpthread on glibc < 2.34 (Bioconda builds against
# 2.17); without it the shared-deps link fails on pthread_create.
find_package(Threads REQUIRED)
list(APPEND _vv_link_common Threads::Threads)

target_link_libraries(vv PRIVATE ${_vv_link_common} ${_vv_curses})

# The core objects: vv's include directories and definitions, plus VV_CORE_LIB
# (no ncurses); linking the reader deps carries their usage requirements
# (Arrow's interface definitions such as -DNOCURL) to the compile.
# remote.cpp uses htslib's inline hFILE accessors, which read struct hFILE's
# off_t fields. htslib is built with large-file support; MinGW's off_t is 32
# bits unless _FILE_OFFSET_BITS=64, which would give remote.cpp a different
# struct layout (and hseek a different signature) from the library's.
if(WIN32)
  set_source_files_properties(src/core/remote.cpp PROPERTIES COMPILE_DEFINITIONS _FILE_OFFSET_BITS=64)
endif()
add_library(vvcore_obj OBJECT ${VV_CORE_SOURCES})
target_compile_definitions(vvcore_obj PRIVATE
    VV_CORE_LIB=1 $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
target_include_directories(vvcore_obj PRIVATE $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
target_link_libraries(vvcore_obj PRIVATE ${_vv_link_common})

# tests/run_tests.sh: HDF5-backed sources read from several threads at once.
add_executable(h5_threads_check tests/h5_threads_check.cpp $<TARGET_OBJECTS:vvcore_obj>)
target_compile_definitions(h5_threads_check PRIVATE
    VV_CORE_LIB=1 $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
target_include_directories(h5_threads_check PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
target_link_libraries(h5_threads_check PRIVATE ${_vv_link_common})

# tests/run_tests.sh: which format options a file and its tabs offer.
add_executable(features_check tests/features_check.cpp $<TARGET_OBJECTS:vvcore_obj>)
target_compile_definitions(features_check PRIVATE
    VV_CORE_LIB=1 $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
target_include_directories(features_check PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
target_link_libraries(features_check PRIVATE ${_vv_link_common})

add_executable(h5_viewport_check tests/h5_viewport_check.cpp $<TARGET_OBJECTS:vvcore_obj>)
target_compile_definitions(h5_viewport_check PRIVATE
    VV_CORE_LIB=1 $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
target_include_directories(h5_viewport_check PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
target_link_libraries(h5_viewport_check PRIVATE ${_vv_link_common})

# `--gc-sections` is GNU ld; macOS ld64 strips unused sections by default
# (via `-dead_strip`, which we don't need to pass explicitly).
if(NOT APPLE)
  target_link_options(vv PRIVATE -Wl,--gc-sections)
endif()
# Only when the directory is actually there: ld64 warns on every link
# otherwise ("directory not found for option -L..."), and macOS never has it.
# (The vvcore target below already guards this the same way.)
if(IS_DIRECTORY "${_static_libs_dir}")
  target_link_options(vv PRIVATE
      # Put static-libs dir first so -lzstd/-llz4/-lbz2/-llzma resolve to .a
      -L${_static_libs_dir}
  )
endif()

# Strip in Release. `--strip-all` is GNU strip; macOS strip uses `-S -x`.
# (Skipping is fine; macOS binaries already strip many debug symbols.)
if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT APPLE)
  add_custom_command(TARGET vv POST_BUILD
      COMMAND ${CMAKE_STRIP} --strip-all $<TARGET_FILE:vv>
      COMMENT "Stripping binary")
endif()

message(STATUS "Build type  : ${CMAKE_BUILD_TYPE}")
message(STATUS "Arrow target: ${ARROW_TARGET}")
message(STATUS "htslib      : ${HTSLIB_VERSION}")

# ── Optional Qt6/KDE graphical frontend ──────────────────────────────────────
# libvvcore is the headless reader core shared by the Qt GUI (vvg) and the
# KF6 thumbnailer / metadata plugins: the same core objects vv links, without
# the CLI and the ncurses viewers. (VV_BUILD_GUI is declared near the top so
# PIC is set — for the core objects too — before the deps build.)
if(VV_BUILD_GUI)
  add_library(vvcore STATIC $<TARGET_OBJECTS:vvcore_obj>)
  set_target_properties(vvcore PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX)
  target_include_directories(vvcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  # Reuse vv's exact reader-dep link list (minus ncurses) so the GUI links
  # precisely what the CLI links — works for both the static (../static-libs)
  # and the shared Arrow configurations. Propagate the -L static-libs dir too
  # so any -l fallbacks resolve to the vendored archives.
  target_link_libraries(vvcore PUBLIC ${_vv_link_common})
  if(IS_DIRECTORY "${_static_libs_dir}")
    target_link_options(vvcore INTERFACE -L${_static_libs_dir})
  endif()
  message(STATUS "GUI         : enabled (libvvcore + vvg)")

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/gui/CMakeLists.txt")
    add_subdirectory(gui)
  endif()
endif()

# ── libFuzzer harnesses (opt-in; needs clang) ────────────────────────────────
# Compile the reader core (with VV_FUZZ, which adds the entry points the
# harnesses call) instrumented for libFuzzer + ASan + UBSan, once, and link it
# into each harness with vv's exact reader-dep link list. Off by default;
# enable with clang:
#   cmake -S . -B build-fuzz -DVV_BUILD_FUZZERS=ON \
#     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
option(VV_BUILD_FUZZERS "Build libFuzzer harnesses (requires clang)" OFF)
if(VV_BUILD_FUZZERS)
  set(_fz_flags -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize=vptr
                -fno-omit-frame-pointer -g)
  add_library(vvcore_fuzz_obj OBJECT ${VV_CORE_SOURCES})
  # (Zarr chunks capped at 16 MiB so the fuzzer explores decoding rather
  # than the memory limit; see VV_ZARR_MAX_CHUNK in src/formats/zarr.cpp)
  target_compile_definitions(vvcore_fuzz_obj PRIVATE
      VV_CORE_LIB=1 VV_FUZZ=1 VV_ZARR_MAX_CHUNK=16777216 $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
  target_include_directories(vvcore_fuzz_obj PRIVATE $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
  target_compile_options(vvcore_fuzz_obj PRIVATE ${_fz_flags})
  target_link_libraries(vvcore_fuzz_obj PRIVATE ${_vv_link_common})
  foreach(_fz colblock npy lzf json rdata pod5 zarr msa hts parquet arrow ucsc text workbook sqlite hdf5)
    add_executable(fuzz_${_fz} tests/fuzz/fuzz_${_fz}.cpp $<TARGET_OBJECTS:vvcore_fuzz_obj>)
    target_compile_definitions(fuzz_${_fz} PRIVATE
        VV_CORE_LIB=1 VV_FUZZ=1
        $<TARGET_PROPERTY:vv,COMPILE_DEFINITIONS>)
    target_include_directories(fuzz_${_fz}
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE $<TARGET_PROPERTY:vv,INCLUDE_DIRECTORIES>)
    target_compile_options(fuzz_${_fz} PRIVATE ${_fz_flags})
    target_link_options(fuzz_${_fz} PRIVATE
        -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_${_fz} PRIVATE ${_vv_link_common})
  endforeach()
  message(STATUS "Fuzzers     : enabled (fuzz_colblock, fuzz_npy, fuzz_lzf, fuzz_json, fuzz_rdata, fuzz_pod5, fuzz_zarr, fuzz_msa, fuzz_hts, fuzz_parquet, fuzz_arrow, fuzz_ucsc, fuzz_text, fuzz_workbook, fuzz_sqlite, fuzz_hdf5)")
endif()

# ── Install rules ─────────────────────────────────────────────────────────────
install(TARGETS vv RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# `vh` is the same binary as `vv`; when invoked via this name it auto-enables
# the transposed preview (viewer, horizontal; non-interactive) so `vh wide.parquet`
# scrolls vertically instead of horizontally.
install(CODE "
    set(_vv \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/vv\")
    set(_vh \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/vh\")
    file(REMOVE \"\${_vh}\")
    execute_process(COMMAND \${CMAKE_COMMAND} -E create_symlink vv \"\${_vh}\")
")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/man/vv.1")
    install(FILES man/vv.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/completions/vv.bash")
    install(FILES completions/vv.bash
            DESTINATION ${CMAKE_INSTALL_DATADIR}/bash-completion/completions
            RENAME vv)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/completions/vv.fish")
    install(FILES completions/vv.fish
            DESTINATION ${CMAKE_INSTALL_DATADIR}/fish/vendor_completions.d)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/completions/_vv")
    install(FILES completions/_vv
            DESTINATION ${CMAKE_INSTALL_DATADIR}/zsh/site-functions)
endif()
