// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// vv -- universal genomic file viewer
// https://github.com/balwierz/vv
//
// main(): open the input and dispatch to the requested mode.

#include "internal.hpp"
#include "core/rows.hpp"

#include <functional>

#ifndef VV_CORE_LIB   // CLI entry point — excluded from libvvcore
// What run_modes() takes from main(): the stderr reporter and its colours.
struct ModeCtx {
    std::function<void(const std::string&, const std::string&)> report;
    const char* bold;
    const char* dim;
    const char* rst;
};

// A CSV / TSV read that stopped at a value its column's inferred type cannot
// hold, to run again with the column widened (the reader's error names the
// --types that reads it). run_modes() returns kReread for it.
constexpr int kReread = -1;
struct Reread {
    int         attempts = 0;
    std::string col, type, note;   // the --types to add; "line N: column 'C' holds 'V'"
};
// Before an error is reported where nothing was written yet: true when the
// read can run again with a wider type (a local file, at most 4 times, a
// --types not given yet), with what to add in `rr`.
static bool reread_wanted(const TabularSource& src, const Config& cfg, Reread* rr) {
    const arrow::Status st = run_read_status(src);
    if (st.ok() || rr->attempts >= 4) return false;
    std::string col, type;
    if (!parse_widen_hint(st.message(), &col, &type)) return false;
    std::error_code ec;
    if (is_remote_url(cfg.path) || !std::filesystem::is_regular_file(cfg.path, ec)) return false;
    for (const auto& [c, t] : cfg.col_types)
        if (c == col) return false;
    rr->col  = col;
    rr->type = type;
    const std::string& m = st.message();
    rr->note = m.substr(0, m.find(", which is not"));
    return true;
}

static int run_modes(Config cfg, const ModeCtx& ctx, Reread* rr);
static int run_rereading(Config cfg, const ModeCtx& ctx);
static int run_fingerprint(const Config& cfg, const ModeCtx& ctx);
static const char* fingerprint_clash(const Config& cfg);

static int run(int argc, char** argv);

int main(int argc, char** argv) {
    init_console();
    const int rc = run(argc, argv);
    // A full disk shows up here at the latest: what stdio still holds is
    // written now. A reader that has gone away (`| head`) is no failure.
    int why = stdout_errno();
    if (std::fflush(stdout) != 0 && !why) why = errno;
    if ((!why && !std::ferror(stdout)) || stdout_reader_gone(why)) return rc;
    std::fprintf(stderr, "vv: writing the output failed%s%s\n", why ? ": " : "", why ? std::strerror(why) : "");
    return rc ? rc : 1;
}

static int run(int argc, char** argv) {
    Config cfg = parse_args(argc, argv);
#ifdef VV_NO_TUI
    if (cfg.interactive)
        std::fprintf(stderr, "vv: built without the interactive viewer; -i ignored "
                             "(vvg is the desktop viewer)\n");
#endif

    // --formats: the registry, no input file needed.
    if (cfg.list_formats) {
        print_formats(cfg.json_array || cfg.json_lines);
        return 0;
    }

    // Apply --regions-file and --slop once, before any source-specific
    // region consumer parses cfg.region.
    if (auto e = apply_region_modifiers(cfg); !e.empty()) {
        std::fprintf(stderr, "vv: %s\n", e.c_str());
        return 1;
    }

    // Config file first — every key applies only where its CLI flag wasn't
    // given, so this is unconditional. (It used to run only when --theme was
    // absent, which silently discarded every OTHER config key — scrolloff —
    // whenever a theme was named on the command line.)
    load_user_config(cfg);
    // Size Arrow's CPU thread pool so use_threads=true on the CSV / Parquet
    // readers actually has workers available — after the config file, whose
    // `threads` key sets it when neither -@ nor --decode-threads is given.
    (void)arrow::SetCpuThreadPoolCapacity(effective_decode_threads(cfg));
    // Resolve theme: CLI flag wins; otherwise the config value; otherwise
    // the built-in default.
    if (cfg.theme.empty()) cfg.theme = "default";
    if (auto* t = find_theme(cfg.theme)) {
        g_theme = themed(t);
    } else {
        std::fprintf(stderr, "vv: unknown --theme '%s'. Available: %s.\n", cfg.theme.c_str(),
                     theme_names().c_str());
        return 2;
    }

    bool use_color = (cfg.color == ColorMode::Always) ||
                     (cfg.color == ColorMode::Auto && isatty(STDOUT_FILENO));
    if (use_color) init_colors();

    bool err_color = (cfg.color == ColorMode::Always) ||
                     (cfg.color == ColorMode::Auto && isatty(STDERR_FILENO));
    const char* C_BOLD = err_color ? "\033[1m"    : "";
    const char* C_RED  = err_color ? "\033[1;31m" : "";
    const char* C_DIM  = err_color ? "\033[2m"    : "";
    const char* C_RST  = err_color ? "\033[0m"    : "";
    auto report = [&](const std::string& path, const std::string& why) {
        std::fprintf(stderr, "%svv:%s %s%s%s: %s%s%s\n",
                     C_BOLD, C_RST, C_DIM, path.c_str(), C_RST,
                     C_RED, why.c_str(), C_RST);
    };

    // Resolve the ASCII-table frame style (--box, else the locale).
    if (auto e = select_box_glyphs(cfg.box_style); !e.empty()) {
        std::fprintf(stderr, "vv: %s\n", e.c_str());
        return 2;
    }

    {
        std::string why = preflight_path(cfg.path);
        if (!why.empty()) { report(cfg.path, why); return 1; }
    }

    // Extra positionals are only meaningful in the interactive viewer, which
    // gives each file its own tab. Every other mode read cfg.path and dropped
    // the rest without a word — say so instead of answering about one file
    // when the user asked about several.
    if (cfg.paths.size() > 1) {
        // A document (markdown today) never reaches the multi-file TUI loop —
        // it returns early below, rendering only cfg.path. Without this it
        // silently showed the first file and exited 0.
        const bool doc = !cfg.force_text &&
                        (fends_ci(cfg.path, ".md")    || fends_ci(cfg.path, ".markdown") ||
                         fends_ci(cfg.path, ".mdown") || fends_ci(cfg.path, ".mkd"));
        bool scripted = doc || cfg.check || cfg.diff || cfg.fingerprint || cfg.schema_only || cfg.stats_only || cfg.info || cfg.describe ||
                        cfg.count || cfg.heatmap || !cfg.unique_cols.empty() ||
                        cfg.json_array || cfg.json_lines || cfg.md ||
                        cfg.delimiter || !cfg.parquet_out.empty() ||
                        !cfg.arrow_out.empty() || cfg.vertical || cfg.validate;
        bool tui = !scripted &&
                   (cfg.interactive ||
                    (!cfg.no_interactive && !cfg.head_rows_set &&
                     isatty(STDOUT_FILENO) && isatty(STDIN_FILENO)));
        if (!tui && !cfg.check && !cfg.diff && !(cfg.fingerprint && cfg.parquet_out.empty())) {
            report(cfg.path,
                   "multiple input files (" + std::to_string(cfg.paths.size()) +
                   " given) are only supported in the interactive viewer; "
                   "this mode reads just the first");
            return 1;
        }
    }

    // --check: do the files agree on their reference sequences?
    if (cfg.check) {
        bool compatible = true;
        if (auto e = run_check(cfg, &compatible); !e.empty()) {
            std::fprintf(stderr, "%svv:%s %s%s%s\n", C_BOLD, C_RST, C_RED, e.c_str(), C_RST);
            return cfg.paths.size() < 2 ? 2 : 1;
        }
        return compatible ? 0 : 1;
    }

    // --diff A B: compare two tables' values.
    if (cfg.diff) {
        bool same = true;
        if (auto e = run_diff(cfg, &same); !e.empty()) {
            std::fprintf(stderr, "%svv:%s %s%s%s\n", C_BOLD, C_RST, C_RED, e.c_str(), C_RST);
            return cfg.paths.size() != 2 ? 2 : 1;
        }
        return same ? 0 : 1;
    }

    // --fingerprint: print each file's; with --parquet, record it (write_parquet).
    if (cfg.fingerprint) {
        if (const char* clash = fingerprint_clash(cfg)) {
            std::fprintf(stderr, "vv: --fingerprint cannot be combined with %s\n", clash);
            return 2;
        }
        if (cfg.parquet_out.empty()) return run_fingerprint(cfg, ModeCtx{report, C_BOLD, C_DIM, C_RST});
    }

    // --validate: LociSSD invariants check. Doesn't go through open_source —
    // we re-open the Parquet file with our own reader so other flags (region,
    // select, filter) don't influence what we scan.
    if (cfg.validate) {
        // The checker is LociSSD-v3-specific (it walks Parquet row groups), so
        // anything else got "Not a valid Parquet file" — misleading for a BED,
        // and outright wrong for a v4 "colblock" .lociss, which is not Parquet
        // at all. Say which case the user is in.
        if (!fends_ci(cfg.path, ".lociss")) {
            report(cfg.path, "--validate checks LociSSD invariants; this is "
                             "not a LociSSD file (expected a .lociss path)");
            return 1;
        }
        {
            unsigned char magic[4] = {0, 0, 0, 0};
            size_t got = 0;
            if (std::FILE* f = std::fopen(cfg.path.c_str(), "rb")) {
                got = std::fread(magic, 1, 4, f);
                std::fclose(f);
            }
            if (got == 4 && magic[0] == 'L' && magic[1] == 'S' &&
                magic[2] == 'B' && magic[3] == '1') {
                report(cfg.path, "--validate supports LociSSD v3 (Parquet) "
                                 "only; this is a v4 \"colblock\" file");
                return 1;
            }
        }
        std::string err = validate_lociss(cfg.path);
        if (!err.empty()) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        return 0;
    }

    // ── Markdown (`.md` / `.markdown` / `.mdown` / `.mkd`) ───────────────────
    // Routed before the TabularSource pipeline because markdown isn't
    // tabular. Parse via md4c, render prose as ANSI, dump every
    // embedded GFM table via the existing print_table path (so column-
    // type inference / colours match a real `.csv`). On a TTY we pipe
    // the whole stream through `less -R` for scroll / search — that's
    // the "interactive" experience for markdown until a proper
    // ncurses tab kind lands in TableTUI (TODO).
    // --text asks for the SOURCE, so it has to be tested before the renderer
    // claims the file. `vv --text notes.md` is the documented example in
    // man/vv.1, docs/USAGE.md and the README; without this guard the branch
    // below swallowed the file first and the flag was a silent no-op.
    if (!cfg.force_text &&
        (fends_ci(cfg.path, ".md")        || fends_ci(cfg.path, ".markdown") ||
         fends_ci(cfg.path, ".mdown")     || fends_ci(cfg.path, ".mkd"))) {
        if (std::string fe = document_flag_error(cfg, DocKind::Markdown); !fe.empty()) {
            report(cfg.path, fe);
            return 1;
        }
        int term_w = detect_terminal_width();
        if (term_w <= 0) term_w = 80;
        md::MarkdownDoc doc;
        std::string merr = md::parse_markdown_file(cfg.path, term_w, &doc);
        if (!merr.empty()) {
            std::fprintf(stderr, "vv: %s\n", merr.c_str());
            return 1;
        }
        // First error from any embedded GFM table (a bad --select / --filter);
        // surfaced after the pager closes so it isn't swallowed by `less`.
        std::string table_err;
        // In a delimited mode the caller wants parseable data, not a
        // rendered document: emit only the embedded tables, without the prose
        // or the captions. `vv x.md --tsv > out.tsv` used to write the whole
        // rendered README ahead of the TSV.
        // --md is a scripted output mode too: `vv README.md --md > tables.md`
        // wants the embedded tables, not the rendered prose. It used to be
        // ignored here, so it returned the ANSI document.
        const bool scripted_out = cfg.delimiter != 0 || cfg.md;
        auto emit = [&]() {
            if (!scripted_out) md::emit_markdown_stdout(doc);
            for (size_t i = 0; i < doc.tables.size(); ++i) {
                if (!scripted_out)
                    std::fprintf(stdout, "\n%s%s%s\n",
                                  g_color.header,
                                  doc.table_captions[i].c_str(),
                                  g_color.reset);
                MemoryTableSource ts(doc.tables[i],
                                      doc.source_path,
                                      "Format: markdown table");
                std::string werr;
                if (cfg.schema_only) {
                    /* schema-only doesn't make sense per-table; skip. */
                } else if (cfg.md) {
                    werr = write_markdown(ts, cfg);
                } else if (cfg.delimiter) {
                    werr = write_delimited(ts, cfg);
                } else {
                    werr = print_table(ts, cfg);
                }
                if (!werr.empty() && table_err.empty()) table_err = werr;
            }
        };
        // Pager when we're plausibly interactive: TTY output, and the
        // user hasn't asked for a scripted form (--tsv/--csv, --schema,
        // -n, --no-interactive).
        bool want_pager = isatty(STDOUT_FILENO)
                          && !cfg.no_interactive
                          && !cfg.md
                          && !cfg.delimiter
                          && !cfg.head_rows_set
                          && !cfg.schema_only
                          && !cfg.describe
                          && !cfg.stats_only
                          && !cfg.info
                          && cfg.parquet_out.empty()
                          && cfg.arrow_out.empty();
        // On a terminal the document opens in the TUI: its rendered lines as a
        // text tab (scroll, `/` search, `h`/`l` across long lines) and each
        // GFM table as a further tab. Images show their [alt] stub and links
        // their URL, which the text view can draw. The pager is the fallback
        // when the terminal cannot run the TUI.
        if (want_pager && tui_wanted(cfg)) {
            md::MarkdownDoc tdoc;
            // Wrapped to leave room for the text view's line-number gutter.
            if (md::parse_markdown_file(cfg.path, std::max(20, term_w - 8), &tdoc,
                                        /*plain_escapes=*/true).empty()) {
                arrow::StringBuilder lb;
                for (const std::string& l : md::markdown_lines(tdoc)) (void)lb.Append(l);
                std::shared_ptr<arrow::Array> la;
                (void)lb.Finish(&la);
                std::vector<std::unique_ptr<TabularSource>> srcs;
                auto prose = std::make_unique<MemoryTableSource>(
                    arrow::Table::Make(arrow::schema({arrow::field("text", arrow::utf8())}), {la}),
                    cfg.path, "Format: Markdown  |  " + std::to_string(tdoc.tables.size()) + " table(s)");
                prose->mark_text();
                srcs.push_back(std::move(prose));
                for (size_t i = 0; i < tdoc.tables.size(); ++i)
                    srcs.push_back(std::make_unique<MemoryTableSource>(
                        tdoc.tables[i], tdoc.table_captions[i], "Format: markdown table"));
                std::unique_ptr<TabularSource> first;
                if (run_table_viewer(std::move(srcs), cfg, TuiStart{}, &first)) return 0;
            }
        }
        if (want_pager) md::emit_via_pager(emit);
        else            emit();
        if (!table_err.empty()) { report(cfg.path, table_err); return 1; }
        return 0;
    }

    // ── JSON documents ───────────────────────────────────────────────────────
    // On a pipe (or with --pretty / --json-paths) a JSON file is printed as a
    // document; a table flag keeps it on the table path. JSON on stdin is
    // recognised by its content inside open_source (json_document asks for
    // the stream rather than a table).
    const bool json_stdin = cfg.path == "-" || path_is_pipe(cfg.path);
    const char* json_tflag = json_table_flag(cfg);
    {
        // Several files open as tabs of the table viewer, as before.
        const bool one_file = cfg.paths.size() <= 1;
        const int jkind = (cfg.force_text || !one_file) ? 0 : json_path_kind(cfg.path);
        if (cfg.json_pretty || cfg.json_paths) {
            const char* which = cfg.json_pretty ? "--pretty" : "--json-paths";
            if (cfg.json_pretty && cfg.json_paths) {
                report(cfg.path, "--pretty and --json-paths both print the document; give one");
                return 1;
            }
            if (json_tflag) {
                report(cfg.path, std::string(which) + " prints the JSON document; it does not "
                                 "combine with " + json_tflag);
                return 1;
            }
            if (jkind == 0 && !json_stdin) {
                report(cfg.path, std::string(which) + " applies to JSON input (.json, .ndjson, "
                                 ".jsonl, .geojson, .ipynb, .har, or JSON on stdin)");
                return 1;
            }
        }
        int jk = jkind;
        if (cfg.json_tree) {
            const char* bad = json_tflag ? json_tflag : cfg.json_pretty ? "--pretty"
                            : cfg.json_paths ? "--json-paths" : nullptr;
            if (bad) {
                report(cfg.path, std::string("--tree opens the JSON viewer; it does not combine with ") + bad);
                return 1;
            }
            // Any extension: --tree takes a file whose content is JSON.
            if (jk == 0 && !json_stdin) {
                std::shared_ptr<arrow::io::InputStream> in;
                std::string head(8192, '\0');
                if (open_json_file(cfg.path, &in).empty()) {
                    auto got = in->Read((int64_t)head.size(), head.data());
                    head.resize(got.ok() ? (size_t)*got : 0);
                    if (vvjson::looks_like_json(head)) jk = 1;
                }
                if (jk == 0) { report(cfg.path, "--tree: the file is not JSON"); return 1; }
            }
        }
        const bool want_tree = jk != 0 && !json_tflag && !cfg.json_pretty && !cfg.json_paths &&
                               (cfg.json_tree || (tui_wanted(cfg) && cfg.json_view != "table"));
        bool tree_failed = false;
        if (want_tree) {
            // The viewer maps the file; a compressed one is decompressed to a
            // temporary copy first (removed at exit).
            std::string file = cfg.path;
            {
                // A URL is copied too: the viewer maps a local file.
                auto raw = open_input_file(cfg.path);
                if (raw.ok() && (is_remote_url(cfg.path) || sniff_file_codec(*raw) != StreamCodec::None)) {
                    std::shared_ptr<arrow::io::InputStream> in;
                    if (auto e = open_json_file(cfg.path, &in); !e.empty()) { report(cfg.path, e); return 1; }
                    int64_t bytes = 0;
                    if (auto e = spool_stream(in, ".json", &file, &bytes, cfg.path); !e.empty()) {
                        report(cfg.path, e);
                        return 1;
                    }
                }
            }
            if (auto e = run_json_viewer(file, cfg.path, cfg.path, jk == 2, false, cfg, &tree_failed);
                !e.empty()) {
                report(cfg.path, e);
                return 1;
            }
            if (!tree_failed) return 0;
            std::fprintf(stderr, "vv: interactive viewer unavailable (terminal init failed); "
                         "showing non-interactive output\n");
        }
        if (jk != 0 && !json_tflag &&
            (tree_failed || cfg.json_pretty || cfg.json_paths || !tui_wanted(cfg))) {
            std::shared_ptr<arrow::io::InputStream> in;
            if (auto e = open_json_file(cfg.path, &in); !e.empty()) { report(cfg.path, e); return 1; }
            if (auto e = print_json_document(*in, cfg, jk == 2); !e.empty()) {
                report(cfg.path, e);
                return 1;
            }
            return 0;
        }
        cfg.json_document = json_stdin && one_file && !json_tflag && !cfg.force_text;
    }

    return run_rereading(cfg, ModeCtx{report, C_BOLD, C_DIM, C_RST});
}

// The modes, again with a column widened when a CSV / TSV read stopped at a
// value its inferred type cannot hold (nothing was written yet).
static int run_rereading(Config cfg, const ModeCtx& ctx) {
    Reread rr;
    for (;;) {
        const int rc = run_modes(cfg, ctx, &rr);
        if (rc != kReread) return rc;
        cfg.col_types.emplace_back(rr.col, rr.type);
        ++rr.attempts;
        reset_chunk_error();
        std::fprintf(stderr, "%svv:%s %s%s%s: %s; reading it again with --types %s:%s\n",
                     ctx.bold, ctx.rst, ctx.dim, cfg.path.c_str(), ctx.rst, rr.note.c_str(),
                     rr.col.c_str(), rr.type.c_str());
    }
}

// --fingerprint: for each file, the SHA-256 of the text --tsv writes with the
// same options, as `sha256sum` prints it.
static const char* fingerprint_clash(const Config& cfg) {
    return cfg.delimiter ? "--tsv / --csv / --delimiter"
         : (cfg.json_array || cfg.json_lines) ? "--json"
         : cfg.md ? "--md"
         : !cfg.arrow_out.empty() ? "--arrow (it is recorded in Parquet output only)"
         : cfg.describe ? "--describe"
         : cfg.count ? "--count"
         : cfg.info ? "--info"
         : cfg.schema_only ? "--schema"
         : cfg.stats_only ? "--stats"
         : !cfg.unique_cols.empty() ? "--value-counts"
         : cfg.heatmap ? "--heatmap"
         : cfg.validate ? "--validate"
         : cfg.vertical ? "--vertical"
         : nullptr;
}

// The vv.fingerprint a Parquet file at `path` records, or "".
static std::string recorded_fingerprint(const std::string& path, const Config& cfg) {
    if (path == "-" || is_remote_url(path)) return "";
    unsigned char magic[4] = {0, 0, 0, 0};
    size_t got = 0;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        got = std::fread(magic, 1, 4, f);
        std::fclose(f);
    }
    if (got != 4 || std::memcmp(magic, "PAR1", 4) != 0) return "";
    std::unique_ptr<TabularSource> src;
    if (!open_source(path, cfg, &src).empty() || !src) return "";
    auto md = src->schema()->metadata();
    auto v = md ? md->Get("vv.fingerprint") : arrow::Result<std::string>(arrow::Status::KeyError(""));
    return v.ok() ? *v : "";
}

// The view is the file as written: no option picks rows or columns.
static bool view_is_whole_file(const Config& c) {
    return c.select_cols.empty() && c.filter_expr.empty() && c.region.empty() && !c.head_rows_set &&
           c.sort_col.empty() && c.sample_n == 0 && !c.tail_rows_set && !c.distinct && !c.no_header &&
           c.col_types.empty() && c.tab.empty();
}

static int run_fingerprint(const Config& cfg, const ModeCtx& ctx) {
    int worst = 0;
    const std::vector<std::string> paths = cfg.paths.empty() ? std::vector<std::string>{cfg.path} : cfg.paths;
    for (const auto& p : paths) {
        if (auto why = preflight_path(p); !why.empty()) { ctx.report(p, why); worst = 1; continue; }
        if (!cfg.force_text && (fends_ci(p, ".md") || fends_ci(p, ".markdown") ||
                                fends_ci(p, ".mdown") || fends_ci(p, ".mkd"))) {
            ctx.report(p, "--fingerprint: a Markdown document is not one table (--text reads it as text)");
            worst = 1;
            continue;
        }
        Config c = cfg;
        c.path = p;
        c.paths = {p};
        c.delimiter = '\t';
        Sha256 h;
        ExportSink sink;
        sink.hash = &h;
        ExportSink* const prev = t_export;
        t_export = &sink;
        const int rc = run_rereading(c, ctx);
        t_export = prev;
        if (rc != 0) { worst = std::max(worst, rc); continue; }
        const std::string hex = h.hex();
        std::printf("%s  %s\n", hex.c_str(), p.c_str());
        std::fflush(stdout);
        // A file written with --parquet --fingerprint: check it against the
        // value it records.
        if (view_is_whole_file(cfg)) {
            const std::string rec = recorded_fingerprint(p, cfg);
            if (rec == "sha256:" + hex) {
                std::fprintf(stderr, "%svv:%s %s%s%s: matches the vv.fingerprint it records\n",
                             ctx.bold, ctx.rst, ctx.dim, p.c_str(), ctx.rst);
            } else if (!rec.empty()) {
                ctx.report(p, "differs from the vv.fingerprint it records (" + rec + ")");
                worst = std::max(worst, 1);
            }
        }
    }
    return worst;
}

// Open the input and run the mode the flags ask for. Takes `cfg` by value:
// the modes adjust it as they go (a sort clears the filter it applied), and
// a re-read starts again from main()'s.
static int run_modes(Config cfg, const ModeCtx& ctx, Reread* rr) {
    const auto& report = ctx.report;
    const char* C_BOLD = ctx.bold;
    const char* C_DIM  = ctx.dim;
    const char* C_RST  = ctx.rst;
    auto reread = [&](const TabularSource& s) { return reread_wanted(s, cfg, rr); };

    // What made a Parquet / Arrow output, taken before the modes below
    // adjust cfg (a sort clears the filter it applied).
    if (!cfg.parquet_out.empty() || !cfg.arrow_out.empty()) fill_provenance(cfg);

    // The viewer shows a file with a malformed row (skipping it, with a note);
    // a scripted run stops at it unless told otherwise.
    if (cfg.on_bad_row.empty() && tui_wanted(cfg) &&
        !(cfg.count || cfg.describe || cfg.schema_only || cfg.stats_only || cfg.info || cfg.heatmap ||
          !cfg.unique_cols.empty() || cfg.json_array || cfg.json_lines || cfg.md || cfg.distinct ||
          cfg.sample_n > 0 || cfg.tail_rows_set || cfg.list_columns || cfg.list_tabs))
        cfg.on_bad_row = "skip";

    std::unique_ptr<TabularSource> src;
    // --contigs is applied inside open_source() now (so the GUI / KDE plugins
    // reach it too); it reads only the header and returns the reference-sequence
    // table, which the modes below (--tsv / --json / --sort / --filter / the TUI)
    // then render.
    if (!tui_wanted(cfg)) stream_forward_only();
    cfg.json_types = tui_wanted(cfg);
    std::string err = open_source(cfg.path, cfg, &src);
    if (!err.empty()) {
        // open_source returns "Cannot open '<path>': <detail>"; split it back
        // out so we can reformat with color and strip Arrow's noisy prefix.
        std::string detail = err;
        const std::string pfx = "Cannot open '" + cfg.path + "': ";
        if (detail.rfind(pfx, 0) == 0) detail.erase(0, pfx.size());
        else if (detail.rfind("Cannot open '", 0) == 0) {
            auto q = detail.find("': ");
            if (q != std::string::npos) detail.erase(0, q + 3);
        }
        report(cfg.path, shorten_reader_error(std::move(detail)));
        return 1;
    }
    add_source_header(cfg, *src);

    // JSON on stdin, wanted as a document: print it from the decoded stream.
    if (auto json_doc = json_document_stream(src.get())) {
        const std::string label = cfg.path == "-" ? "stdin" : cfg.path;
        // A terminal on stdout: the tree viewer, reading keys from the
        // controlling terminal (stdin carries the data), over a copy of the
        // stream it can map.
        if (!cfg.json_pretty && !cfg.json_paths && cfg.json_view != "table" &&
            (cfg.json_tree || cfg.interactive || isatty(STDOUT_FILENO))) {
            std::string tmp;
            int64_t bytes = 0;
            if (auto e = spool_stream(json_doc, ".json", &tmp, &bytes, label); !e.empty()) {
                report(label, e);
                return 1;
            }
            bool failed = false;
            if (auto e = run_json_viewer(tmp, tmp, label, false, true, cfg, &failed); !e.empty()) {
                report(label, e);
                return 1;
            }
            if (!failed) return 0;
            std::shared_ptr<arrow::io::InputStream> in;
            if (auto e = open_json_file(tmp, &in); !e.empty()) { report(label, e); return 1; }
            if (auto e = print_json_document(*in, cfg, false); !e.empty()) { report(label, e); return 1; }
            return 0;
        }
        if (auto e = print_json_document(*json_doc, cfg, false); !e.empty()) {
            report(cfg.path == "-" ? "stdin" : cfg.path, e);
            return 1;
        }
        return 0;
    }
    if (cfg.json_pretty || cfg.json_paths) {
        report(cfg.path, std::string(cfg.json_pretty ? "--pretty" : "--json-paths") +
                         ": the input is not JSON");
        return 1;
    }

    // -r asked for a window this format cannot provide. vv used to ignore the
    // flag and hand back the whole file with exit 0 — the answer looks like a
    // region query and isn't one. Warn rather than fail: the output is still
    // valid, it is just not what was asked for.
    if (!cfg.region.empty() && !src->region_applied())
        std::fprintf(stderr,
                     "%svv:%s %s%s%s: warning: this format has no region index; "
                     "-r was not applied and the whole file is shown\n",
                     C_BOLD, C_RST, C_DIM, cfg.path.c_str(), C_RST);

    // A plain-text source is a document, not a table. Most of the tabular
    // flag surface has no meaning over one utf8 column of lines; reject those
    // rather than answering with a number nobody asked for. --count / --tail /
    // --filter / --list-columns / -n do mean something and are allowed.
    if (src->is_text()) {
        std::string fe = document_flag_error(cfg, DocKind::Text);
        if (!fe.empty()) { report(cfg.path, fe); return 1; }
    }

    // --tab NAME: view a named component tab (AnnData obs/var/X, a workbook
    // sheet, …) instead of the first one. Lets the CLI reach the data tabs that
    // are otherwise only navigable in the interactive TUI. Matching is
    // case-insensitive: exact, or a prefix at a word boundary so `--tab X`
    // selects "X (preview)". Tabs are enumerated by label without building
    // them (lazy), so only the selected component is read.
    if (!cfg.tab.empty()) {
        if (auto terr = select_tab(src, cfg.tab); !terr.empty()) {
            report(cfg.path, terr);
            return 1;
        }
        // A component that failed to read (e.g. an HDF5 dataset compressed with
        // a codec this build lacks) is reported here, before any output mode
        // would print its error placeholder as if it were data.
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
    }

    // The viewer opens every tab of an .npz: --slice is for those that have one.
    if (cfg.slice >= 0 && !src->has_slices() && !(cfg.tab.empty() && tui_wanted(cfg))) {
        report(cfg.path, "--slice: '" + src->tab_label() + "' has no axis to slice (a NumPy array of three or "
                         "more axes has one; --tab names an array of an .npz)");
        return 1;
    }

    // A capped preview (an HDF5 / AnnData matrix, a wide NumPy array) is fine
    // to look at, but an export or an aggregate over it would present the
    // preview as the whole dataset. Refuse those modes up front.
    {
        std::string mode;
        bool cols_matter = true, honours_n = true;
        if      (!cfg.parquet_out.empty())        mode = "--parquet";
        else if (!cfg.arrow_out.empty())          mode = "--arrow";
        else if (cfg.json_array)                  mode = "--json";
        else if (cfg.json_lines)                  mode = "--ndjson";
        else if (cfg.md)                          mode = "--md";
        else if (cfg.delimiter == '\t')           mode = "--tsv";
        else if (cfg.delimiter == ',')            mode = "--csv";
        else if (cfg.delimiter)                   mode = "--delimiter";
        else if (cfg.describe)                  { mode = "--describe"; honours_n = false; }
        else if (!cfg.unique_cols.empty())      { mode = "--value-counts"; honours_n = false; }
        else if (cfg.distinct)                  { mode = "--distinct"; honours_n = false; }
        else if (cfg.sample_n > 0)              { mode = "--sample";   honours_n = false; }
        else if (cfg.tail_rows_set)             { mode = "--tail";     honours_n = false; }
        else if (cfg.count) { mode = "--count"; honours_n = false; cols_matter = false; }
        // An export honours -n: `-n 10 --tsv` of a 1000-row preview is complete.
        const int64_t rows_wanted = (honours_n && cfg.head_rows_set && cfg.head_rows > 0)
                                    ? (int64_t)cfg.head_rows : -1;
        // A matrix preview that can be read in full is exported in full.
        if (!mode.empty() && src->preview_limit().capped() &&
            preview_refusal(*src, mode, rows_wanted, cols_matter) != "")
            if (auto full = src->full_matrix()) src = std::move(full);
        if (!mode.empty())
            if (auto perr = preview_refusal(*src, mode, rows_wanted, cols_matter);
                !perr.empty()) {
                report(cfg.path, perr);
                return 1;
            }
        if (!mode.empty() && cfg.slice < 0 && src->slice_count() > 1)
            std::fprintf(stderr, "vv: %s: '%s' has more than two axes; %s reads slice 0 of %lld along "
                                 "the leading one (--slice N reads another)\n",
                         cfg.path.c_str(), src->tab_label().c_str(), mode.c_str(),
                         (long long)src->slice_count());
    }

    // --list-columns: one name per line — the shape a shell completion or an
    // xargs pipeline wants, without parsing the schema table.
    if (cfg.list_columns) {
        auto sch = src->schema();
        std::set<std::string> hidden;
        for (const auto& h : src->hidden_for_display()) hidden.insert(h);
        for (int i = 0; i < sch->num_fields(); ++i) {
            const std::string& n = sch->field(i)->name();
            // Honour the same hidden semantics the views use; --schema still
            // shows everything.
            if (hidden.count(n)) continue;
            std::printf("%s\n", n.c_str());
        }
        return 0;
    }

    // --list-tabs: the component tabs of a multi-tab container. This is the
    // enumerator from the --tab error path, promoted to a success path.
    // NB it calls expand_tabs(), which CONSTRUCTS the sibling sources — on an
    // .h5ad that is real work, not a metadata peek.
    if (cfg.list_tabs) {
        std::printf("%s\n", src->tab_label().c_str());
        for (auto& sib : src->expand_tabs())
            std::printf("%s\n", sib->tab_label().c_str());
        return 0;
    }

    // --schema: print schema + footer, then exit. With --json/--ndjson emit
    // the machine-readable form instead — both were silently ignored here.
    if (cfg.schema_only) {
        if (cfg.json_array || cfg.json_lines) {
            emit_schema_json(*src, format_label_of(*src));
        } else if (cfg.tab.empty()) {
            auto sibs = src->expand_tabs();
            if (!sibs.empty()) {
                std::vector<std::unique_ptr<TabularSource>> tabs;
                tabs.push_back(std::move(src));
                for (auto& sib : sibs) tabs.push_back(std::move(sib));
                render_multitab_schema(tabs, cfg.path);
            } else {
                print_schema_block(*src);
            }
        } else {
            print_schema_block(*src);
        }
        return 0;
    }

    // --info: how the file is stored, from its footer / header (no data read).
    if (cfg.info) {
        print_details(file_details(*src), cfg.json_array || cfg.json_lines);
        return 0;
    }

    // --stats: Parquet metadata footer dump (no data read).
    if (cfg.stats_only) {
        std::string err = print_stats_only(*src, cfg);
        if (!err.empty()) { report(cfg.path, err); return 1; }
        return 0;
    }

    // --distinct: drop duplicate rows over the shown columns, then fall through
    // to the normal path. Runs, as --sample and --tail do, before --describe /
    // --count / --value-counts / --heatmap / output so they see
    // the deduplicated set (`--distinct --count` counts distinct rows, and
    // `--select chrom --distinct` lists distinct chromosomes). Materialises like
    // --sort; it bakes in --select / --filter, so those are cleared inside.
    const Config asked = cfg;              // before the steps below clear what they applied
    // An export writes the distinct rows as it reads them, keeping only a hash
    // of each. Not from delimited text: a column whose type turns out too
    // narrow makes the run read the file again, which must come before the
    // first row is written.
    cfg.stream_distinct = cfg.distinct && cfg.sort_col.empty() && cfg.sample_n == 0 && !cfg.tail_rows_set &&
        !cfg.count && !cfg.describe && cfg.unique_cols.empty() && !cfg.heatmap && !cfg.validate && !cfg.schema_only &&
        !cfg.info && (cfg.delimiter || cfg.json_array || cfg.json_lines || cfg.md || !cfg.parquet_out.empty() ||
                      !cfg.arrow_out.empty()) && !src->is_text() && !is_delimited_source(*src);
    if (cfg.distinct && !cfg.stream_distinct) {
        std::string derr = build_distinct(src, cfg);
        if (!derr.empty() && reread(*src)) return kReread;
        if (!derr.empty()) { report(cfg.path, derr); return 1; }
    }

    const bool tables_viewer = tui_wanted(cfg) && !src->is_text();
    // A matrix tab holds every gene (62,710 columns): the table and vertical
    // views print its first kMatrixViewCols data columns, as -c would, unless
    // --select or -c chooses (print_table notes the rest). Set before
    // --sample, --tail and --sort, which then read only those columns.
    if (!tables_viewer && src->is_matrix_tab() && cfg.select_cols.empty() && !cfg.max_cols_set &&
        !cfg.delimiter && cfg.parquet_out.empty() && cfg.arrow_out.empty() && !cfg.json_array &&
        !cfg.json_lines && !cfg.md && !cfg.describe && cfg.unique_cols.empty() && !cfg.count &&
        !cfg.schema_only && !cfg.stats_only && !cfg.info && !cfg.heatmap && !cfg.validate) {
        const auto sch = src->schema();
        const bool label = sch->num_fields() > 0 && sch->field(0)->type()->id() == arrow::Type::STRING;
        if (sch->num_fields() > kMatrixViewCols + (label ? 1 : 0))
            cfg.max_cols = kMatrixViewCols + (label ? 1 : 0);
    }

    // --sample N: reservoir-sample N rows, then fall through to normal output.
    // build_sample applies --filter while reading, so clear it afterwards so
    // the rendering layer doesn't redo the work.
    if (cfg.sample_n > 0) {
        std::string err = build_sample(src, cfg, /*project=*/!tables_viewer);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) { report(cfg.path, err); return 1; }
        cfg.filter_expr.clear();
        if (!cfg.head_rows_set) cfg.head_rows = 0;     // all of them, or -n's
    }

    // --tail N: keep only the last N rows. Like --sample, this fully
    // materialises the result as a MemoryTableSource so every downstream
    // view / export mode renders it identically.
    // Plain text is the exception: build_tail() concatenates every chunk to
    // slice off the last N rows, and `vv --tail 100 /var/log/syslog` is
    // exactly the command where slurping the file is worst. emit_text_stream()
    // keeps a bounded ring instead, so the pipe path skips this. The TUI still
    // materialises (it needs random access), and mark_text() keeps the result
    // rendering as text.
    const bool text_tail_streams = src->is_text() && !tui_wanted(cfg) && !cfg.count && !cfg.describe &&
                                   cfg.unique_cols.empty();
    if (cfg.tail_rows > 0 && !text_tail_streams) {
        bool was_text = src->is_text();
        std::string err = build_tail(src, cfg, /*project=*/!tables_viewer);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) { report(cfg.path, err); return 1; }
        if (was_text)
            if (auto* m = dynamic_cast<MemoryTableSource*>(src.get())) m->mark_text();
        cfg.filter_expr.clear();
        if (!cfg.head_rows_set) cfg.head_rows = 0;
    }

    // --describe: per-column statistics.
    if (cfg.describe) {
        std::string err = print_describe(*src, cfg);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) { report(cfg.path, err); return 1; }
        if (!run_read_status(*src).ok()) {
            if (reread(*src)) return kReread;
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // --count: row count and exit. Reflects any -r region (baked into
    // total_rows()); with --filter, counts the matching rows via a scan.
    if (cfg.count) {
        int64_t total = 0;
        IndexStats ix;
        // Nothing narrows the rows: an index that counts records answers
        // without reading them (samtools idxstats / bcftools index --stats).
        // --samples long makes one row per record × sample, so it scans.
        if (cfg.filter_expr.empty() && cfg.region.empty() && !cfg.no_windows && !cfg.distinct &&
            cfg.sample_n == 0 && !cfg.tail_rows_set &&
            !cfg.pileup && !cfg.contigs && cfg.tab.empty() && cfg.samples != "long" &&
            !cfg.per_transcript &&
            read_index_stats(cfg.path, &ix, cfg.index_path)) {
            total = (int64_t)ix.total();
        } else if (cfg.filter_expr.empty()) {
            while (src->total_rows() < 0) src->ensure(src->num_chunks());
            total = src->total_rows();
        } else {
            Config every;
            every.filter_expr = cfg.filter_expr;
            RowStream in;
            if (auto e = in.open(*src, every, true); !e.empty()) { report(cfg.path, e); return 1; }
            for (int c = 0; ; ++c) {
                src->ensure(c);
                if (c >= src->num_chunks()) break;
                total += in.count(c);
            }
        }
        if (!run_read_status(*src).ok()) {
            if (reread(*src)) return kReread;
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        if (cfg.json_array || cfg.json_lines)
            std::printf("{\"rows\": %lld}\n", (long long)total);
        else
            std::printf("%lld\n", (long long)total);
        return 0;
    }

    // --heatmap: render the numeric matrix as a terminal colour heatmap.
    if (cfg.heatmap) {
        std::string err = render_heatmap(*src, cfg);
        if (!err.empty()) { report(cfg.path, err); return 1; }
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // --value-counts (--unique): distinct value counts per column.
    if (!cfg.unique_cols.empty()) {
        std::string err = print_unique(*src, cfg);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) { report(cfg.path, err); return 1; }
        if (!run_read_status(*src).ok()) {
            if (reread(*src)) return kReread;
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // The TUI opens with --select / --filter / --sort as its own live state
    // (TuiStart) rather than a baked-in view; validate them here so a typo is
    // reported instead of silently ignored.
    TuiStart tui_start;
    const bool tui_view = tables_viewer;
    if (tui_view) {
        if (!cfg.select_cols.empty()) {
            std::vector<std::string> unknown;
            tui_start.select = select_field_indices(*src, cfg, &unknown, true);
            if (!unknown.empty()) { report(cfg.path, unknown_columns_error(*src, unknown)); return 1; }
        }
        if (!cfg.filter_expr.empty()) {
            FilterExpr fx; std::string ferr;
            if (!parse_filter_expr(cfg.filter_expr, *src->schema(), &fx, &ferr)) {
                report(cfg.path, std::string("--filter: ") + ferr); return 1;
            }
        }
    }
    // The TUI sorts by an on-screen column; a --sort column left out by
    // --select is materialised as before.
    bool tui_sorts = false;
    if (tui_view && !cfg.sort_col.empty() && cfg.sort_then.empty()) {   // the TUI sorts by one key
        const int si = sort_field_index(*src->schema(), cfg.sort_col);
        tui_sorts = si >= 0 && (tui_start.select.empty() ||
                                std::find(tui_start.select.begin(), tui_start.select.end(), si)
                                    != tui_start.select.end());
        if (si < 0) { report(cfg.path, "--sort: unknown column '" + cfg.sort_col + "'"); return 1; }
    }

    // --sort COL: materialise + stable-sort the rows, then fall through to the
    // normal view / export path (which now sees a pre-sorted MemoryTableSource).
    if (!cfg.sort_col.empty() && !tui_sorts) {
        // Only the rows the output shows: -n's, for a table 10 without it.
        const bool table = !cfg.delimiter && !cfg.json_array && !cfg.json_lines && !cfg.md &&
                           cfg.parquet_out.empty() && cfg.arrow_out.empty();
        const int64_t keep = !tui_view && (table || cfg.head_rows_set) ? cfg.head_rows : 0;
        std::string err = build_sort(src, cfg, /*project=*/!tui_view, keep);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) { report(cfg.path, err); return 1; }
        cfg.filter_expr.clear();   // applied during the sort's materialisation
    }
    if (tui_view) {
        if (cfg.distinct || cfg.sample_n > 0 || cfg.tail_rows > 0 || (!cfg.sort_col.empty() && !tui_sorts)) {
            auto made = std::make_shared<Config>(asked);
            if (tui_sorts) { made->sort_col.clear(); made->sort_then.clear(); }   // the viewer's own sort
            tui_start.made = std::move(made);
        }
        tui_start.filter = cfg.filter_expr;
        if (tui_sorts) {
            tui_start.sort_col  = sort_field_index(*src->schema(), cfg.sort_col);
            tui_start.sort_desc = cfg.sort_desc;
        }
    }

    // --json / --ndjson: stream JSON rows to stdout.
    if (cfg.json_array || cfg.json_lines) {
        Config jcfg = cfg;
        if (!jcfg.head_rows_set) jcfg.head_rows = 0;
        std::string err = write_json(*src, jcfg);
        if (!err.empty()) { report(cfg.path, err); return 1; }
        // A streaming source that hit a parse/I/O error mid-file has emitted a
        // truncated result; report it and exit non-zero so pipelines can tell.
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // --md: GitHub-flavored markdown table to stdout.
    if (cfg.md) {
        Config mcfg = cfg;
        if (!mcfg.head_rows_set) mcfg.head_rows = 0;
        std::string err = write_markdown(*src, mcfg);
        if (!err.empty()) { report(cfg.path, err); return 1; }
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // Interactive viewer
    {
        if (tui_wanted(cfg)) {
            // Build tabs: file #0 is the source we already opened; any
            // additional positionals get opened here. Open errors abort
            // start-up so the user sees them before the TUI takes over.
            std::vector<std::unique_ptr<TabularSource>> tab_srcs;
            tab_srcs.push_back(std::move(src));
            // SQLite: a single positional that points at a multi-table
            // database expands into one tab per user table. The handle
            // is shared (refcounted) across the sibling sources.
            for (auto& s : sqlite_sibling_tables(tab_srcs.back().get()))
                tab_srcs.push_back(std::move(s));
            // Spreadsheet (.xlsx today, future .ods): one tab per sheet,
            // sharing the underlying workbook handle.
            for (auto& s : workbook_siblings(*tab_srcs.back()))
                tab_srcs.push_back(std::move(s));
            for (size_t i = 1; i < cfg.paths.size(); ++i) {
                std::string why = preflight_path(cfg.paths[i]);
                if (!why.empty()) { report(cfg.paths[i], why); return 1; }
                std::unique_ptr<TabularSource> s;
                std::string err = open_source(cfg.paths[i], cfg, &s);
                if (!err.empty()) {
                    std::string detail = err;
                    const std::string pfx = "Cannot open '" + cfg.paths[i] + "': ";
                    if (detail.rfind(pfx, 0) == 0) detail.erase(0, pfx.size());
                    report(cfg.paths[i], shorten_reader_error(std::move(detail)));
                    return 1;
                }
                tab_srcs.push_back(std::move(s));
                for (auto& es : sqlite_sibling_tables(tab_srcs.back().get()))
                    tab_srcs.push_back(std::move(es));
                for (auto& es : workbook_siblings(*tab_srcs.back()))
                    tab_srcs.push_back(std::move(es));
            }
            // The TUI takes ownership of the sources while it runs. If
            // tui.run() fails (e.g. unsupported terminal), reclaim the
            // first source so the non-interactive fall-through paths
            // below can still use *src.
            if (run_table_viewer(std::move(tab_srcs), cfg, tui_start, &src)) return 0;
            // Falling back to a non-interactive view: apply a sort the TUI
            // was going to do.
            if (tui_sorts) {
                std::string err = build_sort(src, cfg);
                if (!err.empty()) { report(cfg.path, err); return 1; }
                cfg.filter_expr.clear();
            }
            // The TUI could not start. With an explicit -i that is an error;
            // for auto-launch (a TTY, no -i) it used to fall through silently,
            // so the user saw a static table with no hint the interactive
            // viewer was even attempted. Note the fallback either way.
            if (cfg.interactive)
                std::fprintf(stderr, "error: cannot start the interactive viewer "
                                     "(no terminal, or missing terminfo)\n");
            else
                std::fprintf(stderr, "vv: interactive viewer unavailable "
                             "(terminal init failed); showing non-interactive "
                             "output\n");
        }
    }

    // Plain text with no TUI (a pipe, -n N, --no-interactive, or a terminal
    // vv could not initialise): dump the file verbatim. Reached only after
    // the interactive block above declined, so "is the TUI running?" is
    // decided in exactly one place. --count / --list-columns / --filter have
    // already had their say further up.
    if (src->is_text()) return emit_text_stream(*src, cfg);

    // Delimited output
    if (cfg.delimiter) {
        Config dcfg = cfg;
        if (!dcfg.head_rows_set) dcfg.head_rows = 0;
        std::string werr = write_delimited(*src, dcfg);
        if (!werr.empty()) { report(cfg.path, werr); return 1; }
        // A streaming source that hit a parse/I/O error mid-file has emitted a
        // truncated result; report it and exit non-zero so pipelines can tell.
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // Parquet output
    if (!cfg.parquet_out.empty()) {
        if (auto e = output_conflict(cfg.path, cfg.parquet_out); !e.empty()) {
            report(cfg.path, "--parquet: " + e);
            return 1;
        }
        Config pcfg = cfg;
        if (!pcfg.head_rows_set) pcfg.head_rows = 0;  // default to "all rows"
        std::string err = write_parquet(*src, pcfg);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) {
            report(cfg.path, err);
            return 1;
        }
        // Never hand back a silently truncated conversion.
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // Arrow IPC / Feather output
    if (!cfg.arrow_out.empty()) {
        if (auto e = output_conflict(cfg.path, cfg.arrow_out); !e.empty()) {
            report(cfg.path, "--arrow: " + e);
            return 1;
        }
        Config acfg = cfg;
        if (!acfg.head_rows_set) acfg.head_rows = 0;  // default to "all rows"
        std::string err = write_arrow(*src, acfg);
        if (!err.empty() && reread(*src)) return kReread;
        if (!err.empty()) {
            report(cfg.path, err);
            return 1;
        }
        if (!run_read_status(*src).ok()) {
            report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
            return 1;
        }
        return 0;
    }

    // Table display
    {
        if (!cfg.vertical && cfg.tab.empty()) {
            auto sibs = src->expand_tabs();
            if (!sibs.empty()) {
                std::vector<std::unique_ptr<TabularSource>> tabs;
                tabs.push_back(std::move(src));
                for (auto& sib : sibs) tabs.push_back(std::move(sib));
                std::string terr = render_multitab_table(tabs, cfg);
                if (!terr.empty()) { report(cfg.path, terr); return 1; }
                for (const auto& t : tabs)
                    if (auto st = run_read_status(*t); !st.ok()) {
                        report(cfg.path, shorten_reader_error(st.ToString()));
                        return 1;
                    }
                return 0;
            }
        }
        std::string terr = cfg.vertical ? print_vertical_table(*src, cfg)
                                        : print_table(*src, cfg);
        if (!terr.empty()) { report(cfg.path, terr); return 1; }
    }
    if (!run_read_status(*src).ok()) {
        report(cfg.path, shorten_reader_error(run_read_status(*src).ToString()));
        return 1;
    }
    return 0;
}
#endif  // VV_CORE_LIB
