#include "rows.hpp"


std::string RowStream::open(TabularSource& src, const Config& cfg, bool hidden) {
    std::vector<std::string> unknown;
    std::vector<int> cols = select_field_indices(src, cfg, &unknown, hidden);
    if (!unknown.empty()) return unknown_columns_error(src, unknown);
    if (!cfg.filter_expr.empty()) {
        std::string err;
        if (!parse_filter_expr(cfg.filter_expr, *src.schema(), &own_, &err)) return "--filter: " + err;
    }
    open(src, std::move(cols), &own_);
    return "";
}

void RowStream::open(TabularSource& src, std::vector<int> cols, const FilterExpr* fx) {
    src_  = &src;
    cols_ = std::move(cols);
    fx_   = fx && !fx->groups.empty() ? fx : nullptr;
    const auto all = src.schema();
    arrow::FieldVector fields;
    fields.reserve(cols_.size());
    for (int c : cols_) fields.push_back(all->field(c));
    schema_ = arrow::schema(std::move(fields));

    // What is read: each column once.
    std::vector<int> at((size_t)all->num_fields(), -1);
    read_set_.clear();
    if (fx_) read_set_ = union_with_filter(cols_, *fx_);
    else
        for (int c : cols_)
            if (at[(size_t)c] < 0) { at[(size_t)c] = 0; read_set_.push_back(c); }
    pos_.clear();
    if (read_set_ != cols_) {
        for (size_t k = 0; k < read_set_.size(); ++k) at[(size_t)read_set_[k]] = (int)k;
        for (int c : cols_) pos_.push_back(at[(size_t)c]);
    }
    tally_ = {};
    left_ = INT64_MAX;
    rows_ = 0;
    chunk_ = 0;
    started_ = false;
}

std::shared_ptr<arrow::Table> RowStream::project(std::shared_ptr<arrow::Table> t) const {
    if (pos_.empty() || !t) return t;
    std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
    arrow::FieldVector fields;
    cols.reserve(pos_.size());
    fields.reserve(pos_.size());
    for (int p : pos_) {
        cols.push_back(t->column(p));
        fields.push_back(t->schema()->field(p));
    }
    return arrow::Table::Make(arrow::schema(std::move(fields)), std::move(cols), t->num_rows());
}

std::shared_ptr<arrow::Table> RowStream::read(int chunk) {
    std::shared_ptr<arrow::Table> t;
    const auto st = fx_ ? read_filtered_chunk(*src_, chunk, read_set_, *fx_, &t, &tally_)
                        : src_->read_chunk(chunk, read_set_, &t);
    if (!st.ok()) { note_chunk_error(st); return nullptr; }
    if (!t || t->num_rows() == 0) return nullptr;
    return project(std::move(t));
}

int64_t RowStream::count(int chunk) {
    if (!fx_) return src_->chunk_meta(chunk).num_rows;
    if (!chunk_may_match(*src_, chunk, *fx_)) return 0;
    const std::vector<int> cols = union_with_filter({}, *fx_);
    std::shared_ptr<arrow::Table> t;
    if (auto st = src_->read_chunk(chunk, cols, &t); !st.ok() || !t) { note_chunk_error(st); return 0; }
    return count_filter_matches(*t, *fx_, cols);
}

// Whether the first `rows` rows of `cols` columns may be built as one table:
// up to 4 M cells. Past that they are read chunk by chunk: `-n 20000` of a
// 28,523-gene matrix built 570 M cells (5.6 GB) before writing any.
static bool head_fits_one_table(int64_t rows, size_t cols) {
    constexpr int64_t kCells = 4 << 20;
    return rows <= kCells / std::max<int64_t>(1, (int64_t)cols);
}

std::shared_ptr<arrow::Table> RowStream::next() {
    auto give = [&](std::shared_ptr<arrow::Table> t) {
        if (t->num_rows() > left_) t = t->Slice(0, left_);
        left_ -= t->num_rows();
        rows_ += t->num_rows();
        return t;
    };
    const auto stopped = [&] { return export_canceled() || stdout_errno() || (go_on_ && !go_on_()); };
    // The first rows alone, for which a Parquet file is read up to the pages
    // that hold them and not whole row groups. A filter needs more rows than
    // it keeps.
    if (!started_ && left_ != INT64_MAX && !fx_ && head_fits_one_table(left_, read_set_.size())) {
        started_ = true;
        if (stopped()) return nullptr;
        std::shared_ptr<arrow::Table> t;
        if (src_->read_first(left_, read_set_, &t).ok() && t) {
            auto out = t->num_rows() ? give(project(std::move(t))) : nullptr;
            left_ = 0;
            return out;
        }
        // It failed: chunk by chunk, which notes what cannot be read.
    }
    started_ = true;
    while (left_ > 0 && !stopped()) {
        src_->ensure(chunk_);
        if (chunk_ >= src_->num_chunks()) break;
        if (auto t = read(chunk_++)) return give(std::move(t));
    }
    return nullptr;
}

arrow::Result<std::shared_ptr<arrow::Table>> RowStream::rest() {
    std::vector<std::shared_ptr<arrow::Table>> parts;
    while (auto t = next()) parts.push_back(std::move(t));
    if (parts.empty()) {
        std::vector<std::shared_ptr<arrow::ChunkedArray>> none;
        for (const auto& f : schema_->fields())
            none.push_back(std::make_shared<arrow::ChunkedArray>(arrow::ArrayVector{}, f->type()));
        return arrow::Table::Make(schema_, none, 0);
    }
    if (parts.size() == 1) return parts[0];
    return arrow::ConcatenateTables(parts);
}
