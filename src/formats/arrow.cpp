// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// Arrow IPC / Feather, IPC streams and Apache ORC.

#include "internal.hpp"
#include <arrow/util/byte_size.h>
#include <zlib.h>

// ── Arrow IPC / Feather source ────────────────────────────────────────────────

// The IPC reader checks a record batch's buffer sizes only: offsets that run
// backwards or past their data (a corrupt or crafted file) reached the cell
// formatters and the writers, which read out of bounds. Each column a read
// asks for is checked in full the first time (check_column_structure: not
// UTF-8, which vv shows as stored); `checked` remembers which were.
static arrow::Status check_ipc_columns(const arrow::RecordBatch& b, const std::vector<int>& cols,
                                       std::vector<char>* checked) {
    checked->resize((size_t)b.num_columns(), 0);
    for (int c : cols) {
        if (c < 0 || c >= b.num_columns() || (*checked)[(size_t)c]) continue;
        ARROW_RETURN_NOT_OK(check_column_structure(*b.column(c), b.schema()->field(c)->name()));
        (*checked)[(size_t)c] = 1;
    }
    return arrow::Status::OK();
}

// A decoded record batch, before its rows are counted: its columns agree
// with its length and buffers (RecordBatch::Validate), and the length keeps
// the running row count in range — a batch without columns can claim any
// length, and a claimed 2^63 overflowed the count.
static arrow::Status check_ipc_batch(const arrow::RecordBatch& b, int64_t rows_before) {
    ARROW_RETURN_NOT_OK(b.Validate());
    if (b.num_rows() < 0 || rows_before > INT64_MAX - b.num_rows())
        return arrow::Status::Invalid("a record batch claims ", b.num_rows(), " rows (a corrupt file)");
    return arrow::Status::OK();
}

// ── Run-end encoded and list-view columns ───────────────────────────────────
//
// Two layouts of the same values: a run-end encoded column stores each run
// once, a list view keeps an offset and a size per list. They are read as the
// plain column and the plain list they stand for, at any depth, so that every
// output, filter and sort treats them alike.

static std::shared_ptr<arrow::DataType> plain_type(const std::shared_ptr<arrow::DataType>& t) {
    const auto child = [&](int i) { return t->field(i)->WithType(plain_type(t->field(i)->type())); };
    switch (t->id()) {
        case arrow::Type::RUN_END_ENCODED:
            return plain_type(static_cast<const arrow::RunEndEncodedType&>(*t).value_type());
        case arrow::Type::LIST_VIEW:
        case arrow::Type::LARGE_LIST_VIEW: {
            auto c = child(0);
            if (t->id() == arrow::Type::LIST_VIEW) return arrow::list(std::move(c));
            return arrow::large_list(std::move(c));
        }
        case arrow::Type::LIST:
        case arrow::Type::LARGE_LIST:
        case arrow::Type::FIXED_SIZE_LIST:
        case arrow::Type::MAP:
        case arrow::Type::STRUCT: {
            arrow::FieldVector fs;
            bool same = true;
            for (int i = 0; i < t->num_fields(); ++i) {
                fs.push_back(child(i));
                same = same && fs.back()->type() == t->field(i)->type();
            }
            if (same) return t;
            if (t->id() == arrow::Type::LIST)       return arrow::list(fs[0]);
            if (t->id() == arrow::Type::LARGE_LIST) return arrow::large_list(fs[0]);
            if (t->id() == arrow::Type::FIXED_SIZE_LIST)
                return arrow::fixed_size_list(fs[0], static_cast<const arrow::FixedSizeListType&>(*t).list_size());
            if (t->id() == arrow::Type::MAP)
                return std::make_shared<arrow::MapType>(fs[0], static_cast<const arrow::MapType&>(*t).keys_sorted());
            return arrow::struct_(std::move(fs));
        }
        default: return t;
    }
}

static std::shared_ptr<arrow::Schema> plain_schema(const std::shared_ptr<arrow::Schema>& s) {
    arrow::FieldVector fs;
    bool same = true;
    for (const auto& f : s->fields()) {
        fs.push_back(f->WithType(plain_type(f->type())));
        same = same && fs.back()->type() == f->type();
    }
    return same ? s : arrow::schema(std::move(fs), s->metadata());
}

// `times` copies of the values [at, at + len).
struct Stretch { int64_t at, len, times; };

// What the stretches of `values` amount to, laid end to end. A few bytes can
// claim any number of rows, so the result is limited: 2^28 values, 1 GiB.
static arrow::Result<std::shared_ptr<arrow::ArrayData>> lay_out(const std::shared_ptr<arrow::ArrayData>& values,
                                                                const std::vector<Stretch>& stretches) {
    if (values->type->id() == arrow::Type::DICTIONARY) {          // the indices; the dictionary stays
        auto indices = values->Copy();
        indices->type = static_cast<const arrow::DictionaryType&>(*values->type).index_type();
        indices->dictionary = nullptr;
        ARROW_ASSIGN_OR_RAISE(auto out, lay_out(indices, stretches));
        out = out->Copy();
        out->type = values->type;
        out->dictionary = values->dictionary;
        return out;
    }
    if (values->type->id() == arrow::Type::EXTENSION) {
        auto storage = values->Copy();
        storage->type = static_cast<const arrow::ExtensionType&>(*values->type).storage_type();
        ARROW_ASSIGN_OR_RAISE(auto out, lay_out(storage, stretches));
        out = out->Copy();
        out->type = values->type;
        return out;
    }
    constexpr int64_t kMaxValues = int64_t(1) << 28, kMaxBytes = int64_t(1) << 30;
    int64_t total = 0;
    for (const auto& s : stretches) {
        if (s.len > 0 && s.times > (kMaxValues - total) / s.len)
            return arrow::Status::CapacityError("over 2^28 values in one record batch");
        total += s.len * s.times;
    }
    static arrow::ProxyMemoryPool* pool = new arrow::ProxyMemoryPool(arrow::default_memory_pool());
    const int64_t before = pool->bytes_allocated();
    std::unique_ptr<arrow::ArrayBuilder> b;
    ARROW_RETURN_NOT_OK(arrow::MakeBuilderExactIndex(pool, values->type, &b));
    const arrow::ArraySpan span(*values);
    for (const auto& s : stretches) {
        if (s.len <= 0) continue;
        for (int64_t k = 0; k < s.times; ++k) {
            ARROW_RETURN_NOT_OK(b->AppendArraySlice(span, s.at, s.len));
            if (pool->bytes_allocated() - before > kMaxBytes)
                return arrow::Status::CapacityError("over 1 GiB decoded in one record batch");
        }
    }
    std::shared_ptr<arrow::ArrayData> out;
    ARROW_RETURN_NOT_OK(b->FinishInternal(&out));
    return out;
}

template <class ViewArray, class Offset>
static arrow::Result<std::shared_ptr<arrow::ArrayData>> plain_list(const ViewArray& a,
                                                                   const std::shared_ptr<arrow::ArrayData>& values,
                                                                   const std::shared_ptr<arrow::DataType>& type) {
    const int64_t n = a.length();
    ARROW_ASSIGN_OR_RAISE(std::shared_ptr<arrow::Buffer> offsets,
                          arrow::AllocateBuffer((n + 1) * (int64_t)sizeof(Offset)));
    auto* o = reinterpret_cast<Offset*>(offsets->mutable_data());
    std::vector<Stretch> stretches;
    int64_t at = 0;
    for (int64_t i = 0; i < n; ++i) {
        o[i] = (Offset)at;
        if (a.IsNull(i) || a.value_length(i) <= 0) continue;
        const int64_t from = a.value_offset(i), len = a.value_length(i);
        if (len > std::numeric_limits<Offset>::max() - at)
            return arrow::Status::CapacityError("a list view of over 2^31 values in one record batch");
        at += len;
        if (!stretches.empty() && stretches.back().at + stretches.back().len == from) stretches.back().len += len;
        else stretches.push_back({from, len, 1});
    }
    o[n] = (Offset)at;
    ARROW_ASSIGN_OR_RAISE(auto items, lay_out(values, stretches));
    std::shared_ptr<arrow::Buffer> valid;
    if (a.null_count() > 0) {
        ARROW_ASSIGN_OR_RAISE(valid, arrow::internal::CopyBitmap(arrow::default_memory_pool(), a.null_bitmap_data(),
                                                                 a.offset(), n));
    }
    return arrow::ArrayData::Make(type, n, {std::move(valid), std::move(offsets)}, {std::move(items)}, a.null_count());
}

// `d` as plain_type() types it.
static arrow::Result<std::shared_ptr<arrow::ArrayData>> plain_data(const std::shared_ptr<arrow::ArrayData>& d) {
    const auto type = plain_type(d->type);
    if (type == d->type) return d;
    const auto id = d->type->id();
    if (id == arrow::Type::RUN_END_ENCODED) {
        const arrow::RunEndEncodedArray a(d);
        ARROW_ASSIGN_OR_RAISE(auto values, plain_data(a.values()->data()));
        std::vector<Stretch> runs;
        const auto each = [&](const auto& ends) {
            int64_t from = a.offset();
            for (int64_t r = a.FindPhysicalOffset(); from < a.offset() + a.length() && r < ends.length(); ++r) {
                const int64_t to = std::min<int64_t>(ends.Value(r), a.offset() + a.length());
                if (to > from) { runs.push_back({r, 1, to - from}); from = to; }
            }
            return from == a.offset() + a.length() || a.length() == 0;
        };
        const auto& ends = *a.run_ends();
        const bool whole = ends.type_id() == arrow::Type::INT16 ? each(static_cast<const arrow::Int16Array&>(ends))
                         : ends.type_id() == arrow::Type::INT32 ? each(static_cast<const arrow::Int32Array&>(ends))
                                                                : each(static_cast<const arrow::Int64Array&>(ends));
        if (!whole) return arrow::Status::Invalid("the runs end before the column does");
        return lay_out(values, runs);
    }
    if (id == arrow::Type::LIST_VIEW || id == arrow::Type::LARGE_LIST_VIEW) {
        ARROW_ASSIGN_OR_RAISE(auto values, plain_data(d->child_data[0]));
        if (id == arrow::Type::LIST_VIEW)
            return plain_list<arrow::ListViewArray, int32_t>(arrow::ListViewArray(d), values, type);
        return plain_list<arrow::LargeListViewArray, int64_t>(arrow::LargeListViewArray(d), values, type);
    }
    auto out = d->Copy();
    out->type = type;
    for (auto& c : out->child_data) { ARROW_ASSIGN_OR_RAISE(c, plain_data(c)); }
    return out;
}

// The columns of a checked batch, typed as `schema` (plain_schema of its own).
static arrow::Result<std::shared_ptr<arrow::Table>> plain_columns(const arrow::RecordBatch& b,
                                                                  const std::vector<int>& cols,
                                                                  const std::shared_ptr<arrow::Schema>& schema) {
    arrow::FieldVector fields;
    std::vector<std::shared_ptr<arrow::Array>> out;
    for (int c : cols) {
        if (c < 0 || c >= b.num_columns()) return arrow::Status::IndexError("column ", c, " out of range");
        auto d = plain_data(b.column_data(c));
        if (!d.ok()) return d.status().WithMessage("column '", schema->field(c)->name(), "': ", d.status().message());
        fields.push_back(schema->field(c));
        out.push_back(arrow::MakeArray(*d));
    }
    return arrow::Table::Make(arrow::schema(std::move(fields)), std::move(out), b.num_rows());
}

class IpcSource : public TabularSource {
    std::string                                       path_;
    bool                                              is_feather_ = false;
    bool                                              feather_v1_ = false;  // read whole
    std::shared_ptr<arrow::Schema>                    schema_;
    bool                                              decode_ = false;   // plain_columns()
    std::shared_ptr<arrow::ipc::RecordBatchFileReader> rdr_;       // Arrow IPC only
    int                                               num_record_batches_ = 0; // Arrow IPC only
    mutable std::vector<std::shared_ptr<arrow::RecordBatch>> batches_;
    mutable std::vector<int64_t>                      batch_first_row_;
    mutable std::vector<int64_t>                             batch_num_rows_;
    mutable std::list<int>                                   lru_;
    mutable int64_t                                          cached_bytes_ = 0;
    mutable int64_t                                   total_rows_ = 0;
    mutable bool                                      all_read_   = false;
    mutable arrow::Status                             read_status_;  // sticky error
    // The columns of each batch checked in full (check_ipc_columns).
    mutable std::map<int, std::vector<char>>          checked_;

    static constexpr int64_t BATCH_ROWS = 65536;

    // Slice a Table into BATCH_ROWS-sized RecordBatches and append to batches_
    // (Feather v1 path: the reader returns a single Table).
    arrow::Status ingest_table(const std::shared_ptr<arrow::Table>& table) {
        arrow::TableBatchReader rdr(*table);
        rdr.set_chunksize(BATCH_ROWS);
        std::shared_ptr<arrow::RecordBatch> batch;
        while (true) {
            ARROW_RETURN_NOT_OK(rdr.ReadNext(&batch));
            if (!batch) break;
            batch_first_row_.push_back(total_rows_);
            batch_num_rows_.push_back(batch->num_rows());
            total_rows_ += batch->num_rows();
            batches_.push_back(std::move(batch));
        }
        all_read_ = true;
        return arrow::Status::OK();
    }

    void cache_batch(int i, std::shared_ptr<arrow::RecordBatch> batch) const {
        lru_.remove(i);
        if (batches_[(size_t)i])
            cached_bytes_ -= arrow::util::TotalBufferSize(*batches_[(size_t)i]);
        cached_bytes_ += arrow::util::TotalBufferSize(*batch);
        batches_[(size_t)i] = std::move(batch);
        lru_.push_front(i);
        while (cached_bytes_ > (64 << 20) && lru_.size() > 1) {
            int victim = lru_.back();
            lru_.pop_back();
            cached_bytes_ -= arrow::util::TotalBufferSize(*batches_[(size_t)victim]);
            batches_[(size_t)victim].reset();
        }
    }

    // Decode the next not-yet-loaded record batch (Arrow IPC only).
    arrow::Status load_next_ipc() const {
        if (all_read_) return arrow::Status::OK();
        int i = (int)batches_.size();
        if (i >= num_record_batches_) { all_read_ = true; return arrow::Status::OK(); }
        auto maybe_b = rdr_->ReadRecordBatch(i);
        if (!maybe_b.ok()) {
            // A batch that fails to decode (truncated/corrupt IPC) must not
            // leave ensure() spinning: record the error stickily and stop.
            read_status_ = maybe_b.status();
            all_read_ = true;
            return maybe_b.status();
        }
        auto b = maybe_b.ValueOrDie();
        if (auto st = check_ipc_batch(*b, total_rows_); !st.ok()) {
            read_status_ = st;
            all_read_ = true;
            return st;
        }
        batch_first_row_.push_back(total_rows_);
        batch_num_rows_.push_back(b->num_rows());
        total_rows_ += b->num_rows();
        batches_.push_back(nullptr);
        cache_batch(i, std::move(b));
        if ((int)batches_.size() >= num_record_batches_) all_read_ = true;
        return arrow::Status::OK();
    }

public:
    static std::string open(const std::string& path, bool is_feather,
                             std::unique_ptr<IpcSource>* out) {
        auto self = std::make_unique<IpcSource>();
        self->path_       = path;
        self->is_feather_ = is_feather;

        auto maybe_file = open_input_file(path);
        if (!maybe_file.ok())
            return "Cannot open '" + path + "': " + maybe_file.status().ToString();
        auto file = maybe_file.ValueOrDie();

        // Feather V2 is an Arrow IPC file ("ARROW1"), read lazily below like
        // any .arrow. Only Feather V1 ("FEA1") needs feather::Reader, which
        // reads the whole table and is deprecated as of Arrow 26.
        if (is_feather)
            if (auto head = file->ReadAt(0, 4); head.ok() && (*head)->size() == 4)
                self->feather_v1_ = std::memcmp((*head)->data(), "FEA1", 4) == 0;
        if (self->feather_v1_) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
            auto maybe_rdr = arrow::ipc::feather::Reader::Open(file);
#pragma GCC diagnostic pop
            if (!maybe_rdr.ok())
                return "Not a valid Feather file: " + maybe_rdr.status().ToString();
            auto rdr = maybe_rdr.ValueOrDie();
            self->schema_ = rdr->schema();
            std::shared_ptr<arrow::Table> table;
            auto st = rdr->Read(&table);
            if (!st.ok()) return "Error reading Feather: " + st.ToString();
            st = self->ingest_table(table);
            if (!st.ok()) return "Error batching Feather: " + st.ToString();
        } else {
            // Arrow IPC: open the footer only — batches decoded lazily by ensure().
            auto maybe_rdr = arrow::ipc::RecordBatchFileReader::Open(file);
            if (!maybe_rdr.ok())
                return "Not a valid Arrow IPC file: " + maybe_rdr.status().ToString();
            self->rdr_                 = maybe_rdr.ValueOrDie();
            self->schema_              = self->rdr_->schema();
            self->num_record_batches_  = self->rdr_->num_record_batches();
            if (self->num_record_batches_ == 0) self->all_read_ = true;
        }

        if (self->batches_.empty() && self->all_read_) {
            // Empty file (Feather with 0 rows, or 0-batch IPC): seed a zero-row
            // batch so the schema can still render, each column of its own type.
            std::vector<std::shared_ptr<arrow::Array>> empty;
            for (const auto& f : self->schema_->fields()) {
                auto a = arrow::MakeEmptyArray(f->type());
                if (!a.ok()) return "Cannot read '" + path + "': " + a.status().ToString();
                empty.push_back(*a);
            }
            self->batch_first_row_.push_back(0);
            self->batch_num_rows_.push_back(0);
            self->batches_.push_back(arrow::RecordBatch::Make(self->schema_, 0, std::move(empty)));
        }

        auto plain = plain_schema(self->schema_);
        self->decode_ = plain != self->schema_;
        self->schema_ = std::move(plain);
        *out = std::move(self);
        return "";
    }

public:
    std::shared_ptr<arrow::Schema> schema()    const override { return schema_; }
    int64_t total_rows()                        const override {
        return all_read_ ? total_rows_ : -1;
    }
    int     num_chunks()                        const override {
        // Arrow's public file reader does not expose individual metadata row
        // counts. Expose the discovered frontier, never decode a hidden prefix
        // from chunk_meta() just because the frontend binary-searches offsets.
        return (int)batches_.size();
    }
    arrow::Status read_status()                 const override { return read_status_; }
    ChunkMeta chunk_meta(int i)                 const override {
        // num_chunks() reports the declared record-batch count, but a batch
        // that fails to decode leaves batches_ short (load_next_ipc records the
        // sticky read_status_ and stops). Indexing batches_[i]/batch_first_row_
        // past the end read out of bounds and dereferenced a garbage pointer.
        // Report an empty chunk instead, keeping the caller's row math
        // monotonic; the rows render blank and read_status() surfaces the error.
        if (i < 0 || i >= (int)batches_.size()) {
            int64_t end =
                batch_first_row_.empty() ? 0 : batch_first_row_.back() + batch_num_rows_.back();
            return {end, 0};
        }
        return {batch_first_row_[i], batch_num_rows_[i]};
    }
    void ensure(int i) override {
        if (feather_v1_) return;
        while (!all_read_ && (int)batches_.size() <= i)
            (void)load_next_ipc();
    }
    const std::string& path()                   const override { return path_; }
    std::string footer()                        const override {
        return std::string("Format: ") +
               (feather_v1_ ? "Feather v1" : is_feather_ ? "Feather v2" : "Arrow IPC");
    }
    // The IPC footer: format version, record batches, their rows (each
    // batch's message header, not its body) and the file's own metadata.
    void add_details(FileDetails& d) const override {
        if (!rdr_) return;   // Feather v1: one table, no footer to describe
        DetailItem ipc{"Arrow IPC", "", {}};
        auto add = [](DetailItem& s, std::string k, std::string v) {
            s.children.push_back({std::move(k), std::move(v), {}});
        };
        add(ipc, "Metadata version", "V" + std::to_string((int)rdr_->version() + 1));
        add(ipc, "Record batches", digits_with_sep(std::to_string(num_record_batches_)));
        if (auto n = rdr_->CountRows(); n.ok())
            add(ipc, "Rows", digits_with_sep(std::to_string(*n)));
        d.push_back(std::move(ipc));
        if (auto kv = rdr_->metadata(); kv && kv->size() > 0) {
            DetailItem fm{"File metadata", "", {}};
            for (int64_t i = 0; i < kv->size(); ++i) add(fm, kv->key(i), kv->value(i));
            d.push_back(std::move(fm));
        }
    }

    // A file vv wrote: the header it carried from its own source.
    std::vector<std::string> source_header() const override {
        auto kv = schema_ ? schema_->metadata() : nullptr;
        auto v = kv ? kv->Get("vv.source_header") : arrow::Result<std::string>(arrow::Status::KeyError(""));
        return v.ok() ? split_lines(*v) : std::vector<std::string>{};
    }

    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                              std::shared_ptr<arrow::Table>* out) override {
        ensure(i);
        if (i < 0 || i >= (int)batches_.size())
            return arrow::Status::IndexError("chunk ", i, " out of range");
        if (!feather_v1_) {
            if (!batches_[(size_t)i]) {
                auto b = rdr_->ReadRecordBatch(i);
                if (!b.ok()) return read_status_ = b.status();
                if (auto st = (*b)->Validate(); !st.ok()) return read_status_ = st;
                cache_batch(i, *b);
            } else {
                lru_.remove(i);
                lru_.push_front(i);
            }
        }
        if (auto st = check_ipc_columns(*batches_[(size_t)i], col_indices, &checked_[i]); !st.ok())
            return read_status_ = st;
        if (decode_) {
            auto t = plain_columns(*batches_[i], col_indices, schema_);
            if (!t.ok()) return read_status_ = t.status();
            *out = *t;
            return arrow::Status::OK();
        }
        *out = batch_slice_to_table(*batches_[i], col_indices, schema_);
        return arrow::Status::OK();
    }
};

std::string open_ipc_source(const std::string& path, bool is_feather, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<IpcSource> s;
    std::string e = IpcSource::open(path, is_feather, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}

// ── Apache ORC source ────────────────────────────────────────────────────────
//
// Compiled in only when the Arrow build we link against has the ORC adapter
// (`arrow/adapters/orc/adapter.h`). CMake detects the header at configure
// time and defines VV_HAVE_ORC. The Apache Arrow apt repo and Homebrew's
// apache-arrow ship Arrow with ORC enabled; the AlmaLinux 8 static build
// passes -DARROW_ORC=ON to the arrow-build stage. Local dev builds need
// the same flag — without it `vv file.orc` reports a build-time message.

// ── Arrow IPC stream format (.arrows, or a stream on stdin / a pipe) ────────
//
// The stream format is the IPC file format without the footer: a schema
// message, then record batches, read front to back. There is nothing to seek
// to, so it streams like the text readers — each record batch is one chunk,
// kept through the shared bounded-window helper — and works on a pipe
// without the temporary copy the footer-based formats need.
class IpcStreamSource : public TabularSource {
    std::string                                          path_;
    std::shared_ptr<arrow::Schema>                       schema_;
    bool                                                 decode_ = false;   // plain_columns()
    mutable std::shared_ptr<arrow::ipc::RecordBatchReader> reader_;
    mutable BatchWindow batches_;
    mutable bool                                         all_read_    = false;
    mutable arrow::Status                                read_status_;
    mutable std::map<int, std::vector<char>>             checked_;   // check_ipc_columns

    void advance() const {
        if (all_read_) return;
        std::shared_ptr<arrow::RecordBatch> b;
        auto st = reader_->ReadNext(&b);
        if (!st.ok()) { read_status_ = st; all_read_ = true; return; }
        if (!b) { all_read_ = true; return; }
        if (st = check_ipc_batch(*b, batches_.rows()); !st.ok()) { read_status_ = st; all_read_ = true; return; }
        batches_.push(std::move(b));
    }

public:
    // True when `head` starts like an IPC stream: the 0xFFFFFFFF continuation
    // marker, then a metadata length.
    static bool looks_like_stream(const uint8_t* m, size_t n) {
        if (n < 8 || m[0] != 0xff || m[1] != 0xff || m[2] != 0xff || m[3] != 0xff) return false;
        const uint32_t len = (uint32_t)m[4] | ((uint32_t)m[5] << 8) |
                             ((uint32_t)m[6] << 16) | ((uint32_t)m[7] << 24);
        return len > 0 && len < (1u << 26);
    }

    static std::string open_stream(const std::string& label,
                                   std::shared_ptr<arrow::io::InputStream> in,
                                   std::unique_ptr<IpcStreamSource>* out) {
        auto self = std::make_unique<IpcStreamSource>();
        self->path_ = label;
        auto r = arrow::ipc::RecordBatchStreamReader::Open(std::move(in));
        if (!r.ok()) return "Not a valid Arrow IPC stream: " + r.status().ToString();
        self->reader_ = r.ValueOrDie();
        self->schema_ = plain_schema(self->reader_->schema());
        self->decode_ = self->schema_ != self->reader_->schema();
        self->advance();
        if (!self->read_status_.ok() && self->batches_.empty())
            return "Error reading Arrow IPC stream: " + self->read_status_.ToString();
        *out = std::move(self);
        return "";
    }
    static std::string open(const std::string& path, std::unique_ptr<IpcStreamSource>* out) {
        auto f = open_input_file(path);
        if (!f.ok()) return "Cannot open '" + path + "': " + f.status().ToString();
        return open_stream(path, f.ValueOrDie(), out);
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return all_read_ ? batches_.rows() : -1; }
    int     num_chunks() const override { return batches_.size(); }
    ChunkMeta chunk_meta(int i) const override { return batches_.meta(i); }
    void set_retain_all(bool b) override { batches_.pin(b); }
    bool evicted_any() const override { return batches_.evicted_any(); }
    int64_t chunk_bytes(int i) const override { return batches_.bytes(i); }
    void ensure(int i) override {
        while (!all_read_ && batches_.size() <= i) advance();
    }
    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                             std::shared_ptr<arrow::Table>* out) override {
        ensure(i);
        if (i >= batches_.size())
            return arrow::Status::IndexError("chunk ", i, " out of range");
        if (!batches_[i])
            return arrow::Status::CapacityError("chunk ", i, " was released by the streaming window");
        if (auto st = check_ipc_columns(*batches_[i], col_indices, &checked_[i]); !st.ok())
            return read_status_ = st;
        if (decode_) {
            auto t = plain_columns(*batches_[i], col_indices, schema_);
            if (!t.ok()) return read_status_ = t.status();
            *out = *t;
            return arrow::Status::OK();
        }
        *out = batch_slice_to_table(*batches_[i], col_indices, schema_);
        return arrow::Status::OK();
    }
    arrow::Status read_status() const override { return read_status_; }
    const std::string& path() const override { return path_; }
    std::string footer() const override { return "Format: Arrow IPC stream"; }
};

std::string open_ipc_stream_file(const std::string& path, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<IpcStreamSource> s;
    std::string e = IpcStreamSource::open(path, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}
std::string open_ipc_stream(const std::string& label, std::shared_ptr<arrow::io::InputStream> in,
                            std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<IpcStreamSource> s;
    std::string e = IpcStreamSource::open_stream(label, std::move(in), &s);
    if (e.empty()) *out = std::move(s);
    return e;
}
bool looks_like_ipc_stream(const uint8_t* m, size_t n) {
    return IpcStreamSource::looks_like_stream(m, n);
}

#if VV_HAVE_ORC
// ── ORC section check ────────────────────────────────────────────────────────
//
// liborc parses the postscript, the footer and each stripe footer with
// protobuf. When one of those parses fails part-way (malformed wire data, or a
// decompression error thrown from inside the parse), protobuf built without
// NDEBUG (Arch's apache-orc is) aborts the process in the message's destructor
// (TcParser::CheckHasBitConsistency) before ORC's ParseError reaches Arrow:
// `vv bad.orc` exited 134. vv reads these sections first and refuses any that
// protobuf might fail on, by a stricter rule than protobuf's own: no group or
// reserved wire types, varints of at most 10 bytes, lengths inside the
// message, the message fields of orc_proto.proto checked recursively and
// packed repeated fields whole. Compressed sections must split into chunks
// that each decode, whole, to at most the compression block. A file a real
// writer produced passes; one that fails gets an error instead of an abort.
// LZO sections are left to ORC (no LZO decoder here).
namespace orc_check {

// The orc_proto.proto messages whose length-delimited fields are checked
// further: kPlain stands for every message holding only scalars and strings.
enum Msg : uint8_t {
    kPlain, kPostScript, kFooter, kType, kColStats, kBucket, kGeo, kEncryption,
    kDataMask, kEncVariant, kStripeFooter, kStripeEncVariant,
};
enum class Kind : uint8_t { Opaque, Packed, Message };
struct Sub { Kind kind; Msg msg; };

// What field `f` of message `m` holds when it arrives length-delimited:
// another message, a packed repeated varint, or bytes protobuf does not read.
static Sub sub(Msg m, uint32_t f) {
    const Sub opaque{Kind::Opaque, kPlain}, packed{Kind::Packed, kPlain};
    auto msg = [](Msg x) { return Sub{Kind::Message, x}; };
    switch (m) {
        case kPostScript:        if (f == 4) return packed; break;               // version
        case kFooter:
            switch (f) {
                case 3:  return msg(kPlain);       // StripeInformation
                case 4:  return msg(kType);
                case 5:  return msg(kPlain);       // UserMetadataItem
                case 7:  return msg(kColStats);
                case 10: return msg(kEncryption);
            }
            break;
        case kType:              if (f == 2) return packed;                      // subtypes
                                 if (f == 7) return msg(kPlain); break;          // StringPair
        case kColStats:          if (f == 5) return msg(kBucket);
                                 if (f == 13) return msg(kGeo);
                                 if ((f >= 2 && f <= 9) || f == 12) return msg(kPlain); break;
        case kBucket:            if (f == 1) return packed; break;
        case kGeo:               if (f == 1) return msg(kPlain);                 // BoundingBox
                                 if (f == 2) return packed; break;
        case kEncryption:        if (f == 1) return msg(kDataMask);
                                 if (f == 2) return msg(kPlain);                 // EncryptionKey
                                 if (f == 3) return msg(kEncVariant); break;
        case kDataMask:          if (f == 3) return packed; break;
        case kEncVariant:        if (f == 4) return msg(kPlain); break;          // Stream
        case kStripeFooter:      if (f == 1 || f == 2) return msg(kPlain);       // Stream, ColumnEncoding
                                 if (f == 4) return msg(kStripeEncVariant); break;
        case kStripeEncVariant:  if (f == 1 || f == 2) return msg(kPlain); break;
        case kPlain: break;
    }
    return opaque;
}

static bool varint(const uint8_t*& p, const uint8_t* end, uint64_t* v) {
    uint64_t r = 0;
    for (int i = 0; i < 10 && p < end; ++i) {
        const uint8_t b = *p++;
        if (i == 9 && b > 1) return false;
        r |= uint64_t(b & 0x7f) << (7 * i);
        if (!(b & 0x80)) { *v = r; return true; }
    }
    return false;
}

// Calls fn(field, wire type, varint value, bytes, length) for each field of
// the message in [p, end); false when one is malformed or fn refuses it.
template <class Fn>
static bool fields(const uint8_t* p, const uint8_t* end, Fn&& fn) {
    while (p < end) {
        uint64_t tag = 0, v = 0;
        if (!varint(p, end, &tag) || tag > 0xffffffffu || (tag >> 3) == 0) return false;
        const uint32_t f = (uint32_t)(tag >> 3);
        const int wt = (int)(tag & 7);
        const uint8_t* data = nullptr;
        size_t len = 0;
        switch (wt) {
            case 0: if (!varint(p, end, &v)) return false; break;
            case 1: if (end - p < 8) return false; p += 8; break;
            case 5: if (end - p < 4) return false; p += 4; break;
            case 2:
                if (!varint(p, end, &v) || v > (uint64_t)(end - p)) return false;
                data = p; len = (size_t)v; p += len;
                break;
            default: return false;   // groups (3, 4) and the reserved 6, 7
        }
        if (!fn(f, wt, v, data, len)) return false;
    }
    return true;
}

static bool message(const uint8_t* p, const uint8_t* end, Msg m) {
    return fields(p, end, [m](uint32_t f, int wt, uint64_t, const uint8_t* d, size_t n) {
        if (wt != 2) return true;
        const Sub s = sub(m, f);
        if (s.kind == Kind::Message) return message(d, d + n, s.msg);
        if (s.kind == Kind::Packed) {
            const uint8_t* q = d;
            uint64_t v;
            while (q < d + n) if (!varint(q, d + n, &v)) return false;
        }
        return true;
    });
}

// Upper bound on a section's decoded size; a real footer is a few megabytes.
constexpr uint64_t kMaxSection = uint64_t(1) << 30;

// The decoded bytes of a section compressed with ORC kind `kind` (1 zlib,
// 2 snappy, 4 lz4, 5 zstd): chunks of a 3-byte little-endian header
// (length << 1 | original) followed by that many bytes, stored as they are
// or compressed, each decoding to at most `block` bytes. "" on success.
static std::string decode(int kind, uint64_t block, const uint8_t* p, size_t n, std::string* out) {
    std::unique_ptr<arrow::util::Codec> codec;
    if (kind != 1) {
        const auto t = kind == 2 ? arrow::Compression::SNAPPY
                     : kind == 4 ? arrow::Compression::LZ4 : arrow::Compression::ZSTD;
        auto c = arrow::util::Codec::Create(t);
        if (!c.ok()) return "skip";
        codec = std::move(*c);
    }
    out->clear();
    size_t at = 0;
    for (int chunk = 0; at < n; ++chunk) {
        if (n - at < 3) return "chunk " + std::to_string(chunk) + " header is cut short";
        const uint32_t h = (uint32_t)p[at] | (uint32_t)p[at + 1] << 8 | (uint32_t)p[at + 2] << 16;
        at += 3;
        const size_t len = h >> 1;
        if (len > n - at) return "chunk " + std::to_string(chunk) + " runs past the section";
        if (len > block) return "chunk " + std::to_string(chunk) + " exceeds the compression block";
        const uint8_t* src = p + at;
        at += len;
        const size_t have = out->size();
        if (have + block > kMaxSection) return "over 1 GiB decoded";
        if (h & 1) { out->append((const char*)src, len); continue; }
        out->resize(have + block);
        uint8_t* dst = (uint8_t*)out->data() + have;
        size_t got = 0;
        if (kind == 1) {
            z_stream z{};
            if (inflateInit2(&z, -15) != Z_OK) return "zlib: cannot start";
            z.next_in = const_cast<Bytef*>(src);
            z.avail_in = (uInt)len;
            z.next_out = dst;
            z.avail_out = (uInt)block;
            const int r = inflate(&z, Z_FINISH);
            got = block - z.avail_out;
            const bool whole = r == Z_STREAM_END && z.avail_in == 0;
            inflateEnd(&z);
            if (!whole) return "chunk " + std::to_string(chunk) + " does not decompress (zlib)";
        } else if (kind == 5) {
            // Arrow's one-shot ZSTD decode wants the exact output size, which
            // an ORC chunk does not record: stream it, one whole frame.
            auto dec = codec->MakeDecompressor();
            if (!dec.ok()) return "skip";
            size_t used = 0;
            bool whole = false;
            for (;;) {
                auto r = (*dec)->Decompress((int64_t)(len - used), src + used,
                                            (int64_t)(block - got), dst + got);
                if (!r.ok()) break;
                used += (size_t)r->bytes_read;
                got += (size_t)r->bytes_written;
                if ((*dec)->IsFinished()) { whole = used == len; break; }
                if (r->bytes_read == 0 && r->bytes_written == 0) break;
            }
            if (!whole) return "chunk " + std::to_string(chunk) + " does not decompress (zstd)";
        } else {
            auto r = codec->Decompress((int64_t)len, src, (int64_t)block, dst);
            if (!r.ok()) return "chunk " + std::to_string(chunk) + " does not decompress";
            got = (size_t)*r;
        }
        out->resize(have + got);
    }
    return "";
}

// The decoded bytes [off, off + len) of `file` into *out: "" on success,
// "skip" when they cannot be decoded here (LZO), else what is wrong.
static std::string section_bytes(arrow::io::RandomAccessFile& file, int64_t size, uint64_t off,
                                 uint64_t len, int kind, uint64_t block, std::string* out) {
    if (off > (uint64_t)size || len > (uint64_t)size - off) return "lies outside the file";
    if (len > kMaxSection) return "is over 1 GiB";
    auto buf = file.ReadAt((int64_t)off, (int64_t)len);
    if (!buf.ok()) return "cannot be read: " + buf.status().ToString();
    if ((uint64_t)(*buf)->size() != len) return "is cut short";
    if (kind == 0) { *out = (*buf)->ToString(); return ""; }
    if (kind == 3) return "skip";
    return decode(kind, block, (*buf)->data(), (size_t)len, out);
}

// The section [off, off + len) of `file` as message `m`; "" when it passes or
// cannot be checked here (LZO), else what is wrong with it.
static std::string section(arrow::io::RandomAccessFile& file, int64_t size, uint64_t off,
                           uint64_t len, int kind, uint64_t block, Msg m) {
    std::string b;
    if (std::string e = section_bytes(file, size, off, len, kind, block, &b); !e.empty())
        return e == "skip" ? "" : e;
    const uint8_t* p = (const uint8_t*)b.data();
    return message(p, p + b.size(), m) ? "" : "is not a well-formed protobuf message";
}

// Where a stripe's footer lies and how the file is compressed, from the tail.
struct Tail {
    int      kind = 0;
    uint64_t block = 256 * 1024;
    struct Stripe { uint64_t start = 0, length = 0; bool ok = true; uint64_t first = 0; };
    std::vector<Stripe> stripes;                      // footer's place; `first`: the stripe's
    // The type tree in pre-order (a column id is an index into it), and what
    // the statistics say of each timestamp column.
    enum class Range : uint8_t { Unknown, Nanoseconds, Beyond };
    struct Type { uint64_t kind = 0; std::vector<uint32_t> subtypes; Range range = Range::Unknown; };
    std::vector<Type> types;
    bool all_us = false;                              // every timestamp in microseconds
};
static constexpr uint64_t kTimestamp = 9, kTimestampInstant = 18;

static int64_t unzigzag(uint64_t v) { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1); }

// Whether a timestamp column's values fit 64-bit nanoseconds (1677 to 2262),
// from its ColumnStatistics: the bounds in milliseconds, with two days to
// spare for time zones.
static Tail::Range timestamp_range(const uint8_t* p, size_t n) {
    bool empty = false, have_min = false, have_max = false;
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    fields(p, p + n, [&](uint32_t f, int wt, uint64_t v, const uint8_t* d, size_t dn) {
        if (f == 1 && wt == 0) empty = v == 0;                    // numberOfValues
        if (f != 9 || wt != 2) return true;                       // timestampStatistics
        fields(d, d + dn, [&](uint32_t sf, int swt, uint64_t sv, const uint8_t*, size_t) {
            if (swt != 0) return true;
            const int64_t ms = unzigzag(sv);
            if (sf == 1 || sf == 3) { have_min = true; lo = std::min(lo, ms); }
            if (sf == 2 || sf == 4) { have_max = true; hi = std::max(hi, ms); }
            return true;
        });
        return true;
    });
    if (empty) return Tail::Range::Nanoseconds;
    if (!have_min || !have_max) return Tail::Range::Unknown;
    constexpr int64_t kLimit = INT64_MAX / 1000000 - 2 * 86400000LL;
    return lo > -kLimit && hi < kLimit ? Tail::Range::Nanoseconds : Tail::Range::Beyond;
}

// The postscript and footer of `file` checked as liborc will parse them, and
// the stripe footers located. "" when they pass.
static std::string tail(arrow::io::RandomAccessFile& file, Tail* t) {
    auto size_or = file.GetSize();
    if (!size_or.ok()) return "";                     // ORC reports it
    const int64_t size = *size_or;
    if (size < 4) return "";
    auto last = file.ReadAt(size - 1, 1);
    if (!last.ok() || (*last)->size() != 1) return "";
    const uint64_t ps_len = (*last)->data()[0];
    if (ps_len < 3 || 1 + ps_len > (uint64_t)std::min<int64_t>(size, 16 * 1024)) return "";
    auto ps_buf = file.ReadAt(size - 1 - (int64_t)ps_len, (int64_t)ps_len);
    if (!ps_buf.ok() || (uint64_t)(*ps_buf)->size() != ps_len) return "";
    const uint8_t* ps = (*ps_buf)->data();
    if (!message(ps, ps + ps_len, kPostScript)) return "malformed postscript";
    uint64_t footer_len = 0;
    bool has_kind = false;
    fields(ps, ps + ps_len, [&](uint32_t f, int wt, uint64_t v, const uint8_t*, size_t) {
        if (wt != 0) return true;
        if (f == 1) footer_len = v;
        // An enum value outside CompressionKind stays unset, as in protobuf.
        if (f == 2 && v <= 6) { t->kind = (int)v; has_kind = true; }
        if (f == 3) t->block = v;
        return true;
    });
    if (!has_kind) return "";                         // ORC: "Unknown compression type"
    if (t->kind != 0 && (t->block == 0 || t->block >= (1u << 23)))
        return "invalid compression block size " + std::to_string(t->block);
    if (t->kind == 6) return "";                      // brotli: ORC refuses it before parsing
    const uint64_t tail_len = 1 + ps_len + footer_len;
    if (footer_len >= (uint64_t)size || tail_len >= (uint64_t)size) return "";  // ORC reports it
    std::string e = section(file, size, (uint64_t)size - tail_len, footer_len, t->kind, t->block, kFooter);
    if (!e.empty()) return "footer " + e;
    if (t->kind == 3) return "";
    // The stripes, for their footers' ranges (StripeInformation 1-4).
    auto buf = file.ReadAt(size - (int64_t)tail_len, (int64_t)footer_len);
    if (!buf.ok()) return "";
    std::string decoded;
    const uint8_t* p = (*buf)->data();
    size_t n = (size_t)(*buf)->size();
    if (t->kind != 0) {
        if (!decode(t->kind, t->block, p, n, &decoded).empty()) return "";
        p = (const uint8_t*)decoded.data();
        n = decoded.size();
    }
    // Arrow's adapter turns a DECIMAL type into decimal128(precision, scale),
    // whose constructor aborts (ARROW_CHECK) on a precision outside [1, 38];
    // 0 stands for 38 (Hive 0.11). Type: kind 1, precision 5 (uint32).
    std::string bad_type;
    int type_index = 0;
    std::vector<Tail::Range> ranges;                  // by column id
    fields(p, p + n, [&](uint32_t f, int wt, uint64_t, const uint8_t* d, size_t dn) {
        if (f == 4 && wt == 2) {
            uint64_t kind = 0;
            uint32_t precision = 0;
            Tail::Type type;
            fields(d, d + dn, [&](uint32_t tf, int twt, uint64_t tv, const uint8_t* td, size_t tn) {
                if (tf == 2 && twt == 2)                 // subtypes, packed or one by one
                    for (const uint8_t* q = td; q < td + tn && varint(q, td + tn, &tv);)
                        type.subtypes.push_back((uint32_t)tv);
                if (twt != 0) return true;
                if (tf == 2) type.subtypes.push_back((uint32_t)tv);
                if (tf == 1) kind = tv <= 20 ? tv : 0;   // outside Type.Kind: unset
                if (tf == 5) precision = (uint32_t)tv;
                return true;
            });
            if (kind == 14 && precision > 38 && bad_type.empty())
                bad_type = "type " + std::to_string(type_index) + " is a decimal of precision " +
                           std::to_string(precision) + " (at most 38)";
            ++type_index;
            type.kind = kind;
            t->types.push_back(std::move(type));
            return true;
        }
        if (f == 7 && wt == 2) { ranges.push_back(timestamp_range(d, dn)); return true; }
        if (f != 3 || wt != 2) return true;
        uint64_t v[5] = {0, 0, 0, 0, 0};
        fields(d, d + dn, [&](uint32_t sf, int swt, uint64_t sv, const uint8_t*, size_t) {
            if (swt == 0 && sf >= 1 && sf <= 4) v[sf] = sv;
            return true;
        });
        Tail::Stripe s;
        s.ok = !(v[1] > UINT64_MAX - v[2] || v[1] + v[2] > UINT64_MAX - v[3]);
        s.start = s.ok ? v[1] + v[2] + v[3] : 0;
        s.length = v[4];
        s.first = v[1];
        t->stripes.push_back(s);
        return true;
    });
    for (size_t i = 0; i < t->types.size() && i < ranges.size(); ++i) t->types[i].range = ranges[i];
    return bad_type.empty() ? "" : "footer " + bad_type;
}

// ── Timestamps beyond 1677-2262 ─────────────────────────────────────────────
//
// Arrow's adapter makes every ORC timestamp a 64-bit count of nanoseconds,
// which wraps outside those years: 9999-12-31 came back as 1816. ORC stores
// the seconds as a stream of their own; read here, they say how many times
// 2^64 ns a value wrapped.

// Reads integers of an ORC run-length stream, signed, version 1 or 2.
class RleReader {
    const uint8_t* p_;
    const uint8_t* end_;

    bool be(int bytes, uint64_t* v) {
        if (end_ - p_ < bytes) return false;
        *v = 0;
        while (bytes-- > 0) *v = *v << 8 | *p_++;
        return true;
    }
    static int width_of(int code) {
        static const uint8_t wide[] = {26, 28, 30, 32, 40, 48, 56, 64};
        return code < 24 ? code + 1 : wide[code - 24];
    }
    // The narrowest encodable width of at least n bits.
    static int fixed_width(int n) {
        for (int c = 0; c < 32; ++c) if (width_of(c) >= n) return width_of(c);
        return 0;
    }
    // n big-endian integers of `width` bits, padded to a whole byte.
    bool bits(int width, size_t n, std::vector<uint64_t>* out) {
        const uint64_t bytes = ((uint64_t)n * (uint64_t)width + 7) / 8;
        if ((uint64_t)(end_ - p_) < bytes) return false;
        out->assign(n, 0);
        size_t bit = 0;
        for (auto& v : *out)
            for (int left = width; left > 0;) {
                const int have = 8 - (int)(bit & 7), take = std::min(have, left);
                v = v << take | ((p_[bit >> 3] >> (have - take)) & ((1u << take) - 1));
                bit += (size_t)take;
                left -= take;
            }
        p_ += bytes;
        return true;
    }
    bool run_v1(std::vector<int64_t>* out) {
        const uint8_t h = *p_++;
        uint64_t v = 0;
        if (h < 128) {
            if (p_ == end_) return false;
            const int8_t delta = (int8_t)*p_++;
            if (!varint(p_, end_, &v)) return false;
            for (uint64_t x = (uint64_t)unzigzag(v), i = 0; i < (uint64_t)h + 3; ++i, x += (uint64_t)(int64_t)delta)
                out->push_back((int64_t)x);
            return true;
        }
        for (int i = 256 - h; i > 0; --i) {
            if (!varint(p_, end_, &v)) return false;
            out->push_back(unzigzag(v));
        }
        return true;
    }
    bool run_v2(std::vector<int64_t>* out) {
        const uint8_t h = *p_++;
        const int enc = h >> 6, code = (h >> 1) & 31;
        uint64_t v = 0;
        if (enc == 0) {                                           // short repeat
            if (!be(((h >> 3) & 7) + 1, &v)) return false;
            out->insert(out->end(), (size_t)(h & 7) + 3, unzigzag(v));
            return true;
        }
        if (p_ == end_) return false;
        const size_t n = ((size_t)(h & 1) << 8 | *p_++) + 1;
        std::vector<uint64_t> vals;
        if (enc == 1) {                                           // direct
            if (!bits(width_of(code), n, &vals)) return false;
            for (uint64_t x : vals) out->push_back(unzigzag(x));
            return true;
        }
        if (enc == 2) {                                           // patched base
            if (end_ - p_ < 2) return false;
            const int base_bytes = (p_[0] >> 5) + 1, patch_width = width_of(p_[0] & 31);
            const int gap_width = (p_[1] >> 5) + 1, width = width_of(code);
            const size_t patches = p_[1] & 31;
            p_ += 2;
            if (!be(base_bytes, &v)) return false;
            const uint64_t sign = uint64_t(1) << (base_bytes * 8 - 1);
            const uint64_t base = v & sign ? 0 - (v & (sign - 1)) : v;
            std::vector<uint64_t> patch;
            if (width + patch_width > 64 || gap_width + patch_width > 64 || !bits(width, n, &vals) ||
                !bits(fixed_width(gap_width + patch_width), patches, &patch))
                return false;
            const uint64_t mask = patch_width == 64 ? ~uint64_t(0) : (uint64_t(1) << patch_width) - 1;
            size_t at = 0;
            for (uint64_t x : patch) {
                at += (size_t)(patch_width == 64 ? 0 : x >> patch_width);
                if (!(x & mask)) continue;                        // a gap over 255
                if (at >= n || width == 64) return false;
                vals[at] |= (x & mask) << width;
            }
            for (uint64_t x : vals) out->push_back((int64_t)(base + x));
            return true;
        }
        uint64_t first = 0;                                       // delta
        if (!varint(p_, end_, &first) || !varint(p_, end_, &v)) return false;
        const int64_t step = unzigzag(v);
        uint64_t x = (uint64_t)unzigzag(first);
        out->push_back((int64_t)x);
        if (n < 2) return true;
        out->push_back((int64_t)(x += (uint64_t)step));
        if (code != 0 && !bits(width_of(code), n - 2, &vals)) return false;
        for (size_t i = 2; i < n; ++i) {
            if (code == 0) x += (uint64_t)step;
            else x = step < 0 ? x - vals[i - 2] : x + vals[i - 2];
            out->push_back((int64_t)x);
        }
        return true;
    }
public:
    explicit RleReader(const std::string& b) : p_((const uint8_t*)b.data()), end_(p_ + b.size()) {}
    // The stream's first n integers; false when it holds fewer.
    bool read(bool v2, size_t n, std::vector<int64_t>* out) {
        while (out->size() < n)
            if (p_ == end_ || !(v2 ? run_v2(out) : run_v1(out))) return false;
        out->resize(n);
        return true;
    }
};

// The n stored seconds of timestamp column `column` in stripe `s`, counted
// from 2015 in the writer's time zone. "" on success.
static std::string timestamp_seconds(arrow::io::RandomAccessFile& file, int64_t size, const Tail& t,
                                     const Tail::Stripe& s, uint32_t column, size_t n,
                                     std::vector<int64_t>* out) {
    std::string footer, data;
    if (auto e = section_bytes(file, size, s.start, s.length, t.kind, t.block, &footer); !e.empty()) return e;
    uint64_t at = s.first, off = 0, len = 0;
    bool found = false, v2 = true;
    uint32_t encoded = 0;
    const uint8_t* p = (const uint8_t*)footer.data();
    fields(p, p + footer.size(), [&](uint32_t f, int wt, uint64_t, const uint8_t* d, size_t dn) {
        if (wt != 2 || (f != 1 && f != 2)) return true;
        uint64_t v[4] = {0, 0, 0, 0};
        fields(d, d + dn, [&](uint32_t sf, int swt, uint64_t sv, const uint8_t*, size_t) {
            if (swt == 0 && sf < 4) v[sf] = sv;
            return true;
        });
        if (f == 2) {                                             // ColumnEncoding, by column
            if (encoded++ == column) v2 = v[1] == 2;              // DIRECT_V2
            return true;
        }
        if (v[1] == 1 && v[2] == column) { found = true; off = at; len = v[3]; }   // DATA
        at += v[3];
        return true;
    });
    if (!found) return n == 0 ? "" : "has no data stream";
    if (auto e = section_bytes(file, size, off, len, t.kind, t.block, &data); !e.empty()) return e;
    return RleReader(data).read(v2, n, out) ? "" : "is cut short";
}

// `type` with the timestamps of the columns under `id` that reach beyond the
// nanosecond range in microseconds.
static std::shared_ptr<arrow::DataType> wide_type(const Tail& t, uint32_t id, const std::shared_ptr<arrow::DataType>& type) {
    if (id >= t.types.size()) return type;
    const auto& o = t.types[id];
    if (o.kind == kTimestamp || o.kind == kTimestampInstant) {
        if (type->id() != arrow::Type::TIMESTAMP || (o.range != Tail::Range::Beyond && !t.all_us)) return type;
        return arrow::timestamp(arrow::TimeUnit::MICRO, static_cast<const arrow::TimestampType&>(*type).timezone());
    }
    auto child = [&](size_t k, const std::shared_ptr<arrow::Field>& f) {
        return k < o.subtypes.size() && o.subtypes[k] > id ? f->WithType(wide_type(t, o.subtypes[k], f->type())) : f;
    };
    switch (type->id()) {
        case arrow::Type::LIST: return arrow::list(child(0, type->field(0)));
        case arrow::Type::MAP: {
            const auto& m = static_cast<const arrow::MapType&>(*type);
            return std::make_shared<arrow::MapType>(child(0, m.key_field()), child(1, m.item_field()), m.keys_sorted());
        }
        case arrow::Type::STRUCT: {
            arrow::FieldVector fs;
            for (int k = 0; k < type->num_fields(); ++k) fs.push_back(child((size_t)k, type->field(k)));
            return arrow::struct_(std::move(fs));
        }
        default: return type;
    }
}

// `array`, column `id` of stripe `s` as the adapter read it, as wide_type()
// types it. A timestamp whose statistics are missing keeps its type and is
// checked: a value beyond the range is an error, not another year.
static arrow::Result<std::shared_ptr<arrow::ArrayData>> wide_data(arrow::io::RandomAccessFile& file, const Tail& t,
                                                                  const Tail::Stripe& s, uint32_t id,
                                                                  std::shared_ptr<arrow::ArrayData> data) {
    if (id >= t.types.size()) return data;
    const auto& o = t.types[id];
    if (data->type->id() == arrow::Type::TIMESTAMP) {
        if (!t.all_us && (o.range == Tail::Range::Nanoseconds || (o.range == Tail::Range::Unknown && t.kind == 3)))
            return data;
        const auto fail = [&](const std::string& why) {
            return arrow::Status::Invalid("ORC timestamp column ", id, " ", why);
        };
        auto a = std::static_pointer_cast<arrow::TimestampArray>(arrow::MakeArray(data));
        ARROW_ASSIGN_OR_RAISE(const int64_t size, file.GetSize());
        std::vector<int64_t> seconds;
        if (auto e = timestamp_seconds(file, size, t, s, id, (size_t)(a->length() - a->null_count()), &seconds);
            !e.empty())
            return fail(e);
        const bool beyond = o.range == Tail::Range::Beyond || t.all_us;
        const auto type = wide_type(t, id, data->type);
        arrow::TimestampBuilder b(type, arrow::default_memory_pool());
        ARROW_RETURN_NOT_OK(b.Reserve(a->length()));
        __extension__ typedef __int128 wide;
        const wide turn = (wide)1 << 64;
        size_t k = 0;
        for (int64_t r = 0; r < a->length(); ++r) {
            if (a->IsNull(r)) { b.UnsafeAppendNull(); continue; }
            // 2015-01-01, within a day for the time zone.
            const wide near = ((wide)seconds[k++] + 1420070400) * 1000000000;
            const wide got = a->Value(r);
            const wide d = near - got + turn / 2;
            const wide turns = d >= 0 ? d / turn : -((turn - 1 - d) / turn);
            const wide ns = got + turns * turn;
            const wide off = ns > near ? ns - near : near - ns;
            if (off > (wide)3 * 86400 * 1000000000) return fail("does not match its seconds");
            if (!beyond) {
                if (turns != 0) return fail("holds a time outside the years 1677 to 2262, and the file has no "
                                            "statistics that say so");
                b.UnsafeAppend(a->Value(r));
                continue;
            }
            const wide us = ns >= 0 ? ns / 1000 : -((999 - ns) / 1000);
            if (us > INT64_MAX || us < INT64_MIN) return fail("holds a time out of range");
            b.UnsafeAppend((int64_t)us);
        }
        std::shared_ptr<arrow::Array> out;
        ARROW_RETURN_NOT_OK(b.Finish(&out));
        return out->data();
    }
    // The children of a list, map or struct, whose types follow in order.
    const auto tid = data->type->id();
    if (tid != arrow::Type::LIST && tid != arrow::Type::STRUCT && tid != arrow::Type::MAP) return data;
    auto out = data->Copy();
    out->type = wide_type(t, id, data->type);
    arrow::ArrayData* parent = out.get();
    if (tid == arrow::Type::MAP) {                                // entries: struct<key, value>
        if (out->child_data.size() != 1) return data;
        out->child_data[0] = out->child_data[0]->Copy();
        parent = out->child_data[0].get();
        parent->type = out->type->field(0)->type();
    }
    for (size_t k = 0; k < parent->child_data.size() && k < o.subtypes.size(); ++k)
        if (o.subtypes[k] > id) {
            ARROW_ASSIGN_OR_RAISE(parent->child_data[k], wide_data(file, t, s, o.subtypes[k], parent->child_data[k]));
        }
    return out;
}

}  // namespace orc_check

class OrcSource : public TabularSource {
    std::string                                              path_;
    std::shared_ptr<arrow::Schema>                           schema_;
    std::unique_ptr<arrow::adapters::orc::ORCFileReader>     reader_;
    int64_t                                                  num_stripes_ = 0;
    int64_t                                                  num_rows_total_ = 0;
    arrow::Compression::type                                 compression_ =
        arrow::Compression::UNCOMPRESSED;
    int64_t                                                  file_size_ = 0;
    // Each stripe's first row and row count, from the file footer: stripes are
    // located without decoding, and read_chunk() decodes only the requested
    // columns of one stripe (nothing is cached; the callers cache chunks).
    std::vector<ChunkMeta>                                   stripes_;
    mutable arrow::Status                                    read_status_;  // sticky error
    // The file and its tail as orc_check read them: each stripe footer is
    // checked before ORC first parses it.
    std::shared_ptr<arrow::io::RandomAccessFile>             file_;
    orc_check::Tail                                          tail_;
    std::vector<char>                                        stripe_checked_;
    std::vector<uint32_t>                                    columns_;   // ORC column id of each field

    static std::string fmt_size(int64_t sz) {
        char buf[32];
        if      (sz < 1024)             std::snprintf(buf,sizeof(buf),"%lld B",(long long)sz);
        else if (sz < 1024*1024)        std::snprintf(buf,sizeof(buf),"%.1f KiB",sz/1024.0);
        else if (sz < 1024LL*1024*1024) std::snprintf(buf,sizeof(buf),"%.2f MiB",sz/(1024.0*1024));
        else                            std::snprintf(buf,sizeof(buf),"%.2f GiB",sz/(1024.0*1024*1024));
        return buf;
    }
    static const char* codec_name(arrow::Compression::type c) {
        switch (c) {
            case arrow::Compression::UNCOMPRESSED: return "uncompressed";
            case arrow::Compression::SNAPPY:       return "snappy";
            case arrow::Compression::GZIP:         return "gzip";
            case arrow::Compression::LZO:          return "lzo";
            case arrow::Compression::LZ4:          return "lz4";
            case arrow::Compression::LZ4_FRAME:    return "lz4_frame";
            case arrow::Compression::ZSTD:         return "zstd";
            default:                                return "?";
        }
    }

    // Stripe `i`'s footer, checked once before ORC parses it.
    arrow::Status check_stripe(int i) {
        if (i < 0 || (size_t)i >= tail_.stripes.size()) return arrow::Status::OK();
        if (stripe_checked_.size() < tail_.stripes.size()) stripe_checked_.resize(tail_.stripes.size(), 0);
        if (stripe_checked_[(size_t)i]) return arrow::Status::OK();
        const auto& s = tail_.stripes[(size_t)i];
        std::string e = "lies outside the file";
        if (s.ok) {
            auto size = file_->GetSize();
            if (!size.ok()) return size.status();
            e = orc_check::section(*file_, *size, s.start, s.length, tail_.kind, tail_.block,
                                   orc_check::kStripeFooter);
        }
        if (!e.empty()) return arrow::Status::Invalid("ORC stripe ", i, " footer ", e);
        stripe_checked_[(size_t)i] = 1;
        return arrow::Status::OK();
    }

public:
    static std::string open(const std::string& path, const Config& cfg,
                             std::unique_ptr<OrcSource>* out) {
        auto self = std::make_unique<OrcSource>();
        self->path_ = path;

        auto maybe_file = open_input_file(path);
        if (!maybe_file.ok())
            return "Cannot open '" + path + "': " + maybe_file.status().ToString();
        auto file = maybe_file.ValueOrDie();
        self->tail_.all_us = cfg.timestamps_us;
        if (std::string e = orc_check::tail(*file, &self->tail_); !e.empty())
            return "Not a valid ORC file: " + e;
        self->file_ = file;

        auto maybe_rdr = arrow::adapters::orc::ORCFileReader::Open(
            file, arrow::default_memory_pool());
        if (!maybe_rdr.ok())
            return "Not a valid ORC file: " + maybe_rdr.status().ToString();
        self->reader_ = std::move(*maybe_rdr);

        auto sch_or = self->reader_->ReadSchema();
        if (!sch_or.ok())
            return "ORC schema read failed: " + sch_or.status().ToString();
        self->schema_         = *sch_or;
        // Timestamps beyond what 64-bit nanoseconds hold: in microseconds.
        if (const auto& ty = self->tail_.types;
            !ty.empty() && ty[0].subtypes.size() == (size_t)self->schema_->num_fields()) {
            self->columns_ = ty[0].subtypes;
            arrow::FieldVector fs;
            for (int i = 0; i < self->schema_->num_fields(); ++i) {
                const auto& f = self->schema_->field(i);
                fs.push_back(f->WithType(orc_check::wide_type(self->tail_, self->columns_[(size_t)i], f->type())));
            }
            self->schema_ = arrow::schema(std::move(fs), self->schema_->metadata());
        }
        self->num_stripes_    = self->reader_->NumberOfStripes();
        self->num_rows_total_ = self->reader_->NumberOfRows();
        self->file_size_      = self->reader_->GetFileLength();
        auto cmp_or = self->reader_->GetCompression();
        if (cmp_or.ok()) self->compression_ = *cmp_or;

        for (int64_t i = 0; i < self->num_stripes_; ++i) {
            const auto si = self->reader_->GetStripeInformation(i);
            self->stripes_.push_back({si.first_row_id, si.num_rows});
        }
        *out = std::move(self);
        return "";
    }

    std::shared_ptr<arrow::Schema> schema() const override { return schema_; }
    int64_t total_rows() const override { return num_rows_total_; }
    // An empty file still has one (empty) chunk, so schema-only views work.
    int     num_chunks() const override {
        return num_stripes_ == 0 ? 1 : (int)num_stripes_;
    }
    ChunkMeta chunk_meta(int i) const override {
        if (i < 0 || i >= (int)stripes_.size()) return {0, 0};
        return stripes_[(size_t)i];
    }
    arrow::Status read_status() const override { return read_status_; }
    arrow::Status read_chunk(int i, const std::vector<int>& col_indices,
                              std::shared_ptr<arrow::Table>* out) override {
        if (num_stripes_ == 0 && i == 0) {          // empty file
            arrow::FieldVector fields;
            std::vector<std::shared_ptr<arrow::Array>> cols;
            for (int c : col_indices) {
                fields.push_back(schema_->field(c));
                ARROW_ASSIGN_OR_RAISE(auto a, arrow::MakeArrayOfNull(schema_->field(c)->type(), 0));
                cols.push_back(std::move(a));
            }
            *out = arrow::Table::Make(arrow::schema(fields), cols, 0);
            return arrow::Status::OK();
        }
        if (i < 0 || i >= (int)num_stripes_)
            return arrow::Status::IndexError("chunk ", i, " out of range");
        // ORC decodes the selected top-level fields, returned in schema
        // order; map each requested column (any order, repeats allowed) to
        // its place in that batch.
        std::vector<int> wanted(col_indices.begin(), col_indices.end());
        std::sort(wanted.begin(), wanted.end());
        wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
        if (arrow::Status st = check_stripe(i); !st.ok()) {
            if (read_status_.ok()) read_status_ = st;
            return st;
        }
        auto b = reader_->ReadStripe(i, wanted);
        if (!b.ok()) {
            // A failed stripe read must not become a short table with exit 0.
            if (read_status_.ok()) read_status_ = b.status();
            return b.status();
        }
        const auto& batch = *b;
        arrow::FieldVector fields;
        std::vector<std::shared_ptr<arrow::Array>> cols;
        for (int c : col_indices) {
            const int pos = (int)(std::lower_bound(wanted.begin(), wanted.end(), c) - wanted.begin());
            if (pos >= batch->num_columns())
                return arrow::Status::Invalid("ORC stripe ", i, " lacks column ", c);
            fields.push_back(schema_->field(c));
            auto data = batch->column_data(pos);
            if ((size_t)c < columns_.size() && (size_t)i < tail_.stripes.size()) {
                auto wide = orc_check::wide_data(*file_, tail_, tail_.stripes[(size_t)i], columns_[(size_t)c], data);
                if (!wide.ok()) {
                    if (read_status_.ok()) read_status_ = wide.status();
                    return wide.status();
                }
                data = *wide;
            }
            cols.push_back(arrow::MakeArray(data));
        }
        *out = arrow::Table::Make(arrow::schema(fields), cols, batch->num_rows());
        return arrow::Status::OK();
    }
    const std::string& path() const override { return path_; }
    bool random_access() const override { return true; }
    void add_details(FileDetails& d) const override {
        DetailItem orc{"ORC", "", {}};
        auto add = [](DetailItem& s, std::string k, std::string v) {
            s.children.push_back({std::move(k), std::move(v), {}});
        };
        add(orc, "File version", reader_->GetFileVersion().ToString());
        if (std::string sw = reader_->GetSoftwareVersion(); !sw.empty()) add(orc, "Software", sw);
        // The fix the writer includes, as ORC names it (WriterVersion).
        static const char* const kWriter[] = {"original", "HIVE-8732", "HIVE-4243", "HIVE-12055",
                                              "HIVE-13083", "ORC-101", "ORC-135", "ORC-517",
                                              "ORC-203", "ORC-14"};
        const int wv = (int)reader_->GetWriterVersion();
        add(orc, "Writer version", wv >= 0 && wv < (int)std::size(kWriter) ? kWriter[wv] : std::to_string(wv));
        add(orc, "Codec", codec_name(compression_));
        add(orc, "Compression block", detail_size(reader_->GetCompressionSize()));
        add(orc, "Stripes", digits_with_sep(std::to_string(num_stripes_)));
        add(orc, "Row index stride", digits_with_sep(std::to_string(reader_->GetRowIndexStride())));
        d.push_back(std::move(orc));
        if (auto kv = reader_->ReadMetadata(); kv.ok() && *kv && (*kv)->size() > 0) {
            DetailItem um{"User metadata", "", {}};
            for (int64_t i = 0; i < (*kv)->size(); ++i) add(um, (*kv)->key(i), (*kv)->value(i));
            d.push_back(std::move(um));
        }
    }
    std::string footer() const override {
        std::string s = "Format: ORC  |  Stripes: " +
            std::to_string(num_stripes_);
        s += "  |  Compressed: " + fmt_size(file_size_);
        s += "  |  Codec: " + std::string(codec_name(compression_));
        return s;
    }
};

std::string open_orc_source(const std::string& path, const Config& cfg, std::unique_ptr<TabularSource>* out) {
    std::unique_ptr<OrcSource> s;
    std::string e = OrcSource::open(path, cfg, &s);
    if (e.empty()) *out = std::move(s);
    return e;
}

bool orc_needs_microseconds(const std::string& path) {
    auto file = open_input_file(path);
    orc_check::Tail tail;
    if (!file.ok() || !orc_check::tail(**file, &tail).empty()) return false;
    return std::any_of(tail.types.begin(), tail.types.end(),
                       [](const auto& t) { return t.range == orc_check::Tail::Range::Beyond; });
}
#endif  // VV_HAVE_ORC
