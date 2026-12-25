#include "rows.hpp"

#include <arrow/util/parallel.h>

static uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static uint64_t fmix(uint64_t k) {
    k = (k ^ (k >> 33)) * 0xff51afd7ed558ccdULL;
    k = (k ^ (k >> 33)) * 0xc4ceb9fe1a85ec53ULL;
    return k ^ (k >> 33);
}

// MurmurHash3_x64_128 (Austin Appleby, public domain).
Hash128 murmur3(std::string_view s) {
    const uint64_t c1 = 0x87c37b91114253d5ULL, c2 = 0x4cf5ad432745937fULL;
    uint64_t h1 = 0, h2 = 0;
    const size_t blocks = s.size() / 16;
    for (size_t i = 0; i < blocks; ++i) {
        uint64_t k[2];
        std::memcpy(k, s.data() + i * 16, 16);
        h1 ^= rotl(k[0] * c1, 31) * c2;
        h1 = (rotl(h1, 27) + h2) * 5 + 0x52dce729;
        h2 ^= rotl(k[1] * c2, 33) * c1;
        h2 = (rotl(h2, 31) + h1) * 5 + 0x38495ab5;
    }
    uint64_t tail[2] = {0, 0};
    std::memcpy(tail, s.data() + blocks * 16, s.size() - blocks * 16);
    h2 ^= rotl(tail[1] * c2, 33) * c1;
    h1 ^= rotl(tail[0] * c1, 31) * c2;
    h1 ^= s.size();
    h2 ^= s.size();
    h1 += h2;
    h2 += h1;
    h1 = fmix(h1);
    h2 = fmix(h2);
    h1 += h2;
    return {h1, h2 + h1};
}

arrow::Status hash_rows(const arrow::Table& t, std::vector<Hash128>* out) {
    const int64_t n = t.num_rows();
    const int nc = t.num_columns();
    out->resize((size_t)n);
    if (n == 0) return arrow::Status::OK();
    arrow::ArrayVector cols((size_t)nc);
    bool threads = true;
    for (int c = 0; c < nc; ++c) {
        const auto& chunks = t.column(c)->chunks();
        if (chunks.size() == 1) cols[(size_t)c] = chunks[0];
        else { ARROW_ASSIGN_OR_RAISE(cols[(size_t)c], arrow::Concatenate(chunks)); }
        threads = threads && format_thread_safe(*cols[(size_t)c]->type());
        prepare_parallel_format(*cols[(size_t)c]);
    }
    constexpr int64_t kRun = 4096;
    return arrow::internal::OptionalParallelFor(threads, (int)((n + kRun - 1) / kRun), [&](int part) {
        ExactFloats exact;                       // per thread
        std::string s;
        for (int64_t r = part * kRun; r < std::min(n, (part + 1) * kRun); ++r) {
            s.clear();
            for (const auto& a : cols) append_hash_cell(*a, r, &s);
            (*out)[(size_t)r] = murmur3(s);
        }
        return arrow::Status::OK();
    });
}

void append_hash_cell(const arrow::Array& a, int64_t r, std::string* s) {
    const size_t at = s->size();
    uint32_t len = UINT32_MAX;
    s->append(sizeof len, '\0');
    if (!a.IsNull(r)) {
        append_cell(a, r, *s);
        len = (uint32_t)(s->size() - at - sizeof len);
    }
    std::memcpy(s->data() + at, &len, sizeof len);
}

bool HashSet128::insert(const Hash128& h) {
    static constexpr Hash128 kEmpty{};
    if (h == kEmpty) return !std::exchange(zero_, true);
    const auto put = [this](const Hash128& x) {
        const size_t mask = slots_.size() - 1;
        for (size_t i = (size_t)x.a & mask;; i = (i + 1) & mask) {
            if (slots_[i] == x) return false;
            if (slots_[i] == kEmpty) { slots_[i] = x; return true; }
        }
    };
    if ((size_ + 1) * 3 > slots_.size() * 2) {
        std::vector<Hash128> old(std::max<size_t>(1024, slots_.size() * 2));
        old.swap(slots_);
        for (const Hash128& x : old) if (!(x == kEmpty)) put(x);
    }
    if (!put(h)) return false;
    ++size_;
    return true;
}

std::string RowStream::open(TabularSource& src, const Config& cfg, bool hidden) {
    std::vector<std::string> unknown;
    std::vector<int> cols = select_field_indices(src, cfg, &unknown, hidden && !cfg.stream_distinct);
    if (!unknown.empty()) return unknown_columns_error(src, unknown);
    if (!cfg.filter_expr.empty()) {
        std::string err;
        if (!parse_filter_expr(cfg.filter_expr, *src.schema(), &own_, &err)) return "--filter: " + err;
    }
    open(src, std::move(cols), &own_);
    if (cfg.stream_distinct) distinct();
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
    rows_ = read_ = 0;
    seen_.reset();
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

// `d` with every absent or null-pointer data buffer of an empty array, at any
// depth, replaced by a zero-size allocated one. The IPC reader gives the values
// of a list whose rows are all empty a data buffer with no address; a builder's
// AppendArraySlice copies even zero rows with memcpy, and a null source pointer
// is undefined there.
static arrow::Result<std::shared_ptr<arrow::ArrayData>>
fill_empty_buffers(const std::shared_ptr<arrow::ArrayData>& d) {
    std::shared_ptr<arrow::ArrayData> out;
    auto own = [&] { if (!out) out = d->Copy(); };
    if (d->length == 0 && d->type) {
        const auto layout = d->type->layout();
        for (size_t i = 1; i < d->buffers.size() && i < layout.buffers.size(); ++i) {
            if ((d->buffers[i] && d->buffers[i]->data())
                || layout.buffers[i].kind == arrow::DataTypeLayout::ALWAYS_NULL)
                continue;
            own();
            ARROW_ASSIGN_OR_RAISE(out->buffers[i], arrow::AllocateBuffer(0));
        }
    }
    for (size_t i = 0; i < d->child_data.size(); ++i) {
        ARROW_ASSIGN_OR_RAISE(auto ch, fill_empty_buffers(d->child_data[i]));
        if (ch == d->child_data[i]) continue;
        own();
        out->child_data[i] = std::move(ch);
    }
    if (d->dictionary) {
        ARROW_ASSIGN_OR_RAISE(auto dict, fill_empty_buffers(d->dictionary));
        if (dict != d->dictionary) { own(); out->dictionary = std::move(dict); }
    }
    return out ? out : d;
}

// Rows `idx` of the concatenation of `ca`'s chunks, in that order. Arrow has no
// builder for an extension type: gather its storage and re-wrap it.
arrow::Result<std::shared_ptr<arrow::Array>>
gather_chunked(const arrow::ChunkedArray& ca, const std::vector<int64_t>& idx) {
    const auto& type = ca.type();
    if (type->id() == arrow::Type::EXTENSION) {
        arrow::ArrayVector storage;
        for (const auto& ch : ca.chunks())
            storage.push_back(static_cast<const arrow::ExtensionArray&>(*ch).storage());
        const arrow::ChunkedArray st(std::move(storage),
            static_cast<const arrow::ExtensionType&>(*type).storage_type());
        ARROW_ASSIGN_OR_RAISE(auto g, gather_chunked(st, idx));
        return arrow::ExtensionType::WrapArray(type, g);
    }
    std::unique_ptr<arrow::ArrayBuilder> b;
    ARROW_RETURN_NOT_OK(arrow::MakeBuilder(arrow::default_memory_pool(), type, &b));
    if (!idx.empty()) ARROW_RETURN_NOT_OK(b->Reserve((int64_t)idx.size()));
    std::vector<int64_t> starts;
    std::vector<std::shared_ptr<arrow::ArrayData>> datas;
    std::vector<arrow::ArraySpan> spans;
    int64_t at = 0;
    for (const auto& ch : ca.chunks()) {
        starts.push_back(at);
        ARROW_ASSIGN_OR_RAISE(auto d, fill_empty_buffers(ch->data()));
        datas.push_back(std::move(d));
        at += ch->length();
    }
    for (const auto& d : datas) spans.emplace_back(*d);
    for (int64_t i : idx) {
        const size_t c = spans.size() == 1 ? 0
            : (size_t)(std::upper_bound(starts.begin(), starts.end(), i) - starts.begin()) - 1;
        ARROW_RETURN_NOT_OK(b->AppendArraySlice(spans[c], i - starts[c], 1));
    }
    std::shared_ptr<arrow::Array> out;
    ARROW_RETURN_NOT_OK(b->Finish(&out));
    return out;
}

// The rows of `t` that no earlier one equals; null for none.
std::shared_ptr<arrow::Table> RowStream::new_rows(std::shared_ptr<arrow::Table> t) {
    std::vector<Hash128> hashes;
    if (auto st = hash_rows(*t, &hashes); !st.ok()) { note_chunk_error(st); return nullptr; }
    std::vector<int64_t> keep;
    for (size_t r = 0; r < hashes.size(); ++r)
        if (seen_->insert(hashes[r])) keep.push_back((int64_t)r);
    if ((int64_t)keep.size() == t->num_rows()) return t;
    if (keep.empty()) return nullptr;
    std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
    for (const auto& c : t->columns()) {
        auto g = gather_chunked(*c, keep);
        if (!g.ok()) { note_chunk_error(g.status()); return nullptr; }
        cols.push_back(std::make_shared<arrow::ChunkedArray>(std::move(*g)));
    }
    return arrow::Table::Make(t->schema(), std::move(cols), (int64_t)keep.size());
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
    if (!started_ && left_ != INT64_MAX && !fx_ && !seen_ && head_fits_one_table(left_, read_set_.size())) {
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
        auto t = read(chunk_++);
        if (t) read_ += t->num_rows();
        if (t && seen_) t = new_rows(std::move(t));
        if (t) return give(std::move(t));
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
