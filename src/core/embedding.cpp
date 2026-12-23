// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// What vvg's embedding plot reads: the coordinates of an AnnData obsm tab,
// and a column of obs or of the matrix to colour the cells by.

#include "internal.hpp"
#include "core/rows.hpp"

#include <unordered_map>

namespace {

// "rna:obsm[X_umap]" → "rna:" and "X_umap".
bool split_label(const std::string& label, std::string* prefix, std::string* key) {
    const size_t at = label.rfind("obsm[");
    if (at == std::string::npos || label.back() != ']') return false;
    if (at > 0 && label[at - 1] != ':') return false;
    *prefix = label.substr(0, at);
    *key = label.substr(at + 5, label.size() - at - 6);
    return true;
}

bool is_number(const arrow::DataType& t) {
    return arrow::is_integer(t.id()) || arrow::is_floating(t.id()) || arrow::is_decimal(t.id());
}

std::string open_tab(Config cfg, const std::string& tab, std::unique_ptr<TabularSource>* out) {
    cfg.tab = tab;
    cfg.describe = true;             // an AnnData frame and matrix are read in full
    cfg.matrix = "wide";
    cfg.select_cols.clear();
    cfg.filter_expr.clear();
    if (auto e = open_view_source(cfg, out); !e.empty()) return e;
    if ((*out)->preview_limit().capped())
        if (auto full = (*out)->full_matrix()) *out = std::move(full);
    return preview_refusal(**out, "the plot");
}

// Digits compare as numbers: "T 2" before "T 10".
bool natural_less(const std::string& a, const std::string& b) {
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            const size_t i0 = i, j0 = j;
            while (i < a.size() && a[i] == '0') ++i;
            while (j < b.size() && b[j] == '0') ++j;
            const size_t i1 = i, j1 = j;
            while (i < a.size() && digit(a[i])) ++i;
            while (j < b.size() && digit(b[j])) ++j;
            if (i - i1 != j - j1) return i - i1 < j - j1;
            if (const int c = a.compare(i1, i - i1, b, j1, j - j1)) return c < 0;
            if (i1 - i0 != j1 - j0) return i1 - i0 < j1 - j0;
        } else {
            if (a[i] != b[j]) return (unsigned char)a[i] < (unsigned char)b[j];
            ++i, ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

// Codes and counts follow the levels into natural order.
void sort_levels(PlotColumn* c) {
    std::vector<uint32_t> order(c->levels.size()), place(c->levels.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](uint32_t x, uint32_t y) { return natural_less(c->levels[x], c->levels[y]); });
    std::vector<std::string> levels;
    std::vector<int64_t> counts;
    for (uint32_t i = 0; i < order.size(); ++i) {
        place[order[i]] = i;
        levels.push_back(std::move(c->levels[order[i]]));
        counts.push_back(c->counts[order[i]]);
    }
    c->levels = std::move(levels);
    c->counts = std::move(counts);
    for (uint32_t& k : c->code)
        if (k != PlotColumn::kMissing) k = place[k];
}

}  // namespace

bool is_embedding_tab(const std::string& tab_label) {
    std::string prefix, key;
    return !tab_label.empty() && split_label(tab_label, &prefix, &key);
}

std::string read_embedding_fields(const Config& cfg, const std::string& tab, EmbeddingFields* out) {
    std::string prefix;
    if (tab.empty() || !split_label(tab, &prefix, &out->name)) return "'" + tab + "' is not an embedding";
    std::unique_ptr<TabularSource> src;
    if (auto e = open_tab(cfg, tab, &src); !e.empty()) return e;
    const auto sch = src->schema();
    for (int c = 0; c < sch->num_fields(); ++c)
        if (is_number(*sch->field(c)->type())) out->axes.emplace_back(c, sch->field(c)->name());
    if (out->axes.size() < 2) return tab + " has " + std::to_string(out->axes.size()) + " numeric column(s); a plot needs two";
    if (sch->num_fields() > 0 && !is_number(*sch->field(0)->type())) {
        RowStream in;
        in.open(*src, {0});
        const auto t = in.rest();
        if (!t.ok()) return shorten_reader_error(t.status().ToString());
        if (auto st = run_read_status(*src); !st.ok()) return shorten_reader_error(st.ToString());
        out->cells = (*t)->column(0);
    }

    // The table of the cells, and the matrix: X, else raw.X.
    const auto labels_of = [&] {
        std::vector<std::string> l;
        std::unique_ptr<TabularSource> first;
        Config c = cfg;
        c.tab.clear();
        if (!open_source(c.path, c, &first).empty() || !first) return l;
        l.push_back(first->tab_label());
        for (const auto& s : first->expand_tabs()) l.push_back(s->tab_label());
        return l;
    }();
    const auto has = [&](const std::string& l) {
        return std::find(labels_of.begin(), labels_of.end(), l) != labels_of.end();
    };
    if (has(prefix + "obs") && open_tab(cfg, prefix + "obs", &src).empty()) {
        out->obs_tab = prefix + "obs";
        for (int c = 0; c < src->schema()->num_fields(); ++c) out->obs.push_back(src->schema()->field(c)->name());
    }
    std::string var;
    for (const char* m : {"X", "raw.X"})
        if (has(prefix + m) && open_tab(cfg, prefix + m, &src).empty() && src->schema()->num_fields() > 1) {
            out->matrix_tab = prefix + m;
            var = prefix + (m[0] == 'X' ? "var" : "raw.var");
            for (int c = 1; c < src->schema()->num_fields(); ++c) out->genes.push_back(src->schema()->field(c)->name());
            break;
        }
    // Gene symbols, where var has them beside another identifier.
    if (var.empty() || !has(var) || !open_tab(cfg, var, &src).empty()) return "";
    for (const char* n : {"feature_name", "gene_symbols", "gene_symbol", "gene_name", "gene_names",
                          "gene_short_name", "symbol", "Symbol", "SYMBOL"}) {
        const int c = src->schema()->GetFieldIndex(n);
        if (c < 0 || is_number(*src->schema()->field(c)->type())) continue;
        RowStream in;
        in.open(*src, {c});
        std::vector<std::string> v;
        while (const auto t = in.next())
            for (const auto& a : t->column(0)->chunks())
                for (int64_t r = 0; r < a->length(); ++r)
                    v.push_back(a->IsNull(r) ? std::string() : cell_to_string(*a, r));
        if (v.size() == out->genes.size()) out->symbols = std::move(v);
        break;
    }
    return "";
}

std::string read_plot_column(const Config& cfg, const std::string& tab, int column, bool coordinate,
                             PlotColumn* out, ExportProgress* progress) {
    std::unique_ptr<TabularSource> src;
    if (auto e = open_tab(cfg, tab, &src); !e.empty()) return e;
    if (column < 0 || column >= src->schema()->num_fields()) return tab + ": the file has changed; reload it";
    const auto& field = *src->schema()->field(column);
    out->name = field.name();
    const bool numeric = is_number(*field.type());
    out->categorical = !numeric;
    std::unordered_map<std::string, uint32_t> codes;
    std::string text;
    RowStream in;
    in.open(*src, {column});
    if (progress) in.before_chunk([&] { return !progress->cancel.load(); });
    while (const auto t = in.next()) {
        for (const auto& a : t->column(0)->chunks()) {
            const auto one = arrow::Table::Make(arrow::schema({t->schema()->field(0)}), {a});
            for (int64_t r = 0; r < a->length(); ++r) {
                if (numeric) {
                    double v = 0;
                    out->value.push_back(!a->IsNull(r) && cell_as_double(*one, 0, r, &v)
                                             ? (float)v : std::numeric_limits<float>::quiet_NaN());
                    continue;
                }
                if (a->IsNull(r)) { out->code.push_back(PlotColumn::kMissing); continue; }
                text.clear();
                append_cell(*a, r, text);
                const auto [it, fresh] = codes.emplace(text, (uint32_t)out->levels.size());
                if (fresh) {
                    if (out->levels.size() >= PlotColumn::kMaxLevels)
                        return "'" + out->name + "' has more than " + std::to_string(PlotColumn::kMaxLevels) +
                               " different values; choose another column";
                    out->levels.push_back(text);
                    out->counts.push_back(0);
                }
                out->code.push_back(it->second);
                ++out->counts[it->second];
            }
        }
        if (progress) progress->rows = in.rows();
    }
    if (progress && progress->cancel) return "canceled";
    if (auto st = run_read_status(*src); !st.ok()) return shorten_reader_error(st.ToString());
    // A few whole numbers over many cells are labels (cluster 0, 1, 2, …).
    if (numeric && !coordinate && arrow::is_integer(field.type()->id())) {
        constexpr size_t kFew = 30;
        std::map<float, uint32_t> seen;
        bool few = true;
        for (const float v : out->value) {
            if (std::isnan(v)) continue;
            seen.emplace(v, 0);
            if (seen.size() > kFew || std::fabs(v) >= 16777216.0F) { few = false; break; }   // float's whole numbers
        }
        if (few && !seen.empty() && seen.size() * 10 <= out->value.size()) {
            for (auto& [v, k] : seen) {
                k = (uint32_t)out->levels.size();
                out->levels.push_back(std::to_string((long long)v));
                out->counts.push_back(0);
            }
            for (const float v : out->value) {
                out->code.push_back(std::isnan(v) ? PlotColumn::kMissing : seen.at(v));
                if (!std::isnan(v)) ++out->counts[out->code.back()];
            }
            out->value.clear();
            out->categorical = true;
            return "";
        }
    }
    if (out->categorical) sort_levels(out);
    return "";
}
