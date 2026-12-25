// ArrowTableModel — a QAbstractTableModel backed by a vv TabularSource.
//
// Wraps any libvvcore source (Parquet, Arrow, CSV, BAM, HDF5, NPZ, …) for
// display in a QTableView. Rows/columns map onto the source; cell text is
// decoded lazily, chunk by chunk, with a small LRU cache mirroring the TUI.
//
// View state is a single display→source permutation (order_) combining the
// live filter (vvcore::filter_rows) and the typed sort (vvcore::stable_sort_order,
// hand-rolled — arrow::compute's kernels aren't registered in this linkage) —
// filter first, then sort within the kept rows, just like the TUI's
// rebuild_display_order. Search is overlaid as a cell highlight
// (Qt::BackgroundRole) plus a findNext() cursor.
#pragma once

#include <QAbstractTableModel>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "sourceowner.h"
#include "vv/vvcore.hpp"

class ArrowTableModel : public QAbstractTableModel {
    Q_OBJECT
public:
    // `owner` runs every call into `src`; the tabs of one file share one
    // (their sources share handles). Without one the model makes its own.
    // `async`: the model reads its schema on the owner thread (until then it
    // has no rows or columns and isReady() is false) and loads the chunks the
    // view asks for there, showing "…" until they arrive. Otherwise every
    // read waits for the owner (the self-test's synchronous model).
    explicit ArrowTableModel(std::unique_ptr<TabularSource> src,
                             QObject* parent = nullptr,
                             std::shared_ptr<SourceOwner> owner = {},
                             bool async = false);
    ~ArrowTableModel() override;

    // Cell value without display formatting (no digit grouping), for the
    // clipboard — pasting "1000000" is more useful than "1_000_000".
    // RawTextRole: the cell without digit grouping. NumericRole: the cell as
    // a double for a column summableDigits() accepts; invalid otherwise.
    enum { RawTextRole = Qt::UserRole + 1, NumericRole = Qt::UserRole + 2 };
    // A long cell is formatted only as far as a view can show it: its
    // DisplayRole text is cut at kDisplayBytes, its ToolTipRole text at
    // kToolTipBytes (a list keeps its leading elements and ends ", …)", text
    // ends "…"). Copy (RawTextRole), filters, find and exports use the whole
    // value; a tab that shows its cells in full is not cut.
    static constexpr size_t kDisplayBytes = 512;
    static constexpr size_t kToolTipBytes = 4096;
    // The cell's display text cut at about maxBytes; *cut: something was
    // left out. Empty for a cell not read yet.
    QString cellTextUpTo(int viewRow, int dispCol, size_t maxBytes, bool* cut = nullptr) const;
    // A column drawn by a delegate that needs the whole text (bases /
    // qualities: SequenceDelegate draws as many as the column is wide).
    void setFullTextColumn(int dispCol);
    // Significant digits a sum over this display column is shown with: 19
    // for integers (exact), 7 for float32 / float16, 15 for other numbers;
    // 0 when its cells are not summed (text, dates, times, nested types).
    int summableDigits(int displayCol) const;

    int      rowCount(const QModelIndex& parent = {}) const override;
    // Qt's views count rows, and the header's pixel length, in int: a view
    // whose rows are h pixels high can show INT_MAX / h rows (93 M at 23 px);
    // beyond that QHeaderView's geometry overflows and it repaints without
    // end. A larger table shows its first maxViewRows() rows, and footer()
    // says so. Set before a view is attached.
    static constexpr int64_t kMaxViewRows = 2'000'000'000LL;
    void     setMaxViewRows(int64_t n);
    // The cells' text is formatted again (the digit group separator changed).
    void     refreshText();
    int64_t  maxViewRows() const { return maxViewRows_; }
    int      columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    // Horizontal header: DisplayRole the column name, TypeRole its type
    // (the second line TypedHeaderView draws), ToolTipRole both.
    static constexpr int TypeRole = Qt::UserRole + 1;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;

    // A forward-only stream cannot read a batch again once it has let it
    // go, so the model keeps every batch it has read (set_retain_all) and
    // stops reading on at the load budget: the bytes those batches hold
    // (TabularSource::chunk_bytes). loadMore() raises the budget by its
    // first value and reads on. Sources that read chunks on demand are not
    // limited.
    static constexpr int64_t kDefaultLoadBudget = 1LL << 30;
    void    setLoadBudget(int64_t bytes);
    int64_t loadBudget() const { return loadBudget_; }
    int64_t loadedBytes() const { return meta_.loadedBytes; }
    // The view shows the file's first rows only: more are there, unread.
    bool    budgetReached() const {
        return identity_ && !fully_loaded_ && !loading_ && meta_.loadedBytes >= loadBudget_;
    }
    void    loadMore();
    bool    isFetching() const { return fetching_; }
    // Self-test: run `fn` on the source's owner thread, queued as a job is
    // (a test holds the thread there to order a job and a cancel).
    void    postToOwnerForTest(std::function<void()> fn) { owner_->post(std::move(fn)); }

    // What a pass over every row (a sort, filter or find) reads, and whether
    // that is over the limits: more rows than `rowLimit`, or, while a
    // stream's row count is unknown, a file `path` of more than `byteLimit`
    // bytes or a remote one. On a stream the rows such a pass reads stay in
    // memory until the tab closes.
    static constexpr int64_t kDefaultPassRows  = 10'000'000;
    static constexpr int64_t kDefaultPassBytes = 1LL << 30;
    struct FullPassCost {
        int64_t rows = -1;          // -1: not known yet
        qint64  fileBytes = -1;     // -1: not a local file
        bool    remote = false;
        bool    over = false;
    };
    FullPassCost fullPassCost(const QString& path, int64_t rowLimit, int64_t byteLimit) const;

    // A sort key: a display column and its order. The first key decides,
    // each next one orders the ties of the ones before.
    struct SortKey { int col; Qt::SortOrder order; };
    // Header role: "▲1" / "▼2" for a column that is a key of a sort by
    // several columns; empty otherwise.
    static constexpr int SortMarkRole = Qt::UserRole + 3;

    // Sort by a display column (typed). displayCol < 0 clears the sort.
    // *Sync* variant: computes inline (used by the headless self-test).
    void    sortByDisplayColumn(int displayCol, Qt::SortOrder order);
    int     sortColumn() const { return sortKeys_.empty() ? -1 : sortKeys_.front().col; }
    const std::vector<SortKey>& sortKeys() const { return sortKeys_; }

    // Live filter using vv's --filter DSL (already parsed). clearFilter()
    // restores the unfiltered view. *Sync* variants compute inline.
    void    setFilter(const FilterExpr& expr);
    void    clearFilter();
    bool    hasFilter() const { return hasFilter_; }

    // Async variants: filter_rows / sort_rows_by_column run on the source's
    // owner thread while the model is "blanked" (rowCount()==0, data()=={});
    // the result is installed on completion. A job started while another runs
    // cancels it and queues behind it, so one source never has two readers.
    // Emit recomputeStarted/Finished/Canceled for a progress indicator. The
    // GUI uses these; cancelRecompute() aborts.
    // `text`: the expression as written (filterText()). A canceled job
    // leaves the filter and sort keys the rows shown were computed with.
    void    setFilterAsync(const FilterExpr& expr, const QString& text = {});
    QString filterText() const { return hasFilter_ ? filterText_ : QString(); }
    void    clearFilterAsync();
    void    sortAsyncByDisplayColumn(int displayCol, Qt::SortOrder order);
    void    sortAsyncByKeys(std::vector<SortKey> keys);   // empty clears
    void    cancelRecompute();
    bool    isComputing() const { return computing_; }
    bool    isReordering() const { return computing_ && pendingJob_ == Job::Order; }   // a filter / sort

    // Async find: scans the whole view off the UI thread (same blank-while-
    // computing discipline as the filter/sort path) and builds a sorted list of
    // match positions. String columns are vectorized with Arrow
    // match_substring as a *candidate* prefilter for literal needles; the Qt
    // regex on the displayed cell text is always the source of truth. Emits
    // findReady(matches) on completion; cancelRecompute() aborts. Once a scan
    // for a pattern is done, findNext() navigates it in O(log matches) without
    // touching the source. The sync findNext (self-test) triggers a synchronous
    // scan first if the results are stale (see findResultsValid).
    void    findAsync(const QRegularExpression& re);
    // The display columns Find looks in: not the hidden ones.
    void    setFindHidden(std::vector<int> hidden);
    bool    findResultsValid(const QRegularExpression& re) const;
    qint64  findMatchCount() const { return (qint64)findPos_.size(); }

    // The schema has arrived (always true for a synchronous model).
    bool    isReady() const { return !loading_; }
    // Chunks (or a chunk's columns) requested for the view and not yet delivered.
    bool    hasPendingReads() const {
        return !wantRows_.empty() || !inflight_.empty() || !wantMerge_.empty() || !inflightMerge_.empty();
    }
    // Batches of rows sent to the owner thread so far (the self-test's
    // measure of a view that keeps re-reading).
    int64_t readBatches() const { return readBatches_; }
    // The view's leading rows that are in the chunk cache (of a sorted or
    // filtered view, 2,000 at most): what column autosizing may sample
    // without asking for more.
    int64_t loadedPrefixRows() const;
    // A tab of more than kColumnWindowMin display columns reads only the
    // columns near the view (setColumnWindow), not every column of each
    // chunk: a 62,710-gene matrix built and freed 62,710 Arrow arrays per
    // 128-row block, and paging 6,000 rows took over 30 s. Narrower tabs
    // read every column, as before.
    static constexpr int kColumnWindowMin = 256;
    bool columnWindowed() const { return windowed_; }
    // The display columns on screen plus a margin (and any frozen ones):
    // what a chunk read fetches. Ignored unless columnWindowed(); the first
    // 64 columns until the view sets it.
    void setColumnWindow(std::vector<int> displayCols);
    const std::vector<int>& columnWindow() const { return window_; }
    // The most columns any cached chunk holds (the self-test's bound).
    int  maxHeldColumns() const;
    // While one exists, a cache miss reads the chunk on the owner and waits
    // for it, as before: for copying a selection, the selection sum, the
    // self-test — callers that need the values now. `cols`: the display
    // columns the caller is about to read (a selection's), which a windowed
    // tab then reads together instead of one column per miss.
    class SyncReads {
    public:
        explicit SyncReads(const ArrowTableModel* m, std::vector<int> cols = {})
            : m_(m), prev_(m->syncReads_), prevCols_(std::exchange(m->syncCols_, std::move(cols))) {
            m_->syncReads_ = true;
        }
        ~SyncReads() { m_->syncReads_ = prev_; m_->syncCols_ = std::move(prevCols_); }
    private:
        const ArrowTableModel* m_;
        bool prev_;
        std::vector<int> prevCols_;
    };

signals:
    void    ready();                       // the schema arrived (async model)
    void    chunksLoaded();                // requested chunks arrived
    void    recomputeStarted();
    void    recomputeFinished(qint64 viewRows);
    void    recomputeCanceled();
    // After a canceled job: the stream holds `bytes` of batches, more than
    // the view had read (what the job read on is kept; a re-open lets it go).
    void    heldAfterCancel(qint64 bytes);
    void    findReady(qint64 matches);
    void    fileDetailsReady();

public:

    // Search overlay: matching cells are highlighted (Qt regex over the visible
    // cells, the source of truth). findNext walks the precomputed match list
    // (findAsync) in O(log matches); if no scan has run for the active pattern
    // it computes one synchronously (the self-test path).
    void        setSearch(const QRegularExpression& re);
    void        clearSearch();
    QModelIndex findNext(const QModelIndex& from, bool forward) const;
    // A matrix tab's Find matches gene names (its column names) first: the
    // next display column after `from` (wrapping, `from` itself last) whose
    // name matches the search, -1 when none does. Its cells are searched
    // only in the row-label column (findScanColumns).
    int         findColumnName(int from, bool forward) const;

    // Summaries of display columns over the rows the filter keeps, read from
    // this model's own source on the calling thread (summarize_columns, with
    // value counts) — for a tab that cannot be opened again elsewhere. False
    // with *err while a worker owns the source or on a read error.
    bool summarize(const std::vector<int>& displayCols, std::vector<ColumnSummary>* out,
                   QString* err) const;

    // Show another slice of an array of 3+ axes: `delta` away, or `target`.
    // False when that is the one shown.
    bool    changeSlice(int delta, bool absolute, int64_t target);

    QString footer() const;
    QString columnName(int displayCol) const;
    int64_t sourceRowOf(int viewRow) const { return sourceRow(viewRow); }
    // The view row that shows source row `row` (its number in the row header);
    // -1 when a filter hides it or it is not there (yet).
    int     viewRowOf(int64_t row) const;
    // The last job left the rows as they were: a find, or a canceled job.
    bool    rowsKept() const { return rowsKept_; }
    // Cell (row, displayCol) as a --filter value: its stored text (not
    // digit-grouped, no format_cell), or null. `ok` is false when the row
    // is not loaded.
    ValueCount filterValue(int row, int displayCol, bool* ok) const;
    QString columnType(int displayCol) const;
    int     displayColumnCount() const { return (int)displayCols_.size(); }
    int     sourceColumn(int displayCol) const { return displayCols_[(size_t)displayCol]; }
    int64_t sourceTotal() const;          // total source rows (drains streaming)
    int64_t viewRows() const;             // rows after filter

    // The source's metadata, as last read on the owner thread: what the UI
    // reads instead of calling the source. Refreshed after every job.
    const std::shared_ptr<arrow::Schema>& schema() const { return schema_; }
    const std::string&  tabLabel() const     { return meta_.tabLabel; }
    int64_t             totalRows() const    { return meta_.totalRows; }
    const PreviewLimit& previewLimit() const { return meta_.limit; }
    // What this tab offers beyond its file's format options (read with the
    // schema, on the owner thread).
    const TabTraits& tabTraits() const { return meta_.traits; }
    // How the file is stored (file_details: Details ▸ File), read once on
    // the owner thread. Null until it arrives: the first call asks for it
    // and fileDetailsReady() follows.
    std::shared_ptr<const FileDetails> fileDetails() const;
    // The Columns entry of display column `c` (its storage line and rows),
    // or null: not read yet, or the format lists no columns.
    const DetailItem* columnDetails(int c) const;
    // --select resolved against the source (select_columns), on its owner.
    std::vector<int> selectColumns(const std::string& spec,
                                   std::vector<std::string>* unknown) const;

private:
    // The source and the thread that owns it. Core is shared with the tasks
    // posted to the owner, which keep it alive until they have run; it is
    // only ever touched on the owner thread (or by the UI thread while it
    // waits in runSync).
    struct Core {
        std::unique_ptr<TabularSource> src;
        // chunkFirstRow[c] == chunk_meta(c).first_row, ascending: source rows
        // → chunks, built on demand and extended forward for streams;
        // invariant under sort/filter, cleared when the source rebuilds.
        std::vector<int64_t>           chunkFirstRow;
    };
    std::shared_ptr<SourceOwner> owner_;
    std::shared_ptr<Core>        core_;
    // Results reach the model through the mailbox: the destructor clears
    // `model` under the lock, so a task never posts to a deleted model.
    struct Mailbox { std::mutex m; ArrowTableModel* model = nullptr; };
    std::shared_ptr<Mailbox>     mail_;
    // Run `fn` on the UI thread (queued) if this model still exists.
    template <class F> static void deliver(const std::shared_ptr<Mailbox>& mb, F fn) {
        std::lock_guard<std::mutex> l(mb->m);
        if (mb->model) QMetaObject::invokeMethod(mb->model, std::move(fn), Qt::QueuedConnection);
    }
    template <class F> auto withSource(F fn) const {
        auto core = core_;
        return owner_->runSync([core, &fn] { return fn(*core->src); });
    }
    struct Meta {
        std::string  tabLabel;
        int64_t      totalRows = -1;
        PreviewLimit limit;
        std::string  footer;
        arrow::Status readStatus;
        TabTraits    traits;          // matrix tab / slices / coordinate columns
        int64_t      loadedBytes = 0; // the stream's batches in memory (chunk_bytes)
    };
    Meta meta_;
    std::shared_ptr<const FileDetails> details_;
    mutable bool                       detailsAsked_ = false;
    static Meta readMeta(TabularSource& s);
    static int64_t heldBytes(TabularSource& s);   // a stream's batches (chunk_bytes)
    void refreshMeta();

    struct LoadedChunk {
        int                            idx = -1;
        int64_t                        first_row = 0;
        int64_t                        num_rows = 0;
        // The display columns read, ascending, and their values: every
        // display column, or on a windowed tab the ones near the view.
        std::vector<int>                                  cols;
        std::vector<std::shared_ptr<arrow::ChunkedArray>> arrays;
        const arrow::ChunkedArray* column(int dispCol) const {
            if (dispCol >= 0 && (size_t)dispCol < cols.size() && cols[(size_t)dispCol] == dispCol)
                return arrays[(size_t)dispCol].get();      // a prefix of the columns: direct
            auto it = std::lower_bound(cols.begin(), cols.end(), dispCol);
            return it != cols.end() && *it == dispCol ? arrays[(size_t)(it - cols.begin())].get()
                                                      : nullptr;
        }
    };

    // The cached chunk holding source row `srcRow` with display column
    // `dispCol`; on a miss, nullptr and the chunk (or the column) is
    // requested, or, under SyncReads, read now.
    const LoadedChunk* chunkFor(int64_t srcRow, int dispCol) const;
    const LoadedChunk* cachedChunk(int64_t srcRow) const;
    // Insert a chunk read, or add its columns to the cached one.
    const LoadedChunk* insertChunk(LoadedChunk lc) const;
    // On the owner thread: the chunk index of source row `row` (O(log chunks)
    // via core.chunkFirstRow), -1 if out of range; and that chunk read, with
    // display columns `disp` (source columns `src`, the same order).
    static int  coreChunkIndex(Core& core, int64_t row);
    static bool coreLoadChunk(Core& core, int64_t row, const std::vector<int>& disp,
                              const std::vector<int>& src, LoadedChunk* out);
    // The display columns a read fetches: every one, or on a windowed tab
    // the window plus the columns asked for outside it (and `also`), less
    // the ones `held` already has.
    std::vector<int> readColumns(const LoadedChunk* held, int also = -1) const;
    std::vector<int> sourceColumns(const std::vector<int>& disp) const;
    // Asynchronous reads: rows asked for (wantRows_), and cached chunks
    // missing a column the view wants (wantMerge_), go to the owner in one
    // task per event-loop turn (flushRequests); a result for an older
    // generation (the cache was cleared since) is dropped.
    void requestRow(int64_t srcRow, int dispCol = -1) const;
    void requestColumn(int chunkIdx, int dispCol) const;
    void scheduleFlush() const;
    void flushRequests();
    void onChunksLoaded(uint64_t gen, std::vector<LoadedChunk> chunks,
                        std::vector<int64_t> asked, std::vector<int> merged,
                        std::vector<int64_t> failed, Meta meta);
    void onInitDone(std::shared_ptr<arrow::Schema> schema, std::vector<std::string> hidden,
                    Meta meta, int64_t loadedRows, bool fullyLoaded);
    void setColumns(const std::vector<std::string>& hidden);
    void onFetched(int64_t newrows, bool fullyLoaded, Meta meta);
    int64_t   sourceRow(int viewRow) const {
        return identity_ ? (int64_t)viewRow : (*order_)[(size_t)viewRow];
    }
    QString   cellText(int viewRow, int dispCol) const;
    QString   rawCellText(int viewRow, int dispCol) const;
    QVariant  cellNumber(int viewRow, int dispCol) const;
    void      drainStreaming() const;
    void      reseedRowCount();
    void      noteFullyRead();
    void      rebuildOrder();             // sync: order_ = computeOrderVec(...)
    // Pure computation of the display→source permutation from a filter + sort.
    // Runs on a worker thread for the async path; polls `cancel` between phases
    // and returns {} (identity) if aborted. Drives the source exclusively while
    // the model is blanked, so no UI-thread source access races it.
    static std::vector<int64_t> computeOrderVec(TabularSource& src, std::vector<int> displayCols,
                                                FilterExpr filter, bool hasFilter,
                                                std::vector<SortKey> keys,
                                                std::atomic<bool>* cancel);
    void      startRecompute();           // blank + post the job to the owner
    // Install a finished job's result, unless job `id` was superseded.
    void      onRecomputeDone(uint64_t id, std::vector<int64_t> result, Meta meta);
    // Pure find computation: scan the view (chunk by chunk in source order),
    // returning the matching cell positions (viewRow*cols + col), sorted. Polls
    // `cancel`; returns {} if aborted. Runs on the worker for findAsync and
    // inline for the synchronous findNext fallback.
    static std::vector<int64_t> computeFindPos(TabularSource& src, std::vector<int> displayCols,
                                               std::vector<int> scan,
                                               std::shared_ptr<const std::vector<int64_t>> order,
                                               bool identity, QRegularExpression re,
                                               std::atomic<bool>* cancel);
    void      invalidateFind();           // drop stale match list (view changed)
    // The display columns Find scans: every one, or on a matrix tab only its
    // row-label column (a text column 0; none when it has no labels).
    std::vector<int> findScanColumns() const;

    std::shared_ptr<arrow::Schema> schema_;
    std::vector<int>               displayCols_;
    std::vector<QString>           colNames_;
    std::vector<QString>           colTypes_;

    mutable std::map<int, LoadedChunk> cache_;
    mutable std::list<int>             lru_;
    // The cache keeps at least kMaxCache chunks, and as many as the view
    // used since the last delivery plus the chunks delivered (up to
    // kMaxCacheCeiling): a sorted or filtered view shows rows of many chunks
    // at once, and evicting one it still shows makes the next paint ask for
    // it again — reads and repaints without end.
    static constexpr int               kMaxCache = 8;
    static constexpr int               kMaxCacheCeiling = 1024;
    mutable int                        cacheCap_ = kMaxCache;
    mutable std::set<int>              hitSinceDelivery_;   // chunk indexes the view read
    mutable int                        lastHit_ = -1;
    // The chunk of the last chunkForRow and the end of its rows; reset with
    // the cache (clearChunkCache), and set to the entry chunkForRow returns,
    // which the eviction there never removes.
    mutable const LoadedChunk*         lastChunk_ = nullptr;
    mutable int64_t                    lastChunkEnd_ = 0;
    void clearChunkCache() const;       // also starts a new read generation

    bool                               async_ = false;
    bool                               loading_ = false;    // async: schema not read yet
    mutable bool                       syncReads_ = false;  // SyncReads in effect
    mutable std::set<int64_t>          wantRows_;           // asked for, not yet sent
    mutable std::set<int64_t>          inflight_;           // sent, not yet delivered
    mutable std::set<int64_t>          failedRows_;         // read failed: no retry
    // The column window (columnWindowed tabs): the display columns a read
    // fetches, the ones asked for outside it since the last flush, the
    // cached chunks missing a wanted column (asked for / in flight), and
    // SyncReads' columns.
    bool                               windowed_ = false;
    std::vector<int>                   window_;
    std::vector<int>                   allColumns_;          // 0 .. displayCols_.size() - 1
    mutable std::set<int>              extraCols_;
    mutable std::set<int>              wantMerge_;
    mutable std::set<int>              inflightMerge_;
    mutable std::vector<int>           syncCols_;
    mutable bool                       flushPending_ = false;
    int64_t                            readBatches_ = 0;
    mutable uint64_t                   gen_ = 0;
    bool                               fetching_ = false;   // async fetchMore in flight
    // The cells data() was asked for: the display text (cut at
    // kDisplayBytes) and, while a search is set, whether the whole text
    // matches it (-1: not known yet). A view asks for each visible cell on
    // every paint. Cleared on every reset / layout / data change; a change
    // of the search alone (BackgroundRole) forgets only the matches.
    struct CachedCell { QString text; qint8 match = -1; };
    mutable QHash<quint64, CachedCell> cellCache_;
    mutable CachedCell                 uncachedCell_;
    CachedCell& cachedCell(int viewRow, int dispCol) const;
    QString displayText(int viewRow, int dispCol) const { return cachedCell(viewRow, dispCol).text; }
    bool    cellMatches(int viewRow, int dispCol) const;
    // Source columns shown whole (setFullTextColumn).
    std::set<int> fullTextCols_;

    // display row -> source row (unless identity_); shared with the jobs that
    // read it (find), which get the vector of the moment they were posted.
    std::shared_ptr<const std::vector<int64_t>> order_ = std::make_shared<std::vector<int64_t>>();
    // The view is the source as-is (no filter, no sort), and order_ is unused.
    // Kept separately from order_.empty(): a filter that matches nothing also
    // leaves order_ empty, and that view has zero rows, not all of them.
    bool                 identity_  = true;
    std::vector<SortKey> sortKeys_;          // empty = file order
    FilterExpr           filter_;
    bool                 hasFilter_ = false;
    QString              filterText_;
    // What order_ was computed with: cancelRecompute() returns to it.
    struct Applied {
        std::vector<SortKey> keys;
        FilterExpr           filter;
        bool                 hasFilter = false;
        QString              text;
    };
    Applied              applied_;

    QRegularExpression   searchRe_;
    bool                 hasSearch_ = false;

    // Async recompute (filter/sort/find on the owner thread). jobId_ names
    // the job whose result is awaited; pendingJob_ tells onRecomputeDone how
    // to install it. A superseded job's flag is set and its result dropped.
    enum class Job { None, Order, Find };
    uint64_t                              jobId_ = 0;
    std::shared_ptr<std::atomic<bool>>    cancel_;   // the job holds a copy
    bool                                  computing_ = false;
    bool                                  rowsKept_ = false;
    std::vector<int>                      findHidden_;   // sorted
    int64_t                               maxViewRows_ = kMaxViewRows;
    Job                                   pendingJob_ = Job::None;
    bool                                  pendingHasFilter_ = false;  // for Job::Order
    QRegularExpression                    pendingRe_;     // for Job::Find

    // Precomputed match positions (viewRow*cols + col), ascending. Valid for
    // findPattern_ until the view (order_) or source changes.
    std::vector<int64_t>                  findPos_;
    QString                               findPattern_;
    bool                                  findValid_ = false;

    int64_t         loadBudget_ = kDefaultLoadBudget;
    int64_t         loadStep_   = kDefaultLoadBudget;
    mutable int64_t loaded_rows_  = 0;
    mutable bool    fully_loaded_ = false;
};
