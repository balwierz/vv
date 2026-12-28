// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// internal.hpp: the reader core's shared declarations: the third-party and
// standard includes, types, constants and inline helpers used by more than
// one source file, and declarations of the functions they share. Generated
// once from the single-file main.cpp; edit it like any other source.
#pragma once

#include <arrow/api.h>
#include <arrow/util/byte_size.h>
#include <arrow/io/api.h>
#include <parquet/statistics.h>
#include <arrow/type.h>
#include <arrow/scalar.h>
#include <arrow/csv/api.h>
#include <arrow/json/api.h>
#include <arrow/io/compressed.h>
#include <arrow/ipc/feather.h>
#include <arrow/ipc/reader.h>
#include <arrow/ipc/writer.h>
#include <arrow/util/compression.h>
#include <parquet/arrow/reader.h>
#include <parquet/arrow/schema.h>
#include <parquet/arrow/writer.h>
#include <parquet/file_reader.h>
#include <parquet/properties.h>
#if VV_HAVE_ORC
#include <arrow/adapters/orc/adapter.h>
#endif

#include <htslib/sam.h>
#include <htslib/vcf.h>
#include <htslib/tbx.h>
#include <htslib/kseq.h>
#include <htslib/bgzf.h>
#include <htslib/faidx.h>

// htslib's sam_/bcf_/tbx_index_load save a copy of a remote file's index in
// the working directory (HTS_IDX_SAVE_REMOTE). vv reads the index in place.
// `fnidx`: Config::index_path, or "" for the index beside the file.
inline hts_idx_t* vv_sam_index_load(samFile* fp, const char* fn, const std::string& fnidx = {}) {
    return sam_index_load3(fp, fn, fnidx.empty() ? nullptr : fnidx.c_str(), 0);
}
inline hts_idx_t* vv_bcf_index_load(const char* fn, const std::string& fnidx = {}) {
    return bcf_index_load3(fn, fnidx.empty() ? nullptr : fnidx.c_str(), 0);
}
inline tbx_t* vv_tbx_index_load(const char* fn) { return tbx_index_load3(fn, nullptr, 0); }

// libBigWig (vendored under vendored/libBigWig/, compiled with -DNOCURL).
// Wrapped in an extern "C" because it's a C library; ARROW headers above
// already bring in C++ machinery.
extern "C" {
#include <bigWig.h>
}
extern "C" {
#include <sqlite3.h>
}
// minizip + expat read the spreadsheets (.xlsx, .ods): zip archives of XML.
extern "C" {
// minizip's `unzip.h` lives under <minizip/> with the legacy zlib-contrib
// fork (Arch/Ubuntu/Brew) and under <minizip-ng/> with minizip-ng (our
// AlmaLinux static build). CMake's MINIZIP_INCLUDE_DIR points at the
// correct subdir, so a plain unprefixed include resolves on both.
#include <unzip.h>
#include <expat.h>
}
// md4c — CommonMark + GFM parser, vendored under vendored/md4c/.
// Drives the markdown viewer (`vv README.md`).
extern "C" {
#include <md4c.h>
}
// libhdf5 — drives the AnnData / generic HDF5 viewer
// (`vv x.h5ad`, `vv x.h5`). Headers are C-only; the C++ binding is
// disabled in our static build.
#include <hdf5.h>
// API-version shims. `VV_H5O_INFO_T` / `VV_H5Oget_info_by_name` etc. were
// introduced in HDF5 1.12. Ubuntu 22.04 / 24.04 still ship 1.10 where
// only the older v1 / v2 forms exist. Map our usage to whichever
// generation the installed library exposes.
#if H5_VERSION_GE(1,12,0)
  #define VV_H5O_INFO_T            H5O_info2_t
  #define VV_H5L_INFO_T            H5L_info2_t
  #define VV_H5Oget_info_by_name   H5Oget_info_by_name3
  #define VV_H5Oget_info           H5Oget_info3
  #define VV_H5L_ITERATE_T         H5L_iterate2_t
  #define VV_H5Lvisit              H5Lvisit2
  #define VV_H5Literate            H5Literate2
#else
  #define VV_H5O_INFO_T            H5O_info_t
  #define VV_H5L_INFO_T            H5L_info_t
  #define VV_H5Oget_info_by_name   H5Oget_info_by_name2
  #define VV_H5Oget_info           H5Oget_info2
  #define VV_H5L_ITERATE_T         H5L_iterate_t
  #define VV_H5Lvisit              H5Lvisit
  #define VV_H5Literate            H5Literate
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <strings.h>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <zlib.h>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <numeric>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <mutex>
#include <thread>
#include <string>
#include <unistd.h>
#include <signal.h>
#include <unordered_map>
#include <vector>
#include <cerrno>
#include <sys/stat.h>
#include <fcntl.h>
#ifndef _WIN32
#include <termios.h>
#include <poll.h>
#include <sys/wait.h>
#include <langinfo.h>
#endif
#ifndef O_BINARY   // Windows: open(2) translates line endings unless asked not to
#define O_BINARY 0
#endif

// The ncurses TUI is the CLI frontend only. libvvcore (VV_CORE_LIB) is the
// headless reader core shared with the Qt GUI / KDE plugins and must not pull
// in ncurses or define main().
// VV_NO_TUI: a CLI built without the viewer (Windows), headless like the core.
#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)
#include <ncurses.h>
#undef OK   // ncurses defines OK as 0; conflicts with arrow::Status::OK()
#else
// Headless core: the Theme tables hold ncurses 16-color indices in their
// `nc16` fields but the core never paints with them. Provide the standard
// constants so those tables still compile without <ncurses.h>.
#define COLOR_BLACK   0
#define COLOR_RED     1
#define COLOR_GREEN   2
#define COLOR_YELLOW  3
#define COLOR_BLUE    4
#define COLOR_MAGENTA 5
#define COLOR_CYAN    6
#define COLOR_WHITE   7
#endif

// Public reader-core surface (Config, TabularSource, FilterExpr, formatters,
// open_source), defined in the core sources; this header is what the Qt GUI
// and the KF6 plugins include to drive libvvcore.
#include "vv/vvcore.hpp"
#include "vv/vvjson.hpp"

struct Colors {
    const char* reset      = "";
    const char* border     = "";   // table lines
    const char* header     = "";   // column name row
    const char* row_idx    = "";   // row index column
    const char* null_val   = "";   // null cells
    const char* number     = "";   // numeric / temporal values
    const char* bool_true  = "";   // true
    const char* bool_false = "";   // false
    const char* trunc      = "";   // the "..." suffix
    const char* type_int   = "";   // schema: integer type names
    const char* type_float = "";   // schema: float type names
    const char* type_str   = "";   // schema: string/binary type names
    const char* type_time  = "";   // schema: temporal type names
    const char* type_bool  = "";   // schema: bool type names
    const char* type_other = "";   // schema: everything else
    const char* meta_key   = "";   // summary labels ("File:", "Row groups:", …)
};

inline Colors g_color;

// ── Themes ───────────────────────────────────────────────────────────────────
//
// Two parallel palettes: ANSI escape strings for the non-interactive
// ASCII table and ncurses 256-color indices for the TUI. The Theme
// struct bundles both. Built-in themes live in `kThemes`; selected via
// --theme NAME. Anything else (TOML / per-user themes) can be plumbed
// in later by extending the table.
//
// On terminals with fewer than 256 colors, the TUI falls back to a small
// set of named COLOR_* indices regardless of theme — every theme provides
// `nc16_*` fallbacks for that case.
struct Theme {
    const char* name;

    // ANSI escape strings for the non-interactive table output.
    const char* reset;
    const char* border;
    const char* header;
    const char* row_idx;
    const char* null_val;
    const char* number;
    const char* bool_true;
    const char* bool_false;
    const char* trunc;
    const char* type_int;
    const char* type_float;
    const char* type_str;
    const char* type_time;
    const char* type_bool;
    const char* type_other;
    const char* meta_key;

    // ncurses palette (foreground colors; -1 == terminal default).
    // 256-color indices on c256-capable terminals.
    int nc_fg_header, nc_fg_index, nc_fg_null, nc_fg_number;
    int nc_fg_boolt,  nc_fg_boolf, nc_fg_sep;
    int nc_fg_search, nc_bg_search;
    int nc_bg_zebra;   // -1 disables zebra striping for this theme

    // 16-color fallback for old terminals.
    int nc16_fg_header, nc16_fg_index, nc16_fg_null, nc16_fg_number;
    int nc16_fg_boolt,  nc16_fg_boolf, nc16_fg_sep;
    int nc16_fg_search, nc16_bg_search;
};

// ── Built-in themes ──────────────────────────────────────────────────────────
// "default" matches the colors vv has used since 1.0 — bright accents
// on whatever the terminal's default background is.
inline const Theme kThemeDefault = {
    "default",
    "\033[0m", "\033[90m", "\033[1;97m", "\033[90m",
    "\033[2;3m", "\033[96m", "\033[92m", "\033[33m",
    "\033[90m",
    "\033[96m", "\033[93m", "\033[92m", "\033[95m", "\033[94m",
    "\033[37m", "\033[1m",
    /*nc*/ 111, 244, 243, 81, 114, 210, 238, 232, 220, 235,
    /*nc16*/ COLOR_WHITE, COLOR_WHITE, COLOR_WHITE, COLOR_CYAN,
             COLOR_GREEN, COLOR_YELLOW, COLOR_WHITE, COLOR_BLACK, COLOR_YELLOW,
};

// "dark" — slightly punchier than the default. Darker text gets pushed
// to brighter shades; assumes a true dark (near-black) background.
inline const Theme kThemeDark = {
    "dark",
    "\033[0m", "\033[38;5;240m", "\033[1;38;5;75m", "\033[38;5;244m",
    "\033[2;3;38;5;243m", "\033[38;5;81m", "\033[38;5;114m", "\033[38;5;210m",
    "\033[38;5;240m",
    "\033[38;5;81m", "\033[38;5;221m", "\033[38;5;150m", "\033[38;5;213m",
    "\033[38;5;111m", "\033[38;5;250m", "\033[1m",
    /*nc*/  75, 244, 243, 81, 114, 210, 240, 232, 221, 234,
    /*nc16*/ COLOR_CYAN, COLOR_WHITE, COLOR_WHITE, COLOR_CYAN,
             COLOR_GREEN, COLOR_RED, COLOR_WHITE, COLOR_BLACK, COLOR_YELLOW,
};

// "light" — for terminals with a light background. Bright accents would
// vanish, so every color is shifted to a darker mid-saturation tone.
// Null / dim text stays distinguishable from the background.
inline const Theme kThemeLight = {
    "light",
    "\033[0m", "\033[38;5;245m", "\033[1;38;5;25m", "\033[38;5;240m",
    "\033[2;3;38;5;244m", "\033[38;5;31m", "\033[38;5;28m", "\033[38;5;124m",
    "\033[38;5;245m",
    "\033[38;5;31m", "\033[38;5;130m", "\033[38;5;28m", "\033[38;5;90m",
    "\033[38;5;25m",  "\033[38;5;240m", "\033[1m",
    /*nc*/  25, 240, 244, 31, 28, 124, 245, 231, 130, 254,
    /*nc16*/ COLOR_BLUE, COLOR_BLACK, COLOR_WHITE, COLOR_BLUE,
             COLOR_GREEN, COLOR_RED, COLOR_BLACK, COLOR_WHITE, COLOR_YELLOW,
};

// "solarized-dark" — Ethan Schoonover's Solarized palette
// (base03/02/01/00 dark anchors, base0..3 light anchors, plus the
// accent ring yellow/orange/red/magenta/violet/blue/cyan/green).
// 256-color values come from the canonical Solarized table.
inline const Theme kThemeSolarizedDark = {
    "solarized-dark",
    "\033[0m", "\033[38;5;240m", "\033[1;38;5;33m", "\033[38;5;240m",
    "\033[2;3;38;5;241m", "\033[38;5;37m", "\033[38;5;64m", "\033[38;5;160m",
    "\033[38;5;240m",
    "\033[38;5;37m", "\033[38;5;136m", "\033[38;5;64m", "\033[38;5;125m",
    "\033[38;5;33m", "\033[38;5;244m", "\033[1m",
    /*nc*/  33, 240, 241, 37, 64, 160, 240, 234, 136, 235,
    /*nc16*/ COLOR_BLUE, COLOR_WHITE, COLOR_WHITE, COLOR_CYAN,
             COLOR_GREEN, COLOR_RED, COLOR_WHITE, COLOR_BLACK, COLOR_YELLOW,
};

// "solarized-light" — same accent ring, flipped backgrounds. base3
// (#fdf6e3) substitutes for the terminal default background here too.
inline const Theme kThemeSolarizedLight = {
    "solarized-light",
    "\033[0m", "\033[38;5;245m", "\033[1;38;5;33m", "\033[38;5;245m",
    "\033[2;3;38;5;244m", "\033[38;5;37m", "\033[38;5;64m", "\033[38;5;160m",
    "\033[38;5;245m",
    "\033[38;5;37m", "\033[38;5;136m", "\033[38;5;64m", "\033[38;5;125m",
    "\033[38;5;33m", "\033[38;5;240m", "\033[1m",
    /*nc*/  33, 245, 244, 37, 64, 160, 245, 230, 136, 254,
    /*nc16*/ COLOR_BLUE, COLOR_BLACK, COLOR_WHITE, COLOR_CYAN,
             COLOR_GREEN, COLOR_RED, COLOR_BLACK, COLOR_WHITE, COLOR_YELLOW,
};

// "colorblind" — the Okabe–Ito palette (orange, sky blue, bluish green,
// yellow, blue, vermillion, reddish purple), whose hues stay apart under the
// common colour-vision deficiencies; true / false are blue-green / vermillion
// rather than green / red. Mid tones, for dark or light backgrounds.
inline const Theme kThemeColorblind = {
    "colorblind",
    "\033[0m", "\033[38;5;244m", "\033[1;38;5;214m", "\033[38;5;244m",
    "\033[2;3;38;5;243m", "\033[38;5;74m", "\033[38;5;36m", "\033[38;5;166m",
    "\033[38;5;244m",
    "\033[38;5;74m", "\033[38;5;175m", "\033[38;5;36m", "\033[38;5;178m",
    "\033[38;5;214m", "\033[38;5;246m", "\033[1m",
    /*nc*/  214, 244, 243, 74, 36, 166, 240, 232, 178, 235,
    /*nc16*/ COLOR_YELLOW, COLOR_WHITE, COLOR_WHITE, COLOR_CYAN,
             COLOR_BLUE, COLOR_YELLOW, COLOR_WHITE, COLOR_BLACK, COLOR_YELLOW,
};

// "mono" — no colour: bold headers, dim indexes / nulls / borders, search
// matches in grey. For monochrome terminals, screenshots for print, and
// readers who find colour distracting.
inline const Theme kThemeMono = {
    "mono",
    "\033[0m", "\033[2m", "\033[1m", "\033[2m",
    "\033[2;3m", "", "", "",
    "\033[2m",
    "", "", "", "", "", "", "\033[1m",
    /*nc*/  -1, -1, -1, -1, -1, -1, -1, 232, 250, -1,
    /*nc16*/ -1, -1, -1, -1, -1, -1, -1, COLOR_BLACK, COLOR_WHITE,
};

inline const Theme* g_theme = &kThemeDefault;

// ── Terminal background detection (for zebra-stripe contrast) ─────────────────
// The default/dark themes' zebra shade is a near-black grey that only reads as a
// subtle stripe on a dark terminal; on a light terminal (e.g. JupyterLab's web
// terminal) it becomes a hard black band that swallows the default-foreground
// text. Detect the actual background so the stripe can adapt.
enum class TermBg { Unknown, Dark, Light };

inline TermBg g_term_bg = TermBg::Unknown;

void detect_term_bg();

// Full list, in the order the TUI picker presents them.
inline const Theme* const kAllThemes[] = {
    &kThemeDefault, &kThemeDark, &kThemeLight,
    &kThemeSolarizedDark, &kThemeSolarizedLight,
    &kThemeColorblind, &kThemeMono,
};

inline constexpr int kNumThemes = (int)(sizeof(kAllThemes) / sizeof(kAllThemes[0]));

const Theme* find_theme(const std::string& name);
// The theme names, comma-separated, in picker order.
std::string theme_names();
// A config-file `theme.FIELD = VALUE` line: FIELD is an output role (border,
// header, number, …; VALUE an SGR code such as 38;5;238) or tui.ROLE (VALUE a
// 256-colour index, -1 for the terminal's). "" or why it is not taken.
std::string add_theme_override(const std::string& field, const std::string& value);
// `base` with the config file's overrides applied (base itself without any).
const Theme* themed(const Theme* base);

void init_colors();

void strip_ws_inplace(std::string& s);

void load_user_config(Config& cfg);

bool save_user_setting(const std::string& key, const std::string& value);

const char* type_color(arrow::Type::type t);

arrow::Type::type display_type(const arrow::Field& f);
struct NumberLiteral {
    enum Kind { Int, UInt, Double } kind = Int;   // UInt: past int64
    int64_t  i = 0;
    uint64_t u = 0;
    double   d = 0;
    double as_double() const { return kind == Int ? (double)i : kind == UInt ? (double)u : d; }
};
bool parse_number(std::string_view s, NumberLiteral* out);
// A floating-point field of a text format (VCF Float, bigBed float / double):
// a number, or inf / infinity / nan in any case. Below the smallest
// subnormal it is 0.
bool parse_float_text(const std::string& s, double* out);
double half_to_double(uint16_t h);
double round_to_half(double v);
// Strings and binary of every layout: the types value_as_view reads.
bool is_text_type(arrow::Type::type id);
// A string or binary cell (dictionary-encoded or not) as a view into its
// array; false for null or another type.
bool value_as_view(const arrow::Array& ch, int64_t r, std::string_view* out);
// The array and index that hold a cell's value: itself, or a dictionary's
// entry. False when the cell is null.
inline bool resolve_dict_cell(const arrow::Array& a, int64_t r,
                       const arrow::Array** out_arr, int64_t* out_idx) {
    const arrow::Array* arr = &a;
    int64_t idx = r;
    if (a.type_id() == arrow::Type::DICTIONARY) {
        const auto& d = static_cast<const arrow::DictionaryArray&>(a);
        if (d.IsNull(r)) return false;
        arr = d.dictionary().get();
        idx = d.GetValueIndex(r);
    }
    if (arr->IsNull(idx)) return false;
    *out_arr = arr;
    *out_idx = idx;
    return true;
}
// Stable-sort `order`, positions into the chunks of `key` one after another.
void stable_sort_positions(const arrow::ArrayVector& key, bool descending, std::vector<int64_t>& order);

int effective_threads(const Config& cfg);

int effective_decode_threads(const Config& cfg);

inline constexpr const char* kVersion = "1.41.0";
// `bins` equal-width bins over [lo, hi] (the last one closed) counting
// `values` (NaN and values outside the range skipped); one bin when lo == hi.
// Empty when lo or hi is not finite or bins < 1.
std::vector<int64_t> histogram_bins(const std::vector<double>& values, double lo, double hi,
                                    int bins);
// SplitMix64: the reservoir samplers' random numbers (fixed seeds, so
// summaries are reproducible).
inline uint64_t splitmix64(uint64_t& x) {
    uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}
// One row of eight-level block glyphs (U+2581..U+2588), each bin scaled to
// the largest; an empty bin is a space.
std::string sparkline(const std::vector<int64_t>& bins);
// --cite: the year of this release and the DOI to cite: Zenodo's concept DOI,
// which resolves to the latest release. Both must match CITATION.cff (the
// year of `date-released`, and `doi`); the suite checks it.
inline constexpr const char* kReleaseYear = "2026";
inline constexpr const char* kDoi = "10.5281/zenodo.23365944";

void json_emit_string(const std::string& v);

void print_formats(bool as_json);

bool fends_ci(const std::string& s, const std::string& sfx);

// True when --vertical came from being invoked as `vh`, not from the user
// typing it. Document modes (markdown, plain text) reject a TYPED --vertical
// but must not fail `vh notes.md` on a flag nobody asked for.
inline bool g_vertical_from_argv0 = false;

// SAM FLAG bit names, as samtools flags / view -f / -F spell them.
inline const std::pair<const char*, int> kSamFlagNames[] = {
    {"PAIRED", 0x1},      {"PROPER_PAIR", 0x2}, {"UNMAP", 0x4},
    {"MUNMAP", 0x8},      {"REVERSE", 0x10},    {"MREVERSE", 0x20},
    {"READ1", 0x40},      {"READ2", 0x80},      {"SECONDARY", 0x100},
    {"QCFAIL", 0x200},    {"DUP", 0x400},       {"SUPPLEMENTARY", 0x800},
};

Config parse_args(int argc, char** argv);

// U+2026 HORIZONTAL ELLIPSIS — 3 UTF-8 bytes, but exactly 1 terminal column.
// Used as the truncation marker: shows more content than "..." for the same width.
inline constexpr const char ELLIPSIS[]    = "\xe2\x80\xa6";

// U+2205 EMPTY SET — 3 UTF-8 bytes, 1 terminal column.
// Displayed in place of NULL values: compact and unambiguous.
inline constexpr const char NULL_SYMBOL[] = "\xe2\x88\x85";

// Box-drawing glyphs (each 3 UTF-8 bytes, 1 terminal column).
inline constexpr const char BOX_HLINE[] = "\xe2\x94\x80";

inline constexpr const char BOX_VLINE[] = "\xe2\x94\x82";

inline constexpr const char BOX_TL[]    = "\xe2\x95\xad";

inline constexpr const char BOX_TR[]    = "\xe2\x95\xae";

inline constexpr const char BOX_BR[]    = "\xe2\x95\xaf";

inline constexpr const char BOX_BL[]    = "\xe2\x95\xb0";

inline constexpr const char BOX_LT[]    = "\xe2\x94\x9c";

inline constexpr const char BOX_RT[]    = "\xe2\x94\xa4";

inline constexpr const char BOX_TT[]    = "\xe2\x94\xac";

inline constexpr const char BOX_BT[]    = "\xe2\x94\xb4";

inline constexpr const char BOX_X[]     = "\xe2\x94\xbc";

// The non-interactive table's frame glyphs, chosen at runtime so `--box ascii`
// (or a non-UTF-8 locale) draws with plain ASCII instead of the box-drawing
// characters — which render as mojibake on a C-locale terminal, in an ASCII-only
// pipe, or when pasted somewhere without the font. The Unicode set reuses the
// constants above; the TUI keeps drawing them directly (an interactive terminal
// that runs the ncurses UI is assumed to handle UTF-8).
struct BoxGlyphs {
    const char *hline, *vline, *tl, *tr, *br, *bl, *lt, *rt, *tt, *bt, *x;
    // The truncation marker travels with the frame style: the ASCII table uses
    // "..." (3 columns) where the Unicode one uses "…" (1 column). Both are 3
    // bytes, so the byte arithmetic that finds a trailing marker is identical;
    // only the display width reserved for it differs, handled where it is used.
    const char *ell;
};

inline constexpr BoxGlyphs kBoxUnicode = {
    BOX_HLINE, BOX_VLINE, BOX_TL, BOX_TR, BOX_BR, BOX_BL,
    BOX_LT, BOX_RT, BOX_TT, BOX_BT, BOX_X, ELLIPSIS,
};

inline constexpr BoxGlyphs kBoxAscii = {
    "-", "|", "+", "+", "+", "+", "+", "+", "+", "+", "+", "...",
};

inline const BoxGlyphs* g_box = &kBoxUnicode;

std::string select_box_glyphs(const std::string& style);

std::string repeat_utf8(const char* glyph, int n);

std::string base64_encode(const std::string& in);

void osc52_copy(const std::string& s);

bool is_integer_type(arrow::Type::type t);

uint32_t utf8_decode(const std::string& s, size_t i, int* len);

int codepoint_width(uint32_t cp);

std::string sub_display(const std::string& s, int start, int width);
// `s` laid out on lines of at most `width` display columns, at most
// `max_lines` of them. A collection ([..], (..), {..}) breaks after a
// top-level ", ", other text after a space, and a stretch longer than a line
// at the column. When the text needs more lines, the last ends with the
// truncation marker.
std::vector<std::string> wrap_cell(const std::string& s, int width, int max_lines);

size_t utf8_prefix_for_width(const std::string& s, int max_cols);

bool truncate_cuts(const std::string& s, int max_w);
// A cell's text for truncate(·, max_w): a list, map or struct is formatted
// only as far as truncate() can keep (cell_text_capped), with the same
// result; any other value in full (cell_to_display_string).
std::string cell_text_for_width(const arrow::Array& arr, int64_t row, int max_w);

bool parse_rgb(const std::string& s, int* r, int* g, int* b);

int nearest_256(int r, int g, int b);

// Float text precision. The table / TUI show 6 significant digits; an export
// or an identity key (--distinct, --unique) must not: `%.6g` wrote 1234567.891
// and 1234567.892 both as "1.23457e+06", and merged them. While an ExactFloats
// guard is alive on this thread, cell_to_string writes the shortest decimal
// that reads back as the same value (to_chars would, but its floating-point
// overloads are missing from older macOS runtimes, so search the precision).
inline thread_local bool t_exact_floats = false;

struct ExactFloats {
    bool prev;
    ExactFloats() : prev(t_exact_floats) { t_exact_floats = true; }
    ~ExactFloats() { t_exact_floats = prev; }
    ExactFloats(const ExactFloats&) = delete;
    ExactFloats& operator=(const ExactFloats&) = delete;
};

// RFC 4180 quoting: wrap in double-quotes if the value contains the delimiter,
// a double-quote, or a newline; escape embedded quotes by doubling them.
// ── Export sink ──────────────────────────────────────────────────────────────
// The CLI's writers print to stdout (TSV / CSV / JSON) or to a path (Parquet /
// Arrow). export_view() runs the same writers on a frontend's worker thread
// and installs an ExportSink for that thread: the text writers then print to
// its file instead of stdout, every writer adds the rows it writes to
// progress->rows and stops between chunks once progress->cancel is set, and
// the CLI's "[N rows → path]" stderr summary is left out. With no sink (the
// CLI), the writers behave exactly as before.
// SHA-256 (core/sha256.cpp). hex() finishes the digest: call it once.
class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t n);
    std::string hex();
private:
    uint32_t      h_[8];
    unsigned char buf_[64];
    size_t        fill_  = 0;
    uint64_t      bytes_ = 0;
};

struct ExportSink {
    FILE*           out      = nullptr;   // text writers' output; null = stdout
    ExportProgress* progress = nullptr;
    Sha256*         hash     = nullptr;   // set: the text is hashed, not written (--fingerprint)
};

inline thread_local ExportSink* t_export = nullptr;

FILE* out_stream();
// Write text to the current export sink: out_stream(), or its hash.
void out_write(const char* p, size_t n);
inline void out_putc(char c) { out_write(&c, 1); }
// std::fwrite that remembers why a write failed (a full disk, a closed pipe).
void file_write(const char* p, size_t n, FILE* out);
int stdout_errno();   // the errno of the first failed write to stdout, or 0

bool export_canceled();

void export_count(int64_t rows);

inline constexpr const char kExportCanceled[] = "canceled";

// A header field as the delimited writers write it: quoted when it holds
// the separator, a double quote or a line break.
std::string csv_field_text(const std::string& val, char sep);
void write_csv_field(const std::string& val, char sep);
// `| ` and the text `s`, escaped, as a Markdown table cell (writers.cpp).
void md_append_cell(std::string& out, std::string_view s);

// ── Cell text for the exporters (core/format_fast.cpp) ───────────────────────
// cell_to_string()'s text appended to a buffer, with the switch on the type
// done once per column instead of once per cell. An appender is called for a
// non-null row only; values inside it (a dictionary entry, a list element)
// render their own nulls as NULL_SYMBOL, as cell_to_string does. The float
// appender is chosen by t_exact_floats at the time of the call, so pick inside
// the ExactFloats guard the text is for.
using CellAppender = void (*)(const arrow::Array&, int64_t, std::string&);
CellAppender pick_appender(const arrow::DataType& type);
// cell_to_string(arr, row) appended to `out`, nulls included.
void append_cell(const arrow::Array& arr, int64_t row, std::string& out);
// True when the text of `type` may be computed on several threads at once over
// the same arrays: a DictionaryArray builds dictionary() on first use without a
// lock, so a dictionary is allowed only at the top level, after
// prepare_parallel_format() has run on each of its chunks.
bool format_thread_safe(const arrow::DataType& type);
void prepare_parallel_format(const arrow::Array& arr);
size_t exact_float_chars(double v, bool single, char* buf);   // buf: 40 bytes
void append_binary_text(const uint8_t* p, int64_t n, std::string& out);
// The field appended to buf at `start` as write_csv_field writes it: the null
// symbol becomes an empty field, a field holding the separator, a double quote
// or a line break is quoted RFC 4180 style, and an unquoted field ends at its
// first NUL byte.
void finish_csv_field(std::string& buf, size_t start, char sep);
// A JSON string literal of `v`, appended.
void json_append_string(std::string& out, std::string_view v);

// Minimal InputStream that serves 'prefix' bytes first, then delegates to 'rest'.
// Used to "put back" the first non-preamble line when reading gzipped files.
class PrependInputStream : public arrow::io::InputStream {
    std::string  prefix_;
    size_t       pos_ = 0;
    std::shared_ptr<arrow::io::InputStream> rest_;
public:
    PrependInputStream(std::string prefix, std::shared_ptr<arrow::io::InputStream> rest)
        : prefix_(std::move(prefix)), rest_(std::move(rest)) {}

    arrow::Status Close() override { return rest_->Close(); }
    bool closed() const override { return rest_->closed(); }
    arrow::Result<int64_t> Tell() const override {
        return arrow::Status::NotImplemented("PrependInputStream::Tell");
    }
    arrow::Result<int64_t> Read(int64_t n, void* out) override {
        uint8_t* p = static_cast<uint8_t*>(out);
        int64_t total = 0;
        if (pos_ < prefix_.size()) {
            int64_t from_pre = std::min<int64_t>(n, (int64_t)(prefix_.size() - pos_));
            std::memcpy(p, prefix_.data() + pos_, (size_t)from_pre);
            pos_ += (size_t)from_pre; p += from_pre; n -= from_pre; total += from_pre;
        }
        if (n > 0) {
            ARROW_ASSIGN_OR_RAISE(int64_t from_rest, rest_->Read(n, p));
            total += from_rest;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};

// Sequential-only InputStream that wraps a raw file descriptor via read(2).
// We can't use Arrow's ReadableFile-by-fd here because that calls lseek()
// at open time (fails on a pipe), and arrow::io::StdinStream goes through
// std::cin which conflicts with our preceding raw read(2) sniff.
class FdInputStream : public arrow::io::InputStream {
    int  fd_     = -1;
    bool closed_ = false;
    int64_t pos_ = 0;
public:
    explicit FdInputStream(int fd) : fd_(fd) {}
    ~FdInputStream() override { if (!closed_) (void)Close(); }

    arrow::Status Close() override { closed_ = true; return arrow::Status::OK(); }
    bool closed() const override { return closed_; }
    arrow::Result<int64_t> Tell() const override { return pos_; }

    arrow::Result<int64_t> Read(int64_t n, void* out) override {
        uint8_t* p = (uint8_t*)out;
        int64_t total = 0;
        while (n > 0) {
            ssize_t got = ::read(fd_, p, (size_t)n);
            if (got == 0) break;
            if (got < 0) {
                if (errno == EINTR) continue;
                return arrow::Status::IOError("fd read failed: ", std::strerror(errno));
            }
            p += got; n -= got; total += got; pos_ += got;
        }
        return total;
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        ARROW_ASSIGN_OR_RAISE(auto buf, arrow::AllocateResizableBuffer(n));
        ARROW_ASSIGN_OR_RAISE(int64_t actual, Read(n, buf->mutable_data()));
        ARROW_RETURN_NOT_OK(buf->Resize(actual, false));
        return std::shared_ptr<arrow::Buffer>(std::move(buf));
    }
};

std::string chrom_alias(const std::string& n);

// Resolve a queried chromosome to the file's naming: `chrom` if the file has it,
// else its human/mouse alias if the file has that (noting the swap once), else
// `chrom` unchanged (so an actually-missing contig still errors/empties as before).
void region_note(const std::string& path, const std::string& text);   // see take_region_note
template <typename HavePred>
static std::string resolve_chrom(const std::string& chrom, HavePred have,
                                 const std::string& path, bool& noted) {
    if (have(chrom)) return chrom;
    std::string alt = chrom_alias(chrom);
    if (!alt.empty() && have(alt)) {
        if (!noted) {
            region_note(path, "region chromosome '" + chrom + "' not found; using '" + alt +
                                  "' (UCSC/Ensembl naming)");
            noted = true;
        }
        return alt;
    }
    return chrom;
}

// Buffered line reader wrapping an Arrow InputStream.
// Reads in 8 KiB chunks to amortise per-call overhead — critical for
// TruncateFieldsStream which processes every data line in GFF/SAM files.
class LineReader {
    std::shared_ptr<arrow::io::InputStream> src_;
    static constexpr int BUF = 8192;
    char   buf_[BUF];
    int    pos_ = 0, fill_ = 0;
    bool   eof_ = false;

    void refill_buf() {
        auto r = src_->Read(BUF);
        if (!r.ok() || (*r)->size() == 0) { eof_ = true; return; }
        fill_ = (int)(*r)->size();
        std::memcpy(buf_, (*r)->data(), fill_);
        pos_ = 0;
    }
public:
    explicit LineReader(std::shared_ptr<arrow::io::InputStream> s) : src_(std::move(s)) {}

    // Returns true if a '\n' terminated the line; false on EOF (line may have
    // content). Every '\r' is dropped.
    bool read_line(std::string* out) {
        out->clear();
        for (;;) {
            if (pos_ >= fill_) {
                if (eof_) return false;
                refill_buf();
                if (eof_ && pos_ >= fill_) return !out->empty();
            }
            const char* start = buf_ + pos_;
            const char* nl = static_cast<const char*>(std::memchr(start, '\n', (size_t)(fill_ - pos_)));
            const char* end = nl ? nl : buf_ + fill_;
            if (!std::memchr(start, '\r', (size_t)(end - start)))
                out->append(start, (size_t)(end - start));
            else
                for (const char* q = start; q < end; ++q)
                    if (*q != '\r') *out += *q;
            pos_ = (int)(end - buf_) + (nl ? 1 : 0);
            if (nl) return true;
        }
    }

    // Any bytes already fetched from the stream but not yet consumed by read_line.
    // Use this to create a PrependInputStream after preamble stripping so no
    // look-ahead bytes are lost.
    std::string leftover() const {
        return (pos_ < fill_) ? std::string(buf_ + pos_, fill_ - pos_) : std::string{};
    }
};

std::vector<std::string> strip_bed_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input, std::string* put_back);

std::vector<std::string> strip_psl_preamble(const std::shared_ptr<arrow::io::InputStream>& input,
                                            std::string* put_back);
std::vector<std::string> strip_prefix_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    char prefix_char, std::string* put_back);

std::vector<std::string> strip_gct_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::string* put_back, std::vector<std::string>* col_names);

std::vector<std::string> strip_pairs_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::string* put_back, std::vector<std::string>* col_names);

std::vector<std::string> strip_vcf_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    std::vector<std::string>* col_names_out, std::string* put_back);

std::vector<std::string> strip_tsv_csv_preamble(
    const std::shared_ptr<arrow::io::InputStream>& input,
    char delim, std::string* put_back,
    std::vector<std::string>* col_names_out);

// ── Region parsing ───────────────────────────────────────────────────────────
//
// Append the windows of a -r list, "chrom[:start[-end]][,…]", to *out as
// 0-based half-open (region.cpp has the grammar). `one_based`: the positions
// are 1-based inclusive (--coords NCBI). "" or an error naming the window.
std::string parse_region_list(const std::string& spec, bool one_based, std::vector<Region>* out);
// The list as -r text, 0-based half-open.
std::string region_list_text(const std::vector<Region>& windows);

// The contig lookup of the two functions below: a file's contig → its place
// among the file's contigs, or -1 for one the file does not have.
using ContigRank = std::function<int64_t(const std::string&)>;

// A window over a file's contig. The windows file_windows() returns do not
// overlap, but a row can reach into two of them; it is returned for the first.
// In ascending order that is the case exactly when the row starts at or after
// the end of the window before, `seen_end`.
struct FileWindow {
    std::string chrom;
    int64_t     start    = INT64_MIN;
    int64_t     end      = INT64_MAX;
    int64_t     seen_end = INT64_MIN;     // of the window before on this contig
};

// The windows asked for as windows over the file's contigs: names resolved
// (UCSC / Ensembl aliases, contig names that hold a colon), contigs the file
// lacks noted on stderr and dropped, the rest in the order of the file's
// contigs, then by position, with overlapping ones joined.
std::vector<FileWindow> file_windows(const std::vector<Region>& asked, const ContigRank& rank,
                                     const std::string& path);
// The windows as asked, one for one, with their names resolved: for the
// outputs with something per window (FASTA -r, --bins). One the file lacks
// keeps its name.
std::vector<Region> resolve_windows(const std::vector<Region>& asked, const ContigRank& rank,
                                    const std::string& path);
// "no contig 'x' in the file" as a region_note, once per file and contig.
void note_absent_contigs(const std::vector<std::string>& names, const std::string& path);

// Positions of one contig: windows that are added in any order, then seal()ed
// into a sorted list without overlaps to ask with a binary search.
class Spans {
    std::vector<std::pair<int64_t, int64_t>> v_;
public:
    void add(int64_t start, int64_t end) { v_.emplace_back(start, end); }
    void seal();
    const std::vector<std::pair<int64_t, int64_t>>& list() const { return v_; }
    bool overlaps(int64_t beg, int64_t end) const {
        const auto it = std::partition_point(v_.begin(), v_.end(), [&](const auto& w) { return w.second <= beg; });
        return it != v_.end() && it->first < end;
    }
};

// The asked windows against the contig names a forward read meets, line by
// line: each window under the name asked for, its UCSC / Ensembl alias, and
// its whole text where that could be a name. Which contigs the file has is
// known only at its end: finish() notes the ones never met.
class WindowScan {
    struct Contig { Spans spans; std::vector<size_t> asked; };
    std::map<std::string, Contig, std::less<>> contigs_;
    std::vector<std::string> asked_;     // the names asked for, …
    std::vector<char>        found_;     // … and whether a line had one
    std::string              path_;
    std::string              last_name_;                // the contig of the line before
    const Contig*            last_ = nullptr;
public:
    WindowScan(const std::vector<Region>& windows, std::string path);
    WindowScan(const WindowScan&) = delete;
    WindowScan& operator=(const WindowScan&) = delete;
    // Whether the 0-based half-open span reaches into a window.
    bool overlaps(std::string_view chrom, int64_t beg, int64_t end);
    void finish();
};

// htslib's text for a window: 1-based inclusive, the name in braces when it
// holds a colon or comma.
std::string region_to_htslib(const FileWindow& w);

bool tabix_index_exists(const std::string& path);
// True when `schema` has the chromosome / start / end columns a Parquet
// region query (-r) finds by name (parquet.cpp).
bool has_genomic_coord_columns(const arrow::Schema& schema);
// True when `path` is a PLINK .bed (binary genotypes), not a BED text file
// (open.cpp: its magic bytes).
bool is_plink_bed(const std::string& path);
// PLINK 1 genotypes (src/formats/plink.cpp) with the .bim / .fam beside them.
std::string open_plink_bed_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string filter_quote_name(const std::string& name);

// A pattern of `~` / `!~` (core/regex.cpp): std::regex's ECMAScript over
// bytes, run by RE2 where that gives the same answer. The constructor throws
// std::regex_error for a bad pattern. `std_only`: never RE2 (for tests).
class TextRegex {
public:
    explicit TextRegex(const std::string& pattern, bool std_only = false);
    ~TextRegex();
    // False also when std::regex gives up on `s` (libc++ stops a search that
    // backtracks too far): sets *gave_up, or without it says so once on stderr.
    bool search(std::string_view s, bool* gave_up = nullptr) const;
    bool linear() const;                 // RE2 runs it
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The filter that keeps a row when both `a` and `b` do ("" keeps every row).
std::string filter_both(const std::string& a, const std::string& b);

bool cell_as_double(const arrow::Table& tbl, int col, int64_t row,
                     double* out);

bool eval_atom(const arrow::Table& tbl, int64_t row, const FilterAtom& a,
                const std::vector<int>& read_indices);

// False when chunk `chunk` of `src` holds no row `fx` can match, judged from
// the source's ChunkBounds alone (no data read); true when it may, when the
// source keeps no bounds, for an empty filter, and under VV_NO_PUSHDOWN=1.
// VV_DEBUG_PUSHDOWN=1 notes each skipped chunk on stderr.
bool chunk_may_match(TabularSource& src, int chunk, const FilterExpr& fx);

// Chunk `c`'s rows that match `fx`, columns `cols` (which hold the filter's),
// as read_chunk + apply_filter give them; null when none. A chunk its bounds
// rule out is not read; on a random-access source the filter's columns are
// read first and the others only for a chunk with matches.
// `tally` (one per pass over a source) turns the split read off once most
// chunks read so far had matches, where it would read for nothing twice.
struct LateReadTally { int chunks = 0, with_matches = 0; };
arrow::Status read_filtered_chunk(TabularSource& src, int c, const std::vector<int>& cols,
                                  const FilterExpr& fx, std::shared_ptr<arrow::Table>* out,
                                  LateReadTally* tally = nullptr);

std::shared_ptr<arrow::Table> apply_filter(
 const std::shared_ptr<arrow::Table>& tbl, const FilterExpr& expr,
 const std::vector<int>& read_indices);

// The number of rows of `tbl` that `expr` keeps (apply_filter's row count,
// without building the table).
int64_t count_filter_matches(const arrow::Table& tbl, const FilterExpr& expr,
                             const std::vector<int>& read_indices);

std::vector<int> union_with_filter(
 const std::vector<int>& base, const FilterExpr& expr);

// ── autoSql parser (minimal, hand-rolled) ────────────────────────────────────
//
// Parses the bigBed-embedded autoSql definition into an ordered list of
// (name, Arrow-type) pairs. The full UCSC autoSql grammar is sizeable
// (it can describe nested structs); for bigBed we only need the field
// list inside the top-level `table ... ( ... )` block. Unsupported types
// (object, simple, table references, lstring lists) fall back to `string`.
struct AutosqlField {
    std::string                     name;
    std::shared_ptr<arrow::DataType> arrow_type;
    bool                            is_list = false;
    std::shared_ptr<arrow::DataType> elem_type;  // only valid if is_list
};

std::vector<AutosqlField> parse_autosql(const std::string& sql);

// ── LociSSD manifest parser (minimal, hand-rolled) ───────────────────────────
//
// The manifest is a UTF-8 JSON blob in the Parquet file footer under the
// `lociSSD_manifest` key. We only need three fields: each chromosome's
// `name`, `row_offset`, and `rows`. A focused string-scanning extractor is
// simpler than pulling in a JSON library and is robust to additive future
// fields. Returns true on a successful parse of at least one chromosome.
struct LocissChrom {
    std::string name;
    int64_t     row_offset = 0;
    int64_t     rows       = 0;
};

// The manifest's per-chromosome row ranges: `chromosomes` (format 2 / 3) or
// `chromosome_table` (format 5).
bool parse_lociss_chromosomes(const std::string& json,
                              std::vector<LocissChrom>* out);
// The manifest's format_version, 0 when it has none; and whether this vv
// reads that version's manifest (2, 3, 5, or none stated).
int  lociss_format_version(const std::string& json);
bool lociss_format_known(int version);

bool lociss_manifest_value(const std::string& json, const char* key,
                           std::string* out);

std::string assembly_to_species(const std::string& assembly);

std::string open_lociss_v4_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

// Arrow's streaming CSV / JSON readers read ahead on its IO thread pool and parse
// on the CPU pool. A source that stops reading a large file part-way (a preview,
// a thumbnail) and is destroyed leaves that pipeline running; at process exit
// it then races the destruction of Arrow's thread pools and memory pool — a
// hang or crash in exit(). So each reader is fed through a ReadGate: closing a
// source flips the gate, which makes further reads return end-of-file, and then
// drains the reader so the blocks already read ahead finish. Afterwards nothing
// belonging to that source is left running.
struct ReadGate { std::atomic<bool> stop{false}; };

class GatedInputStream : public arrow::io::InputStream {
    std::shared_ptr<arrow::io::InputStream> inner_;
    std::shared_ptr<ReadGate>               gate_;
public:
    GatedInputStream(std::shared_ptr<arrow::io::InputStream> inner,
                     std::shared_ptr<ReadGate> gate)
        : inner_(std::move(inner)), gate_(std::move(gate)) {}
    arrow::Status Close() override { return inner_->Close(); }
    bool closed() const override { return inner_->closed(); }
    arrow::Result<int64_t> Tell() const override { return inner_->Tell(); }
    arrow::Result<int64_t> Read(int64_t n, void* buf) override {
        if (gate_->stop.load()) return 0;
        return inner_->Read(n, buf);
    }
    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(int64_t n) override {
        if (gate_->stop.load()) return std::make_shared<arrow::Buffer>(nullptr, 0);
        return inner_->Read(n);
    }
};

// Stop `gate` and drain `reader` (csv or json StreamingReader) until it reports
// the end of its (now truncated) input or an error, then release it. Bounded:
// only the blocks already read ahead remain to be parsed.
template <class Reader>
static void close_stream_reader(std::shared_ptr<Reader>& reader,
                                const std::shared_ptr<ReadGate>& gate) {
    if (!reader) return;
    if (gate) gate->stop.store(true);
    for (int i = 0; i < 1024; ++i) {
        std::shared_ptr<arrow::RecordBatch> b;
        if (!reader->ReadNext(&b).ok() || !b) break;
    }
    reader.reset();
}

// A chunk a whole-file pass could not read is skipped, its rows missing.
// note_chunk_error() keeps the first such error of the run, and
// run_read_status() is the source's own read status or, when that is OK,
// that error — so the run still ends in an error (exit 1) instead of a short
// output that looks complete.
void note_chunk_error(const arrow::Status& st);
// Forget the noted chunk error (a CLI run that reads the input again).
void reset_chunk_error();
arrow::Status run_read_status(const TabularSource& src);

std::vector<int> select_field_indices(
 const TabularSource& src, const Config& cfg,
 std::vector<std::string>* unknown_out = nullptr,
 bool include_hidden = false);

// The schema's column nearest to `probe` by edit distance ("" when none is
// close): the did-you-mean of --select, --compute.
std::string closest_column_name(const arrow::Schema& schema, const std::string& probe);
std::string unknown_columns_error(const TabularSource& src,
                                  const std::vector<std::string>& unknown);

std::string open_parquet_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

bool is_parquet_source(const TabularSource& src);
// "" when every row group's row count agrees with its column chunks; else
// the message for a footer that claims more rows than a chunk holds.
std::string parquet_row_count_error(const parquet::FileMetaData& meta);
// A Parquet writer for `schema`. A fixed_size_list column is written from
// list arrays (parquet_writable gives them), and the stored ARROW:schema
// keeps the fixed-size type, so ParquetSource reads the column back as
// written.
arrow::Result<std::unique_ptr<parquet::arrow::FileWriter>> open_parquet_writer(
    const std::shared_ptr<arrow::Schema>& schema, std::shared_ptr<arrow::io::OutputStream> sink,
    std::shared_ptr<parquet::WriterProperties> props,
    std::shared_ptr<parquet::ArrowWriterProperties> arrow_props);
// `t` as an open_parquet_writer writer takes it: no list slot that is null,
// or under a null struct, holds values (Arrow's writer up to 24.0.0 refuses
// one), and fixed-size lists as lists.
arrow::Result<std::shared_ptr<arrow::Table>> parquet_writable(const std::shared_ptr<arrow::Table>& t);

enum class DelimKind { CSV, TSV, BED, VCF, GFF, SAM, PAF, Mpileup, Mtx, IntervalList, Psl };

// TSV layouts read by DelimKind::TSV with their own header handling.
enum class TsvDialect { None, Bedpe, Pairs, Gct, Maf, Blast };

// ENCODE peak / signal flavours of BED. Carried alongside DelimKind::BED so
// the BED reader can apply variant-specific column names (signalValue,
// pValue, qValue, peak, value, sequence) instead of the generic +1/+2.
enum class BedVariant {
    None,         // vanilla BED3..BED12
    NarrowPeak,   // BED6+4: chr,start,end,name,score,strand + signal,p,q,peak
    BroadPeak,    // BED6+3: chr,start,end,name,score,strand + signal,p,q
    GappedPeak,   // BED12+3
    BedGraph,     // BED4: chr,start,end,value(float)
    TagAlign,     // BED6 with col3 = sequence (not Name)
};

std::shared_ptr<arrow::Table> batch_slice_to_table(
    const arrow::RecordBatch& batch,
    const std::vector<int>& col_indices,
    const std::shared_ptr<arrow::Schema>& full_schema);

// Trailing-window size (in decoded batches) for forward-only streaming
// sources. A forward-only stream can't re-read a freed batch, so we keep only
// the most-recent `cap` batches resident and free older ones; their
// (first_row, num_rows) metadata is retained forever so total_rows() /
// chunk_meta() / num_chunks() stay exact. This bounds RAM to ~cap×batch
// regardless of file size: pressing G / deep-scrolling a multi-GB stream no
// longer loads the whole file. Override with VV_STREAM_BATCH_CAP (used by the
// test suite to force eviction on a modest fixture). Operations that must see
// the whole file at once (search / sort / filter / stats) pin retention first
// (set_retain_all), so they keep their current behaviour.
//
// A run that prints and exits reads front to back and asks for a window of 4
// (stream_forward_only); a viewer scrolls back over 64.
inline std::atomic<int> g_stream_batches{64};
inline void stream_forward_only() { g_stream_batches = 4; }
inline bool stream_is_forward_only() { return g_stream_batches == 4; }
inline int stream_batch_cap() {
    static const int asked = [] {
        const char* e = std::getenv("VV_STREAM_BATCH_CAP");
        return e ? std::max(0, std::atoi(e)) : 0;
    }();
    return asked > 0 ? asked : g_stream_batches.load(std::memory_order_relaxed);
}

// Per-batch byte budget for record-oriented streaming sources (FASTA/FASTQ).
// Batching purely by record count assumes records are small; a genome FASTA of
// a few chromosome-sized records would otherwise pack gigabytes into one batch,
// defeating the trailing-window eviction above. Cap the accumulated payload per
// batch so memory stays bounded by record size, not file size. A single record
// larger than the budget still forms its own (one-row) batch — no record is
// split or dropped. BCF batches use the same budget for their record text (a
// 2,504-sample record is ~10 KB). Override with VV_FASTX_BATCH_BYTES (used by
// the test suite).
inline int64_t fastx_byte_budget() {
    static const int64_t budget = [] () -> int64_t {
        if (const char* e = std::getenv("VV_FASTX_BATCH_BYTES")) {
            char* end = nullptr;
            long long v = std::strtoll(e, &end, 10);
            if (end != e && v > 0) return (int64_t)v;
        }
        return (int64_t)64 << 20;   // 64 MiB
    }();
    return budget;
}

int64_t csv_block_bytes();
// The block size the delimited reader parses in: csv_block_bytes(), or the
// smaller block chosen after the first one at the default size (make_reader).
int64_t csv_parse_block_bytes();

// The window's byte bound: after the count cap, older batches are freed while
// the ones still held exceed this many bytes (the newest two are always
// kept). 64 batches of a 2,504-sample BCF are ~10 GB; of a BAM, ~1 GB.
// Override with VV_STREAM_BYTE_CAP (tests).
inline int64_t stream_byte_cap() {
    static const int64_t cap = [] () -> int64_t {
        if (const char* e = std::getenv("VV_STREAM_BYTE_CAP")) {
            char* end = nullptr;
            long long v = std::strtoll(e, &end, 10);
            if (end != e && v > 0) return (int64_t)v;
        }
        return (int64_t)1 << 30;   // 1 GiB
    }();
    return cap;
}

// The batches of a forward-only streaming source: the trailing window that is
// still held, and the (first_row, num_rows) of every batch read, kept forever
// so chunk_meta() / total_rows() stay exact. push() frees the oldest batches
// past the window's count and byte bounds, unless pin(true) said to keep them
// all. A freed batch reads as nullptr (read_chunk() returns CapacityError).
class BatchWindow {
    std::vector<std::shared_ptr<arrow::RecordBatch>> batches_;
    std::vector<int64_t> first_row_, num_rows_, bytes_;
    int64_t rows_    = 0;
    int64_t held_    = 0;       // bytes of the batches from lo_ on
    size_t  lo_      = 0;       // the first batch still held
    bool    pinned_  = false;
    bool    evicted_ = false;
public:
    void push(std::shared_ptr<arrow::RecordBatch> batch) {
        first_row_.push_back(rows_);
        num_rows_.push_back(batch->num_rows());
        rows_ += batch->num_rows();
        // Once per batch: the walk over a wide batch's buffers is not cheap.
        bytes_.push_back(arrow::util::TotalBufferSize(*batch));
        held_ += bytes_.back();
        batches_.push_back(std::move(batch));
        if (pinned_) return;
        while (batches_.size() - lo_ > (size_t)stream_batch_cap() ||
               (batches_.size() - lo_ > 2 && held_ > stream_byte_cap())) {
            held_ -= bytes_[lo_];
            batches_[lo_++].reset();
            evicted_ = true;
        }
    }
    void pin(bool all) { pinned_ = all; }
    bool evicted_any() const { return evicted_; }
    int  size() const { return (int)batches_.size(); }
    bool empty() const { return batches_.empty(); }
    int64_t rows() const { return rows_; }              // read so far
    const std::shared_ptr<arrow::RecordBatch>& operator[](size_t i) const { return batches_[i]; }
    ChunkMeta meta(int i) const { return {first_row_[(size_t)i], num_rows_[(size_t)i]}; }
    // TabularSource::chunk_bytes: -1 once the batch was released.
    int64_t bytes(int i) const {
        return i < 0 || i >= size() || !batches_[(size_t)i] ? -1 : bytes_[(size_t)i];
    }
};

void split_delimited_line(const std::string& line, char delim,
                          std::vector<std::string>* out);

std::vector<std::string>
leading_zero_columns(const std::vector<std::string>& sample_lines, char delim,
              const std::vector<std::string>& col_names);

// The columns a run of a CSV / TSV uses, as written on its command line:
// exact names (--select, --sort keys, --unique), the --filter text (parsed
// against the file's typed columns once they are known) and, for --count,
// any one column. Inactive: every column.
struct ColumnNeed {
    bool active = false;
    bool any_one = false;
    std::vector<std::string> names;
    std::string filter;
};

// What the run will read, decided before the open (open_source_dispatch).
// `vcf_sites_only`: a VCF's lines are cut after INFO before Arrow parses
// them — the run reads no FORMAT / sample column. `parse_threads` > 1: a
// full scan, parsed on that many threads (ParallelCsvReader). `columns`: a
// CSV / TSV converts only these (ConvertOptions::include_columns); the
// source's schema is then those columns. `preview_rows` > 0: the run shows
// that many rows from the top and exits, so the first block parsed need hold
// no more than those.
struct DelimitedHints {
    bool vcf_sites_only = false;
    int  parse_threads  = 1;
    int64_t preview_rows = 0;
    ColumnNeed columns;
    // --on-bad-row: "skip" / "null" check every row's field count
    // (FieldCountStream); otherwise a malformed row stops the read with an
    // error naming its line. --bad-rows: where the skipped / padded rows go.
    std::string on_bad_row;
    std::string bad_rows_path;
    // --types: (column, string|int|float); plain CSV / TSV only.
    std::vector<std::pair<std::string, std::string>> col_types;
    // Types the format gives its columns, by the names the reader sees, and
    // columns that are reals even if the first 16 MiB hold whole numbers.
    std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>> pinned;
    std::vector<std::string> late_double;
};
std::string open_delimited_source(const std::string& path, DelimKind kind, const std::vector<Region>& region,
                                  std::unique_ptr<TabularSource>* out, char delim_override = 0,
                                  HeaderMode header_mode = HeaderMode::Auto,
                                  TsvDialect dialect = TsvDialect::None,
                                  const std::vector<std::string>& paf_tags = {},
                                  DelimitedHints hints = {});

std::string open_delimited_stream(std::shared_ptr<arrow::io::InputStream> input,
                                  const std::string& path_label, DelimKind kind, bool is_gz,
                                  const std::vector<Region>& region, std::unique_ptr<TabularSource>* out,
                                  char delim_override = 0, HeaderMode header_mode = HeaderMode::Auto,
                                  DelimitedHints hints = {});

// A CSV / TSV read error that names a --types to read the file with ("…, and
// --types CHR:string reads it"): the column and the type. False otherwise.
bool parse_widen_hint(const std::string& msg, std::string* col, std::string* type);

// True when `src` is a CSV / TSV reader that applied --types.
bool delimited_took_types(const TabularSource& src);
bool bam_took_types(const TabularSource& src);

void delimited_apply_column_names(TabularSource& src, const std::vector<std::string>& names,
                                  std::string note);

bool delimited_mtx_shape(TabularSource* src, int64_t* rows, int64_t* cols);

void delimited_apply_tenx_sidecar(TabularSource& src, int kind);

void delimited_apply_bed_variant(TabularSource& src, BedVariant v);

// R data (src/formats/rdata.cpp): .rds / .RData data frames, vectors, matrices.
std::string open_rdata_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

// UCSC wiggle (src/formats/wig.cpp): fixedStep / variableStep expanded to
// bedGraph rows.
std::string open_wig_source(const std::string& path, const Config& cfg,
                            std::unique_ptr<TabularSource>* out);

std::string delimited_first_line_after_meta(const std::string& path);

std::string delimited_first_line_after_meta_raw(const std::string& path);

std::vector<std::string> parse_bam_tag_list(const std::string& spec,
                                            std::string* err);

std::string open_bam_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string open_bam_pileup_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string open_bcf_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string open_big_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string open_fastx_source(const std::string& path, bool is_fastq, const Config& cfg, std::unique_ptr<TabularSource>* out);
// FASTA with -r: one row per window (name, start, end, length, seq) via the
// file's .fai index.
std::string open_faidx_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

// Result of the binary heuristic.
enum class TextSniffResult { Text, Binary, Utf16, Utf32 };

TextSniffResult sniff_text(const char* p, size_t n);

std::string text_binary_error(const std::string& what,
                              TextSniffResult r);

// Compressed input (src/core/compress.cpp): the codec a stream starts with,
// by magic bytes, and a decoded stream over it.
enum class StreamCodec { None, Gzip, Zstd, Bz2, Xz };
StreamCodec sniff_codec(const uint8_t* m, size_t n);
// The codec a file starts with; rewinds `rf`.
StreamCodec sniff_file_codec(const std::shared_ptr<arrow::io::RandomAccessFile>& rf);
const char* codec_label(StreamCodec c);           // "gzip", "zstd", "bzip2", "xz", ""
bool has_compression_suffix(const std::string& path);    // .gz .bgz .zst .zstd .xz .bz2
std::string strip_compression_suffix(const std::string& path);
// `in` decoded with codec `c` (None: `in` itself). "" or an error.
// Text that starts with a UTF-16 byte-order mark is replaced by its UTF-8 form,
// and lone-CR line ends by LF.
std::string decode_text(std::shared_ptr<arrow::io::InputStream>* in);
std::string decode_stream(StreamCodec c, std::shared_ptr<arrow::io::InputStream> in,
                          std::shared_ptr<arrow::io::InputStream>* out);
// Open `path` and decode it by its magic bytes; *codec gets the codec found.
std::string open_decoded_file(const std::string& path, std::shared_ptr<arrow::io::InputStream>* out,
                              StreamCodec* codec = nullptr);

std::string open_text_stream(const std::string& label, std::shared_ptr<arrow::io::InputStream> in,
                             std::unique_ptr<TabularSource>* out);

bool text_final_newline(const TabularSource& src);

std::string open_json_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);
// Whether the options read every row of the file (an export or a report without -n).
bool full_scan_run(const Config& cfg);

std::string open_json_stream(const std::string& label, std::shared_ptr<arrow::io::InputStream> input,
                             StreamCodec comp, std::unique_ptr<TabularSource>* out);

bool is_json_source(const TabularSource* src);
namespace vvjson {

bool looks_like_json(const std::string& head);
}  // namespace vvjson

std::shared_ptr<arrow::io::InputStream> json_document_stream(TabularSource* src);

void make_json_stream_source(const std::string& label, std::shared_ptr<arrow::io::InputStream> in,
                             std::unique_ptr<TabularSource>* out);

std::string open_twobit_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);

std::shared_ptr<arrow::DataType> arrow_type_for_id(arrow::Type::type t);

std::string open_sqlite_source(const std::string& path, std::unique_ptr<TabularSource>* out);

std::vector<std::unique_ptr<TabularSource>> sqlite_sibling_tables(TabularSource* src);

std::string open_ipc_source(const std::string& path, bool is_feather, std::unique_ptr<TabularSource>* out);

std::string open_ipc_stream_file(const std::string& path, std::unique_ptr<TabularSource>* out);

std::string open_ipc_stream(const std::string& label, std::shared_ptr<arrow::io::InputStream> in,
                            std::unique_ptr<TabularSource>* out);

bool looks_like_ipc_stream(const uint8_t* m, size_t n);
#if VV_HAVE_ORC

std::string open_orc_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);
// Whether an ORC file's statistics show timestamps beyond 64-bit nanoseconds.
bool orc_needs_microseconds(const std::string& path);
#endif

void remove_spooled_files();
// Remove `path` when vv exits, normally or on SIGINT / SIGTERM / SIGHUP (a
// temporary file; unlinking one that is gone already is harmless).
void spool_register(const std::string& path);
// `t` with text as binary, decimals as fixed-width binary and temporal types
// as their integers, nested types included: the type to View a column as for
// a full structural check.
std::shared_ptr<arrow::DataType> structural_twin(const std::shared_ptr<arrow::DataType>& t);
// Column `a` (named `name`) checked in full — offsets, lengths, child arrays,
// dictionary indices — but not UTF-8 or decimal precision. "OK" or an
// Invalid naming the column, for a corrupt file.
arrow::Status check_column_structure(const arrow::Array& a, const std::string& name);

std::string human_bytes(int64_t sz);

// `verb` and `expected` (the total size, when known) word the progress line.
std::string spool_stream(const std::shared_ptr<arrow::io::InputStream>& in,
                         const std::string& ext, std::string* path_out,
                         int64_t* bytes_out, const std::string& progress = "",
                         const char* verb = "decompressing", int64_t expected = -1);


// ── In-memory adapter: wrap an Arrow Table as a TabularSource ────────────────
//
// Used by `--sample` (and potentially future row-selecting flags) to feed
// a pre-computed Table through the normal rendering / export pipeline as
// if it had been read from a file.
class MemoryTableSource : public TabularSource {
protected:
    std::shared_ptr<arrow::Table>    table_;
    std::string                       label_;
    std::string                       footer_str_;
    std::vector<std::string>          hidden_;
    bool                              is_text_ = false;
    bool                              region_applied_ = false;
    std::shared_ptr<arrow::Schema>    full_schema_;   // keep_schema(): else null
    int64_t                           total_rows_ = -1;
    std::vector<int>                  place_;         // its columns' places in table_, -1: not held

public:
    // The table holds only the columns `held` of `full`: the source keeps the
    // schema (and so what a position, a range or a type class in --select
    // means) of the file, and refuses to read a column it does not hold.
    void keep_schema(std::shared_ptr<arrow::Schema> full, const std::vector<int>& held) {
        place_.assign((size_t)full->num_fields(), -1);
        for (size_t k = 0; k < held.size(); ++k) place_[(size_t)held[k]] = (int)k;
        full_schema_ = std::move(full);
    }
    // The rows of the whole result when the table holds its first ones alone.
    void set_total_rows(int64_t n) { total_rows_ = n; }
    // Set when this table was derived from a plain-text source (--tail on a
    // .log), so the frontends keep rendering it as text rather than as a
    // one-column table.
    void mark_text() { is_text_ = true; }
    bool is_text() const override { return is_text_; }
    // Set when the table was built for Config::region (a --bins summary).
    void mark_region_applied() { region_applied_ = true; }
    bool region_applied() const override { return region_applied_; }
protected:
    // For slice navigation: swap the underlying table without
    // re-creating the source (preserves identity for the TUI).
    void replace_table(std::shared_ptr<arrow::Table> t, std::string footer) {
        table_      = std::move(t);
        footer_str_ = std::move(footer);
    }
public:
    MemoryTableSource(std::shared_ptr<arrow::Table> t,
                       std::string label, std::string footer,
                       std::vector<std::string> hidden = {})
        : table_(std::move(t)),
          label_(std::move(label)),
          footer_str_(std::move(footer)),
          hidden_(std::move(hidden)) {}

    std::shared_ptr<arrow::Schema> schema() const override {
        return full_schema_ ? full_schema_ : table_->schema();
    }
    int64_t total_rows() const override { return total_rows_ >= 0 ? total_rows_ : table_->num_rows(); }
    int     num_chunks() const override { return 1; }
    ChunkMeta chunk_meta(int) const override {
        return {0, table_->num_rows()};
    }
    arrow::Status read_chunk(int /*i*/, const std::vector<int>& col_indices,
                              std::shared_ptr<arrow::Table>* out) override {
        std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
        arrow::FieldVector fields;
        for (int c : col_indices) {
            const int at = full_schema_ ? place_[(size_t)c] : c;
            if (at < 0)
                return arrow::Status::Invalid("column '", full_schema_->field(c)->name(), "' was not read");
            cols.push_back(table_->column(at));
            fields.push_back(table_->schema()->field(at));
        }
        *out = arrow::Table::Make(arrow::schema(fields), cols,
                                  table_->num_rows());
        return arrow::Status::OK();
    }
    const std::string& path() const override { return label_; }
    std::string footer() const override { return footer_str_; }
    std::vector<std::string> hidden_for_display() const override { return hidden_; }
    bool random_access() const override { return true; }
};

// A source that derives columns from another one's (--expand, --flatten,
// --gt-stats, --samples, --compute): it supplies read() and footer(), and says
// which of its columns are the inner source's, unchanged. Everything else
// about the file is the inner source's answer. Chunk boundaries are the inner
// ones, so the streaming contract (retention, chunk_meta, row counts) holds.
class ForwardingSource : public TabularSource {
protected:
    std::unique_ptr<TabularSource> inner_;
    std::shared_ptr<arrow::Schema> schema_;
    int                            n_inner_ = 0;   // the inner source's columns

    // The inner column that column `c` is; -1 for a derived one. As written:
    // the derived columns come after all of the inner ones.
    virtual int inner_column(int c) const { return c < n_inner_ ? c : -1; }
    // Chunk i, or with rows >= 0 the first `rows` rows (i is then 0).
    virtual arrow::Status read(int i, int64_t rows, const std::vector<int>& cols,
                               std::shared_ptr<arrow::Table>* out) = 0;
    arrow::Status read_inner(int i, int64_t rows, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) {
        return rows >= 0 ? inner_->read_first(rows, cols, out) : inner_->read_chunk(i, cols, out);
    }

public:
    const TabularSource& inner() const { return *inner_; }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    arrow::Status read_chunk(int i, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        return read(i, -1, cols, out);
    }
    arrow::Status read_first(int64_t rows, const std::vector<int>& cols,
                             std::shared_ptr<arrow::Table>* out) override {
        return read(0, rows, cols, out);
    }
    // Per column: a derived one has no bounds, format or width of its own.
    bool chunk_bounds(int i, int col, ChunkBounds* out) override {
        const int c = inner_column(col);
        return c >= 0 && inner_->chunk_bounds(i, c, out);
    }
    std::string format_cell(int col, std::string val) const override {
        const int c = inner_column(col);
        return c >= 0 ? inner_->format_cell(c, std::move(val)) : val;
    }
    int min_col_width(int col) const override {
        const int c = inner_column(col);
        return c >= 0 ? inner_->min_col_width(c) : TabularSource::min_col_width(col);
    }

    int64_t   total_rows() const override { return inner_->total_rows(); }
    int       num_chunks() const override { return inner_->num_chunks(); }
    ChunkMeta chunk_meta(int i) const override { return inner_->chunk_meta(i); }
    void      ensure(int i) override { inner_->ensure(i); }
    void      set_retain_all(bool b) override { inner_->set_retain_all(b); }
    bool      random_access() const override { return inner_->random_access(); }
    bool      evicted_any() const override { return inner_->evicted_any(); }
    int64_t   chunk_bytes(int i) const override { return inner_->chunk_bytes(i); }
    arrow::Status read_status() const override { return inner_->read_status(); }
    bool region_applied() const override { return inner_->region_applied(); }
    int64_t slice_count() const override { return inner_->slice_count(); }
    int64_t slice() const override { return inner_->slice(); }
    bool change_slice(int d, bool abs, int64_t t) override { return inner_->change_slice(d, abs, t); }
    bool is_matrix_tab() const override { return inner_->is_matrix_tab(); }
    // full_matrix() is not the inner one's: that lacks the derived columns.
    PreviewLimit preview_limit() const override { return inner_->preview_limit(); }
    const std::string& path() const override { return inner_->path(); }
    std::string tab_label() const override { return inner_->tab_label(); }
    std::string created_by() const override { return inner_->created_by(); }
    std::string top_banner() const override { return inner_->top_banner(); }
    std::string sequence_alphabet() const override { return inner_->sequence_alphabet(); }
    bool show_cells_in_full() const override { return inner_->show_cells_in_full(); }
    std::vector<std::string> preamble_above() const override { return inner_->preamble_above(); }
    std::vector<std::string> preamble_below() const override { return inner_->preamble_below(); }
    std::vector<std::string> source_header() const override { return inner_->source_header(); }
    std::vector<std::string> hidden_for_display() const override { return inner_->hidden_for_display(); }
    void add_details(FileDetails& d) const override { inner_->add_details(d); }
};

class WorkbookSource : public MemoryTableSource {
public:
    using MemoryTableSource::MemoryTableSource;
    virtual std::vector<std::unique_ptr<TabularSource>>
    open_sibling_sheets() const = 0;
    std::vector<std::unique_ptr<TabularSource>> expand_tabs() const override {
        return open_sibling_sheets();
    }
};

arrow::Result<std::shared_ptr<arrow::Table>>
csv_buffer_to_table(const std::string& buf);

std::string open_xlsx_source(const std::string& path, std::unique_ptr<TabularSource>* out);

std::string open_ods_source(const std::string& path, std::unique_ptr<TabularSource>* out, bool flat = false);
namespace h5v {

std::string open_hdf5_source(const std::string& path, std::unique_ptr<TabularSource>* out,
                             bool matrix_long = false);

// Zarr stores (src/formats/zarr.cpp): a .zarr directory or a .zarr.zip.
bool is_zarr_dir(const std::string& path);
std::string open_zarr_source(const std::string& path, const Config& cfg,
                             std::unique_ptr<TabularSource>* out);

// Shared with the Cooler reader (src/formats/cooler.cpp).
// A scalar string attribute of an HDF5 object; "" when absent or not a string.
std::string read_string_attr(hid_t obj, const char* name);
// "'<dataset path>': cannot read HDF5 dataset: <why>" (names a missing filter).
std::string h5_read_failure(hid_t dset);
// Register vv's decoders for HDF5 filters libhdf5 lacks (LZF); once per process.
void register_hdf5_filters();
// libhdf5 is usually built without its thread-safe option: no two threads may
// be inside it at once, even on different files. Every HDF5-backed source is
// returned wrapped by lock_hdf5_source, which holds hdf5_mutex() around each
// call (and its destruction); the open functions hold it while they run.
std::recursive_mutex& hdf5_mutex();
std::unique_ptr<TabularSource> lock_hdf5_source(std::unique_ptr<TabularSource> src);
}  // namespace h5v

// The sibling tabs the interactive viewer opens beside a workbook-like source
// (xlsx, ods, HDF5 / AnnData): its sheets; empty for any other source.
std::vector<std::unique_ptr<TabularSource>> workbook_siblings(const TabularSource& src);

// Multiple sequence alignments (src/formats/msa.cpp): Stockholm, Clustal,
// PHYLIP, NEXUS, MSF, A2M / A3M, aligned FASTA. `kind` ("stockholm",
// "clustal", "phylip", "nexus", "msf", "a3m", "afa") or "" to decide by
// msa_kind() and then the extension.  `strict`: a name that does not say PHYLIP needs
// sequences of the declared length.
std::string open_msa_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out,
                            std::string kind = {}, bool strict = false);
// UCSC MAF (src/formats/maf.cpp): a .maf that starts with "##maf", streamed,
// a row per "s" line.
std::string open_maf_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);
// The alignment format a file's first lines show (a kind above), or "".
std::string msa_kind(const std::string& path);
// A FASTA file whose first records (those whole in its first 64 KiB, at
// least two) have one length and gaps ('-'): an alignment, not sequences.
bool fasta_is_aligned(const std::string& path);
// UCSC chain files (src/formats/chain.cpp), streamed: tabs `chains` and
// `blocks`; and Picard / HTSJDK metrics files (src/formats/picard.cpp): tabs
// `metrics` and `histogram`.
std::string open_chain_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out);
std::string open_picard_metrics_source(const std::string& path, std::unique_ptr<TabularSource>* out);
// Flow cytometry files (src/formats/fcs.cpp): events, parameters, keywords.
std::string open_fcs_source(const std::string& path, std::unique_ptr<TabularSource>* out);
// GenBank / EMBL flat files (src/formats/genbank.cpp): features, records, sequences.
std::string open_genbank_source(const std::string& path, const Config& cfg,
                                std::unique_ptr<TabularSource>* out);

// Oxford Nanopore POD5 (src/formats/pod5.cpp): reads / signal / run_info tabs.
std::string open_pod5_source(const std::string& path, std::unique_ptr<TabularSource>* out);

// Text from a file as valid UTF-8 (invalid bytes → U+FFFD) (src/core/common.cpp).
std::string valid_utf8(std::string_view v);

// The obs / var row cap of an AnnData store for this run (src/core/open.cpp):
// the preview cap in the viewer, every row (or -n) for a complete answer.

// DuckDB databases (src/formats/duckdb.cpp; libduckdb optional, VV_HAVE_DUCKDB).
bool is_duckdb_file(const std::string& path);
std::string open_duckdb_source(const std::string& path, const Config& cfg,
                               std::unique_ptr<TabularSource>* out);

// Cooler Hi-C contact matrices (src/formats/cooler.cpp): .cool, .mcool.
bool is_cooler_file(const std::string& path);
std::string open_cooler_source(const std::string& path, const Config& cfg,
                               std::unique_ptr<TabularSource>* out);
namespace npz {

// `slice`: the slice an array of 3+ axes opens at (clamped to its range).
std::string open_npz_source(const std::string& path, int64_t slice, std::unique_ptr<TabularSource>* out);

std::string open_npy_source(const std::string& path, int64_t slice, std::unique_ptr<TabularSource>* out);
}  // namespace npz

std::string open_decoded_pileup_source(std::unique_ptr<TabularSource>  src,
                                       std::unique_ptr<TabularSource>* out);
namespace md {

// Logical "colour role" for a run. Maps to a g_color field at render
// time so light / dark / solarized themes work without re-rendering.
enum MdRole : uint8_t {
    ROLE_NONE = 0,
    ROLE_H1, ROLE_H2, ROLE_H3, ROLE_H4_PLUS,
    ROLE_CODE,
    ROLE_QUOTE,
    ROLE_LINK,
    ROLE_LINK_URL,
    ROLE_LIST_MARK,
    ROLE_HR,
    ROLE_IMAGE,
};

struct MdSegment {
    std::string text;
    uint16_t    style = 0;
    uint8_t     role  = ROLE_NONE;
    bool        verbatim = false;   // OSC-8 escape etc. — pass through
                                    // emit_line_ansi without SGR wrapping,
                                    // and don't count against the wrap
                                    // budget in wrap_runs.
};

struct MdLine {
    std::vector<MdSegment> runs;
};

enum class MdBlockKind {
    Heading, Paragraph, Code, Quote, List, ListItem,
    HRule, TablePlaceholder, Image, Spacer
};

struct MdBlock {
    MdBlockKind kind = MdBlockKind::Paragraph;
    int         level = 0;             // heading level OR list nesting
    std::vector<MdLine> lines;
    int         table_idx = -1;        // points into MarkdownDoc::tables
    int         image_idx = -1;
};

struct MarkdownDoc {
    std::vector<MdBlock> blocks;
    std::vector<std::shared_ptr<arrow::Table>> tables;
    std::vector<std::string>                   table_captions;
    std::string  source_dir;
    std::string  source_path;
};

enum class ImageProto { None, Kitty, ITerm2 };

ImageProto detect_image_proto();

// `plain_escapes`: no inline images and no OSC 8 hyperlinks (an image shows
// its [alt] stub, a link its URL in brackets) — for the TUI, whose text view
// draws SGR colours only.
std::string parse_markdown_file(const std::string& path,
                                 int width,
                                 MarkdownDoc* out,
                                 bool plain_escapes = false);

void emit_via_pager(const std::function<void()>& emit_fn);

void emit_markdown_stdout(const MarkdownDoc& doc);
// The rendered document, one ANSI-coloured screen line per entry (a blank
// line between blocks), as emit_markdown_stdout writes it.
std::vector<std::string> markdown_lines(const MarkdownDoc& doc);
}  // namespace md

std::vector<std::pair<std::string,std::string>>
parse_kv_list(const std::string& s);

bool looks_like_kv_list(const std::string& s);

// The INFO fields a VCF header declares: Integer / Float with Number=1 as
// int64 / double, with any other Number as a list of them, Flag as bool, the
// rest as text.
std::vector<std::pair<std::string, std::shared_ptr<arrow::DataType>>>
parse_vcf_info_headers(const std::vector<std::string>& preamble);

bool is_expanded_source(const TabularSource& src);
bool is_delimited_source(const TabularSource& src);    // likewise
bool reads_delimited(const TabularSource& src);        // the reader itself

// Transcript annotations packed in one INFO key (core/annotations.cpp): VEP's
// CSQ, SnpEff's ANN, bcftools' BCSQ, or any other key whose ##INFO
// Description lists its '|'-separated subfields.
struct AnnotationKey { std::string name; std::vector<std::string> subfields; };
std::vector<AnnotationKey> annotation_keys(const std::vector<std::string>& header);
// `inner` with a column KEY.SUBFIELD per subfield of `keys` (from its INFO
// column), or one row per transcript of the one key. `types`: --types entries
// of those columns.
std::string open_annotation_source(std::unique_ptr<TabularSource> inner, const std::vector<AnnotationKey>& keys,
                                   bool per_transcript,
                                   const std::vector<std::pair<std::string, std::string>>& types,
                                   std::unique_ptr<TabularSource>* out);
// The terms of --expand ("INFO,CSQ").
std::vector<std::string> expand_terms(const std::string& spec);

// --compute 'name=expr' (core/compute.cpp): `inner` with one column appended
// per spec; "" or the error (syntax with a caret, unknown column, a text
// column in arithmetic, a name in use).
std::string open_compute_source(std::unique_ptr<TabularSource> inner, const std::vector<std::string>& specs,
                                std::unique_ptr<TabularSource>* out);
// The source a ComputeSource wraps; nullptr for any other source.
// The column names the specs read that they do not define themselves (in
// order, repeats kept), and the names they define; false on a syntax error.
bool compute_columns_read(const std::vector<std::string>& specs, std::vector<std::string>* names,
                          std::vector<std::string>* defined);
// An integer-typed cell (integers, dates / times / durations, booleans;
// dictionary cells decoded) as int64; false for a null, another type, or a
// uint64 beyond int64.
bool array_value_as_int64(const arrow::Array& a, int64_t r, int64_t* out);

bool text_ext(const std::string& p);
// Whether the text at `path` is a tab-separated table (open.cpp).
bool looks_like_tab_table(const std::string& path);

bool has_no_extension(const std::string& path);

std::string open_text(const std::string& path, const Config& cfg,
                      std::unique_ptr<TabularSource>* out,
                      bool note = false);

// A markdown file's embedded GFM tables, one per tab (like a workbook's
// sheets). The CLI renders markdown in main() before it ever reaches
// open_source(); the other libvvcore consumers — the Qt GUI and the KDE
// plugins — do go through open_source(), where a .md previously fell to the
// plain-text reader and showed as a single `line` column. This surfaces its
// tables instead. A markdown file with no table is left to the text reader.
class MarkdownTablesSource : public MemoryTableSource {
    std::vector<std::shared_ptr<arrow::Table>> tables_;
    std::vector<std::string>                   captions_;
    size_t                                     which_;

    static std::string tab_name(const std::vector<std::string>& caps, size_t i) {
        if (i < caps.size() && !caps[i].empty()) return caps[i];
        return "table " + std::to_string(i + 1);
    }
public:
    MarkdownTablesSource(std::vector<std::shared_ptr<arrow::Table>> tables,
                         std::vector<std::string> captions,
                         const std::string& path, size_t which)
        : MemoryTableSource(tables[which], path,
              "Format: markdown table (" + tab_name(captions, which) + ")"),
          tables_(std::move(tables)), captions_(std::move(captions)),
          which_(which) {}

    std::string tab_label() const override { return tab_name(captions_, which_); }

    std::vector<std::unique_ptr<TabularSource>> expand_tabs() const override {
        std::vector<std::unique_ptr<TabularSource>> out;
        for (size_t i = 0; i < tables_.size(); ++i) {
            if (i == which_) continue;
            out.push_back(std::make_unique<MarkdownTablesSource>(
                tables_, captions_, path(), i));
        }
        return out;
    }
};

bool fastx_ext(const std::string& path, const std::string& det,
               std::initializer_list<const char*> exts);

std::string open_source_dispatch(const std::string& path, const Config& cfg,
                         std::unique_ptr<TabularSource>* out);

std::string build_contigs(const Config& cfg,
                          std::unique_ptr<TabularSource>* out);

std::string build_seq_stats(const Config& cfg, std::unique_ptr<TabularSource>* out);

std::string render_heatmap(TabularSource& src, const Config& cfg);

std::string write_delimited(TabularSource& src, const Config& cfg);

std::string write_markdown(TabularSource& src, const Config& cfg);

// "" when writing `out_path` cannot overwrite or join the input `in_path`
// (the same file, or a file inside an input dataset directory); else why.
std::string output_conflict(const std::string& in_path, const std::string& out_path);
// Parquet / Arrow to cfg.parquet_out / cfg.arrow_out: a file is written as
// <file>.part and renamed once the input was read whole (an existing file is
// kept on failure); `-` is spooled and copied to stdout under the same rule.
std::string write_parquet(TabularSource& src, const Config& cfg);

std::string write_arrow(TabularSource& src, const Config& cfg);

std::string write_json(TabularSource& src, const Config& cfg);

std::string validate_lociss(const std::string& path);

std::string shorten_reader_error(std::string msg);

// The lines of a format's header that are its record of origin, for
// TabularSource::source_header() (core/modes.cpp). family: '@' a SAM header
// (@PG), 'V' a VCF header (## other than the field / contig definitions), 'G'
// a GFF / GTF preamble (#! and ## pragmas other than ##gff-version /
// ##sequence-region).
std::vector<std::string> lineage_header_lines(char family, const std::vector<std::string>& lines);

// `s` cut at each '\n' (no empty last line for a trailing newline).
inline std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find('\n', a);
        if (b == std::string::npos) b = s.size();
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

std::string print_describe(TabularSource& src, const Config& cfg);

// The schema table (at most `max_cols` columns, 0 = all), then the file info.
void print_schema_block(TabularSource& src, int max_cols = 0);
// Data columns the table / vertical view prints of a matrix tab, unless
// --select or -c chooses.
constexpr int kMatrixViewCols = 200;

void print_schema_metadata(const arrow::Schema& schema);

void emit_metadata_json(const arrow::Schema& schema);

std::string format_label_of(TabularSource& src);
// File details (src/core/details.cpp): a size as "2.1 KiB", a ratio as
// "1.62×" ("" when either side is 0), and --info's text / JSON output.
std::string detail_size(int64_t bytes);
std::string detail_ratio(int64_t raw, int64_t stored);
void print_details(const FileDetails& d, bool json);
// A VCF / BCF or SAM / BAM / CRAM header's sections (src/formats/htslib.cpp):
// what the header states, its INFO / FORMAT / FILTER definitions or read
// groups and programs; nothing for another file.
void header_details(const std::string& path, FileDetails& d);

std::string print_stats_only(TabularSource& src, const Config& cfg);

std::string print_unique(TabularSource& src, const Config& cfg);

// `project`: hold only the columns the rest of the run reads (--select, the
// --sort keys), for a run that is not a viewer.
std::string build_sample(std::unique_ptr<TabularSource>& src,
                          const Config& cfg, bool project = false);

std::string build_tail(std::unique_ptr<TabularSource>& src,
                        const Config& cfg, bool project = false);

// project: keep only the columns --select names (and the sort column), for
// a caller whose output is limited to them by name (an export); the TUI's
// start view refers to columns by index, so it keeps the full schema.
std::string build_sort(std::unique_ptr<TabularSource>& src,
                        const Config& cfg, bool project = false, int64_t keep = 0);

std::string build_distinct(std::unique_ptr<TabularSource>& src,
                           Config& cfg);

// Keep only the source rows `rows` (any order, duplicates ignored), in source
// order, as a MemoryTableSource. Reads chunk by chunk and holds only the
// rows kept.
std::string build_row_subset(std::unique_ptr<TabularSource>& src,
                             const std::vector<int64_t>& rows);
#ifndef VV_CORE_LIB

// The view the TUI opens with, from --select / --filter / --sort, applied as
// its own live state (the column layout, the `&` filter, the `s` sort) so it
// can be changed or cleared in the viewer. Applies to the first file.
struct TuiStart {
    std::vector<int> select;     // source field indices, in --select order; empty = all
    std::string      filter;     // --filter text; empty = none
    int              sort_col = -1;   // --sort column's field index; -1 = none
    bool             sort_desc = false;
    // The first file's rows were built before the viewer opened (--distinct,
    // --sample, --tail, a --sort by several columns): the options they were
    // built with, for `Y` and `:region`. Null: the source is the file's.
    std::shared_ptr<const Config> made;
};

std::string run_json_viewer(const std::string& file, const std::string& table_path,
                            const std::string& label, bool lines, bool keys_from_tty,
                            const Config& cfg, bool* term_failed);
#endif

int json_path_kind(const std::string& path);

std::string open_json_file(const std::string& path,
                           std::shared_ptr<arrow::io::InputStream>* out);
#ifndef VV_CORE_LIB

bool run_table_viewer(std::vector<std::unique_ptr<TabularSource>> srcs, const Config& cfg,
                      const TuiStart& start, std::unique_ptr<TabularSource>* first);
#endif

// ── Platform (src/core/platform.cpp) ─────────────────────────────────────────
// `why`, the errno of a failed write to stdout, says that the reader of the
// pipe has gone away.
bool stdout_reader_gone(int why);
// The last character that separates directories in a path; npos without one.
size_t last_separator(const std::string& path);
// The system calls whose POSIX and Windows forms differ.

// The terminal's size in cells; false when `fd` is not a terminal.
bool term_size(int fd, int* cols, int* rows);
// fnmatch(3) with no flags: `*`, `?`, `[...]` and `\` escapes.
bool glob_match(const char* pattern, const char* name);
// mkstemps(3): replace the six Xs before the last `suffix_len` characters of
// `*tmpl` and create that file; its descriptor, or -1.
int make_temp_file(std::string* tmpl, int suffix_len = 0);
// The directory for temporary files: $TMPDIR, else the system's.
std::string temp_dir();
// A read-write file in temp_dir() for data one process writes and reads
// back: its descriptor, or -1 with errno set. On POSIX it is unlinked at
// once (*path ""); on Windows *path names it and it is removed by
// close_scratch_file, or at exit.
int open_scratch_file(std::string* path);
void close_scratch_file(int fd, const std::string& path);
// Write / read exactly n bytes at byte `off` of the file; false with errno
// set (ENOSPC for a write that stores nothing, EIO for a read past the end).
bool write_at(int fd, const void* buf, size_t n, int64_t off);
bool read_at(int fd, void* buf, size_t n, int64_t off);
void set_env(const char* name, const char* value, bool overwrite = true);
// A character device, FIFO or socket (stdin redirected from one, /dev/stdin, a
// process substitution): read once and spooled, not opened by name.
bool path_is_pipe(const std::string& path);
// Windows: UTF-8 console output, ANSI escape processing and binary stdin /
// stdout (no line-ending translation). Nothing elsewhere.
void init_console();
// Point stderr at the null device; returns the saved descriptor (or -1) for
// stderr_unmute, which restores it.
int stderr_mute();
void stderr_unmute(int saved);
// A whole file mapped read-only (mmap / MapViewOfFile). An empty file maps
// to no bytes. On POSIX the mapping is registered with vvjson's SIGBUS guard,
// so a file truncated while mapped reads as zeros past its new end and
// truncated() turns true, instead of the process dying.
class MappedFile {
public:
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile();
    // "" or why the file could not be mapped.
    std::string open(const std::string& path);
    const uint8_t* data() const { return static_cast<const uint8_t*>(view_); }
    size_t size() const { return size_; }
    bool truncated() const;
private:
    void*  view_  = nullptr;
    size_t size_  = 0;
    int    guard_ = -1;
};

// ── Remote input (src/core/remote.cpp) ───────────────────────────────────────
// A URL (https://, s3://, gs://, ...; not file://) names remote input, read
// through htslib's hFILE layer when its htslib has libcurl.
// The URL without its ?query / #fragment (a pre-signed URL's signature), for
// matching extensions; other paths unchanged.
std::string strip_url_query(const std::string& url);
// The last path component of a URL, query removed and %XX decoded: its label.
std::string url_display_name(const std::string& url);
// is_remote_url, remote_schemes and remote_supported are in vvcore.hpp.
std::string remote_unsupported_message(const std::string& url);
// A local file (arrow::io::ReadableFile) or a URL (over an hFILE), for reading
// at offsets.
arrow::Result<std::shared_ptr<arrow::io::RandomAccessFile>> open_input_file(const std::string& path);
// The first up-to-n bytes of a file or URL; false when it cannot be opened.
bool read_head(const std::string& path, void* buf, size_t n, size_t* got);

int detect_terminal_width();

std::string print_vertical_table(TabularSource& src, const Config& cfg);

std::string print_table(TabularSource& src, const Config& cfg,
                        bool with_footer = true);

void render_multitab_schema(
 std::vector<std::unique_ptr<TabularSource>>& tabs,
 const std::string& path);

std::string render_multitab_table(
 std::vector<std::unique_ptr<TabularSource>>& tabs,
 const Config& cfg);

void emit_schema_json(TabularSource& src, const std::string& fmt_name);

const char* json_table_flag(const Config& cfg);

std::string print_json_document(arrow::io::InputStream& in, const Config& cfg,
                                bool lines);

enum class DocKind { Markdown = 1, Text = 2 };

std::string document_flag_error(const Config& cfg, DocKind kind);

bool tui_wanted(const Config& cfg);

int emit_text_stream(TabularSource& src, const Config& cfg);

std::string preflight_path(const std::string& path);

std::string preview_refusal(const TabularSource& src, const std::string& mode,
                            int64_t rows_wanted = -1, bool cols_matter = true);

std::string select_tab(std::unique_ptr<TabularSource>& src,
                       const std::string& tab);

// Record counts held in a BAM (.bai / .csi), BCF (.csi) or bgzipped VCF
// (.tbi / .csi) index, per reference sequence — what `samtools idxstats` and
// `bcftools index --stats` print, read without touching the records. A CRAM
// index (.crai) holds none. `names` is the index's own sequence order (a
// tabix index lists only sequences that have records).
// --check: compare cfg.paths' reference sequences with the first one's,
// printing a report; "" or the error, `compatible` false on a mismatch.
std::string run_check(const Config& cfg, bool* compatible);
// --diff: compare cfg.paths' two tables (schema, row count, cells in file
// order), printing a report; "" or the error, `same` false when they differ.
std::string run_diff(const Config& cfg, bool* same);

// The assembly a contig table belongs to ("GRCh38 / hg38 (Homo sapiens)"),
// by its chr1 / 1 length; "" when none is known.
std::string detect_assembly(const std::vector<std::string>& names,
                            const std::vector<int64_t>& lengths);
// The sequence names a tabix index (.tbi / .csi beside `path`) lists; false
// when there is no index.
bool tabix_seqnames(const std::string& path, std::vector<std::string>* out);
// --bins N: a bigWig's mean / min / max / coverage in N bins per -r window
// (else per chromosome), from its zoom levels when one suits.
std::string open_bigwig_bins(const Config& cfg, std::unique_ptr<TabularSource>* out);
// A bigWig / bigBed file's chromosomes and their lengths.
bool big_chrom_list(const std::string& path, std::vector<std::string>* names,
                    std::vector<int64_t>* lengths);

struct IndexStats {
    bool                     variant = false;
    std::vector<std::string> names;
    std::vector<uint64_t>    mapped, unmapped;   // unmapped: alignments only
    uint64_t                 no_coor = 0;        // unplaced unmapped reads
    uint64_t total() const {
        uint64_t n = no_coor;
        for (size_t i = 0; i < mapped.size(); ++i) n += mapped[i] + unmapped[i];
        return n;
    }
};

bool read_index_stats(const std::string& path, IndexStats* out, const std::string& index = {});
