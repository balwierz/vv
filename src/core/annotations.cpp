// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// --expand CSQ / ANN / BCSQ: the transcript annotations VEP, SnpEff and
// bcftools csq pack into one INFO key, as columns (CSQ.Consequence, …).

#include "internal.hpp"

namespace {

std::string_view trimmed(std::string_view s, const char* what = " \t") {
    const size_t a = s.find_first_not_of(what);
    if (a == std::string_view::npos) return {};
    return s.substr(a, s.find_last_not_of(what) - a + 1);
}

// The subfield names a Description lists: after "Format:" (VEP, bcftools csq,
// SnpEff's LOF / NMD), else the quoted list of SnpEff's ANN ("Functional
// annotations: 'Allele | Annotation | …'"). Empty when it lists none.
std::vector<std::string> subfield_names(std::string_view desc) {
    std::string_view list;
    if (const size_t f = desc.find("Format:"); f != std::string_view::npos) {
        list = desc.substr(f + 7);
    } else if (const size_t q = desc.find('\''); q != std::string_view::npos) {
        list = desc.substr(q);
    }
    list = trimmed(list, " \t'\"");
    // The old EFF key nests its list in parentheses: not one per '|'.
    if (list.find('|') == std::string_view::npos || list.find('(') != std::string_view::npos) return {};
    std::vector<std::string> out;
    for (size_t a = 0; a <= list.size();) {
        size_t b = list.find('|', a);
        if (b == std::string_view::npos) b = list.size();
        std::string name(trimmed(list.substr(a, b - a), " \t'\""));
        if (name.empty()) name = "field" + std::to_string(out.size() + 1);
        std::string unique = name;
        for (int n = 2; std::find(out.begin(), out.end(), unique) != out.end(); ++n)
            unique = name + "_" + std::to_string(n);
        out.push_back(std::move(unique));
        a = b + 1;
    }
    return out;
}

// The value of `key` in an INFO string; empty when it is absent or ".".
std::string_view info_value(std::string_view info, std::string_view key) {
    for (size_t a = 0; a < info.size();) {
        size_t b = info.find(';', a);
        if (b == std::string_view::npos) b = info.size();
        if (b - a > key.size() && info[a + key.size()] == '=' && info.compare(a, key.size(), key) == 0) {
            const std::string_view v = info.substr(a + key.size() + 1, b - a - key.size() - 1);
            return v == "." ? std::string_view{} : v;
        }
        a = b + 1;
    }
    return {};
}

int64_t transcripts(std::string_view value) { return 1 + std::count(value.begin(), value.end(), ','); }

// The numeric subfields, as `bcftools +split-vep --columns-types -` lists
// them. Every other one is text: positions come as "12-14" or "?-34".
arrow::Type::type known_type(const std::string& name) {
    static const char* const kInt[] = {"DISTANCE", "Distance", "STRAND", "TSL", "GENE_PHENO", "HGVS_OFFSET",
                                       "MOTIF_POS", "existing_InFrame_oORFs", "existing_OutOfFrame_oORFs",
                                       "existing_uORFs"};
    for (const char* k : kInt) if (name == k) return arrow::Type::INT64;
    auto ends = [&](std::string_view s) {
        return name.size() >= s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0;
    };
    if (ends("_POPS")) return arrow::Type::STRING;
    if (name.rfind("SpliceAI_pred_DP_", 0) == 0) return arrow::Type::INT64;
    if (name == "AF" || ends("_AF") || name.rfind("MAX_AF_", 0) == 0 || name == "MOTIF_SCORE_CHANGE" ||
        name.rfind("SpliceAI_pred_DS_", 0) == 0)
        return arrow::Type::DOUBLE;
    return arrow::Type::STRING;
}

bool fits(std::string_view v, arrow::Type::type t, NumberLiteral* n) {
    return parse_number(v, n) && (t == arrow::Type::DOUBLE || n->kind == NumberLiteral::Int);
}

// A chunk's text column, one array of string_views.
struct Text {
    std::shared_ptr<arrow::Array> arr;
    std::string                   tmp;
    arrow::Status set(const arrow::ChunkedArray& c) {
        if (c.num_chunks() == 1) arr = c.chunk(0);
        else if (c.num_chunks() == 0) { ARROW_ASSIGN_OR_RAISE(arr, arrow::MakeArrayOfNull(c.type(), 0)); }
        else { ARROW_ASSIGN_OR_RAISE(arr, arrow::Concatenate(c.chunks())); }
        return arrow::Status::OK();
    }
    std::string_view get(int64_t r) {
        if (arr->IsNull(r)) return {};
        if (arr->type_id() == arrow::Type::STRING)
            return static_cast<const arrow::StringArray&>(*arr).GetView(r);
        tmp = cell_to_string(*arr, r);
        return tmp;
    }
};

// The derived columns follow the inner ones. As opened, a record is a row and
// a subfield holds its transcripts' values joined with ',' ("." where one has
// none, so that the columns stay aligned). Per transcript, a record is one
// row per transcript, its other columns repeated; a record without the
// annotation stays, as one row.
class AnnotationSource : public ForwardingSource {
    struct Sub { int key; int index; arrow::Type::type type; };
    std::vector<std::string> keys_;            // CSQ, ANN, …
    std::vector<Sub>         subs_;            // the derived columns
    int                      info_ = -1;       // the INFO column
    bool                     rows_ = false;    // one row per transcript
    arrow::Status            status_;

    // Per transcript: a chunk is records [r0, r0 + nr) of inner chunk k, cut
    // at about kChunkRows rows. They become known as ensure() counts the
    // transcripts of each inner chunk.
    static constexpr int64_t kChunkRows = int64_t(1) << 18;
    struct Part { int k; int64_t r0, nr, first_row, num_rows; };
    std::vector<Part>        parts_;
    int                      counted_ = 0;     // inner chunks in parts_
    int64_t                  total_ = 0;

    arrow::Status count_chunk(int k) {
        std::shared_ptr<arrow::Table> t;
        ARROW_RETURN_NOT_OK(inner_->read_chunk(k, {info_}, &t));
        Text info;
        if (t) ARROW_RETURN_NOT_OK(info.set(*t->column(0)));
        const int64_t n = t ? t->num_rows() : 0;
        Part p{k, 0, 0, total_, 0};
        for (int64_t r = 0; r < n; ++r) {
            if (p.num_rows >= kChunkRows) {
                parts_.push_back(p);
                total_ += p.num_rows;
                p = Part{k, r, 0, total_, 0};
            }
            p.num_rows += transcripts(info_value(info.get(r), keys_[0]));
            ++p.nr;
        }
        parts_.push_back(p);
        total_ += p.num_rows;
        return arrow::Status::OK();
    }

    arrow::Status append(arrow::ArrayBuilder* b, const Sub& s, int col, std::string_view v) const {
        if (v.empty()) return b->AppendNull();
        if (s.type == arrow::Type::STRING) return static_cast<arrow::StringBuilder*>(b)->Append(v);
        NumberLiteral n;
        if (!fits(v, s.type, &n)) {
            const std::string& name = schema_->field(n_inner_ + col)->name();
            return arrow::Status::Invalid("column '", name, "' holds '", std::string(v), "', which is not ",
                                          s.type == arrow::Type::INT64 ? "int64" : "float64",
                                          " as in the first records, and --types ", name, ":",
                                          s.type == arrow::Type::INT64 && parse_number(v, &n) ? "float" : "string",
                                          " reads it");
        }
        if (s.type == arrow::Type::INT64) return static_cast<arrow::Int64Builder*>(b)->Append(n.i);
        return static_cast<arrow::DoubleBuilder*>(b)->Append(n.as_double());
    }

    // The derived columns `want` (indices into subs_) of a chunk's INFO.
    arrow::Status derive(Text& info, int64_t n, const std::vector<int>& want,
                         std::vector<std::shared_ptr<arrow::Array>>* out) const {
        std::vector<std::unique_ptr<arrow::ArrayBuilder>> b(want.size());
        for (size_t w = 0; w < want.size(); ++w)
            ARROW_RETURN_NOT_OK(arrow::MakeBuilder(arrow::default_memory_pool(),
                                                   arrow_type_for_id(subs_[(size_t)want[w]].type), &b[w]));
        std::vector<std::string_view> f;                 // one transcript's subfields
        std::vector<std::string>      joined(want.size());
        std::vector<char>             any(want.size());
        for (size_t key = 0; key < keys_.size(); ++key) {
            std::vector<size_t> mine;                    // places in `want` of this key's columns
            size_t last = 0;
            for (size_t w = 0; w < want.size(); ++w)
                if (subs_[(size_t)want[w]].key == (int)key) {
                    mine.push_back(w);
                    last = std::max(last, (size_t)subs_[(size_t)want[w]].index);
                }
            if (mine.empty()) continue;
            for (int64_t r = 0; r < n; ++r) {
                std::string_view v = info_value(info.get(r), keys_[key]);
                for (size_t w : mine) { joined[w].clear(); any[w] = 0; }
                for (bool first = true, more = true; more; first = false) {
                    const size_t c = v.find(',');
                    std::string_view t = v.substr(0, c);
                    more = c != std::string_view::npos;
                    if (more) v.remove_prefix(c + 1);
                    if (t.size() >= 2 && t.front() == '(' && t.back() == ')') t = t.substr(1, t.size() - 2);
                    f.clear();
                    for (size_t a = 0; a <= t.size() && f.size() <= last;) {
                        size_t e = t.find('|', a);
                        if (e == std::string_view::npos) e = t.size();
                        f.push_back(trimmed(t.substr(a, e - a)));
                        a = e + 1;
                    }
                    for (size_t w : mine) {
                        const Sub& s = subs_[(size_t)want[w]];
                        const std::string_view x = (size_t)s.index < f.size() ? f[(size_t)s.index] : std::string_view{};
                        if (rows_) {
                            ARROW_RETURN_NOT_OK(append(b[w].get(), s, want[w], x));
                            continue;
                        }
                        if (!first) joined[w] += ',';
                        if (x.empty()) joined[w] += '.';
                        else { joined[w] += x; any[w] = 1; }
                    }
                }
                if (rows_) continue;
                for (size_t w : mine)
                    ARROW_RETURN_NOT_OK(append(b[w].get(), subs_[(size_t)want[w]], want[w],
                                               any[w] ? std::string_view(joined[w]) : std::string_view{}));
            }
        }
        out->resize(want.size());
        for (size_t w = 0; w < want.size(); ++w) ARROW_RETURN_NOT_OK(b[w]->Finish(&(*out)[w]));
        return arrow::Status::OK();
    }

    // Row r of `c` counts[r] times.
    static arrow::Status repeated(const arrow::ChunkedArray& c, const std::vector<int64_t>& counts, int64_t total,
                                  std::shared_ptr<arrow::Array>* out) {
        std::unique_ptr<arrow::ArrayBuilder> b;
        ARROW_RETURN_NOT_OK(arrow::MakeBuilder(arrow::default_memory_pool(), c.type(), &b));
        ARROW_RETURN_NOT_OK(b->Reserve(total));
        size_t at = 0;
        for (const auto& ch : c.chunks()) {
            const arrow::ArraySpan span(*ch->data());
            for (int64_t r = 0; r < ch->length(); ++r, ++at)
                for (int64_t k = 0; k < counts[at]; ++k) ARROW_RETURN_NOT_OK(b->AppendArraySlice(span, r, 1));
        }
        return b->Finish(out);
    }

    // A numeric type holds for the first records at least; --types decides
    // before that.
    std::string settle_types(const std::vector<std::pair<std::string, std::string>>& types,
                             std::vector<char>* given) {
        for (const auto& [col, type] : types) {
            const int c = schema_->GetFieldIndex(col);
            if (c < n_inner_) return "--types: no column named '" + col + "'";
            subs_[(size_t)(c - n_inner_)].type = type == "int" ? arrow::Type::INT64
                                               : type == "float" ? arrow::Type::DOUBLE : arrow::Type::STRING;
            (*given)[(size_t)(c - n_inner_)] = 1;
        }
        return "";
    }
    arrow::Status check_first_records(const std::vector<char>& given) {
        std::vector<int> numeric;
        for (size_t s = 0; s < subs_.size(); ++s)
            if (!given[s] && subs_[s].type != arrow::Type::STRING) numeric.push_back((int)s);
        if (numeric.empty()) return arrow::Status::OK();
        inner_->ensure(0);
        if (inner_->num_chunks() == 0) return arrow::Status::OK();
        std::shared_ptr<arrow::Table> t;
        ARROW_RETURN_NOT_OK(inner_->read_chunk(0, {info_}, &t));
        if (!t) return arrow::Status::OK();
        Text info;
        ARROW_RETURN_NOT_OK(info.set(*t->column(0)));
        std::vector<arrow::Type::type> want;
        for (int s : numeric) { want.push_back(subs_[(size_t)s].type); subs_[(size_t)s].type = arrow::Type::STRING; }
        std::vector<std::shared_ptr<arrow::Array>> text;
        ARROW_RETURN_NOT_OK(derive(info, t->num_rows(), numeric, &text));
        for (size_t w = 0; w < numeric.size(); ++w) {
            const auto& a = static_cast<const arrow::StringArray&>(*text[w]);
            NumberLiteral n;
            bool ok = true;
            for (int64_t r = 0; r < a.length() && ok; ++r) ok = a.IsNull(r) || fits(a.GetView(r), want[w], &n);
            if (ok) subs_[(size_t)numeric[w]].type = want[w];
        }
        return arrow::Status::OK();
    }
    void make_schema(const std::vector<std::string>& names) {
        arrow::FieldVector fields = inner_->schema()->fields();
        for (size_t s = 0; s < subs_.size(); ++s)
            fields.push_back(arrow::field(names[s], arrow_type_for_id(subs_[s].type)));
        schema_ = arrow::schema(std::move(fields));
    }

public:
    static std::string open(std::unique_ptr<TabularSource> inner, const std::vector<AnnotationKey>& keys,
                            bool per_transcript,
                            const std::vector<std::pair<std::string, std::string>>& types,
                            std::unique_ptr<TabularSource>* out) {
        auto self = std::make_unique<AnnotationSource>();
        self->inner_   = std::move(inner);
        self->n_inner_ = self->inner_->schema()->num_fields();
        self->info_    = self->inner_->schema()->GetFieldIndex("INFO");
        self->rows_    = per_transcript;
        std::vector<std::string> names;
        for (const auto& k : keys) {
            for (size_t i = 0; i < k.subfields.size(); ++i) {
                self->subs_.push_back({(int)self->keys_.size(), (int)i,
                                       per_transcript ? known_type(k.subfields[i]) : arrow::Type::STRING});
                names.push_back(k.name + "." + k.subfields[i]);
            }
            self->keys_.push_back(k.name);
        }
        self->make_schema(names);
        std::vector<char> given(names.size(), 0);
        if (auto e = self->settle_types(types, &given); !e.empty()) return e;
        if (auto st = self->check_first_records(given); !st.ok()) return st.message();
        self->make_schema(names);
        *out = std::move(self);
        return "";
    }

    arrow::Status read(int i, int64_t rows, const std::vector<int>& col_indices,
                       std::shared_ptr<arrow::Table>* out) override {
        std::vector<int> need, want;                     // inner columns; subs_
        for (int c : col_indices) {
            std::vector<int>& to = c < n_inner_ ? need : want;
            const int x = c < n_inner_ ? c : c - n_inner_;
            if (std::find(to.begin(), to.end(), x) == to.end()) to.push_back(x);
        }
        const bool info_too = (rows_ || !want.empty()) && std::find(need.begin(), need.end(), info_) == need.end();
        if (info_too) need.push_back(info_);
        std::shared_ptr<arrow::Table> in;
        if (rows_ && rows < 0) {
            if (i < 0 || i >= (int)parts_.size()) return arrow::Status::IndexError("no chunk ", i);
            const Part& p = parts_[(size_t)i];
            ARROW_RETURN_NOT_OK(inner_->read_chunk(p.k, need, &in));
            if (in) in = in->Slice(p.r0, p.nr);
        } else {
            ARROW_RETURN_NOT_OK(read_inner(i, rows, need, &in));
        }
        if (!in) { *out = nullptr; return arrow::Status::OK(); }
        auto at = [&](int c) { return in->column((int)(std::find(need.begin(), need.end(), c) - need.begin())); };

        int64_t n = in->num_rows(), n_out = n;
        Text info;
        if (rows_ || !want.empty()) ARROW_RETURN_NOT_OK(info.set(*at(info_)));
        std::vector<int64_t> counts;
        if (rows_) {
            n_out = 0;
            int64_t r = 0;
            for (; r < n && (rows < 0 || n_out < rows); ++r) {
                counts.push_back(transcripts(info_value(info.get(r), keys_[0])));
                n_out += counts.back();
            }
            if (r < n) in = in->Slice(0, n = r);
        }
        std::vector<std::shared_ptr<arrow::Array>> derived;
        ARROW_RETURN_NOT_OK(derive(info, n, want, &derived));

        arrow::FieldVector fields;
        std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
        std::unordered_map<int, std::shared_ptr<arrow::ChunkedArray>> done;
        for (int c : col_indices) {
            fields.push_back(schema_->field(c));
            auto& col = done[c];
            if (!col && c >= n_inner_) {
                const size_t w = (size_t)(std::find(want.begin(), want.end(), c - n_inner_) - want.begin());
                col = std::make_shared<arrow::ChunkedArray>(derived[w]);
            } else if (!col && rows_) {
                std::shared_ptr<arrow::Array> a;
                ARROW_RETURN_NOT_OK(repeated(*at(c), counts, n_out, &a));
                col = std::make_shared<arrow::ChunkedArray>(std::move(a));
            } else if (!col) {
                col = at(c);
            }
            cols.push_back(col);
        }
        *out = arrow::Table::Make(arrow::schema(fields), cols, n_out);
        if (rows >= 0 && n_out > rows) *out = (*out)->Slice(0, rows);
        return arrow::Status::OK();
    }

    // Per transcript, the chunks and the row count are known as far as the
    // records were read.
    int num_chunks() const override { return rows_ ? (int)parts_.size() : inner_->num_chunks(); }
    ChunkMeta chunk_meta(int i) const override {
        if (!rows_) return inner_->chunk_meta(i);
        return {parts_[(size_t)i].first_row, parts_[(size_t)i].num_rows};
    }
    int64_t total_rows() const override {
        if (!rows_) return inner_->total_rows();
        return status_.ok() && (inner_->total_rows() < 0 || counted_ < inner_->num_chunks()) ? -1 : total_;
    }
    void ensure(int i) override {
        if (!rows_) { inner_->ensure(i); return; }
        while (i >= (int)parts_.size() && status_.ok()) {
            inner_->ensure(counted_);
            if (counted_ >= inner_->num_chunks()) break;
            status_ = count_chunk(counted_++);
        }
    }
    bool random_access() const override { return !rows_ && inner_->random_access(); }
    int64_t chunk_bytes(int i) const override {
        if (!rows_) return inner_->chunk_bytes(i);
        const Part& p = parts_[(size_t)i];
        const int64_t b = inner_->chunk_bytes(p.k), records = inner_->chunk_meta(p.k).num_rows;
        return b < 0 || records <= 0 ? b : (int64_t)((double)b * (double)p.nr / (double)records);
    }
    bool chunk_bounds(int i, int col, ChunkBounds* out) override {
        return !rows_ && ForwardingSource::chunk_bounds(i, col, out);
    }
    arrow::Status read_status() const override { return status_.ok() ? inner_->read_status() : status_; }
    std::string footer() const override {
        std::string k;
        for (const auto& n : keys_) k += (k.empty() ? "" : ", ") + n;
        return inner_->footer() + "  |  " + (rows_ ? "one row per " + k + " transcript"
                                                   : "expanded " + k + " \xe2\x86\x92 " +
                                                         std::to_string(subs_.size()) + " columns");
    }
};

}  // namespace

std::vector<AnnotationKey> annotation_keys(const std::vector<std::string>& header) {
    std::vector<AnnotationKey> out;
    for (const auto& line : header) {
        if (line.rfind("##INFO=<", 0) != 0) continue;
        const size_t id = line.find("ID="), d = line.find("Description=\"");
        if (id == std::string::npos || d == std::string::npos || id > d) continue;
        AnnotationKey k;
        k.name = line.substr(id + 3, line.find_first_of(",>", id) - id - 3);
        const size_t a = d + 13, b = line.rfind('"');
        if (k.name.empty() || b == std::string::npos || b <= a) continue;
        k.subfields = subfield_names(std::string_view(line).substr(a, b - a));
        if (!k.subfields.empty()) out.push_back(std::move(k));
    }
    return out;
}

std::string open_annotation_source(std::unique_ptr<TabularSource> inner, const std::vector<AnnotationKey>& keys,
                                   bool per_transcript,
                                   const std::vector<std::pair<std::string, std::string>>& types,
                                   std::unique_ptr<TabularSource>* out) {
    return AnnotationSource::open(std::move(inner), keys, per_transcript, types, out);
}
