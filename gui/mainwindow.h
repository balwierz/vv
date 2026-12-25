// MainWindow — vvg's window: the tabs and the files they come from, the
// menus and the toolbar, filter / sort / find, the detail dock, copy and
// export, the session, settings.
//
//   mainwindow.cpp        the window itself: menus, toolbar, zoom, settings,
//                         events, the status bar
//   mainwindow_files.cpp  opening, tabs, reload, session, index and reference,
//                         JSON tree tabs, Genome Goggles
//   mainwindow_table.cpp  what is done with a table tab: columns, sort,
//                         filter, find, statistics, detail, copy, export
//   selftest.cpp          the headless self-tests
#pragma once

#include <QApplication>
#include <QStandardPaths>
#include <QCryptographicHash>
#include <QProcess>
#include <QFontDatabase>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QDateTime>
#include <QFileSystemWatcher>
#include <QDialogButtonBox>
#include <QListWidget>
#include <QStringListModel>
#include <QCompleter>
#include <QIcon>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QFontComboBox>
#include <QDockWidget>
#include <QAction>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGraphicsOpacityEffect>
#include <QHash>
#include <QPainter>
#include <QPropertyAnimation>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QThread>
#include <QElapsedTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMap>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryFile>
#include <QToolBar>
#include <QToolButton>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QPolygonF>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QBitArray>

#include <cmath>
#include <functional>
#include <future>
#include <map>

#include <cstdio>
#include <cstdlib>
#include <set>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "embeddingview.h"
#include "arrowtablemodel.h"
#include "jsontreemodel.h"
#include "vvcommand.h"
#include "columnpanel.h"
#include "detailstree.h"
#include "contextbar.h"
#include "fileoptions.h"
#include "tabpane.h"
#include "typedheader.h"
#include "tableview.h"
#include "loadsources.h"
#include "columnwidths.h"
#include "cursordelegate.h"
#include "sequencedelegate.h"
#include "viewstate.h"
#include "helpdialog.h"
#include "settingsdialog.h"
#include "shortcutsdialog.h"
#include "actionpalette.h"
#include "vv/vvcore.hpp"

// Toolbar icons drawn by vvg where the icon theme has none (glyphIcon).
enum class Glyph { Menu, Details, Export, Filter, Find, Open, Directory, Copy, CopyRow, History };

class MainWindow : public QMainWindow {
public:
    explicit MainWindow(std::vector<std::unique_ptr<TabularSource>> sources = {});

    void openPaths(const QStringList& paths_in, bool quiet = false);
    int tabCount() const { return tabs_->count(); }
    int firstTabRows() const { const Tab* t = tabAt(0); return t && t->model ? t->model->rowCount() : 0; }
    int firstTabCols() const { const Tab* t = tabAt(0); return t && t->model ? t->model->columnCount() : 0; }
    // Open JSON documents as tables instead of trees (vv's table flags given).
    void setJsonAsTable(bool on) { jsonAsTable_ = on; }
    // Headless mode (window self-test): route would-be modal dialogs to stderr
    // so an offscreen run never blocks on a QMessageBox::exec().
    void setHeadless(bool h) { headless_ = h; }

private:
    struct JsonTab;                       // a JSON tree tab (defined below)
    struct Tab;                           // an open tab (defined below)
    struct OpenFile {                     // an open file and its format options
        int         id = 0;
        QString     path;
        FileOptions opts;
        bool        jsonTree = false;     // a JSON tree tab: no format options
        FileFeatures feat;                // which format options it offers
        CramReference cramRef;            // a CRAM: its recorded reference, found or not
        QString     regionNote;           // what its region had to say (take_region_note)
    };

    void onCurrentTab(int i);

    void applyScrollMode(QTableView* view) const;

    Tab* addSourceTab(std::unique_ptr<TabularSource> src, const QString& origin,
                      bool primary, const QString& expand = QString(),
                      std::shared_ptr<SourceOwner> owner = {}, int fileId = 0,
                      bool now = false, int at = -1);

    void materializeTab(int i, bool makeCurrent = true);
    void materializeAllTabs();

    void buildTab(Tab* t, std::unique_ptr<TabularSource> src);

    void closeTab(int i, bool keepFile = false);

    static QString ggProgram();
    // How gg takes a file of this format: as a track, as the genome (FASTA,
    // 2bit), or not at all.
    enum class GgRole { None, Track, Genome };
    static GgRole ggRole(const std::string& fmt);
    static QString rowLocus(ArrowTableModel* m, int row, const std::string& fmt);
    static QStringList ggArguments(const OpenFile& f, const QString& locus);
    QAction* addGgAction(QMenu& menu, const OpenFile* f, const QString& locus);

    void applySequenceDelegates(ArrowTableModel* m, QTableView* v, int fileId);

    void headerMenu(ArrowTableModel* model, TableView* view, QHeaderView* h, const QPoint& p);

    void closeFile(int id);
    int tabsOfFile(int id) const;
    int filesWithTabs() const;

    QColor fileColor(int id) const;

    void relabelTabs();

    void updateTitle();

    void tabMenu(const QPoint& pos);

    void stepTab(int dir);
    void goToTabNumber(int n);
    void focusData();
    bool cursorColumn(TableView** v, ArrowTableModel** m, int* col) const;
    void sortCursorColumn(Qt::SortOrder ord, bool add);
    void hideCursorColumn();
    void showAllColumns();
    void freezeToCursorColumn();
    void fitCursorColumn();
    void resetColumnWidths();
    static int matchColumn(const QStringList& names, const QString& text);
    void goToColumn(int col);
    void gotoColumnDialog();

    static int nearestZoom(int pct);
    // Neither a zoom level nor a font of its own: the data views are as the
    // desktop draws them.
    bool plainDataFont() const { return zoom_ == 100 && fontChoice_ == QLatin1String("system"); }
    void setZoomedFont(QWidget* w) const;
    static double digitAdvance(const QWidget* w);
    static int scaledWidth(Tab* t, int key, int now, double ratio);
    void scaleColumnWidths(Tab* t, double ratio);
    static int testMinRowPx();
    void styleTable(Tab* t, bool rescale);
    void styleTree(Tab* t, bool rescale);
    void styleDetails();
    void applyDataFont();
    void setZoom(int pct);
    void zoomStep(int dir);
    bool eventFilter(QObject* watched, QEvent* e) override;

    QAction* makeAction(const QString& text, const QKeySequence& key, const QString& explanation,
                        std::function<void()> fn = {});
    QAction* reg(QAction* a, const QString& explanation);
    QIcon themedIcon(const char* themeName, Glyph g) const;
    void setActionIcon(QAction* a, const char* themeName, Glyph g);
    void refreshIcons();

    void buildMenus();

    void refreshColumnsMenu();

    void gotoRow();
    static void goToRow(QTableView* v, int row);
    bool goToRowNumber(ArrowTableModel* m, QTableView* v, qint64 row);

    static QStringList openNameFilters();
    void openFilesDialog();

    void openUrlDialog();
    void openDirectoryDialog();

    void addRecent(const QString& path);
    void rebuildRecentMenu();

    static LoadResult loadFile(const QString& path, const FileOptions& opts);

    static FileOptions withQuery(FileOptions o, const QString& region, bool ncbi, int slop,
                                 bool pileup, const QString& tags, bool gtStats, bool contigs,
                                 const QString& samples, const QString& matrix);

    static int frozenColumns(QTableView* v);
    void setFrozenColumns(QTableView* v, int n);
    TabViewState captureViewState(int i) const;
    void applyViewState(ArrowTableModel* m, QTableView* v, TabViewState st);
    void placePendingCursor(Tab* t);

    bool reloadFile(int id);

    // ── Files changed on disk ────────────────────────────────────────────────
    // Each local file's size and modification time when it was read; a file
    // watcher (and, since inotify misses changes made on another machine of
    // a network file system, a check whenever the window is activated)
    // compares them and offers Reload in the file's strip.
    struct FileStamp { qint64 size = -1; QDateTime mtime; };
    static FileStamp statFile(const QString& path);
    void stampFile(int id);
    void checkChangedFiles();
    void whenNoPopup(std::function<void()> fn, int ms = 0);
    void reloadChangedFiles(const QList<int>& ids);
    void ignoreChange(int id);

    QJsonObject sessionJson() const;
    void saveSession();
public:
    int restoreSession();
private:
    void giveStates(int id, const QHash<QString, TabViewState>& states);
    void giveState(Tab* t, const TabViewState& st);

    // ── Reopen Closed Tab (Ctrl+Shift+T) ─────────────────────────────────────
    struct ClosedTab {
        QString path; FileOptions opts; bool jsonTree = false; TabViewState state;
        int offset = 0;   // its place among its file's tabs
    };
    void rememberClosedTab(int i);
public:
    bool reopenClosedTab();
private:
    bool reopenFile(int id, const FileOptions& opts,
                    const QHash<QString, TabViewState>& states = {});

    OpenFile* fileById(int id);
    const OpenFile* fileById(int id) const;
    const OpenFile* activeFile() const { return fileById(fileOfTab(tabs_->currentIndex())); }

    static QString cachedIndexPath(const QString& path);
    static QString knownIndex(const QString& path);
    void buildIndex(int id);

    std::vector<std::string> referenceCandidates() const;
    void autoReference(OpenFile& f);
    QString waitBusy(QFuture<QString> future, const QString& what);
    QString usableReference(const QString& fasta, QString* err);
    QString pickReference(const QString& alignment, const QString& preset = {}, bool askMismatch = true);
    void chooseReference(int id, const QString& preset = {});

    static QString partialText(const ArrowTableModel* m);
    void loadMoreRows();

    void syncFileControls();

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void closeEvent(QCloseEvent* e) override;
    void saveSetting(const QString& key, const QVariant& value);
    void syncHeaderTypes(QTableView* v);
    bool event(QEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    QTableView*      activeView() const { const Tab* t = activeTab(); return t ? t->view : nullptr; }
    ArrowTableModel* activeModel() const { const Tab* t = activeTab(); return t ? t->model : nullptr; }

    void buildDetailDock();

    // ── Column tab ──────────────────────────────────────────────────────────
    // Summaries come from summarize_columns over a second copy of the tab,
    // opened on a worker (open_view_source, as export does), so the table
    // stays usable while a large file is scanned. One scan covers every
    // column (up to kStatsAllColumns): on a row-oriented file one column
    // costs the whole read anyway, and moving the cursor is then instant.
    // A large table (statsOnRequest) is summarised only when the Compute
    // button is clicked, and only the cursor column. Results are cached per
    // tab and filter.
    struct StatsResult {
        std::string                error;
        std::vector<int>           cols;        // source columns, parallel to sums
        std::vector<ColumnSummary> sums;
        int64_t                    totalRows = -1;   // of the copy read
        PreviewLimit               limit;            // of the copy read
    };
    struct StatsCache {
        QString                    filter;
        std::map<int, ColumnSummary> bySrcCol;
        int64_t                    totalRows = -1;
        PreviewLimit               limit;
    };
    static constexpr int kStatsAllColumns = 256;
    // A larger table is summarised only on request, one column at a time:
    // a scan reads every row of the file (all of it, on a row-oriented
    // format), which on a 3.4 G-row table takes hours. "Larger": over the
    // limits a sort or filter asks at (ArrowTableModel::fullPassCost).
    int64_t statsAutoRows_ = ArrowTableModel::kDefaultPassRows;   // VVG_STATS_AUTO_ROWS (self-test)
    bool statsOnRequest(ArrowTableModel* m) const;

    bool confirmFullPass(ArrowTableModel* m, const QString& what);

    // Settings ▸ Memory, opened at the first limit. True: a limit changed.
    bool editMemoryLimits() { return openSettings(/*atMemory=*/true); }
    void setMemoryLimits(qint64 load, qint64 rows, qint64 bytes);

    UiSettings currentSettings() const;
    static UiSettings defaultSettings();
    static char separatorFor(const QString& grouping);
    void applySettings(const UiSettings& s);
    bool openSettings(bool atMemory = false);

    int currentColumn(QTableView* v) const;
    void scheduleColumnWindow(QTableView* v, ArrowTableModel* m);
    void updateColumnWindow(QTableView* v, ArrowTableModel* m);

    // Details ▸ File: file_details() as a tree (DetailsTree). Ctrl+C reaches
    // its copySelected() through the window's Copy (focus there).
    void buildFilePanel() { filePanel_ = new DetailsTree(/*ownCopyShortcut=*/false, detailTabs_); }
    void refreshFileTab(bool force = false);
    void updateColumnLocation();
    void showCursorColumn();
    QString activeFilterText(const ArrowTableModel* m) const;
    void cancelColumnStats();

    void refreshColumnStats(bool force = false);

    void computeColumnStatsRequested();

    void startColumnStats(ArrowTableModel* m, int col, const QString& filter,
                          bool cursorOnly = false);

    void showColumnStatsProgress();

    void onColumnStatsDone();

    void computeColumnStatsHere();

    QString statsScope(ArrowTableModel* m, const StatsCache& c, const ColumnSummary& s) const;

    void filterToValue(int i);

    void copyColumnCommand();

    void sortByColumn(ArrowTableModel* m, QTableView* v, int section, Qt::SortOrder ord);
    void clearSortOf(ArrowTableModel* m, QTableView* v);
    void addSortKey(ArrowTableModel* m, QTableView* v, int section, Qt::SortOrder ord);
    void headerSortClick(ArrowTableModel* m, QTableView* v, int section, bool add);
    void setSortKeys(ArrowTableModel* m, QTableView* v, std::vector<ArrowTableModel::SortKey> keys,
                     bool ask = true);
    static void showSortKeys(ArrowTableModel* m, QTableView* v);
    QTableView* viewOf(ArrowTableModel* m) const;
    QString pathOf(ArrowTableModel* m) const;      // its file, "" for none

    void buildToolbar();

    void sizeToolbarButtons();

    void compactToolbar(bool force = false);

    void showColumnTab();

    void applyFilter(bool ask = true);
    void applyWaiting(ArrowTableModel* m);

    QString filterFamilyKey() const;
    void rememberFilter(const QString& text);
    void syncFilterCompletions();
    void saveFilter(const QString& name, const QString& expr);
    void useFilter(const QString& expr);
    void filterHistoryMenu();
    void manageSavedFilters();

    void doJsonFind(JsonTab* jt, bool forward);
    void onJsonFindDone(JsonTab* jt);

    void doFind(bool forward);

    void jumpToFind(ArrowTableModel* m, QTableView* v,
                    const QModelIndex& from, bool forward);

    void onFindReady(ArrowTableModel* m, qint64 matches);

    void stepSlice(int delta);
    bool changeSlice(ArrowTableModel* m, int delta, bool absolute, int64_t target);

    void updateJsonDetail(JsonTab* jt, const QModelIndex& cur);

    void updateDetail(const QModelIndex& cur);
    void showDetailRow(ArrowTableModel* m, int row);

    void copySelection();

    // Copy the full row(s) touched by the selection (or the current cell) as
    // one TSV line each — every visible column, in on-screen order, raw values.
    void copyRows() { copySelectionAs(CopyFormat::Tsv, true); }

    enum class CopyFormat { Tsv, TsvHeader, Csv, Markdown };
    // The selection as a grid: its rows (view order) and its columns (display
    // columns, on-screen order, hidden ones left out); with `wholeRows` every
    // visible column. A cell of the grid that is not selected is empty.
    struct SelectionGrid { std::vector<int> rows, cols; QSet<quint64> cells; bool all = false; };
    SelectionGrid selectionGrid(QTableView* v, ArrowTableModel* m, bool wholeRows) const;
    static QString gridText(ArrowTableModel* m, const SelectionGrid& g, CopyFormat f);
    void copySelectionAs(CopyFormat f, bool wholeRows);

    // The vv command line that reproduces the active tab (see vvcommand.h).
    // Returns "" when no tab is open.
public:
    QString commandForActiveTab() const;
    bool specForActiveTab(VvCommandSpec* out) const;
    bool specForModel(ArrowTableModel* m, QTableView* v, VvCommandSpec* out) const;
    bool sortActiveByName(const QString& column, bool desc);
    QString sortActiveByNames(const QStringList& specs);

    // vv's view flags on vvg's command line (vvg --filter … --sort … file).
    struct ViewOptions {
        QString filter, select, tab, region, tags, samples, matrix, types, expand;
        QStringList sort;   // one --sort per key, "COL[:asc|:desc]"
        bool ncbi = false, pileup = false, gtStats = false, contigs = false, perTranscript = false,
             text = false;
        int  slop = 0;
        qint64 slice = -1;  // --slice, -1: not given
        bool session() const {
            return !region.isEmpty() || !tags.isEmpty() || pileup || gtStats || contigs || text || slop ||
                   !samples.isEmpty() || !matrix.isEmpty() || !types.isEmpty() || !expand.isEmpty();
        }
    };
    QStringList applyViewOptions(const ViewOptions& o);
private:
    static bool exportFormatForPath(const QString& path, ExportFormat* f);

    void exportViewDialog(bool selection = false);

    bool restrictToSelection(VvCommandSpec* s) const;
    static QString selectTerm(ArrowTableModel* m, int c);

    void startExport(const VvCommandSpec& spec, const QString& out, ExportFormat f);

    void onExportDone();

    void copyCommand();

    void showTableContextMenu(QTableView* view, const QPoint& pos);

    static QList<QModelIndex> cellsForFilter(QTableView* view, const QModelIndex& clicked);
    QString cellFilterLabel(ArrowTableModel* m, const QList<QModelIndex>& cells) const;
    static constexpr size_t kMaxFilterValues = 10000;
    static std::vector<ValueCount> cellValues(ArrowTableModel* m, const QList<QModelIndex>& cells);
    QString applyCellFilter(ArrowTableModel* m, const QList<QModelIndex>& cells, bool exclude);

    void refreshStatus();

    // ── JSON tree tabs ──────────────────────────────────────────────────────
    struct JsonTab {
        JsonTreeModel* model = nullptr;      // owned by the view's parent chain (deleted with it)
        QTreeView*     view  = nullptr;
        QString        path;
        // Kept as they change, for a reload: once the file is written over,
        // the document's bytes are no longer the ones the tree was built on.
        QString        curPath;
        QStringList    openPaths;            // expanded items, parents first
        std::unique_ptr<QTemporaryFile> tmp; // a compressed file's decompressed copy
        // Find: a scan of the mapped bytes off the UI thread.
        QFutureWatcher<uint64_t>* finder = nullptr;   // child of the view
        std::atomic<bool>     findCancel{false};
        std::atomic<uint64_t> findPos{0};
        bool findWrapped = false, findCancelled = false;
        bool searching() const { return finder && finder->isRunning(); }
        ~JsonTab() {                         // the scan reads the document: stop it first
            findCancel = true;
            if (finder) finder->waitForFinished();
        }
    };
    // Entered while the tab was busy; see applyWaiting().
    struct Waiting { QString filter; bool find = false, forward = true; };
    // One tab, and everything the window keeps for it. Its page is a
    // placeholder until it is first shown (materializeTab), then a table
    // (view, model) or a JSON tree (json).
    struct Tab {
        QWidget*                       page = nullptr;    // the page in tabs_
        int                            fileId = 0;        // OpenFile::id, 0 for none
        // How it opened. `reopen`: it can be opened again from `path` (not
        // stdin / a FIFO, not a table made from a JSON-tree node).
        QString                        path;
        bool                           primary = true;    // the file's first tab
        QString                        expand;            // the --expand column it shows
        bool                           reopen = true;
        std::shared_ptr<SourceOwner>   owner;             // the thread its file is read on
        // Not shown yet: the unread source, the view state to give it.
        std::unique_ptr<TabularSource> source;
        std::optional<TabViewState>    state;
        // A table.
        TableView*                     view  = nullptr;
        ArrowTableModel*               model = nullptr;
        std::optional<Waiting>         waiting;
        std::optional<int>             keepCol;           // cursor column across a model reset
        std::optional<QPoint>          back;              // cursor (column, row) before a job
        int                            backTop = 0;       // … and the first row on screen
        std::optional<QPair<qint64, int>> cursor;         // row, column to go to once loaded
        std::optional<StatsCache>      stats;             // the Column page's results
        // A JSON tree: its model, document and temporary copy.
        std::unique_ptr<JsonTab>       json;
        // An embedding plot (the page).
        EmbeddingView*                 plot = nullptr;
        // Column (-1: the default width) -> (width given, its exact value).
        QHash<int, QPair<int, double>> zoomWidths;
    };
    std::vector<std::unique_ptr<Tab>> tabList_;           // in tab order
    Tab* tabAt(int i) const;                              // null when out of range
    Tab* activeTab() const { return tabAt(std::max(0, tabs_->currentIndex())); }
    Tab* tabOf(const QObject* pageOrModel) const;         // null for none
    int  fileOfTab(int i) const { const Tab* t = tabAt(i); return t ? t->fileId : 0; }
    // Put `t` at tab index `at` (-1: last) under `label`.
    void insertTab(std::unique_ptr<Tab> t, int at, const QString& label);
    bool jsonAsTable_ = false;

    // ── Embedding plots ─────────────────────────────────────────────────────
    // The plot of file `fileId`'s obsm tab state["tab"], beside it; its
    // index, -1 when the file has no such tab. One plot per obsm tab.
    int  addPlotTab(int fileId, const QJsonObject& state);
    void plotEmbedding();                 // View ▸ Plot Embedding
    // The plot's cell in the file's obs tab: its cursor there, its row in
    // the detail dock; `go`: that tab is shown.
    void showCell(EmbeddingView* plot, qint64 cell, bool go);
    QMetaObject::Connection cellWait_[2];   // showCell waiting for a job
    EmbeddingView* activePlot() const { const Tab* t = activeTab(); return t ? t->plot : nullptr; }
    static QString plotLabel(QString tab) {       // "rna:obsm[X_umap]" → "Plot rna:X_umap"
        tab.chop(1);
        return tr("Plot %1").arg(tab.replace(QLatin1String("obsm["), QString()));
    }

    JsonTab* activeJsonTab() const;
    static bool jsonDocumentPath(const QString& path);
    static QString decompressTo(const QString& path, QTemporaryFile* out);
    QString openJsonTreeTab(const QString& path, int fileId, int at = -1);
    bool    reloadJsonTree(int fileId);
    QModelIndex findJsonPath(JsonTab* jt, const QString& path);
    void openRecordsTable(JsonTab* jt, const QModelIndex& at);
    void showJsonContextMenu(JsonTab* jt, const QPoint& pos);

    void buildProgressUI();

    void updateSelectionSummary();
    // The model with a filter, sort or find running: the active tab's first.
    ArrowTableModel* computingModel() const;
    void syncBusy();                      // the busy bar and Cancel, shown while anything runs
    void onRecomputeStarted(ArrowTableModel* m);
    void onRecomputeFinished(ArrowTableModel* m);
    void onRecomputeStopped(ArrowTableModel* m);

    TabPane*                       tabs_   = nullptr;
    ContextBar*                    contextBar_ = nullptr;   // the current tab's format options
    QTableWidget*                  detail_ = nullptr;
    QPointer<ArrowTableModel>      detailModel_;      // model / row the dock shows
    int                            detailRow_ = -1;
    std::vector<int>               detailCols_;       // the display columns it lists
    QLineEdit*                     filterEdit_ = nullptr;
    QLineEdit*                     findEdit_   = nullptr;
    bool                           smoothScroll_  = true;   // per-pixel scrolling
    bool                           showTypes_     = true;   // the header's type line
    QAction*                       typesAct_      = nullptr;   // View ▸ Column Types
    QAction*                       closeFileAct_  = nullptr;   // File ▸ Close File
    QAction*                       reloadAct_     = nullptr;   // View ▸ Reload (F5)
    QAction*                       reopenClosedAct_ = nullptr; // File ▸ Reopen Closed Tab
    QAction*                       restoreSessionAct_ = nullptr;
    bool                           restoreSession_ = true;   // ui/restoreSession
    // Bytes of a stream's batches a tab reads before it stops and offers
    // Load More (limits/loadBytes; ArrowTableModel::setLoadBudget).
    qint64                         loadBudget_ = ArrowTableModel::kDefaultLoadBudget;
    QAction*                       loadMoreAct_ = nullptr;   // View ▸ Load More Rows
    QAction*                       plotAct_     = nullptr;   // View ▸ Plot Embedding
    // A sort, filter or find over more rows than this, or a file of more
    // bytes while its row count is unknown, asks first (confirmFullPass;
    // limits/passRows, limits/passBytes). Column statistics use the same.
    qint64                         passRows_  = ArrowTableModel::kDefaultPassRows;
    qint64                         passBytes_ = ArrowTableModel::kDefaultPassBytes;
    int                            passAsked_ = 0;     // questions asked (self-test)
    int                            passAnswer_ = -1;   // self-test: 1 yes, 0 no; -1 ask
    QHash<int, QFutureWatcher<QString>*> indexBuilds_;  // file id → its index build
    QStringList                    knownRefs_;      // references/known: FASTAs chosen before
    QList<ClosedTab>               closedTabs_;             // newest last, 20 kept
    QAction*                       openAct_       = nullptr;   // toolbar + File
    QAction*                       openDirAct_    = nullptr;
    QAction*                       openUrlAct_    = nullptr;   // File ▸ Open URL
    QAction*                       copyAct_       = nullptr;   // toolbar + Edit
    QAction*                       copyRowAct_    = nullptr;
    QMenu*                         copyAsMenu_    = nullptr;   // Edit ▸ Copy As
    QList<QAction*>                copyAsActs_;
    QAction*                       exportSelAct_  = nullptr;   // Export Selection As…
    QStringList                    recent_;                 // Open Recent, newest first
    QString                        openFilter_;             // the Open dialog's last type
    QHash<QString, QStringList>    recentFilters_;          // family key -> newest first
    QHash<QString, QVariantMap>    savedFilters_;           // family key -> name -> expression
    QStringListModel*              filterHistModel_ = nullptr;   // the Filter box's completions
    QHash<int, FileStamp>          stamps_;                 // file id -> size / mtime when read
    QSet<int>                      changedFiles_;           // changed on disk since
    QFileSystemWatcher*            watcher_    = nullptr;
    QTimer*                        watchTimer_ = nullptr;   // debounces the watcher
    QThread*                       settingsThread_ = nullptr;   // writes vvg.conf (saveSetting)
    QObject*                       settingsCtx_    = nullptr;   // lives on settingsThread_
    QMenu*                         recentMenu_  = nullptr;
    QMenu*                         columnsMenu_ = nullptr;
    static constexpr qint64        kSelectionSumMaxCells = 1'000'000;
    QLabel*                        selSum_     = nullptr;   // status-bar Σ of the selection
    QTimer*                        selTimer_   = nullptr;   // coalesces selection changes
    QProgressBar*                  progress_   = nullptr;
    QPushButton*                   cancelBtn_  = nullptr;
    ArrowTableModel*               pendingFindModel_ = nullptr;  // awaiting findReady
    int                            pendingFindRow_ = -1;
    int                            pendingFindCol_ = -1;
    bool                           pendingFindForward_ = true;
    QString                        lastDir_;
    bool                           headless_ = false;   // suppress modal dialogs
    // The open files and their format options (Tab::fileId names one).
    std::vector<OpenFile>          files_;
    int                            nextFileId_ = 1;
    FileOptions                    newFileOptions_;   // a file's options when it opens
    // The toolbar row and the menus (buildMenus / buildToolbar).
    QToolBar*    mainBar_        = nullptr;
    QWidget*     searchGroup_    = nullptr;   // the Filter and Find boxes
    QToolButton* detailsButton_  = nullptr;
    QToolButton* exportButton_   = nullptr;
    QToolButton* appButton_      = nullptr;   // ≡
    QMenu*       appMenu_        = nullptr;
    QMenu*       exportMenu_     = nullptr;
    QAction*     detailsAct_     = nullptr;
    QAction*     copyCmdAct_     = nullptr;
    QAction*     openExportDirAct_ = nullptr;
    QAction*     showMenuBarAct_ = nullptr;
    QAction*     showAppMenuAct_ = nullptr;
    QAction*     fullScreenAct_  = nullptr;
    QList<QAction*> columnActs_;          // View ▸ Cursor Column
    QAction*     zoomInAct_      = nullptr;
    QAction*     zoomOutAct_     = nullptr;
    QAction*     zoomResetAct_   = nullptr;
    int          zoom_           = 100;   // percent, one of kZoomSteps
    int          wheelZoom_      = 0;     // Ctrl+wheel angle not yet a whole notch
    // Edit ▸ Settings… (UiSettings names the keys and the values).
    QString      fontChoice_     = QStringLiteral("system");
    QString      rowSpacing_     = QStringLiteral("normal");
    bool         alternatingRows_ = true;
    QString      digitGrouping_  = QStringLiteral("underscore");
    int          maxColumnChars_ = 50;
    bool         reloadChanged_  = false;
    QHash<int, FileStamp> reloadTried_;   // file id → its state at a reload that failed
    QAction*     smoothAct_      = nullptr;
    QAction*     settingsAct_    = nullptr;
    int          detailRowPx_    = 30;    // the Row page's row height at 100%
    int          compactLevel_   = 0;
    struct IconAction { QAction* action; const char* themeName; Glyph glyph; };
    std::vector<IconAction> iconActions_;
    QMenu*                                viewMenu_  = nullptr;
    QDockWidget*                          detailsDock_ = nullptr;
    QTabWidget*                           detailTabs_  = nullptr;   // Row | Column
    ColumnPanel*                          colPanel_  = nullptr;
    DetailsTree*                          filePanel_ = nullptr;   // Details ▸ File
    QTimer*                               colTimer_  = nullptr;   // debounces cursor moves
    QTimer*                               statsPoll_ = nullptr;   // progress of a scan
    QFutureWatcher<StatsResult>*          statsWatcher_ = nullptr;
    QList<QFuture<StatsResult>>           statsFutures_;          // joined on close
    std::shared_ptr<ExportProgress>       statsProg_;             // the current scan
    QPointer<ArrowTableModel>             statsModel_;
    QString                               statsFilter_;
    std::vector<int>                      statsCols_;
    // Export View As…: one export at a time, on a worker thread.
    QAction*                              exportAction_   = nullptr;
    QFutureWatcher<QString>*              exportWatcher_  = nullptr;
    std::shared_ptr<ExportProgress>       exportProgress_;
    QTimer*                               exportTimer_    = nullptr;
    QString                               exportPath_;
    QString                               lastExportError_;
    qint64                                lastExportRows_ = 0;
public:
    ~MainWindow() override;
    ShortcutsDialog::Commands commandsForHelp() const;
    ActionPalette* openPalette(const QString& query = {});
    bool restoresSession() const { return restoreSession_; }

    // ── Self-tests (selftest.cpp) ───────────────────────────────────────────
    // What the VVG_* variables drive (runWindowSelfTest). Each acts as the
    // user would, waits until the window is idle and returns or prints what
    // it shows.
    JsonTab* showJsonTabForTest();
    void jsonFindForTest(const QString& q, bool forward);
    void jsonTreeForTest(const QString& path, bool table);
    void dumpTabDims();
    int applyFilterAsyncForTest(const QString& expr);
    QString raceForTest(const QString& expr);
    QString detailForTest(int row, int col);
    QString columnStatsForTest(int col);
    QString sliceForTest(int delta);
    QString computeColumnStatsForTest(int col);
    void setStatsAutoRowsForTest(int64_t n) { statsAutoRows_ = n; }
    QString waitColumnStatsForTest();
    void fixGeometryForTest(QTableView* v);
    QString headerClickForTest(int col);
    QString showColumnForTest(int col);
    QString selectionSummaryForTest(int r0, int c0, int r1, int c1);
    qint64 findAsyncForTest(const QString& pattern);
    void applyRegionQuery(const QString& region, bool ncbi = false,
                          int slop = 0, bool pileup = false,
                          const QString& tags = QString(), bool gtStats = false,
                          bool contigs = false, const QString& samples = QString(),
                          const QString& matrix = QString());
    QString exportActiveForTest(const QString& out, qint64* rows,
                                qint64 cancelAfterRows = -1);
    bool hideActiveColumnForTest(const QString& column);
    void selectTabForTest(int i) { tabs_->setCurrentIndex(i); waitIdleForTest(); }
    QString cellsForTest(const QString& spec);
    QString closeLoadingForTest(int i);
    QString earlyInputForTest(int i, const QString& filter, const QString& find);
    QString cancelStateForTest(const QString& first, const QString& second);
    QString doubleReloadForTest(const QString& spec);
    QString busyForTest(int other);
    QString freezeFollowForTest();
    QString menuReloadForTest(const QString& line);
    void waitIdleForTest();
    QString plotForTest(const QString& steps);
    QString stepsForTest(const QString& steps);
    int  activeRowsForTest();
    int  builtTabsForTest() const;
    int  tabCountForTest() const { return tabs_->count(); }
    void closeTabForTest(int i) { closeTab(i); waitIdleForTest(); }
    QString overlapsForTest(int w);
    QString headerForTest();
    QString settleForTest(int ms);
    QString regionNoteForTest() { return contextBar_ ? contextBar_->hintForTest() : QString(); }
    QString contextForTest() { waitIdleForTest(); syncFileControls(); return contextBar_->describeForTest(); }
    QString findForTest(const QString& pattern);
    QString fileDetailsForTest();
    QString columnWindowForTest();
    QString longCellsForTest(const QString& pattern);
    std::pair<int, int> hscrollForTest(int value);
    QString referenceForTest(const QString& fasta);
    QString buildIndexForTest(const QString& region);
    QString fullPassForTest(qint64 rows, qint64 bytes, bool answer);
    QString cancelForTest(int ms);
    QString gotoForTest(int row, int frozen);
    QString streamForTest();
    const char* scrollModeForTest() const;
    void setExpandForTest(bool on);
    void dumpMenusForTest() const;
    int dumpShortcutsForTest() const;
    void runForTest(const QString& steps);
    void zoomForTest(const QString& steps);
    void settingsForTest(const QString& steps);
    QString colWidthsForTest();
    QString cellFilterForTest(const QString& spec, bool exclude);
    void headerSortForTest(const QString& clicks);
    bool selectForTest(int r0, int c0, int r1, int c1);
    QString copyAsForTest(const QString& fmt);
    QString exportSelectionForTest(const QString& out, qint64* rows);
    QString openUrlStateForTest() const;
    QString filterHistoryForTest(const QStringList& exprs, const QString& saveAs);
    QString reloadForTest(const QString& spec, const QString& line);
    void dumpViewStatesForTest();
    void saveSessionForTest() { waitIdleForTest(); saveSession(); }
    QString freezeForTest(int n, int width);
    QString seqRenderForTest();
    QString ggCommandForTest(int row);
    void dumpPaletteForTest(const QString& query);
    void dumpHelpForTest();
    void dumpTabLabelsForTest();
    static void dumpOpenFiltersForTest();
    qint64 toggleTypesForTest();
};
