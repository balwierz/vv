// RowStream: the rows a run shows, counts or writes.
//
// --select resolved, --filter parsed, and the matching rows handed out as
// tables of the selected columns, front to back. Every output and report
// reads its rows here, so they agree on the columns, on which rows a filter
// keeps, on what is read for them and on what happens to a chunk that cannot
// be read.
#pragma once
#include "internal.hpp"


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
    int     chunk() const { return chunk_; }   // the first one next() has not read

private:
    std::shared_ptr<arrow::Table> project(std::shared_ptr<arrow::Table> t) const;

    TabularSource*                 src_ = nullptr;
    std::vector<int>               cols_, read_set_;
    std::vector<int>               pos_;          // cols_ in read_set_; empty when they are equal
    std::shared_ptr<arrow::Schema> schema_;
    FilterExpr                     own_;
    const FilterExpr*              fx_ = nullptr;
    std::function<bool()>          go_on_;
    LateReadTally                  tally_;
    int64_t                        left_ = INT64_MAX, rows_ = 0;
    int                            chunk_ = 0;
    bool                           started_ = false;
};
