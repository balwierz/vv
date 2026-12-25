// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// TSV / CSV, Markdown, Parquet / Arrow and JSON writers.

#include "internal.hpp"
#include "core/rows.hpp"

#include <arrow/util/byte_size.h>

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>

namespace {

// One output column of a table written row by row: the current row's chunk
// and offset in it, and the appender of the column's type.
// The fields of one chunk of a struct column, looked up once: a VCF of 2,504
// samples has as many struct columns, and StructArray::field() takes a shared
// reference, contended between threads, on every call.
struct StructField {
    std::shared_ptr<arrow::Array> arr;
    CellAppender app;
    std::string  text_key;           // "name: "
    std::string  json_key;           // "\"name\": "
};
using StructFields = std::vector<std::vector<StructField>>;      // by chunk

std::shared_ptr<const StructFields> struct_fields(const arrow::ChunkedArray& col) {
    if (col.type()->id() != arrow::Type::STRUCT) return nullptr;
    auto out = std::make_shared<StructFields>();
    for (const auto& ch : col.chunks()) {
        const auto& sa = static_cast<const arrow::StructArray&>(*ch);
        std::vector<StructField>& v = out->emplace_back();
        for (int f = 0; f < sa.num_fields(); ++f) {
            const std::string& name = col.type()->field(f)->name();
            auto arr = sa.field(f);                  // offset-adjusted
            StructField sf{arr, pick_appender(*arr->type()), name + ": ", ""};
            json_append_string(sf.json_key, name);
            sf.json_key += ": ";
            v.push_back(std::move(sf));
        }
    }
    return out;
}

struct ColCursor {
    const arrow::ChunkedArray* col = nullptr;
    CellAppender app = nullptr;
    const StructFields* fields = nullptr;            // of a struct column
    int chunk = 0;
    int64_t off = 0, len = 0;
    const arrow::Array* arr = nullptr;

    void settle() {
        const int n = col->num_chunks();
        while (chunk < n && off >= col->chunk(chunk)->length()) {
            off -= col->chunk(chunk)->length();
            ++chunk;
        }
        if (chunk < n) { arr = col->chunk(chunk).get(); len = arr->length(); }
        else           { arr = nullptr; len = INT64_MAX; }
    }
    void seek(int64_t row) { chunk = 0; off = row; settle(); }
    void next() { if (++off >= len) settle(); }
    // The text of the current cell, which is not null.
    void append(std::string& out) const {
        if (!fields) return app(*arr, off, out);
        out += '{';
        bool first = true;
        for (const StructField& f : (*fields)[(size_t)chunk]) {
            if (f.arr->IsNull(off)) continue;
            if (!first) out += ", ";
            first = false;
            out += f.text_key;
            f.app(*f.arr, off, out);
        }
        out += '}';
    }
};

// VV_FORMAT_CHECK=1: compare every exported field with cell_to_string and
// abort on a difference (a test of the appenders, not for normal use).
bool format_check() {
    static const bool on = [] {
        const char* e = std::getenv("VV_FORMAT_CHECK");
        return e && *e == '1';
    }();
    return on;
}

void check_field(const std::string& buf, size_t start, const arrow::Array& arr, int64_t row) {
    const std::string want = cell_to_string(arr, row);
    if (buf.compare(start, std::string::npos, want) == 0) return;
    std::fprintf(stderr, "VV_FORMAT_CHECK: %s cell %lld: \"%s\" != \"%s\"\n",
                 arr.type()->ToString().c_str(), (long long)row,
                 buf.substr(start).c_str(), want.c_str());
    std::abort();
}

// Threads to format the columns `cols` of `schema` on: `want`, or 1 when a
// column's text cannot be computed concurrently (see format_thread_safe).
int format_threads(const arrow::Schema& schema, const std::vector<int>& cols, int want) {
    if (want <= 1) return 1;
    for (int c : cols)
        if (!format_thread_safe(*schema.field(c)->type())) return 1;
    return want;
}

// Make a chunk's columns safe to format concurrently (see
// prepare_parallel_format).
void prepare_columns(const arrow::Table& t, const std::vector<int>& cols) {
    for (int c : cols)
        for (const auto& ch : t.column(c)->chunks()) prepare_parallel_format(*ch);
}

// Text produced on worker threads and written in the order it was submitted.
// submit() queues a job that appends its text to a buffer; the calling thread
// writes the finished buffers in order whenever it is in submit() or finish(),
// so reading the next chunk overlaps formatting the last. At most `window`
// jobs are queued or unwritten at a time, which bounds the memory held. With
// threads <= 1 a job runs inside submit(). The bytes written are the same
// either way.
class OrderedWriter {
public:
    using Job = std::function<void(std::string&)>;

    // hash: the text goes into it instead of `out` (null: the export sink's).
    OrderedWriter(FILE* out, int threads, Sha256* hash = nullptr)
        : out_(out), hash_(hash ? hash : t_export ? t_export->hash : nullptr),
          window_((size_t)std::max(1, threads) * 4), exact_(t_exact_floats) {
        for (int t = 0; t < threads && threads > 1; ++t)
            pool_.emplace_back([this] { work(); });
    }
    ~OrderedWriter() {                 // an early return: drop what is left
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = abandon_ = true;
        }
        cv_work_.notify_all();
        for (auto& t : pool_) t.join();
    }

    void submit(Job job) {
        if (pool_.empty()) {
            buf_.clear();
            job(buf_);
            emit(buf_);
            return;
        }
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            flush_done(lk);
            if (q_.size() < window_) break;
            cv_done_.wait(lk);
        }
        Slot slot;
        slot.job = std::move(job);
        q_.push_back(std::move(slot));
        ++tail_;
        cv_work_.notify_one();
    }

    void finish() {
        if (pool_.empty()) return;
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            flush_done(lk);
            if (q_.empty()) break;
            cv_done_.wait(lk);
        }
    }

private:
    struct Slot {
        Job job;
        std::string text;
        bool done = false;
    };

    void work() {
        std::optional<ExactFloats> ef;   // the guard is thread-local: hand it on
        if (exact_) ef.emplace();
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            cv_work_.wait(lk, [&] { return stop_ || next_ < tail_; });
            if (abandon_ || next_ >= tail_) return;
            Slot& s = q_[(size_t)(next_ - head_)];   // deque: stable while queued
            ++next_;
            const size_t hint = last_size_;
            lk.unlock();
            s.text.reserve(hint + hint / 8);   // one allocation, mostly
            s.job(s.text);
            s.job = nullptr;                          // release the chunk early
            lk.lock();
            last_size_ = s.text.size();
            s.done = true;
            cv_done_.notify_one();
        }
    }

    // Write the finished jobs at the head of the queue, in order.
    void flush_done(std::unique_lock<std::mutex>& lk) {
        while (!q_.empty() && q_.front().done) {
            std::string text = std::move(q_.front().text);
            q_.pop_front();
            ++head_;
            lk.unlock();
            emit(text);
            std::string().swap(text);          // free it outside the lock
            lk.lock();
        }
    }

    // Writes happen on the thread that made the writer (in submit / finish).
    void emit(const std::string& t) {
        if (hash_) hash_->update(t.data(), t.size());
        else file_write(t.data(), t.size(), out_);
    }

    FILE* out_;
    Sha256* hash_;
    size_t window_;
    bool exact_;
    std::vector<std::thread> pool_;
    std::mutex m_;
    std::condition_variable cv_work_, cv_done_;
    std::deque<Slot> q_;               // q_[0] is job number head_
    std::string buf_;                  // the single-thread buffer
    int64_t head_ = 0, next_ = 0, tail_ = 0;
    size_t last_size_ = 0;             // text of the last job, to reserve
    bool stop_ = false, abandon_ = false;
};

// Queue rows [0, n) of a table as jobs of about 256 Ki cells each:
// fmt(r0, r1, buf) appends the text of rows [r0, r1). Smaller jobs cost more
// on a wide table, where every job walks the metadata of every column (a
// 30,872-column matrix: 15.0 s at 64 Ki cells, 10.7 s at 256 Ki, 8 threads).
void submit_rows(OrderedWriter& w, int64_t n, int64_t cols,
                 const std::function<void(int64_t, int64_t, std::string&)>& fmt) {
    const int64_t range = std::max<int64_t>(1, (int64_t{1} << 18) / std::max<int64_t>(1, cols));
    for (int64_t r0 = 0; r0 < n; r0 += range) {
        const int64_t r1 = std::min(n, r0 + range);
        w.submit([fmt, r0, r1](std::string& buf) { fmt(r0, r1, buf); });
    }
}

// Queue rows [0, n_rows) of `table` as delimited text: the columns at
// `cols` (indices into the table), in that order, each field quoted as
// write_csv_field quotes it.
void submit_delimited(OrderedWriter& writer, const std::shared_ptr<arrow::Table>& table,
                      const std::vector<int>& cols, int64_t n_rows, char sep, int threads) {
    const int show_cols = (int)cols.size();
    const bool check = format_check();
    auto proto = std::make_shared<std::vector<ColCursor>>((size_t)show_cols);
    std::vector<std::shared_ptr<const StructFields>> structs;
    for (int ci = 0; ci < show_cols; ++ci) {
        (*proto)[ci].col = table->column(cols[ci]).get();
        (*proto)[ci].app = pick_appender(*(*proto)[ci].col->type());
        if (auto sf = struct_fields(*(*proto)[ci].col)) {
            (*proto)[ci].fields = sf.get();
            structs.push_back(std::move(sf));
        }
    }
    if (threads > 1) prepare_columns(*table, cols);
    const bool blank_quoted = show_cols == 1 && sep != '\t';
    auto fmt = [table, proto, structs = std::move(structs), show_cols, sep, check, blank_quoted](int64_t r0, int64_t r1,
                                                     std::string& buf) {
        thread_local std::vector<ColCursor> cur;   // no allocation per range
        cur.assign(proto->begin(), proto->end());
        for (auto& c : cur) c.seek(r0);
        for (int64_t r = r0; r < r1; ++r) {
            const size_t row = buf.size();
            for (int ci = 0; ci < show_cols; ++ci) {
                if (ci) buf += sep;
                ColCursor& c = cur[ci];
                if (!c.arr->IsNull(c.off)) {
                    const size_t start = buf.size();
                    c.append(buf);
                    if (check) check_field(buf, start, *c.arr, c.off);
                    finish_csv_field(buf, start, sep);
                }
                c.next();
            }
            // One column, no value: CSV readers skip a blank line.
            if (blank_quoted && buf.size() == row) buf += "\"\"";
            buf += '\n';
        }
    };
    submit_rows(writer, n_rows, show_cols, fmt);
}

}  // namespace

// ── Delimited output ──────────────────────────────────────────────────────────

// (write_csv_field is defined above)

// Returns "" on success, an error message otherwise — same contract as
// write_json / write_parquet, so a bad --select or --filter reaches main()'s
// report() and exits non-zero instead of printing to stderr and exiting 0.
std::string write_delimited(TabularSource& src, const Config& cfg) {
    ExactFloats exact;   // an export writes every digit a float has
    char sep = cfg.delimiter;
    FILE* out = out_stream();
    RowStream in;
    if (auto e = in.open(src, cfg, true); !e.empty()) return e;
    in.limit(cfg.head_rows);
    const int show_cols = (int)in.columns().size();
    std::vector<int> all((size_t)show_cols);
    std::iota(all.begin(), all.end(), 0);

    if (!cfg.no_header) {
        for (int ci = 0; ci < show_cols; ++ci) {
            if (ci) out_putc(sep);
            write_csv_field(in.schema()->field(ci)->name(), sep);
        }
        out_putc('\n');
    }

    const int threads = format_threads(*in.schema(), all, effective_threads(cfg));
    OrderedWriter writer(out, threads);
    while (auto table = in.next()) {
        submit_delimited(writer, table, all, table->num_rows(), sep, threads);
        export_count(table->num_rows());
    }
    if (export_canceled()) return kExportCanceled;
    writer.finish();
    return "";
}

// ── GitHub-flavored Markdown table output ────────────────────────────────────
//
// Stream the source as a pipe-delimited markdown table. Designed for pasting
// into GitHub / GitLab issues, READMEs, and other markdown-rendering surfaces.
// Pipes are backslash-escaped (they would break the table), embedded newlines
// become <br>. Honours --select, --filter, -n, --no-header.
//
// Characters Markdown would act on are escaped where it would: `*`, `` ` ``
// and `\` anywhere, `_` at the edge of a word (gene_id needs none), `<`
// before what could open a tag (<DEL>), `&` before an entity.
static void md_append_cell(std::string& out, std::string_view s) {
    const auto word = [](unsigned char c) { return std::isalnum(c) || c >= 0x80; };
    out += "| ";
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const unsigned char next = i + 1 < s.size() ? (unsigned char)s[i + 1] : ' ';
        switch (c) {
            case '*': case '`': case '\\': out += '\\'; out += c; break;
            case '_': {
                size_t a = i, b = i;                 // the run of underscores
                while (a > 0 && s[a - 1] == '_') --a;
                while (b + 1 < s.size() && s[b + 1] == '_') ++b;
                if (a == 0 || b + 1 == s.size() || !word((unsigned char)s[a - 1]) || !word((unsigned char)s[b + 1]))
                    out += '\\';
                out += c;
                break;
            }
            case '<':
                if (std::isalpha(next) || next == '/' || next == '!' || next == '?') out += '\\';
                out += c;
                break;
            case '&': {
                size_t e = i + 1;
                while (e < s.size() && (std::isalnum((unsigned char)s[e]) || s[e] == '#')) ++e;
                if (e > i + 1 && e < s.size() && s[e] == ';') out += '\\';
                out += c;
                break;
            }
            case '|':  out += "\\|"; break;
            case '\n': out += "<br>"; break;
            case '\r': /* drop */ break;
            default:   out += c;
        }
    }
    out += ' ';
}

// Returns "" on success, an error message otherwise (see write_delimited).
std::string write_markdown(TabularSource& src, const Config& cfg) {
    ExactFloats exact;   // an export writes every digit a float has
    RowStream in;
    if (auto e = in.open(src, cfg, true); !e.empty()) return e;
    in.limit(cfg.head_rows);
    const int show_cols = (int)in.columns().size();

    std::string buf;
    if (!cfg.no_header) {
        for (int ci = 0; ci < show_cols; ++ci) md_append_cell(buf, in.schema()->field(ci)->name());
        buf += "|\n";
        for (int ci = 0; ci < show_cols; ++ci) buf += "| --- ";
        buf += "|\n";
    }
    out_write(buf.data(), buf.size());

    std::vector<int> all((size_t)show_cols);
    std::iota(all.begin(), all.end(), 0);
    const int threads = format_threads(*in.schema(), all, effective_threads(cfg));
    OrderedWriter writer(out_stream(), threads);
    while (auto t = in.next()) {
        if (threads > 1) prepare_columns(*t, all);
        submit_rows(writer, t->num_rows(), show_cols, [t, show_cols](int64_t r0, int64_t r1, std::string& to) {
            std::vector<ColCursor> cur((size_t)show_cols);
            for (int ci = 0; ci < show_cols; ++ci) {
                cur[(size_t)ci].col = t->column(ci).get();
                cur[(size_t)ci].seek(r0);
            }
            for (int64_t r = r0; r < r1; ++r) {
                for (ColCursor& c : cur) {
                    const std::string val = cell_to_display_string(*c.arr, c.off);
                    md_append_cell(to, val == NULL_SYMBOL ? std::string_view() : std::string_view(val));
                    c.next();
                }
                to += "|\n";
            }
        });
    }
    writer.finish();
    return "";
}

// ── Parquet output ───────────────────────────────────────────────────────────

// Map a user-facing codec name to Arrow's enum. Returns false on error.
static bool resolve_compression(const std::string& name,
                                arrow::Compression::type* out) {
    if      (name == "zstd")    *out = arrow::Compression::ZSTD;
    else if (name == "snappy")  *out = arrow::Compression::SNAPPY;
    else if (name == "gzip")    *out = arrow::Compression::GZIP;
    else if (name == "lz4")     *out = arrow::Compression::LZ4;
    else if (name == "none" ||
             name == "uncompressed") *out = arrow::Compression::UNCOMPRESSED;
    else return false;
    return true;
}

// Build an mkstemps() template under $TMPDIR (falling back to the system's
// temporary directory). The `--parquet -` / `--arrow -` spools need a
// seekable file; hardcoding /tmp breaks containers whose /tmp is tiny or
// read-only.
// cfg.provenance as Arrow key-value metadata (Parquet stores it in its
// footer's key_value_metadata).
static std::shared_ptr<const arrow::KeyValueMetadata> provenance_metadata(const Config& cfg) {
    std::vector<std::string> keys, values;
    for (const auto& [k, v] : cfg.provenance) { keys.push_back(k); values.push_back(v); }
    return arrow::key_value_metadata(keys, values);
}

static std::string spool_template(const char* name) {
    return temp_dir() + "/" + name;
}

// The file a Parquet / Arrow writer writes into. A file target is written as
// "<target>.part" and renamed over the target only once the whole input was
// read, so a failed or interrupted conversion leaves no file that looks
// complete (and an existing target as it was). `-` is spooled to a temporary
// file (the footer needs seeks) and copied to stdout under the same rule. A
// target that exists and is not a regular file (/dev/stdout redirected to a
// file, a FIFO) is written in place. The temporary file is removed on every
// path out, and on SIGINT / SIGTERM / SIGHUP.
class OutputTarget {
public:
    // "" or the reason the file cannot be created.
    std::string open(const std::string& target, const char* spool_name, int suffix_len) {
        namespace fs = std::filesystem;
        target_ = target;
        to_stdout_ = target == "-";
        if (to_stdout_) {
            tmp_ = spool_template(spool_name);
            int fd = make_temp_file(&tmp_, suffix_len);
            if (fd < 0) {
                tmp_.clear();
                return std::string("Cannot create temp file for ") + spool_name + ": " +
                       std::strerror(errno);
            }
            ::close(fd);              // the writer opens the path by name
            spool_register(tmp_);
            path_ = tmp_;
            return "";
        }
        // A device, FIFO or /dev/stdout-style name is written in place; a
        // symlink to a file keeps its link (the file it names is replaced).
        std::error_code ec, sec;
        fs::path real = target;
        if (fs::is_symlink(fs::symlink_status(real, sec))) real = fs::canonical(real, ec);
        const auto st = fs::status(real, sec);
        const bool missing = st.type() == fs::file_type::not_found;   // a new file
        const std::string rs = real.generic_string();
        if (ec || (sec && !missing) || (!missing && !fs::is_regular_file(st)) ||
            target.rfind("/dev/", 0) == 0 || target.rfind("/proc/", 0) == 0 ||
            rs.rfind("/dev/", 0) == 0 || rs.rfind("/proc/", 0) == 0) {
            path_ = target;
            return "";
        }
        target_ = rs;
        tmp_ = rs + ".part";
        spool_register(tmp_);
        path_ = tmp_;
        return "";
    }
    const std::string& path() const { return path_; }
    // Move the finished file into place: copy the spool to stdout, or rename
    // the .part over the target. "" or the reason it failed.
    std::string commit() {
        if (tmp_.empty()) return "";
        if (to_stdout_) {
            FILE* in = std::fopen(tmp_.c_str(), "rb");
            if (!in) return std::string("cannot read back temp file: ") + std::strerror(errno);
            constexpr size_t BUF = 64 * 1024;
            std::vector<char> buf(BUF);
            std::fflush(stdout);
            while (size_t n = std::fread(buf.data(), 1, BUF, in)) {
                if (std::fwrite(buf.data(), 1, n, stdout) != n) {
                    std::fclose(in);
                    return std::string("write to stdout failed: ") + std::strerror(errno);
                }
            }
            std::fclose(in);
            std::fflush(stdout);
            abort();
            return "";
        }
        std::error_code ec;
        std::filesystem::rename(tmp_, target_, ec);   // replaces the target, also on Windows
        if (ec) return "cannot rename '" + tmp_ + "' to '" + target_ + "': " + ec.message();
        tmp_.clear();
        return "";
    }
    void abort() {
        if (!tmp_.empty()) ::unlink(tmp_.c_str());
        tmp_.clear();
    }
    ~OutputTarget() { abort(); }

private:
    std::string target_, tmp_, path_;
    bool to_stdout_ = false;
};

// A column as a Parquet file returns it: Parquet has no second-resolution
// times or timestamps and no date64, so the writer stores timestamp[s] /
// time32[s] in milliseconds and date64 as date32 (whole days, truncated). The
// --fingerprint vv.fingerprint records is the text of the values as stored.
static std::shared_ptr<arrow::Array> as_parquet_stores(const std::shared_ptr<arrow::Array>& a) {
    using namespace arrow;
    const auto& t = *a->type();
    auto finish = [](auto& b) { return b.Finish().ValueOr(nullptr); };
    if (t.id() == Type::TIMESTAMP && static_cast<const TimestampType&>(t).unit() == TimeUnit::SECOND) {
        const auto& arr = static_cast<const TimestampArray&>(*a);
        TimestampBuilder b(timestamp(TimeUnit::MILLI, static_cast<const TimestampType&>(t).timezone()),
                           default_memory_pool());
        if (!b.Reserve(arr.length()).ok()) return a;
        for (int64_t i = 0; i < arr.length(); ++i)
            arr.IsNull(i) ? b.UnsafeAppendNull() : b.UnsafeAppend((int64_t)((uint64_t)arr.Value(i) * 1000u));
        auto out = finish(b);
        return out ? out : a;
    }
    if (t.id() == Type::TIME32 && static_cast<const Time32Type&>(t).unit() == TimeUnit::SECOND) {
        const auto& arr = static_cast<const Time32Array&>(*a);
        Time32Builder b(time32(TimeUnit::MILLI), default_memory_pool());
        if (!b.Reserve(arr.length()).ok()) return a;
        for (int64_t i = 0; i < arr.length(); ++i)
            arr.IsNull(i) ? b.UnsafeAppendNull() : b.UnsafeAppend((int32_t)((uint32_t)arr.Value(i) * 1000u));
        auto out = finish(b);
        return out ? out : a;
    }
    if (t.id() == Type::DATE64) {
        const auto& arr = static_cast<const Date64Array&>(*a);
        Date32Builder b(default_memory_pool());
        if (!b.Reserve(arr.length()).ok()) return a;
        for (int64_t i = 0; i < arr.length(); ++i)
            arr.IsNull(i) ? b.UnsafeAppendNull() : b.UnsafeAppend((int32_t)(arr.Value(i) / 86400000));
        auto out = finish(b);
        return out ? out : a;
    }
    return a;
}

static bool parquet_changes_type(const arrow::DataType& t) {
    using namespace arrow;
    return (t.id() == Type::TIMESTAMP && static_cast<const TimestampType&>(t).unit() == TimeUnit::SECOND) ||
           (t.id() == Type::TIME32 && static_cast<const Time32Type&>(t).unit() == TimeUnit::SECOND) ||
           t.id() == Type::DATE64;
}

static std::shared_ptr<arrow::Table> as_parquet_stores(const std::shared_ptr<arrow::Table>& table) {
    bool any = false;
    for (const auto& f : table->schema()->fields()) any = any || parquet_changes_type(*f->type());
    if (!any) return table;
    std::vector<std::shared_ptr<arrow::ChunkedArray>> cols;
    arrow::FieldVector fields;
    for (int c = 0; c < table->num_columns(); ++c) {
        auto col = table->column(c);
        if (!parquet_changes_type(*col->type())) {
            cols.push_back(col);
            fields.push_back(table->schema()->field(c));
            continue;
        }
        arrow::ArrayVector chunks;
        for (const auto& ch : col->chunks()) chunks.push_back(as_parquet_stores(ch));
        auto type = chunks.empty() ? col->type() : chunks.front()->type();
        cols.push_back(std::make_shared<arrow::ChunkedArray>(chunks, type));
        fields.push_back(table->schema()->field(c)->WithType(type));
    }
    return arrow::Table::Make(arrow::schema(fields), cols, table->num_rows());
}

// After the writer closed its file: "" when the input was read whole and the
// export was not canceled, else the error to return (the file is not kept).
static std::string output_read_check(const TabularSource& src) {
    if (auto st = run_read_status(src); !st.ok()) return shorten_reader_error(st.ToString());
    if (export_canceled()) return kExportCanceled;
    return "";
}

// Stream the source's chunks into a Parquet file at cfg.parquet_out.
// Returns "" on success, an error message otherwise. Writes an
// "[N rows -> path]" summary to stderr on success.
std::string write_parquet(TabularSource& src, const Config& cfg) {
    arrow::Compression::type codec;
    if (!resolve_compression(cfg.compression, &codec))
        return "Unknown --compression '" + cfg.compression +
               "' (try: zstd, snappy, gzip, lz4, none)";

    RowStream in;
    if (auto e = in.open(src, cfg, true); !e.empty()) return e;
    in.limit(cfg.head_rows);
    auto out_schema = in.schema();
    if (!cfg.provenance.empty()) out_schema = out_schema->WithMetadata(provenance_metadata(cfg));

    // Parquet's footer-at-end needs seekable writes: `-` is spooled, a file
    // is written as <file>.part and renamed once complete (OutputTarget).
    const bool to_stdout = (cfg.parquet_out == "-");
    OutputTarget target;
    if (auto e = target.open(cfg.parquet_out, "vv-parquet-XXXXXX.parquet", 8); !e.empty()) return e;
    const std::string& out_path = target.path();

    auto sink_or = arrow::io::FileOutputStream::Open(out_path);
    if (!sink_or.ok())
        return "Cannot open '" + std::string(to_stdout ? out_path : cfg.parquet_out) + "' for write: " +
               sink_or.status().ToString();
    auto sink = sink_or.ValueOrDie();

    auto wprops = parquet::WriterProperties::Builder()
                      .compression(codec)
                      ->created_by("vv " + std::string(kVersion))
                      ->build();
    auto aprops = parquet::ArrowWriterProperties::Builder()
                      .store_schema()        // round-trip Arrow types
                      ->build();

    auto writer_or = open_parquet_writer(out_schema, sink, wprops, aprops);
    if (!writer_or.ok()) {
        (void)sink->Close();
        return "Parquet writer init failed: " + writer_or.status().ToString();
    }
    auto writer = std::move(writer_or).ValueOrDie();

    // --fingerprint: the SHA-256 of the text --tsv would write for the rows
    // written (header included), recorded as vv.fingerprint, so that
    // `vv --fingerprint FILE` on the result gives the same value.
    Sha256 fp_hash;
    std::optional<ExactFloats> fp_exact;
    std::optional<OrderedWriter> fp_writer;
    std::vector<int> fp_cols(in.columns().size());
    std::iota(fp_cols.begin(), fp_cols.end(), 0);
    const int fp_threads = format_threads(*out_schema, fp_cols, effective_threads(cfg));
    if (cfg.fingerprint) {
        fp_exact.emplace();
        std::string head;
        for (size_t k = 0; k < fp_cols.size(); ++k) {
            if (k) head += '\t';
            head += csv_field_text(out_schema->field((int)k)->name(), '\t');
        }
        head += '\n';
        fp_hash.update(head.data(), head.size());
        fp_writer.emplace(nullptr, fp_threads, &fp_hash);
    }

    // A source's chunks can be a few thousand rows; a row group of each makes
    // the file larger and slower to read. They are gathered up to kGroupRows
    // rows or kGroupBytes of memory; a larger chunk is a group of its own.
    constexpr int64_t kGroupRows = 1 << 20, kGroupBytes = 128 << 20;
    std::vector<std::shared_ptr<arrow::Table>> group;
    int64_t group_rows = 0, group_bytes = 0;
    const auto write_group = [&]() -> arrow::Status {
        if (group.empty()) return arrow::Status::OK();
        ARROW_ASSIGN_OR_RAISE(auto one, arrow::ConcatenateTables(group));
        group.clear();
        ARROW_RETURN_NOT_OK(writer->WriteTable(*one, one->num_rows()));
        group_rows = group_bytes = 0;
        return arrow::Status::OK();
    };
    const auto write_failed = [&](const arrow::Status& st) {
        (void)writer->Close();
        (void)sink->Close();
        return "WriteTable failed: " + st.ToString();
    };
    while (auto table = in.next()) {
        auto writable = parquet_writable(table);
        if (!writable.ok()) return write_failed(writable.status());
        const int64_t n = table->num_rows();
        const int64_t bytes = arrow::util::ReferencedBufferSize(**writable).ValueOr(kGroupBytes);
        if (group_rows + n > kGroupRows || group_bytes + bytes > kGroupBytes)
            if (auto st = write_group(); !st.ok()) return write_failed(st);
        group.push_back(*writable);
        group_rows += n;
        group_bytes += bytes;
        if (fp_writer)
            submit_delimited(*fp_writer, as_parquet_stores(table), fp_cols, table->num_rows(), '\t', fp_threads);
        export_count(table->num_rows());
    }
    if (export_canceled()) {
        (void)writer->Close();
        (void)sink->Close();
        return kExportCanceled;
    }
    if (auto st = write_group(); !st.ok()) return write_failed(st);
    const int64_t total = in.rows();
    if (fp_writer) {
        fp_writer->finish();
        fp_writer.reset();
        if (auto ks = writer->AddKeyValueMetadata(
                arrow::key_value_metadata({"vv.fingerprint"}, {"sha256:" + fp_hash.hex()}));
            !ks.ok()) {
            (void)writer->Close();
            (void)sink->Close();
            return "Parquet metadata failed: " + ks.ToString();
        }
    }

    auto cs = writer->Close();
    if (!cs.ok()) return "Parquet Close failed: " + cs.ToString();
    auto fc = sink->Close();
    if (!fc.ok()) return "File close failed: " + fc.ToString();
    if (auto e = output_read_check(src); !e.empty()) return e;
    if (auto e = target.commit(); !e.empty()) return e;

    if (to_stdout) {
        std::fprintf(stderr, "%s[%lld rows → stdout, %s]%s\n",
                     g_color.meta_key, (long long)total,
                     cfg.compression.c_str(), g_color.reset);
    } else if (!t_export) {
        std::fprintf(stderr, "%s[%lld rows → %s, %s]%s\n",
                     g_color.meta_key, (long long)total,
                     cfg.parquet_out.c_str(), cfg.compression.c_str(),
                     g_color.reset);
    }
    return "";
}

// Stream the source's chunks into an Arrow IPC file (a.k.a. Feather v2) at
// cfg.arrow_out. Same shape as write_parquet — column projection + --filter, an
// "[N rows → path]" stderr summary, and a temp-file spool for `-` (stdout).
std::string write_arrow(TabularSource& src, const Config& cfg) {
    // IPC body compression is limited to zstd / lz4 / none (no snappy/gzip).
    std::shared_ptr<arrow::util::Codec> ipc_codec;
    const std::string& comp = cfg.compression;
    if (comp.empty() || comp == "none" || comp == "uncompressed") {
        // uncompressed
    } else if (comp == "zstd") {
        ipc_codec = *arrow::util::Codec::Create(arrow::Compression::ZSTD);
    } else if (comp == "lz4") {
        ipc_codec = *arrow::util::Codec::Create(arrow::Compression::LZ4_FRAME);
    } else {
        return "Arrow/Feather output supports --compression zstd, lz4, or none "
               "(not '" + comp + "')";
    }

    RowStream in;
    if (auto e = in.open(src, cfg, true); !e.empty()) return e;
    in.limit(cfg.head_rows);
    auto out_schema = in.schema();
    if (!cfg.provenance.empty()) out_schema = out_schema->WithMetadata(provenance_metadata(cfg));

    // `-` is spooled, a file is written as <file>.part and renamed once
    // complete (OutputTarget), as for --parquet.
    const bool to_stdout = (cfg.arrow_out == "-");
    OutputTarget target;
    if (auto e = target.open(cfg.arrow_out, "vv-arrow-XXXXXX.arrow", 6); !e.empty()) return e;
    const std::string& out_path = target.path();

    auto sink_or = arrow::io::FileOutputStream::Open(out_path);
    if (!sink_or.ok())
        return "Cannot open '" + std::string(to_stdout ? out_path : cfg.arrow_out) + "' for write: " +
               sink_or.status().ToString();
    auto sink = sink_or.ValueOrDie();

    auto wopts = arrow::ipc::IpcWriteOptions::Defaults();
    if (ipc_codec) wopts.codec = ipc_codec;
    auto writer_or = arrow::ipc::MakeFileWriter(sink, out_schema, wopts);
    if (!writer_or.ok()) {
        (void)sink->Close();
        return "Arrow IPC writer init failed: " + writer_or.status().ToString();
    }
    auto writer = std::move(writer_or).ValueOrDie();

    while (auto table = in.next()) {
        const auto st = writer->WriteTable(*table);
        if (!st.ok()) {
            (void)writer->Close();
            (void)sink->Close();
            return "WriteTable failed: " + st.ToString();
        }
        export_count(table->num_rows());
    }
    if (export_canceled()) {
        (void)writer->Close();
        (void)sink->Close();
        return kExportCanceled;
    }
    const int64_t total = in.rows();

    auto cs = writer->Close();
    if (!cs.ok()) return "Arrow Close failed: " + cs.ToString();
    auto fc = sink->Close();
    if (!fc.ok()) return "File close failed: " + fc.ToString();
    if (auto e = output_read_check(src); !e.empty()) return e;
    if (auto e = target.commit(); !e.empty()) return e;

    const char* clabel = ipc_codec ? comp.c_str() : "none";
    if (to_stdout) {
        std::fprintf(stderr, "%s[%lld rows → stdout, %s]%s\n",
                     g_color.meta_key, (long long)total, clabel, g_color.reset);
    } else if (!t_export) {
        std::fprintf(stderr, "%s[%lld rows → %s, %s]%s\n",
                     g_color.meta_key, (long long)total,
                     cfg.arrow_out.c_str(), clabel, g_color.reset);
    }
    return "";
}

// ── JSON / JSON-Lines output ─────────────────────────────────────────────────

// Quote a string as a JSON string literal.
void json_emit_string(const std::string& v) {
    std::string buf;
    json_append_string(buf, v);
    file_write(buf.data(), buf.size(), out_stream());
}

// One Arrow cell as a JSON value, appended. Numbers go bare, strings are
// quoted, booleans as true/false, nulls as null; lists, structs and maps
// as JSON arrays / objects (see below).
static void json_append_cell(std::string& out, const arrow::Array& arr, int64_t row) {
    if (arr.IsNull(row)) { out += "null"; return; }
    if (arr.type_id() == arrow::Type::EXTENSION &&
        static_cast<const arrow::ExtensionType&>(*arr.type()).extension_name() == "arrow.bool8") {
        out += cell_to_string(arr, row) == "true" ? "true" : "false";
        return;
    }
    switch (arr.type_id()) {
        case arrow::Type::BOOL:
            out += static_cast<const arrow::BooleanArray&>(arr).Value(row) ? "true" : "false";
            return;
        case arrow::Type::HALF_FLOAT: case arrow::Type::FLOAT: case arrow::Type::DOUBLE: {
            // JSON has no NaN / Infinity literal: write null, as JSON.stringify
            // and pandas' to_json do, rather than an unparseable `nan`.
            double v = 0;
            array_value_as_double(arr, row, &v);
            if (!std::isfinite(v)) { out += "null"; return; }
            pick_appender(*arr.type())(arr, row, out);
            return;
        }
        case arrow::Type::INT8: case arrow::Type::INT16: case arrow::Type::INT32:
        case arrow::Type::INT64: case arrow::Type::UINT8: case arrow::Type::UINT16:
        case arrow::Type::UINT32: case arrow::Type::UINT64:
            // The decimal text cell_to_string gives is valid JSON for these.
            pick_appender(*arr.type())(arr, row, out);
            return;
        case arrow::Type::STRING:
            json_append_string(out, static_cast<const arrow::StringArray&>(arr).GetView(row));
            return;
        case arrow::Type::LARGE_STRING:
            json_append_string(out, static_cast<const arrow::LargeStringArray&>(arr).GetView(row));
            return;
        // Nested values as JSON, recursively (each element typed like a
        // top-level cell): a list as an array, a struct as an object, a map as
        // an object whose keys are the keys' text.
        case arrow::Type::LIST: case arrow::Type::LARGE_LIST: {
            int64_t off, len;
            const arrow::Array* values;
            if (arr.type_id() == arrow::Type::LIST) {
                auto& la = static_cast<const arrow::ListArray&>(arr);
                off = la.value_offset(row); len = la.value_length(row); values = la.values().get();
            } else {
                auto& la = static_cast<const arrow::LargeListArray&>(arr);
                off = la.value_offset(row); len = la.value_length(row); values = la.values().get();
            }
            out += '[';
            for (int64_t i = 0; i < len; ++i) {
                if (i) out += ", ";
                json_append_cell(out, *values, off + i);
            }
            out += ']';
            return;
        }
        case arrow::Type::FIXED_SIZE_LIST: {
            auto& la = static_cast<const arrow::FixedSizeListArray&>(arr);
            const int32_t n = la.list_type()->list_size();
            const int64_t off = la.value_offset(row);
            out += '[';
            for (int32_t i = 0; i < n; ++i) {
                if (i) out += ", ";
                json_append_cell(out, *la.values(), off + i);
            }
            out += ']';
            return;
        }
        case arrow::Type::STRUCT: {
            auto& sa = static_cast<const arrow::StructArray&>(arr);
            const auto& st = static_cast<const arrow::StructType&>(*arr.type());
            out += '{';
            for (int f = 0; f < st.num_fields(); ++f) {
                if (f) out += ", ";
                json_append_string(out, st.field(f)->name());
                out += ": ";
                json_append_cell(out, *sa.field(f), row);   // field() is offset-adjusted
            }
            out += '}';
            return;
        }
        case arrow::Type::MAP: {
            auto& ma = static_cast<const arrow::MapArray&>(arr);
            const int64_t off = ma.value_offset(row), len = ma.value_length(row);
            out += '{';
            for (int64_t i = 0; i < len; ++i) {
                if (i) out += ", ";
                json_append_string(out, cell_to_string(*ma.keys(), off + i));
                out += ": ";
                json_append_cell(out, *ma.items(), off + i);
            }
            out += '}';
            return;
        }
        case arrow::Type::DICTIONARY: {
            // The decoded value, typed (a dictionary of ints stays a number).
            auto& da = static_cast<const arrow::DictionaryArray&>(arr);
            const int64_t k = da.GetValueIndex(row);
            if (k < 0 || k >= da.dictionary()->length()) { out += "null"; return; }
            json_append_cell(out, *da.dictionary(), k);
            return;
        }
        case arrow::Type::NA:
            out += "null";
            return;
        default: {
            // Other types (dates, decimals, binary, …): their text form.
            thread_local std::string text;
            text.clear();
            append_cell(arr, row, text);
            json_append_string(out, text);
            return;
        }
    }
}

std::string write_json(TabularSource& src, const Config& cfg) {
    ExactFloats exact;   // an export writes every digit a float has
    RowStream in;
    if (auto e = in.open(src, cfg, true); !e.empty()) return e;
    in.limit(cfg.head_rows);
    const size_t n_cols = in.columns().size();
    if (n_cols == 0) return "";
    std::vector<int> all(n_cols);
    std::iota(all.begin(), all.end(), 0);

    // Each column's key written once: `"name": ` (after ", " but for the first).
    std::vector<std::string> keys(n_cols);
    for (size_t k = 0; k < n_cols; ++k) {
        if (k) keys[k] = ", ";
        json_append_string(keys[k], in.schema()->field((int)k)->name());
        keys[k] += ": ";
    }

    FILE* out = out_stream();
    const char* row_sep = cfg.json_array ? ",\n" : "\n";
    const int threads = format_threads(*in.schema(), all, effective_threads(cfg));
    OrderedWriter writer(out, threads);
    auto shared_keys = std::make_shared<const std::vector<std::string>>(std::move(keys));
    if (cfg.json_array) std::fputc('[', out);

    while (auto chunk = in.next()) {
        const int64_t take = chunk->num_rows();
        const int64_t first = in.rows() - take;
        auto proto = std::make_shared<std::vector<ColCursor>>(n_cols);
        std::vector<std::shared_ptr<const StructFields>> structs;
        for (size_t k = 0; k < n_cols; ++k) {
            (*proto)[k].col = chunk->column((int)k).get();
            if (auto sf = struct_fields(*(*proto)[k].col)) {
                (*proto)[k].fields = sf.get();
                structs.push_back(std::move(sf));
            }
        }
        if (threads > 1) prepare_columns(*chunk, all);
        auto fmt = [chunk, proto, structs = std::move(structs), shared_keys, first, row_sep](int64_t r0, int64_t r1,
                                                               std::string& buf) {
            thread_local std::vector<ColCursor> cur;   // no allocation per range
            cur.assign(proto->begin(), proto->end());
            for (auto& cc : cur) cc.seek(r0);
            const std::vector<std::string>& keys = *shared_keys;
            for (int64_t r = r0; r < r1; ++r) {
                if (first + r > 0) buf += row_sep;
                buf += '{';
                for (size_t k = 0; k < cur.size(); ++k) {
                    buf += keys[k];
                    const ColCursor& c = cur[k];
                    if (c.fields && !c.arr->IsNull(c.off)) {
                        buf += '{';
                        const char* sep = "";
                        for (const StructField& f : (*c.fields)[(size_t)c.chunk]) {
                            buf += sep;
                            buf += f.json_key;
                            json_append_cell(buf, *f.arr, c.off);
                            sep = ", ";
                        }
                        buf += '}';
                    } else {
                        json_append_cell(buf, *c.arr, c.off);
                    }
                    cur[k].next();
                }
                buf += '}';
            }
        };
        submit_rows(writer, take, (int64_t)n_cols, fmt);
        export_count(take);
    }
    if (export_canceled()) return kExportCanceled;
    writer.finish();
    if (cfg.json_array) std::fputs("]\n", out);
    else if (in.rows() > 0) std::fputc('\n', out);
    return "";
}
