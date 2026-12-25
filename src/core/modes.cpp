// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Document modes (markdown, text, JSON documents) and shared CLI helpers.

#include "internal.hpp"
#include "rows.hpp"

#include <deque>

// ── Document modes (markdown today; plain text next) ─────────────────────────
//
// A "document" is a file vv renders rather than tabulates. It returns early in
// main(), before the TabularSource pipeline, so most of the tabular flag
// surface simply does not apply.
//
// Markdown used to IGNORE those flags: `vv --count foo.md` rendered the
// document and exited 0, and so did --schema / --describe / --stats /
// --list-tabs. PR #86 removed exactly that class of silent no-op everywhere
// else; this is the same fix for the one path that was missed.
//
// Markdown deliberately KEEPS --tsv / --csv / --select / --filter: a markdown
// file can embed GFM tables, and those flags genuinely drive them.
// Plain text differs from markdown in both directions. It IS a real
// TabularSource (one utf8 column, `line`), so --count / --tail / --filter /
// --list-columns / -n work naturally and are allowed. But --tsv / --csv /
// --select on a file with no fields produce output that fails downstream
// parsers for no stated reason, so those are errors here and not for markdown.
// ── JSON documents (routing) ─────────────────────────────────────────────────
//
// A JSON file is a document first: on a pipe `vv x.json` prints it re-indented
// (or, with --json-paths, as path = value lines). A flag that asks for rows or
// columns — an export, a report, a filter, -n, --table, --no-tree — keeps it
// on the table path (JsonSource), exactly as before.

// 1 for .json, 2 for NDJSON / JSON Lines (after .gz / .bgz / .zst), else 0.
int json_path_kind(const std::string& path) {
    const std::string p = strip_compression_suffix(path);
    // GeoJSON, Jupyter notebooks and HTTP archives are JSON documents.
    if (fends_ci(p, ".json") || fends_ci(p, ".geojson") || fends_ci(p, ".ipynb") ||
        fends_ci(p, ".har")) return 1;
    if (fends_ci(p, ".ndjson") || fends_ci(p, ".jsonl")) return 2;
    return 0;
}

// The first flag that asks for JSON as a table, or nullptr.
const char* json_table_flag(const Config& cfg) {
    struct F { bool set; const char* name; };
    const F flags[] = {
        {cfg.delimiter == '\t', "--tsv"}, {cfg.delimiter == ',', "--csv"},
        {cfg.delimiter != 0, "--delimiter"}, {cfg.json_array, "--json"},
        {cfg.json_lines, "--ndjson"}, {cfg.md, "--md"},
        {!cfg.parquet_out.empty(), "--parquet"}, {!cfg.arrow_out.empty(), "--arrow"},
        {cfg.schema_only, "--schema"}, {cfg.describe, "--describe"},
        {cfg.stats_only, "--stats"}, {cfg.info, "--info"}, {cfg.count, "--count"},
        {!cfg.unique_cols.empty(), "--value-counts"}, {cfg.sample_n > 0, "--sample"},
        {cfg.tail_rows_set, "--tail"}, {cfg.list_columns, "--list-columns"},
        {cfg.list_tabs, "--list-tabs"}, {!cfg.tab.empty(), "--tab"},
        {cfg.heatmap, "--heatmap"}, {cfg.distinct, "--distinct"},
        {!cfg.filter_expr.empty(), "--filter"}, {!cfg.select_cols.empty(), "--select"},
        {!cfg.sort_col.empty(), "--sort"}, {cfg.flatten, "--flatten"},
        {!cfg.expand_col.empty(), "--expand"}, {!cfg.compute.empty(), "--compute"},
        {cfg.head_rows_set, "-n"},
        {cfg.vertical, "--vertical"}, {cfg.max_cols > 0, "-c"},
        {cfg.max_col_w_set, "-w"}, {cfg.no_index, "--no-index"},
        {cfg.no_header, "--no-header"},
        {!cfg.region.empty() || !cfg.regions_file.empty(), "-r"},
        {cfg.in_delimiter != 0, "-d"}, {cfg.no_interactive, "--table"},
        {cfg.json_no_tree, "--no-tree"},
    };
    for (const auto& f : flags) if (f.set) return f.name;
    return nullptr;
}

// Print a JSON document from `in` (pretty, or --json-paths); "" or the error.
std::string print_json_document(arrow::io::InputStream& in, const Config& cfg,
                                bool lines) {
    const vvjson::JsonError e = vvjson::write_json_document(
        in, stdout, cfg.json_paths ? vvjson::JsonOut::Paths : vvjson::JsonOut::Pretty,
        lines, /*color=*/*g_color.reset != '\0');
    return e.ok() ? std::string() : e.describe();
}

// The decoded bytes of a JSON file (gzip / zstd / bzip2 / xz by magic).
std::string open_json_file(const std::string& path,
                           std::shared_ptr<arrow::io::InputStream>* out) {
    return open_decoded_file(path, out);
}


std::string document_flag_error(const Config& cfg, DocKind kind) {
    const int k = (int)kind;
    const bool md = (kind == DocKind::Markdown);
    const char* what = md ? "a markdown file" : "a text file";
    // `both` = rejected by markdown and by text; MD / TX = one kind only.
    const int BOTH = 3, MD = 1, TX = 2;
    struct Rule { bool set; int kinds; const char* flag; const char* why; };
    const Rule rules[] = {
        {cfg.schema_only,              BOTH, "--schema",    md ? "it has no columns" : "its only column is `line`"},
        {cfg.describe,                 BOTH, "--describe",  md ? "it has no columns" : "its only column is `line`"},
        {cfg.stats_only,               BOTH, "--stats",     "it has no Parquet metadata"},
        {cfg.info,                     BOTH, "--info",      md ? "it is a document, not a table" : "it is read as plain text"},
        {cfg.seq_stats,                BOTH, "--seq-stats", "it is not a FASTA / FASTQ file"},
        {cfg.count,                    MD,   "--count",     "it has no rows"},
        {!cfg.unique_cols.empty(),     BOTH, "--value-counts", md ? "it has no columns" : "its only column is `line`"},
        {cfg.sample_n > 0,             BOTH, "--sample",    "it has no rows"},
        {cfg.heatmap,                  BOTH, "--heatmap",   "it has no numeric columns"},
        {cfg.list_columns,             MD,   "--list-columns", "it has no columns"},
        {cfg.list_tabs,                BOTH, "--list-tabs", "it has no component tabs"},
        {!cfg.tab.empty(),             BOTH, "--tab",       "it has no component tabs"},
        {cfg.slice >= 0,               BOTH, "--slice",     "it is not an array"},
        {!cfg.expand_col.empty(),      BOTH, "--expand",    md ? "it has no columns" : "its only column is `line`"},
        {!cfg.select_cols.empty(),     TX,   "--select",    "its only column is `line`"},
        {!cfg.parquet_out.empty(),     BOTH, "--parquet",   "it is not tabular"},
        {!cfg.arrow_out.empty(),       BOTH, "--arrow",     "it is not tabular"},
        {cfg.json_array || cfg.json_lines, BOTH, "--json",  "it is not tabular"},
        {cfg.pileup,                   BOTH, "--pileup",    "it is not an alignment file"},
        {cfg.decode_pileup,            BOTH, "--decode-pileup", "it is not an mpileup file"},
        {cfg.tail_rows_set,            MD,   "--tail",      "it has no rows"},
        {cfg.delimiter != 0,           TX,   "--tsv/--csv/--delimiter",
                                             "it has no fields to separate; it is already plain text"},
        {cfg.md,                       TX,   "--md/--markdown",
                                             "it has no fields; a one-column `line` table is not a table"},
        {cfg.vertical && !g_vertical_from_argv0,
                                       BOTH, "--vertical",  md ? "it has no columns to transpose"
                                                               : "its only column is `line`"},
    };
    for (const auto& r : rules) {
        if (!r.set || !(r.kinds & k)) continue;
        return std::string(r.flag) + " does not apply to " + what + " — " + r.why;
    }
    return "";
}


// Will the interactive viewer take over? The single source of truth for that
// question — main() asks it twice (once to decide whether --tail may stream,
// once to actually launch), and the two must not drift.
bool tui_wanted(const Config& cfg) {
#ifdef VV_NO_TUI
    (void)cfg;
    return false;   // built without the viewers: always the table / document output
#else
    bool auto_tui = !cfg.no_interactive && !cfg.delimiter && !cfg.vertical
                    && cfg.parquet_out.empty() && cfg.arrow_out.empty()
                    && !cfg.head_rows_set
                    && isatty(STDOUT_FILENO) && isatty(STDIN_FILENO);
    return cfg.interactive || auto_tui;
#endif
}

// Stream a text source to stdout verbatim: the bytes that came in, with the
// line terminators put back. `vv f.log > copy` must be byte-identical to
// f.log, so this deliberately does NOT go through the table renderer, the
// index gutter, truncation, or the colouriser.
//
// Honours -n N (0 = all), --tail N and --filter 'line contains "..."'.
int emit_text_stream(TabularSource& src, const Config& cfg) {
    Config line;                       // the one column, whatever --select says
    line.filter_expr = cfg.filter_expr;
    RowStream in;
    if (auto e = in.open(src, line, true); !e.empty()) {
        std::fprintf(stderr, "vv: %s: %s\n", cfg.path.c_str(), e.c_str());
        return 1;
    }
    // A trailing line with no terminator must stay that way. Only TextSource
    // knows; anything else (stdin) is treated as newline-terminated.
    const bool final_newline = text_final_newline(src);

    // --tail keeps a bounded ring of the last N lines (of which -n prints the
    // first); everything else streams straight out.
    const bool tail = cfg.tail_rows_set && cfg.tail_rows > 0;
    std::deque<std::string> ring;
    int64_t limit = (cfg.head_rows_set && cfg.head_rows > 0)
                    ? (int64_t)cfg.head_rows : INT64_MAX;
    if (cfg.head_rows_set && cfg.head_rows == 0) limit = INT64_MAX;  // -n 0 = all
    int64_t emitted = 0;
    bool truncated = false;   // stopped early, so the last line printed is not
                              // the file's last line
    if (tail) src.set_retain_all(false);

    while (!truncated) {
        const auto tbl = in.next();
        if (!tbl) break;
        for (int ch = 0; ch < tbl->column(0)->num_chunks(); ++ch) {
            auto arr = std::static_pointer_cast<arrow::StringArray>(
                           tbl->column(0)->chunk(ch));
            for (int64_t i = 0; i < arr->length(); ++i) {
                std::string_view v =
                    arr->IsNull(i) ? std::string_view() : std::string_view(arr->GetView(i));
                if (tail) {
                    ring.emplace_back(v.data(), v.size());
                    if ((int64_t)ring.size() > (int64_t)cfg.tail_rows)
                        ring.pop_front();
                    continue;
                }
                if (emitted > 0) out_putc('\n');
                out_write(v.data(), v.size());
                if (++emitted >= limit) { truncated = true; break; }
            }
            if (truncated) break;
        }
    }
    if (tail) {
        const size_t show = (size_t)std::min<int64_t>((int64_t)ring.size(), limit);
        for (size_t i = 0; i < show; ++i) {
            out_write(ring[i].data(), ring[i].size());
            if (i + 1 < show) out_putc('\n');
        }
        if (show > 0 && (show < ring.size() || final_newline)) out_putc('\n');
    } else if (emitted > 0) {
        // The newline after the final line: present unless the file itself
        // ended without one AND we printed all the way to the end.
        if (truncated || final_newline) out_putc('\n');
    }
    if (!run_read_status(src).ok()) {
        std::fprintf(stderr, "vv: %s: %s\n", cfg.path.c_str(),
                     shorten_reader_error(run_read_status(src).ToString()).c_str());
        return 1;
    }
    return 0;
}

// ── Main ──────────────────────────────────────────────────────────────────────

// Friendly, short message for common filesystem problems; returns "" if the
// path is a readable regular file (further errors will come from the reader).
std::string preflight_path(const std::string& path) {
    if (path == "-") return "";
    // A URL is checked when it is opened (remote.cpp, open_source_dispatch).
    if (is_remote_url(path)) return "";
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
        switch (errno) {
            case ENOENT: return "file not found";
            case EACCES: return "permission denied";
            case ENOTDIR: return "not a directory";
            case ELOOP:  return "too many symlinks";
            default:     return std::string("cannot stat: ") + std::strerror(errno);
        }
    }
    // A directory is a dataset (concatenated data files); let the dataset
    // opener validate its contents and report any problem.
    if (!S_ISDIR(st.st_mode) &&
        !S_ISREG(st.st_mode) && !S_ISFIFO(st.st_mode)
#ifdef S_ISLNK
        && !S_ISLNK(st.st_mode)
#endif
        )
        return "not a regular file";
    if (::access(path.c_str(), R_OK) != 0) return "permission denied";
    return "";
}

// Strip "IOError: Failed to open local file '<path>'. Detail: [errno N] "
// redundancy from Arrow's open-error strings — the path is already in our
// own "cannot open '...': " prefix.
std::string shorten_reader_error(std::string msg) {
    if (msg.find("straddling object straddles two block boundaries") != std::string::npos)
        return "a record is longer than the " + std::to_string(csv_parse_block_bytes() >> 20) +
               " MiB read block; set VV_CSV_BLOCK_MB to a larger size (e.g. " +
               std::to_string(std::max<int64_t>(csv_block_bytes() >> 20, 16) * 8) + ") and run again";
    auto erase = [&](const std::string& needle) {
        auto p = msg.find(needle);
        if (p != std::string::npos) msg.erase(p, needle.size());
    };
    erase("IOError: ");
    auto dp = msg.find(". Detail: ");
    if (dp != std::string::npos) {
        std::string detail = msg.substr(dp + 10);
        auto bracket = detail.find("] ");
        if (detail.rfind("[errno ", 0) == 0 && bracket != std::string::npos)
            detail.erase(0, bracket + 2);
        msg = msg.substr(0, dp);
        if (!detail.empty()) msg = std::move(detail);
    }
    return msg;
}

std::vector<int> select_columns(const TabularSource& src, const std::string& spec,
                                std::vector<std::string>* unknown) {
    Config cfg;
    cfg.select_cols = spec;
    return select_field_indices(src, cfg, unknown);
}

std::string packed_column_for(const std::string& path) {
    std::string det = path;
    if      (fends_ci(det, ".zstd")) det.resize(det.size() - 5);
    else if (fends_ci(det, ".zst"))  det.resize(det.size() - 4);
    if (fends_ci(det, ".gz")) det.resize(det.size() - 3);
    if (fends_ci(det, ".gff") || fends_ci(det, ".gff3") || fends_ci(det, ".gtf"))
        return "attributes";
    if (fends_ci(det, ".vcf") || fends_ci(det, ".bcf"))
        return "INFO";
    return "";
}

// Why `mode` (e.g. "--tsv") must not run on `src`, or "" when it may. A mode
// that writes or aggregates every row would otherwise present a capped preview
// as the whole dataset and exit 0. HDF5 matrices never get here (they hold
// every column, and the callers swap a CSC matrix's row-capped preview for
// full_matrix()); what remains is a NumPy array past 65,536 columns. `rows_wanted`: how many rows the mode reads (-n), or -1 for all — a row
// cap matters only when the mode wants more rows than the preview holds.
// `cols_matter`: false for a mode that only counts rows (--count).
std::string preview_refusal(const TabularSource& src, const std::string& mode,
                            int64_t rows_wanted, bool cols_matter) {
    const PreviewLimit l = src.preview_limit();
    const bool rows_short = l.rows_capped() &&
                            (rows_wanted < 0 || rows_wanted > l.shown_rows);
    if (!rows_short && !(cols_matter && l.cols_capped())) return "";
    auto shape = [](int64_t r, int64_t c) {
        return std::to_string(r) + " \xc3\x97 " + std::to_string(c);
    };
    return "tab '" + src.tab_label() + "' is a " + shape(l.shown_rows, l.shown_cols) +
           " preview of a " + shape(l.full_rows, l.full_cols) +
           " (rows \xc3\x97 columns) matrix; " + mode +
           " would give the preview as if it were the whole matrix. Exports stream "
           "HDF5 / AnnData / Loom / Cell Ranger / R matrices in full, but not NumPy "
           "arrays past 65,536 columns; use the TUI or the table view to look at "
           "this one";
}

// --tab NAME: replace `src` with its component tab NAME (AnnData obs/var/X, a
// workbook sheet, …). Matching is case-insensitive: exact, or a prefix at a
// word boundary so `--tab X` selects "X (preview)". Tabs are enumerated by
// label without building them (lazy), so only the selected component is read.
// Returns "" or an error listing the available tabs.
std::string select_tab(std::unique_ptr<TabularSource>& src,
                       const std::string& tab) {
    auto lc = [](std::string s) {
        for (char& c : s) c = (char)std::tolower((unsigned char)c);
        return s;
    };
    const std::string want = lc(tab);
    auto matches = [&](const std::string& label) {
        std::string a = lc(label);
        if (a == want) return true;
        return a.size() > want.size() &&
               a.compare(0, want.size(), want) == 0 &&
               (a[want.size()] == ' ' || a[want.size()] == '(' ||
                a[want.size()] == '[');
    };
    std::vector<std::string> avail{ src->tab_label() };
    if (matches(src->tab_label())) return "";
    std::unique_ptr<TabularSource> chosen;
    for (auto& sib : src->expand_tabs()) {
        avail.push_back(sib->tab_label());
        if (!chosen && matches(sib->tab_label())) chosen = std::move(sib);
    }
    if (!chosen) {
        std::string list;
        for (auto& a : avail) { if (!list.empty()) list += ", "; list += a; }
        return "no tab named '" + tab + "'; available: " + list;
    }
    src = std::move(chosen);
    return "";
}

std::string open_view_source(Config cfg, std::unique_ptr<TabularSource>* out) {
    if (auto err = apply_region_modifiers(cfg); !err.empty()) return err;
    std::unique_ptr<TabularSource> src;
    if (auto err = open_source(cfg.path, cfg, &src); !err.empty() || !src)
        return err.empty() ? "cannot open '" + cfg.path + "'" : err;
    if (!cfg.tab.empty())
        if (auto err = select_tab(src, cfg.tab); !err.empty()) return err;
    if (!run_read_status(*src).ok())
        return shorten_reader_error(run_read_status(*src).ToString());
    *out = std::move(src);
    return "";
}

void fill_provenance(Config& cfg) {
    auto& p = cfg.provenance;
    p.clear();
    if (cfg.no_provenance) return;
    p.emplace_back("vv.version", kVersion);
    if (cfg.path != "-") {
        p.emplace_back("vv.source", display_basename(cfg.path));
        std::error_code ec;
        const auto size = std::filesystem::file_size(cfg.path, ec);
        if (!ec) p.emplace_back("vv.source_bytes", std::to_string(size));
    } else {
        p.emplace_back("vv.source", "standard input");
    }
    if (!cfg.tab.empty())         p.emplace_back("vv.tab", cfg.tab);
    if (!cfg.region.empty())      p.emplace_back("vv.region", cfg.region);
    if (cfg.slice >= 0)           p.emplace_back("vv.slice", std::to_string(cfg.slice));
    if (!cfg.expand_col.empty())  p.emplace_back("vv.expand", cfg.expand_col);
    if (cfg.per_transcript)       p.emplace_back("vv.per_transcript", "true");
    if (!cfg.filter_expr.empty()) p.emplace_back("vv.filter", cfg.filter_expr);
    if (!cfg.select_cols.empty()) p.emplace_back("vv.select", cfg.select_cols);
    if (!cfg.sort_col.empty()) {
        std::string s = cfg.sort_col + (cfg.sort_desc ? ":desc" : "");
        for (const auto& k : cfg.sort_then) s += "," + k.col + (k.desc ? ":desc" : "");
        p.emplace_back("vv.sort", s);
    }
    if (!cfg.col_types.empty()) {
        std::string t;
        for (const auto& [c, ty] : cfg.col_types) t += (t.empty() ? "" : ",") + c + ":" + ty;
        p.emplace_back("vv.types", t);
    }
    // vvg's Export Selection: these rows of the view only.
    if (!cfg.row_subset.empty())
        p.emplace_back("vv.selection", std::to_string(cfg.row_subset.size()) + " rows");
}

void add_source_header(Config& cfg, const TabularSource& src) {
    auto& p = cfg.provenance;
    if (p.empty()) return;
    const auto lines = src.source_header();
    if (lines.empty()) return;
    constexpr size_t kCap = 64 * 1024;
    std::string v;
    size_t used = 0;
    for (const auto& l : lines) {
        if (v.size() + l.size() + 1 > kCap) break;
        if (!v.empty()) v += '\n';
        v += l;
        ++used;
    }
    if (used < lines.size())
        v += (v.empty() ? "" : "\n") + std::string("… (") + std::to_string(lines.size() - used) +
             " more lines)";
    auto at = p.begin();
    for (auto it = p.begin(); it != p.end(); ++it)
        if (it->first == "vv.source" || it->first == "vv.source_bytes") at = it + 1;
    p.insert(at, {"vv.source_header", std::move(v)});
}

// Which header lines are a file's record of its origin (see
// TabularSource::source_header). family: '@' SAM, 'V' VCF, 'G' GFF / GTF.
std::vector<std::string> lineage_header_lines(char family, const std::vector<std::string>& lines) {
    std::vector<std::string> out;
    auto starts = [](const std::string& s, const char* p) { return s.rfind(p, 0) == 0; };
    for (const auto& l : lines) {
        bool keep = false;
        if (family == '@') {
            keep = starts(l, "@PG\t");
        } else if (family == 'V') {
            if (starts(l, "##")) {
                static const char* const kDefs[] = {"INFO", "FORMAT", "FILTER", "ALT", "contig",
                                                    "fileformat", "SAMPLE", "PEDIGREE", "META"};
                const auto eq = l.find('=');
                const std::string key = l.substr(2, eq == std::string::npos ? std::string::npos : eq - 2);
                keep = std::none_of(std::begin(kDefs), std::end(kDefs),
                                    [&](const char* d) { return key == d; });
            }
        } else if (family == 'G') {
            keep = starts(l, "#!") || (starts(l, "##") && !starts(l, "###") &&
                                       !starts(l, "##gff-version") && !starts(l, "##sequence-region") &&
                                       !starts(l, "##FASTA"));
        }
        if (keep) {
            std::string t = l;
            while (!t.empty() && (t.back() == '\r' || t.back() == '\n')) t.pop_back();
            out.push_back(std::move(t));
        }
    }
    return out;
}

std::string shell_quote(const std::string& s) {
    if (!s.empty() && s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                          "0123456789_./:=,@%+-") == std::string::npos)
        return s;
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

std::string view_command_line(const Config& cfg) {
    std::string w = "vv";
    auto opt = [&](const char* flag, const std::string& v) { w += std::string(" ") + flag + " " + shell_quote(v); };
    if (cfg.force_text) w += " --text";
    if (cfg.in_delimiter != 0) opt("-d", cfg.in_delimiter == '\t' ? "tab" : std::string(1, cfg.in_delimiter));
    if (cfg.header != HeaderMode::Auto) opt("--header", cfg.header == HeaderMode::On ? "on" : "off");
    if (!cfg.tab.empty()) opt("--tab", cfg.tab);
    if (cfg.contigs) {
        w += " --contigs";
    } else {
        if (!cfg.region.empty()) {
            opt("-r", cfg.region);
            if (cfg.coords_one_based) opt("--coords", "NCBI");
            if (cfg.slop > 0) opt("--slop", std::to_string(cfg.slop));
            if (!cfg.regions_file.empty()) opt("--regions-file", cfg.regions_file);
            if (!cfg.index_path.empty()) opt("--index", cfg.index_path);
        }
        if (!cfg.pileup_ref.empty()) opt("-f", cfg.pileup_ref);
        if (cfg.pileup) w += " --pileup";
        if (!cfg.bam_tags.empty()) opt("--tags", cfg.bam_tags);
        if (cfg.gt_stats) w += " --gt-stats";
        if (!cfg.expand_col.empty()) opt("--expand", cfg.expand_col);
        if (cfg.per_transcript) w += " --per-transcript";
    }
    if (!cfg.samples.empty() && cfg.samples != "struct") opt("--samples", cfg.samples);
    if (!cfg.matrix.empty() && cfg.matrix != "wide") opt("--matrix", cfg.matrix);
    if (cfg.slice > 0) opt("--slice", std::to_string(cfg.slice));
    if (!cfg.col_types.empty()) {
        std::string t;
        for (const auto& [c, ty] : cfg.col_types) t += (t.empty() ? "" : ",") + c + ":" + ty;
        opt("--types", t);
    }
    if (!cfg.filter_expr.empty()) opt("--filter", cfg.filter_expr);
    // --sort reads a trailing :asc / :desc as the direction, so a name that
    // contains a colon always gets an explicit one. One --sort per key.
    auto sort_key = [&](const std::string& col, bool desc) {
        const bool colon = col.find(':') != std::string::npos;
        opt("--sort", col + (desc ? ":desc" : colon ? ":asc" : ""));
    };
    if (!cfg.sort_col.empty()) {
        sort_key(cfg.sort_col, cfg.sort_desc);
        for (const auto& k : cfg.sort_then) sort_key(k.col, k.desc);
    }
    if (!cfg.select_cols.empty()) opt("--select", cfg.select_cols);
    if (cfg.distinct) w += " --distinct";
    if (cfg.sample_n > 0) opt("--sample", std::to_string(cfg.sample_n));
    if (cfg.tail_rows_set) opt("--tail", std::to_string(cfg.tail_rows));
    if (cfg.describe) w += " --describe";
    return w + " " + shell_quote(cfg.path);
}

bool export_format_for_path(const std::string& path, ExportFormat* f) {
    const size_t dot = path.find_last_of("./\\");
    if (dot == std::string::npos || path[dot] != '.') return false;
    std::string ext = path.substr(dot + 1);
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == "parquet" || ext == "pq")                        *f = ExportFormat::Parquet;
    else if (ext == "arrow" || ext == "feather" || ext == "ipc") *f = ExportFormat::Arrow;
    else if (ext == "tsv" || ext == "tab" || ext == "txt")      *f = ExportFormat::Tsv;
    else if (ext == "csv")                                      *f = ExportFormat::Csv;
    else if (ext == "json")                                     *f = ExportFormat::Json;
    else if (ext == "ndjson" || ext == "jsonl")                 *f = ExportFormat::Ndjson;
    else return false;
    return true;
}

std::string output_conflict(const std::string& in_path, const std::string& out_path) {
    namespace fs = std::filesystem;
    if (out_path.empty() || out_path == "-" || in_path.empty() || in_path == "-") return "";
    std::error_code ec;
    const fs::path in_p(in_path), out_p(out_path);
    if (fs::exists(out_p, ec) && fs::equivalent(in_p, out_p, ec))
        return "'" + out_path + "' is the input file; choose another name";
    if (fs::is_directory(in_p, ec)) {
        // A dataset directory is re-read on every open; a file written into it
        // would join the dataset.
        const fs::path dir  = fs::weakly_canonical(in_p, ec);
        const fs::path dest = fs::weakly_canonical(out_p, ec).parent_path();
        auto d = dest.begin(), r = dir.begin();
        for (; r != dir.end() && d != dest.end() && *r == *d; ++r, ++d) {}
        if (r == dir.end())
            return "'" + out_path + "' is inside the input dataset directory; "
                   "choose another location";
    }
    return "";
}

std::string export_view(const Config& cfg_in, const std::string& out_path,
                        ExportFormat format, ExportProgress* progress,
                        std::unique_ptr<TabularSource> rows) {
    namespace fs = std::filesystem;
    Config cfg = cfg_in;
    if (out_path.empty()) return "no output file";
    if (auto e = output_conflict(cfg.path, out_path); !e.empty()) return e;
    std::error_code ec;
    const fs::path out_p(out_path);

    // The output mode is set before the source opens: readers size their
    // previews by it (an AnnData obs / var is read in full only when every row
    // will be written). The Parquet / Arrow writers write <out_path>.part and
    // rename it themselves; the text formats are written to it here.
    const std::string part = out_path + ".part";
    const char* mode = "";
    switch (format) {
        case ExportFormat::Parquet: cfg.parquet_out = out_path; mode = "a Parquet export"; break;
        case ExportFormat::Arrow:   cfg.arrow_out   = out_path; mode = "an Arrow export";  break;
        case ExportFormat::Tsv:     cfg.delimiter = '\t';   mode = "a TSV export";     break;
        case ExportFormat::Csv:     cfg.delimiter = ',';    mode = "a CSV export";     break;
        case ExportFormat::Json:    cfg.json_array = true;  mode = "a JSON export";    break;
        case ExportFormat::Ndjson:  cfg.json_lines = true;  mode = "an NDJSON export"; break;
    }
    // The view's vv.* keys, as the CLI's --parquet / --arrow write them;
    // taken before the sort below clears the filter.
    if (format != ExportFormat::Parquet && format != ExportFormat::Arrow) cfg.provenance.clear();
    else if (!rows) fill_provenance(cfg);
    std::unique_ptr<TabularSource> src = std::move(rows);
    if (!src)
        if (auto err = open_view_source(cfg, &src); !err.empty()) return err;
    add_source_header(cfg, *src);
    if (src->preview_limit().capped())                 // stream a whole matrix
        if (auto full = src->full_matrix()) src = std::move(full);
    if (auto err = preview_refusal(*src, mode); !err.empty()) return err;
    if (!cfg.row_subset.empty())
        if (auto err = build_row_subset(src, cfg.row_subset); !err.empty()) return err;
    if (!cfg.sort_col.empty()) {
        if (auto err = build_sort(src, cfg, /*project=*/true); !err.empty()) return err;
        cfg.filter_expr.clear();   // applied during the sort's materialisation
    }
    cfg.head_rows = 0; cfg.head_rows_set = false;
    cfg.no_header = false;

    ExportSink sink;
    sink.progress = progress;
    FILE* f = nullptr;
    if (format != ExportFormat::Parquet && format != ExportFormat::Arrow) {
        f = std::fopen(part.c_str(), "wb");
        if (!f) return "cannot write '" + part + "': " + std::strerror(errno);
        sink.out = f;
    }
    std::string err;
    t_export = &sink;
    switch (format) {
        case ExportFormat::Parquet: err = write_parquet(*src, cfg);   break;
        case ExportFormat::Arrow:   err = write_arrow(*src, cfg);     break;
        case ExportFormat::Tsv:
        case ExportFormat::Csv:     err = write_delimited(*src, cfg); break;
        case ExportFormat::Json:
        case ExportFormat::Ndjson:  err = write_json(*src, cfg);      break;
    }
    t_export = nullptr;
    if (f) {
        const bool bad = std::ferror(f) != 0;
        if (std::fclose(f) != 0 || bad)
            if (err.empty()) err = "write to '" + part + "' failed: " + std::strerror(errno);
    }
    if (!f) return err;          // Parquet / Arrow: written and renamed, or removed
    if (err.empty() && !run_read_status(*src).ok())
        err = shorten_reader_error(run_read_status(*src).ToString());
    if (err.empty() && progress && progress->cancel.load()) err = kExportCanceled;
    if (!err.empty()) {
        std::remove(part.c_str());
        return err;
    }
    fs::rename(part, out_p, ec);
    if (ec) {
        std::remove(part.c_str());
        return "cannot rename '" + part + "' to '" + out_path + "': " + ec.message();
    }
    return "";
}
