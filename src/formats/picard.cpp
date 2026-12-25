// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Metrics files of Picard, GATK and fgbio (HTSJDK's MetricsFile), found by
// their first line whatever their name: "##" / "#" lines with the command and
// its start time, a "## METRICS CLASS" table and a "## HISTOGRAM" one. Each
// table is a tab. Read into memory: a table has a row per sample, library or
// read group, a histogram one per value.

#include "internal.hpp"

namespace {

struct Section {
    std::string kind, cls;                           // "metrics" / "histogram", the Java class
    std::vector<std::vector<std::string>> rows;      // the first one holds the names
};

struct Tab { std::shared_ptr<arrow::Table> table; std::string label, footer; };

// A column with the type its values have: whole numbers, reals, or text. An
// empty cell is null, and so is Picard's "?" (a value that is not finite)
// among numbers.
arrow::Status typed_column(const Section& s, size_t c, std::shared_ptr<arrow::Array>* out) {
    bool ints = true, reals = true, any = false;
    auto cell = [&](size_t r) { return c < s.rows[r].size() ? std::string_view(s.rows[r][c]) : std::string_view(); };
    for (size_t r = 1; r < s.rows.size(); ++r) {
        const std::string_view v = cell(r);
        if (v.empty() || v == "?") continue;
        any = true;
        NumberLiteral n;
        // 007 and 1e5 are names as often as numbers; Picard writes neither.
        const bool number = v.find_first_not_of("0123456789.-") == std::string_view::npos && parse_number(v, &n) &&
                            !(v.size() > 1 && v[0] == '0' && std::isdigit((unsigned char)v[1]));
        if (!number) { ints = reals = false; break; }
        if (n.kind != NumberLiteral::Int) ints = false;
    }
    auto fill = [&](auto& b, auto value) {
        for (size_t r = 1; r < s.rows.size(); ++r) {
            const std::string_view v = cell(r);
            NumberLiteral n;
            if (v.empty() || (v == "?" && any && reals)) ARROW_RETURN_NOT_OK(b.AppendNull());
            else ARROW_RETURN_NOT_OK(value(b, v, n));
        }
        return b.Finish(out);
    };
    if (any && ints) {
        arrow::Int64Builder b;
        return fill(b, [](auto& to, std::string_view v, NumberLiteral& n) { parse_number(v, &n); return to.Append(n.i); });
    }
    if (any && reals) {
        arrow::DoubleBuilder b;
        return fill(b, [](auto& to, std::string_view v, NumberLiteral& n) { parse_number(v, &n); return to.Append(n.as_double()); });
    }
    arrow::StringBuilder b;
    return fill(b, [](auto& to, std::string_view v, NumberLiteral&) { return to.Append(valid_utf8(v)); });
}

class MetricsSource : public WorkbookSource {
public:
    MetricsSource(std::shared_ptr<const std::vector<Tab>> tabs, size_t idx, std::string path,
                  std::vector<std::string> header)
        : WorkbookSource((*tabs)[idx].table, std::move(path), (*tabs)[idx].footer), tabs_(std::move(tabs)),
          idx_(idx), header_(std::move(header)) {}
    std::string tab_label() const override { return (*tabs_)[idx_].label; }
    std::vector<std::string> preamble_below() const override { return header_; }
    std::vector<std::unique_ptr<TabularSource>> open_sibling_sheets() const override {
        std::vector<std::unique_ptr<TabularSource>> v;
        if (idx_ != 0) return v;
        for (size_t k = 1; k < tabs_->size(); ++k)
            v.push_back(std::make_unique<MetricsSource>(tabs_, k, path(), header_));
        return v;
    }
private:
    std::shared_ptr<const std::vector<Tab>> tabs_;
    size_t                                  idx_;
    std::vector<std::string>                header_;
};

}  // namespace

std::string open_picard_metrics_source(const std::string& path, std::unique_ptr<TabularSource>* out) {
    std::shared_ptr<arrow::io::InputStream> in;
    if (auto e = open_decoded_file(path, &in); !e.empty()) return e;
    std::vector<Section> sections;
    std::vector<std::string> header;
    bool open = false;                               // inside a table
    LineReader lr(in);
    for (std::string line;;) {
        const bool nl = lr.read_line(&line);
        if (!nl && line.empty()) break;
        const bool metrics = line.rfind("## METRICS CLASS", 0) == 0;
        if (metrics || line.rfind("## HISTOGRAM", 0) == 0) {
            const size_t tab = line.find('\t');
            sections.push_back({metrics ? "metrics" : "histogram",
                                tab == std::string::npos ? "" : valid_utf8(line.substr(tab + 1)), {}});
            open = true;
        } else if (line.empty()) {
            open = open && sections.back().rows.empty();   // a blank line ends a table
        } else if (open) {
            std::vector<std::string> f;
            split_delimited_line(line, '\t', &f);
            sections.back().rows.push_back(std::move(f));
        } else if (line[0] == '#') {
            header.push_back(valid_utf8(line));
        }
        if (!nl) break;
    }
    auto tabs = std::make_shared<std::vector<Tab>>();
    std::map<std::string, int> seen;
    for (const Section& s : sections) {
        if (s.rows.empty()) continue;
        size_t width = 0;
        for (const auto& r : s.rows) width = std::max(width, r.size());
        arrow::FieldVector fields;
        arrow::ArrayVector columns(width);
        for (size_t c = 0; c < width; ++c) {
            if (auto st = typed_column(s, c, &columns[c]); !st.ok()) return st.ToString();
            const std::string name = c < s.rows[0].size() ? valid_utf8(s.rows[0][c]) : "";
            fields.push_back(arrow::field(name.empty() ? "f" + std::to_string(c) : name, columns[c]->type()));
        }
        const int k = ++seen[s.kind];
        tabs->push_back({arrow::Table::Make(arrow::schema(fields), columns, (int64_t)s.rows.size() - 1),
                         s.kind + (k > 1 ? " " + std::to_string(k) : ""),
                         "Format: Picard " + s.kind + (s.cls.empty() ? "" : "  |  " + s.cls)});
    }
    if (tabs->empty()) return "'" + path + "': a Picard metrics file without a table";
    *out = std::make_unique<MetricsSource>(tabs, 0, path, header);
    return "";
}
