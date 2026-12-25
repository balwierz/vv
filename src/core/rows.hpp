// RowStream: the rows a run shows, counts or writes.
//
// --select resolved, --filter parsed, and the matching rows handed out as
// tables of the selected columns, front to back. Every output and report
// reads its rows here, so they agree on the columns, on which rows a filter
// keeps, on what is read for them and on what happens to a chunk that cannot
// be read.
#pragma once
#include "internal.hpp"

// 128 bits of a text (MurmurHash3_x64_128): two of a billion different rows
// share one with a probability of about 1e-21.
struct Hash128 {
    uint64_t a = 0, b = 0;
    bool operator==(const Hash128&) const = default;
};
Hash128 murmur3(std::string_view s);

// A cell as hash_rows() takes it: its exact text after its length, so that
// ("ab", "c") is not ("a", "bc"); a null has a length no text has.
void append_hash_cell(const arrow::Array& a, int64_t r, std::string* s);

// The hash of each row of `t`, over all of its columns: every cell's exact
// text after its length, a null apart from every text. Computed on Arrow's
// threads.
arrow::Status hash_rows(const arrow::Table& t, std::vector<Hash128>* out);

// Rows `idx` of `ca`, in that order, as one array.
arrow::Result<std::shared_ptr<arrow::Array>> gather_chunked(const arrow::ChunkedArray& ca,
                                                            const std::vector<int64_t>& idx);

// The hashes seen so far, by open addressing: 16 bytes each, up to 2/3 full.
class HashSet128 {
public:
    bool insert(const Hash128& h);       // false: it was there
    size_t size() const { return size_; }
private:
    std::vector<Hash128> slots_;         // {0, 0}: empty
    size_t               size_ = 0;
    bool                 zero_ = false;  // {0, 0} itself was inserted
};

class RowStream {
public:
    RowStream() = default;
    RowStream(const RowStream&) = delete;
    RowStream& operator=(const RowStream&) = delete;

    // cfg's --select (every column without one; `hidden`: also those the
    // views leave out, for an export) and --filter. "" or the message.
    std::string open(TabularSource& src, const Config& cfg, bool hidden);
    // Columns already resolved; `fx` null or empty for every row.
    void open(TabularSource& src, std::vector<int> cols, const FilterExpr* fx = nullptr);

    // Stop after `rows` rows; 0 or less for all.
    void limit(int64_t rows) { left_ = rows > 0 ? rows : INT64_MAX; }
    // Leave out rows whose selected columns equal those of an earlier row
    // (--distinct). open() turns it on for cfg.stream_distinct.
    void distinct() { seen_ = std::make_unique<HashSet128>(); }
    // Ask before each chunk; false ends the stream.
    void before_chunk(std::function<bool()> go_on) { go_on_ = std::move(go_on); }

    const std::vector<int>& columns() const { return cols_; }     // fields of the source
    const FilterExpr*       filter() const { return fx_; }        // null: none
    // The selected fields: the schema of an output.
    std::shared_ptr<arrow::Schema> schema() const { return schema_; }

    // The next rows (never an empty table), columns() in that order; null at
    // the end, when an export is cancelled and once stdout failed. A chunk
    // that cannot be read is left out and noted for run_read_status().
    std::shared_ptr<arrow::Table> next();
    // Everything next() still gives, as one table; an empty one for no rows.
    arrow::Result<std::shared_ptr<arrow::Table>> rest();
    // The rows of one chunk that match, null for none; outside next()'s order
    // and limit, for a source with random access.
    std::shared_ptr<arrow::Table> read(int chunk);
    // How many rows read(chunk) would give, from the filter's columns alone.
    int64_t count(int chunk);

    int64_t rows() const { return rows_; }     // given by next() so far
    int64_t read_rows() const { return read_; }     // before distinct() left any out
    int     chunk() const { return chunk_; }   // the first one next() has not read

private:
    std::shared_ptr<arrow::Table> project(std::shared_ptr<arrow::Table> t) const;
    std::shared_ptr<arrow::Table> new_rows(std::shared_ptr<arrow::Table> t);

    TabularSource*                 src_ = nullptr;
    std::vector<int>               cols_, read_set_;
    std::vector<int>               pos_;          // cols_ in read_set_; empty when they are equal
    std::shared_ptr<arrow::Schema> schema_;
    FilterExpr                     own_;
    const FilterExpr*              fx_ = nullptr;
    std::function<bool()>          go_on_;
    LateReadTally                  tally_;
    std::unique_ptr<HashSet128>    seen_;         // distinct()
    int64_t                        left_ = INT64_MAX, rows_ = 0, read_ = 0;
    int                            chunk_ = 0;
    bool                           started_ = false;
};
