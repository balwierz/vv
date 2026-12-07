// SPDX-License-Identifier: MIT
// tests/run_tests.sh: file_features / tab_traits for each file given, one
// line per file and one per tab:
//   file <name> region=<none|ready|needs-index> [by-columns] pileup=0|1 tags=…
//        contigs=… variants=… samples=… expand=<column> hint=<region_hint>
//   tab <label> matrix=0|1 slices=0|1 coords=0|1 [alphabet=nucleotide|protein]
// --matrix-long opens the files after it with --matrix long.
// --narrow FILE COLUMN keep|drop CURRENT VALUE…: the filter
// narrow_filter_by_values builds (a VALUE of \N is a null), or "error: …".
// --digit-sep FILE COLUMN: digits_with_sep and COLUMN's first cells
// (cell_to_display_string, then the source's format_cell) under each
// set_digit_separator: '_' (the default), ',' and none.
#include "vv/vvcore.hpp"

#include <cstdio>
#include <string>

static int narrow(int argc, char** argv) {
    if (argc < 7) { std::fprintf(stderr, "--narrow FILE COLUMN keep|drop CURRENT VALUE...\n"); return 2; }
    Config cfg;
    cfg.path = argv[2];
    std::unique_ptr<TabularSource> src;
    if (std::string e = open_source(cfg.path, cfg, &src); !e.empty() || !src) {
        std::printf("error: %s\n", e.c_str());
        return 1;
    }
    const auto schema = src->schema();
    const int col = schema->GetFieldIndex(argv[3]);
    std::vector<ValueCount> values;
    for (int i = 6; i < argc; ++i) {
        ValueCount v;
        if (std::string(argv[i]) == "\\N") v.null = true;
        else v.value = argv[i];
        values.push_back(v);
    }
    std::string out, why;
    if (narrow_filter_by_values(argv[5], *schema, col, values, std::string(argv[4]) == "drop", &out, &why))
        std::printf("%s\n", out.c_str());
    else
        std::printf("error: %s\n", why.c_str());
    return 0;
}

static int digit_sep(int argc, char** argv) {
    if (argc < 4) { std::fprintf(stderr, "--digit-sep FILE COLUMN\n"); return 2; }
    Config cfg;
    cfg.path = argv[2];
    std::unique_ptr<TabularSource> src;
    if (std::string e = open_source(cfg.path, cfg, &src); !e.empty() || !src) {
        std::printf("error: %s\n", e.c_str());
        return 1;
    }
    const int col = src->schema()->GetFieldIndex(argv[3]);
    std::shared_ptr<arrow::Table> t;
    if (col < 0 || !src->read_first(3, {col}, &t).ok() || !t || t->num_columns() != 1) {
        std::printf("error: cannot read %s\n", argv[3]);
        return 1;
    }
    const struct { const char* name; char sep; } modes[] = {{"default", '_'}, {"comma", ','}, {"none", 0}};
    for (const auto& m : modes) {
        set_digit_separator(m.sep);
        std::string cells;
        int64_t row = 0;
        for (const auto& chunk : t->column(0)->chunks())
            for (int64_t i = 0; i < chunk->length() && row < 3; ++i, ++row)
                cells += " " + src->format_cell(col, cell_to_display_string(*chunk, i));
        std::printf("digit-sep %s: %s %s%s\n", m.name, digits_with_sep("-1234567").c_str(),
                    digits_with_sep("999").c_str(), cells.c_str());
    }
    set_digit_separator('_');
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--narrow") return narrow(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "--digit-sep") return digit_sep(argc, argv);
    int rc = 0;
    bool matrix_long = false;
    for (int i = 1; i < argc; ++i) {
        const std::string path = argv[i];
        if (path == "--matrix-long") { matrix_long = true; continue; }
        const FileFeatures f = file_features(path);
        const char* region = f.region == FileFeatures::Region::Ready      ? "ready"
                           : f.region == FileFeatures::Region::NeedsIndex ? "needs-index"
                                                                          : "none";
        std::string name = path.substr(path.find_last_of('/') + 1);
        std::printf("format %s family=%s\n", f.format.empty() ? "-" : f.format.c_str(),
                    f.family.empty() ? "-" : f.family.c_str());
        std::printf("file %s region=%s%s pileup=%d tags=%d contigs=%d variants=%d samples=%d "
                    "expand=%s hint=%s\n",
                    name.c_str(), region, f.region_by_columns ? " by-columns" : "", f.pileup,
                    f.tags, f.contigs, f.variants, f.has_samples,
                    f.expand_column.empty() ? "-" : f.expand_column.c_str(),
                    f.region_hint.empty() ? "-" : f.region_hint.c_str());
        Config cfg;
        cfg.path = path;
        if (matrix_long) cfg.matrix = "long";
        std::unique_ptr<TabularSource> src;
        if (std::string e = open_source(path, cfg, &src); !e.empty() || !src) {
            std::printf("open %s: %s\n", name.c_str(), e.c_str());
            rc = 1;
            continue;
        }
        auto tabs = src->expand_tabs();
        tabs.insert(tabs.begin(), std::move(src));
        for (const auto& t : tabs) {
            const TabTraits tt = tab_traits(*t);
            std::printf("tab %s matrix=%d slices=%d coords=%d%s%s\n", t->tab_label().c_str(),
                        tt.matrix_tab, tt.slices, tt.coord_columns,
                        tt.alphabet.empty() ? "" : " alphabet=", tt.alphabet.c_str());
        }
    }
    return rc;
}
