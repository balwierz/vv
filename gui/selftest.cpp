// vvg's headless self-tests: VVG_SELFTEST=1 checks the model on one file,
// VVG_WINTEST=1 builds the window offscreen, opens the files and runs the
// checks the other VVG_* variables ask for. CI drives both.
#include "selftest.h"

// Deterministic, font-free self-check of the shared column-width planner. Run
// from VVG_SELFTEST so a regression in plan_column_widths fails CI. Returns true
// on success.
static bool checkWidthPlan() {
    auto eq = [](const std::vector<int>& got, std::vector<int> want,
                 const char* name) {
        if (got != want) {
            std::fprintf(stderr, "widthplan FAIL %s: got", name);
            for (int x : got) std::fprintf(stderr, " %d", x);
            std::fprintf(stderr, ", want");
            for (int x : want) std::fprintf(stderr, " %d", x);
            std::fprintf(stderr, "\n");
            return false;
        }
        return true;
    };
    bool ok = true;
    {   // p95 excludes a 5% long tail (95x20 + 5x100 -> 20, not the max, not the cap).
        std::vector<int> col; col.assign(95, 20); col.insert(col.end(), 5, 100);
        ok &= eq(plan_column_widths({col}, {}, 0, WidthPlanOptions{}), {20}, "tail");
    }
    {   // A wide/prose column is capped at c_max (50).
        std::vector<int> col; for (int v = 30; v < 130; ++v) col.push_back(v);
        ok &= eq(plan_column_widths({col}, {}, 0, WidthPlanOptions{}), {50}, "cap");
    }
    {   // Over budget: max-min fair water-filling truncates the widest equally.
        WidthPlanOptions o; o.c_max = 200;
        ok &= eq(plan_column_widths({{40},{60}}, {4,4}, 60, o), {30,30}, "waterfill");
    }
    {   // Fits within the viewport: everyone keeps their desired width.
        ok &= eq(plan_column_widths({{10},{10}}, {4,4}, 100, WidthPlanOptions{}),
                 {10,10}, "fits");
    }
    {   // Even the floors overflow: fall back to floors (scroll), never below.
        ok &= eq(plan_column_widths({{40},{40}}, {30,30}, 40, WidthPlanOptions{}),
                 {30,30}, "floors");
    }
    return ok;
}

// Deterministic check of the Copy-as-vv-command quoting and assembly. Run from
// VVG_SELFTEST. Returns true on success.
static bool checkVvCommand() {
    bool ok = true;
    auto eq = [&](const QString& got, const char* want) {
        if (got != QString::fromUtf8(want)) {
            std::fprintf(stderr, "vvcommand FAIL: got [%s], want [%s]\n",
                         got.toUtf8().constData(), want);
            ok = false;
        }
    };
    eq(shellQuote(QStringLiteral("/data/x.bam")), "/data/x.bam");
    eq(shellQuote(QStringLiteral("")), "''");
    eq(shellQuote(QStringLiteral("a b")), "'a b'");
    eq(shellQuote(QStringLiteral("it's")), "'it'\\''s'");
    eq(shellQuote(QStringLiteral("$HOME*")), "'$HOME*'");
    VvCommandSpec s;
    s.path = QStringLiteral("/d/my file.vcf.gz");
    eq(vvCommandLine(s), "vv '/d/my file.vcf.gz'");
    s.region = QStringLiteral("chr1:100-200");
    s.ncbi = true; s.slop = 50; s.gtStats = true;
    s.filter = QStringLiteral("AF > 0.05 and FILTER == \"PASS\"");
    s.sort = {{QStringLiteral("POS"), true}};
    s.select = QStringList{QStringLiteral("CHROM"), QStringLiteral("POS"), QStringLiteral("AF")};
    eq(vvCommandLine(s), "vv -r chr1:100-200 --coords NCBI --slop 50 --gt-stats "
                         "--filter 'AF > 0.05 and FILTER == \"PASS\"' --sort POS:desc "
                         "--select CHROM,POS,AF '/d/my file.vcf.gz'");
    VvCommandSpec t;
    t.path = QStringLiteral("a.h5ad"); t.tab = QStringLiteral("obs");
    t.sort = {{QStringLiteral("t:0"), false}};
    eq(vvCommandLine(t), "vv --tab obs --sort t:0:asc a.h5ad");
    t.sort = {{QStringLiteral("cell_type"), false}, {QStringLiteral("n_genes"), true}};
    eq(vvCommandLine(t), "vv --tab obs --sort cell_type --sort n_genes:desc a.h5ad");
    {
        const Config c = vvCommandConfig(t);
        eq(QString::fromStdString(c.sort_col + "|" + c.sort_then.at(0).col) +
               (c.sort_then.at(0).desc ? "|desc" : "|asc"), "cell_type|n_genes|desc");
    }
    t.contigs = true; t.region = QStringLiteral("chr1"); t.sort.clear();
    t.expand = QStringLiteral("INFO");      // --contigs takes no --expand
    eq(vvCommandLine(t), "vv --tab obs --contigs a.h5ad");
    VvCommandSpec g;
    g.path = QStringLiteral("genes.gff3.gz"); g.expand = QStringLiteral("attributes");
    g.filter = QStringLiteral("gene_type == \"lncRNA\"");
    eq(vvCommandLine(g), "vv --expand attributes --filter 'gene_type == \"lncRNA\"' genes.gff3.gz");
    // Layouts: only a non-default one is written.
    VvCommandSpec l;
    l.path = QStringLiteral("c.vcf"); l.samples = QStringLiteral("struct"); l.matrix = QStringLiteral("wide");
    eq(vvCommandLine(l), "vv c.vcf");
    l.samples = QStringLiteral("long");
    eq(vvCommandLine(l), "vv --samples long c.vcf");
    l.path = QStringLiteral("a.h5ad"); l.samples.clear(); l.matrix = QStringLiteral("long");
    eq(vvCommandLine(l), "vv --matrix long a.h5ad");
    if (vvCommandConfig(l).matrix != "long") { std::fprintf(stderr, "vvcommand FAIL: config matrix\n"); ok = false; }
    return ok;
}

// The first JSON tree tab, made current; null when there is none.
MainWindow::JsonTab* MainWindow::showJsonTabForTest() {
    for (const auto& t : tabList_)
        if (t->json) { tabs_->setCurrentWidget(t->page); return t->json.get(); }
    return nullptr;
}

// Self-test: Find in the JSON tree tab, wait for the scan, print the
// selected path and the number of highlighted rows on screen.
void MainWindow::jsonFindForTest(const QString& q, bool forward) {
    JsonTab* jt = activeJsonTab();
    if (!jt) jt = showJsonTabForTest();
    if (!jt) { std::printf("json-find: no tree tab\n"); return; }
    findEdit_->setText(q);
    doJsonFind(jt, forward);
    while (jt->searching()) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QCoreApplication::processEvents();
    const QModelIndex cur = jt->view->currentIndex();
    std::printf("json-find '%s' %s -> %s%s\n", q.toLocal8Bit().constData(), forward ? "fwd" : "back",
                cur.isValid() ? jt->model->path(cur).toLocal8Bit().constData() : "(none)",
                statusBar()->currentMessage().contains(QStringLiteral("no match")) ? " (no match)"
                : statusBar()->currentMessage().contains(QStringLiteral("wrapped")) ? " (wrapped)" : "");
}

// Self-test: in the active JSON tree tab, select `path` (expanding to it)
// and print it; with `table`, open the records there as a table tab.
void MainWindow::jsonTreeForTest(const QString& path, bool table) {
    JsonTab* jt = activeJsonTab();
    if (!jt) jt = showJsonTabForTest();
    if (!jt) { std::printf("json-tree: no tree tab\n"); return; }
    QModelIndex at = jt->model->index(0, 0);
    jt->view->expand(at);
    if (!path.isEmpty() && path != QStringLiteral(".")) {
        at = findJsonPath(jt, path);
        if (!at.isValid()) { std::printf("json-tree: no %s\n", path.toLocal8Bit().constData()); return; }
    }
    jt->view->setCurrentIndex(at);
    std::printf("json-tree path=%s type=%s children=%d value=%s\n",
                jt->model->path(at).toLocal8Bit().constData(),
                jt->model->index(at.row(), JsonTreeModel::Type, at.parent()).data().toString().toLocal8Bit().constData(),
                jt->model->rowCount(at),
                jt->model->index(at.row(), JsonTreeModel::Value, at.parent()).data().toString().left(60).toLocal8Bit().constData());
    if (table) {
        openRecordsTable(jt, at);
        // VVG_TREE_TABLE=close: the tree tab goes while the table still reads
        // the file the tree has mapped.
        if (qgetenv("VVG_TREE_TABLE") == "close")
            for (int i = 0; i < tabs_->count(); ++i)
                if (tabAt(i) && tabAt(i)->json.get() == jt) { closeTab(i); break; }
        waitIdleForTest();
        std::printf("json-tree table: tabs=%d rows=%d cols=%d label=%s\n", tabs_->count(),
                    activeModel() ? activeModel()->rowCount() : -1,
                    activeModel() ? activeModel()->columnCount() : -1,
                    activeModel() ? activeModel()->tabLabel().c_str() : "");
    }
}

// Print every open tab's materialised dimensions — used by the self-test to
// confirm dense 2-D matrices are previewed (row/col capped) rather than
// fully densified.
void MainWindow::dumpTabDims() {
    materializeAllTabs();
    waitIdleForTest();
    for (const auto& t : tabList_)
        if (auto* m = t->model) std::printf("tab '%s' rows=%d cols=%d footer=%s\n",
                    m->tabLabel().c_str(),
                    m->rowCount(), m->displayColumnCount(),
                    m->footer().toStdString().c_str());
}

// Drive the *async* filter end-to-end for the self-test: launch it, pump the
// event loop until the worker's result is installed, return the row count.
int MainWindow::applyFilterAsyncForTest(const QString& expr) {
    auto* m = activeModel();
    if (!m) return -1;
    FilterExpr fx; std::string e;
    if (!parse_filter_expr(expr.toStdString(), *m->schema(), &fx, &e))
        return -2;
    m->setFilterAsync(fx, expr);
    for (int guard = 0; m->isComputing() && guard < 2000000; ++guard)
        QCoreApplication::processEvents();
    return (int)m->viewRows();
}

// Window self-test of superseded jobs: a filter, then a sort started
// before the filter finished (the filter job is cancelled; the sort queues
// behind it on the source's owner thread, filtered or not as the model
// holds it). Prints the rows and the first cell. Then a filter, a sort and
// a find started back to back, and the tab closed while they run: the
// jobs stop at their next chunk and nothing is delivered to the closed tab.
QString MainWindow::raceForTest(const QString& expr) {
    auto* m = activeModel();
    if (!m) return QStringLiteral("no model");
    FilterExpr fx; std::string e;
    if (!parse_filter_expr(expr.toStdString(), *m->schema(), &fx, &e))
        return QStringLiteral("bad filter: ") + QString::fromStdString(e);
    m->setFilterAsync(fx);
    m->sortAsyncByDisplayColumn(0, Qt::DescendingOrder);
    for (int guard = 0; m->isComputing() && guard < 2000000; ++guard)
        QCoreApplication::processEvents();
    QString out;
    {
        ArrowTableModel::SyncReads now(m);
        out = QStringLiteral("rows=%1 first=%2")
            .arg(m->viewRows()).arg(m->data(m->index(0, 0), Qt::DisplayRole).toString());
    }
    m->setFilterAsync(fx);
    m->sortAsyncByDisplayColumn(0, Qt::AscendingOrder);
    m->findAsync(QRegularExpression(QStringLiteral(".")));
    closeTab(tabs_->currentIndex());
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 300) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return out + QStringLiteral(" closed tabs=%1").arg(tabs_->count());
}

// Window self-test: put the cursor on (row, col) and report the detail
// dock (row shown, its first two values, whether the value items were
// reused).
QString MainWindow::detailForTest(int row, int col) {
    auto* v = activeView();
    if (!v || !detail_) return QStringLiteral("no view");
    QTableWidgetItem* before = detail_->item(0, 1);
    v->selectionModel()->setCurrentIndex(v->model()->index(row, col),
                                         QItemSelectionModel::ClearAndSelect);
    waitIdleForTest();            // the row's chunk arrives, the dock refills
    QTableWidgetItem* first = detail_->item(0, 1);
    QStringList vals;
    for (int r = 0; r < std::min(2, detail_->rowCount()); ++r)
        vals << (detail_->item(r, 1) ? detail_->item(r, 1)->text() : QString());
    return QStringLiteral("row=%1 rows=%2 values=%3 reused=%4")
        .arg(detailRow_).arg(detail_->rowCount())
        .arg(vals.join(QLatin1Char(',')))
        .arg(before && before == first ? 1 : 0);
}

// Window self-test: put the cursor in column `col`, show its Column-tab
// summary (scanning on the worker, or Compute for a tab that cannot be
// re-read) and return what the panel shows.
QString MainWindow::columnStatsForTest(int col) {
    waitIdleForTest();
    auto* v = activeView();
    if (!v) return QStringLiteral("no view");
    showColumnTab();
    v->selectionModel()->setCurrentIndex(v->model()->index(0, col),
                                         QItemSelectionModel::ClearAndSelect);
    return waitColumnStatsForTest();
}

QString MainWindow::sliceForTest(int delta) {
    auto sum = [this] {
        const QString s = columnStatsForTest(0);
        return s.section(QStringLiteral("sum="), 1).section(QLatin1Char(' '), 0, 0);
    };
    const QString before = sum();
    stepSlice(delta);
    const QString after = sum(), cmd = commandForActiveTab().section(QLatin1Char(' '), 0, -2);
    reloadFile(activeTab()->fileId);
    return QStringLiteral("sum=%1 then=%2 cmd=[%3] reloaded=%4").arg(before, after, cmd, sum());
}

// As columnStatsForTest, then a click on the Compute button when the
// Column tab offers it.
QString MainWindow::computeColumnStatsForTest(int col) {
    const QString first = columnStatsForTest(col);
    if (!first.endsWith(QLatin1Char(']'))) return first;
    computeColumnStatsRequested();
    return waitColumnStatsForTest();
}

QString MainWindow::waitColumnStatsForTest() {
    refreshColumnStats(true);
    QElapsedTimer t;
    t.start();
    while (statsProg_ && t.elapsed() < 60000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(5);
    }
    auto* m = activeModel();
    if (m && !activeTab()->reopen && !colPanel_->summary()) {
        computeColumnStatsHere();
        return QStringLiteral("(here) ") + colPanel_->describeForTest();
    }
    return colPanel_->describeForTest();
}

// Fixed geometry for the location checks, independent of fonts:
// 100-px columns in a 200-px view.
void MainWindow::fixGeometryForTest(QTableView* v) {
    for (int c = 0; c < v->model()->columnCount(); ++c)
        v->horizontalHeader()->resizeSection(c, 100);
    v->resize(200, 300);
    // A view never shown lays out its header only when asked: its columns
    // arrived (async model) after it was created with none, and a hidden
    // widget gets no resize event, so the header's viewport stays empty.
    QMetaObject::invokeMethod(v, "updateGeometries", Qt::DirectConnection);
    QResizeEvent re(v->horizontalHeader()->size(), QSize());
    QCoreApplication::sendEvent(v->horizontalHeader(), &re);
    QCoreApplication::processEvents();
}

// Window self-test: cursor in column 0, then a mouse click on the header
// of column `col` (scrolled into view first, as a user sees it). Prints
// the sort column, the cursor column after the sort and the Column tab.
QString MainWindow::headerClickForTest(int col) {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m || col < 0 || col >= m->displayColumnCount()) return QStringLiteral("no column");
    showColumnTab();
    fixGeometryForTest(v);
    v->selectionModel()->setCurrentIndex(m->index(0, 0), QItemSelectionModel::ClearAndSelect);
    v->scrollTo(m->index(0, col));
    QHeaderView* h = v->horizontalHeader();
    const QPointF at(h->sectionViewportPosition(col) + h->sectionSize(col) / 2.0, h->height() / 2.0);
    for (QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent ev(t, at, h->viewport()->mapToGlobal(at), Qt::LeftButton,
                       t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(h->viewport(), &ev);
    }
    for (int g = 0; m->isComputing() && g < 2000000; ++g) QCoreApplication::processEvents();
    const QModelIndex cur = v->currentIndex();
    const QString stats = waitColumnStatsForTest();   // before the title: it sets it
    return QStringLiteral("sort=%1 cursor=%2,%3 title=%4 where=%5 %6")
        .arg(m->sortColumn()).arg(cur.row()).arg(cur.column())
        .arg(colPanel_->titleForTest(), colPanel_->locationForTest(), stats);
}

// Window self-test: cursor in column `col`, the view scrolled back to
// its left edge, then the Column tab's "show in table". Prints the
// location before and after, and the column's position in the view.
QString MainWindow::showColumnForTest(int col) {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m || col < 0 || col >= m->displayColumnCount()) return QStringLiteral("no column");
    fixGeometryForTest(v);
    v->selectionModel()->setCurrentIndex(m->index(0, col), QItemSelectionModel::ClearAndSelect);
    v->horizontalScrollBar()->setValue(0);
    updateColumnLocation();
    const QString before = colPanel_->locationForTest();
    emit colPanel_->showColumnRequested();
    const int x = v->columnViewportPosition(col);
    return QStringLiteral("before=%1 after=%2 x=%3 visible=%4")
        .arg(before, colPanel_->locationForTest()).arg(x)
        .arg(x >= 0 && x + v->columnWidth(col) <= v->viewport()->width() ? 1 : 0);
}

// Window self-test: select the block (r0, c0)-(r1, c1) and return the
// status bar's selection summary.
QString MainWindow::selectionSummaryForTest(int r0, int c0, int r1, int c1) {
    waitIdleForTest();
    auto* v = activeView();
    if (!v) return QStringLiteral("no view");
    QItemSelection sel(v->model()->index(r0, c0), v->model()->index(r1, c1));
    v->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
    updateSelectionSummary();
    return selSum_->isVisible() || !selSum_->text().isEmpty() ? selSum_->text()
                                                              : QStringLiteral("(none)");
}

// Drive the *async* find end-to-end: scan off-thread, pump until the match
// list is installed, return the number of matches.
qint64 MainWindow::findAsyncForTest(const QString& pattern) {
    auto* m = activeModel();
    if (!m) return -1;
    m->findAsync(QRegularExpression(pattern,
                                    QRegularExpression::CaseInsensitiveOption));
    for (int guard = 0; m->isComputing() && guard < 2000000; ++guard)
        QCoreApplication::processEvents();
    return m->findMatchCount();
}

// Programmatic region query for the self-test / future scripting: sets
// the format options of the active tab's file and re-opens it.
void MainWindow::applyRegionQuery(const QString& region, bool ncbi,
                                  int slop, bool pileup,
                                  const QString& tags, bool gtStats,
                                  bool contigs, const QString& samples,
                                  const QString& matrix) {
    const OpenFile* f = activeFile();
    if (!f) return;
    reopenFile(f->id, withQuery(f->opts, region, ncbi, slop, pileup, tags, gtStats,
                                contigs, samples, matrix));
}

// Headless export (VVG_WINTEST + VVG_EXPORT): start the export of the
// active tab and pump the event loop until it finishes; with
// cancelAfterRows >= 0, cancel once more rows than that are written.
// Returns "" or the error, and the rows written.
QString MainWindow::exportActiveForTest(const QString& out, qint64* rows,
                                        qint64 cancelAfterRows) {
    VvCommandSpec s;
    if (!specForActiveTab(&s)) return QStringLiteral("no tab");
    ExportFormat f;
    if (!exportFormatForPath(out, &f)) return QStringLiteral("unknown extension");
    startExport(s, out, f);
    while (exportWatcher_) {
        if (cancelAfterRows >= 0 && exportProgress_ &&
            exportProgress_->rows.load() > cancelAfterRows)
            exportProgress_->cancel = true;          // as the Cancel button
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
    }
    *rows = lastExportRows_;
    return lastExportError_;
}

bool MainWindow::hideActiveColumnForTest(const QString& column) {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return false;
    for (int c = 0; c < m->displayColumnCount(); ++c)
        if (m->columnName(c) == column) { v->setColumnHidden(c, true); return true; }
    return false;
}

// Window self-test of the asynchronous reads: for each "row:col" of `spec`,
// ask the active tab for the cell (a chunk not loaded shows "…" and is
// requested), wait, and print what it shows then. ticks= counts a 50-ms
// UI timer meanwhile: the UI keeps running while chunks are read.
QString MainWindow::cellsForTest(const QString& spec) {
    waitIdleForTest();
    auto* m = activeModel();
    if (!m) return QStringLiteral("no model");
    int ticks = 0;
    QTimer tick;
    connect(&tick, &QTimer::timeout, this, [&ticks] { ++ticks; });
    tick.start(50);
    QStringList out;
    for (const QString& rc : spec.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QStringList p = rc.split(QLatin1Char(':'));
        if (p.size() != 2) continue;
        const QModelIndex idx = m->index(p[0].toInt(), p[1].toInt());
        const QString before = m->data(idx, Qt::DisplayRole).toString();
        waitIdleForTest();
        out << QStringLiteral("%1=%2%3").arg(rc, m->data(idx, Qt::DisplayRole).toString(),
                                              before == QStringLiteral("\u2026") ? QString()
                                                                                   : QStringLiteral("(cached)"));
    }
    return out.join(QLatin1Char(' ')) + QStringLiteral(" ticks=%1").arg(ticks);
}

// Window self-test: show tab `i` and close it at once, while its schema
// is still being read (with VVG_TEST_READ_DELAY_MS); the read finishes on
// the owner thread and is not delivered.
QString MainWindow::closeLoadingForTest(int i) {
    tabs_->setCurrentIndex(i);
    auto* m = activeModel();
    const bool loading = m && !m->isReady();
    closeTab(tabs_->currentIndex());
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 800) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return QStringLiteral("loading=%1 tabs=%2").arg(loading ? 1 : 0).arg(tabs_->count());
}

// Window self-test: show tab `i` and at once, while its schema is read,
// enter a filter and a find. Then the rows, the filter and the cell found.
QString MainWindow::earlyInputForTest(int i, const QString& filter, const QString& find) {
    tabs_->setCurrentIndex(i);
    const auto* m0 = activeModel();
    const bool loading = m0 && !m0->isReady();
    filterEdit_->setText(filter);
    applyFilter();
    findEdit_->setText(find);
    doFind(true);
    waitIdleForTest();
    auto* m = activeModel();
    if (!m) return QStringLiteral("no table");
    const QModelIndex at = activeView()->currentIndex();
    ArrowTableModel::SyncReads now(m);
    return QStringLiteral("loading=%1 rows=%2 filter=%3 found=%4").arg(loading ? 1 : 0).arg(m->rowCount())
        .arg(m->filterText(), at.isValid() ? m->data(at, Qt::DisplayRole).toString() : QString());
}

// Window self-test: filter by `first`, then start a filter by `second`
// and a sort, and cancel: what the box, the header and the view state say.
QString MainWindow::cancelStateForTest(const QString& first, const QString& second) {
    waitIdleForTest();
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("no table");
    useFilter(first);
    waitIdleForTest();
    std::promise<void> gate;
    m->postToOwnerForTest([f = gate.get_future().share()] { f.wait(); });
    useFilter(second);
    setSortKeys(m, v, {{0, Qt::AscendingOrder}}, /*ask=*/false);
    m->cancelRecompute();
    gate.set_value();
    waitIdleForTest();
    const TabViewState st = captureViewState(tabs_->currentIndex());
    return QStringLiteral("rows=%1 box=%2 state=%3 keys=%4 mark=%5").arg(m->rowCount())
        .arg(filterEdit_->text(), st.filter).arg(st.sort.size())
        .arg(v->horizontalHeader()->isSortIndicatorShown() ? 1 : 0);
}

// Window self-test, after freezeForTest: the frozen columns after a
// resize, a zoom, a hide and a move in the table's header.
QString MainWindow::freezeFollowForTest() {
    auto* v = dynamic_cast<TableView*>(activeView());
    if (!v || !v->frozenColumns()) return QStringLiteral("nothing frozen");
    auto same = [v] {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 150) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        int vis = 0;
        for (; vis < v->horizontalHeader()->count(); ++vis)
            if (!v->isColumnHidden(v->horizontalHeader()->logicalIndex(vis))) break;
        const int c = v->horizontalHeader()->logicalIndex(vis);
        return v->frozenLogical().value(0, -1) == c && v->frozenView()->columnWidth(c) == v->columnWidth(c) ? 1 : 0;
    };
    const int c = v->frozenLogical().value(0);
    v->setColumnWidth(c, v->columnWidth(c) + 37);
    QString out = QStringLiteral("resize=%1").arg(same());
    setZoom(150);
    out += QStringLiteral(" zoom=%1").arg(same());
    v->setColumnHidden(c, true);
    out += QStringLiteral(" hide=%1").arg(same());
    v->horizontalHeader()->moveSection(v->horizontalHeader()->count() - 1, 0);
    return out + QStringLiteral(" move=%1").arg(same());
}

// Window self-test: the file changes (`line` appended) while a header's
// menu is open and files are read again by themselves. The tab is
// replaced after the menu closes, not under it.
QString MainWindow::menuReloadForTest(const QString& line) {
    waitIdleForTest();
    const QPointer<ArrowTableModel> m(activeModel());
    auto* v = dynamic_cast<TableView*>(activeView());
    const OpenFile* f = activeFile();
    if (!m || !v || !f) return QStringLiteral("no table");
    reloadChanged_ = true;
    const QString path = f->path;
    show();
    bool open = false, kept = false;
    QTimer::singleShot(100, this, [&] {
        QFile file(path);
        if (file.open(QIODevice::Append)) file.write((line + QLatin1Char('\n')).toUtf8());
        file.close();
        checkChangedFiles();
        QTimer::singleShot(600, this, [&] {
            open = QApplication::activePopupWidget() != nullptr;
            kept = !m.isNull();
            if (auto* p = QApplication::activePopupWidget()) p->close();
        });
    });
    headerMenu(m, v, v->horizontalHeader(), QPoint(5, 5));
    QElapsedTimer t;
    t.start();
    while (m && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    waitIdleForTest();
    return QStringLiteral("open=%1 kept=%2 replaced=%3 rows=%4").arg(open ? 1 : 0).arg(kept ? 1 : 0)
        .arg(m ? 0 : 1).arg(activeModel() ? activeModel()->rowCount() : -1);
}

// The self-test reads values right after an action; with reads on the
// owner thread, pump events until every built tab has its schema, no job
// and no chunk in flight (the view's requests included), up to 30 s.
void MainWindow::waitIdleForTest() {
    QElapsedTimer t;
    t.start();
    auto busy = [this] {
        for (const auto& t : tabList_)
            if (const auto* m = t->model; m && (!m->isReady() || m->isComputing() || m->hasPendingReads())) return true;
        for (const auto& t : tabList_) if (t->plot && t->plot->busy()) return true;
        return false;
    };
    do QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    while (busy() && t.elapsed() < 30000);
}

// Self-test: steps on the active tab, "name=argument" separated by ';'.
// `show` prints the view: rows, cursor, the cursor row's first cell, the
// Filter box, the slice, lines of the Row page, whether the file goes on.
QString MainWindow::stepsForTest(const QString& steps) {
    waitIdleForTest();
    QStringList out;
    for (const QString& step : steps.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString key = step.section(QLatin1Char('='), 0, 0), arg = step.section(QLatin1Char('='), 1);
        const auto num = [&](int i) { return arg.section(QLatin1Char(','), i, i).toInt(); };
        if (key == QLatin1String("status")) {
            out << QStringLiteral("status=") + statusBar()->currentMessage();
            continue;
        }
        if (JsonTab* jt = activeJsonTab()) {
            if (key == QLatin1String("at")) {
                if (const QModelIndex i = findJsonPath(jt, arg); i.isValid()) jt->view->setCurrentIndex(i);
            } else if (key == QLatin1String("rewrite")) {
                QFile f(jt->path);
                if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(arg.toUtf8());
            } else if (key == QLatin1String("reload")) {
                reloadAct_->trigger();
            } else if (key == QLatin1String("show")) {
                const QModelIndex i = jt->view->currentIndex();
                out << QStringLiteral("tabs=%1 at=%2 value=%3").arg(tabs_->count())
                           .arg(jt->model->path(i), jt->model->valueText(i));
            }
            continue;
        }
        auto* m = activeModel();
        auto* v = activeView();
        if (!m || !v) { out << QStringLiteral("no table"); break; }
        if (key == QLatin1String("filter") || key == QLatin1String("filternow")) {
            filterEdit_->setText(arg);
            applyFilter();
            if (key.endsWith(QLatin1String("now"))) continue;        // the job still runs
        } else if (key == QLatin1String("cancel")) {
            m->cancelRecompute();
        } else if (key == QLatin1String("sort")) {
            sortActiveByName(arg, true);
        } else if (key == QLatin1String("slice") || key == QLatin1String("slicenow")) {
            stepSlice(arg.toInt());
            if (key.endsWith(QLatin1String("now"))) continue;
        } else if (key == QLatin1String("cursor")) {
            v->setCurrentIndex(m->index(num(0), num(1)));
        } else if (key == QLatin1String("find")) {
            findEdit_->setText(arg);
            doFind(true);
        } else if (key == QLatin1String("goto")) {
            goToRowNumber(m, v, arg.toLongLong());
        } else if (key == QLatin1String("hide")) {
            hideActiveColumnForTest(arg);
        } else if (key == QLatin1String("only") || key == QLatin1String("exclude")) {
            // Filter to / Exclude the values of column 0 in rows a to b.
            QList<QModelIndex> cells;
            for (int r = num(0); r <= num(1); ++r) cells << m->index(r, 0);
            applyCellFilter(m, cells, key == QLatin1String("exclude"));
        } else if (key == QLatin1String("copy")) {
            selectForTest(num(0), num(1), num(2), num(3));
            copySelectionAs(CopyFormat::Tsv, false);
            out << QStringLiteral("copy=") + QApplication::clipboard()->text();
        } else if (key == QLatin1String("end")) {
            // Read on as scrolling down does, up to the load budget.
            while (m->canFetchMore({}) || m->isFetching()) {
                if (!m->isFetching()) m->fetchMore({});
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            }
            syncFileControls();
        }
        waitIdleForTest();
        if (key != QLatin1String("show")) continue;
        const QModelIndex cur = v->currentIndex();
        ArrowTableModel::SyncReads now(m);
        out << QStringLiteral("rows=%1 at=%2,%3 cell=%4 filter=[%5] slice=%6 detail=%7 more=%8")
                   .arg(m->rowCount()).arg(cur.row()).arg(cur.column())
                   .arg(m->index(cur.isValid() ? cur.row() : 0, 0).data().toString(), filterEdit_->text().left(60))
                   .arg(m->tabTraits().slices ? m->tabTraits().slice : -1).arg(detail_->rowCount())
                   .arg(contextBar_->partialShownForTest());
    }
    return out.join(QLatin1Char('\n'));
}

// The active obsm tab's plot, driven by ';'-separated steps.
QString MainWindow::plotForTest(const QString& steps) {
    waitIdleForTest();
    if (!activePlot()) {
        if (!plotAct_->isEnabled()) return QStringLiteral("not offered");
        plotAct_->trigger();
    }
    QStringList out;
    for (const QString& step : steps.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        EmbeddingView* p = activePlot();
        const QString key = step.section(QLatin1Char('='), 0, 0), arg = step.section(QLatin1Char('='), 1);
        if (key == QLatin1String("open")) { plotEmbedding(); p = activePlot(); }
        if (key == QLatin1String("tab")) { tabs_->setCurrentIndex(arg.toInt()); waitIdleForTest(); continue; }
        if (key == QLatin1String("filter")) { applyFilterAsyncForTest(arg); continue; }
        if (key == QLatin1String("sort")) { sortActiveByName(arg, true); waitIdleForTest(); continue; }
        if (key == QLatin1String("gobusy")) {
            // "tab,cell,filter": a double click while tab's filter still runs.
            const int plotAt = tabs_->currentIndex();
            tabs_->setCurrentIndex(arg.section(QLatin1Char(','), 0, 0).toInt());
            waitIdleForTest();
            filterEdit_->setText(arg.section(QLatin1Char(','), 2));
            applyFilter();
            const bool busy = activeModel() && activeModel()->isComputing();
            tabs_->setCurrentIndex(plotAt);
            showCell(p, arg.section(QLatin1Char(','), 1, 1).toInt(), true);
            waitIdleForTest();
            auto* v = activeView();
            out << QStringLiteral("gobusy busy=%1 tab=%2 cell=%3").arg(busy).arg(tabs_->label(tabs_->currentIndex()),
                       v && v->currentIndex().isValid()
                           ? v->model()->index(v->currentIndex().row(), 0).data().toString() : QStringLiteral("none"));
            continue;
        }
        if (!p) { out << QStringLiteral("no plot"); break; }
        if (key != QLatin1String("cancel")) waitIdleForTest();
        PointCanvas* c = p->canvas();
        if (key == QLatin1String("show")) out << p->describeForTest();
        else if (key == QLatin1String("column")) { if (!p->colorByColumn(arg)) out << QStringLiteral("no column"); }
        else if (key == QLatin1String("gene")) { if (!p->colorByGene(arg)) out << QStringLiteral("no gene"); }
        else if (key == QLatin1String("cancel")) p->cancel();
        else if (key == QLatin1String("highlight")) p->highlightForTest(arg.toInt());
        else if (key == QLatin1String("zoom")) c->zoomAt(QPointF(c->width() / 2.0, c->height() / 2.0), arg.toDouble());
        else if (key == QLatin1String("fit")) c->fit();
        else if (key == QLatin1String("label")) out << QStringLiteral("tab=%1").arg(tabs_->label(tabs_->currentIndex()));
        else if (key == QLatin1String("reload")) { reloadFile(fileOfTab(tabs_->currentIndex())); }
        else if (key == QLatin1String("close")) { closeTab(tabs_->currentIndex()); reopenClosedTab(); }
        else if (key == QLatin1String("status")) out << QStringLiteral("status=%1").arg(statusBar()->currentMessage());
        else if (key == QLatin1String("ink")) {
            // The pixels a cell's colour covers, and the cell found at the
            // place of every cell (the one on top there may be another).
            const QImage im = c->imageForTest();
            const QRgb back = c->palette().color(QPalette::Base).rgb();
            qint64 ink = 0, found = 0;
            for (int y = 0; y < im.height(); ++y)
                for (int x = 0; x < im.width(); ++x) ink += im.pixel(x, y) != back;
            const size_t n = c->xs().size();
            for (size_t i = 0; i < n; ++i) {
                const qint64 at = c->pointAt(c->toWidget(c->xs()[i], c->ys()[i]));
                found += at >= 0 && std::hypot((c->xs()[(size_t)at] - c->xs()[i]) * c->scale(),
                                               (c->ys()[(size_t)at] - c->ys()[i]) * c->scale()) <= 6;
            }
            out << QStringLiteral("ink=%1 found=%2").arg(ink > 0 ? QStringLiteral("yes") : QStringLiteral("no")).arg(found);
        } else if (key == QLatin1String("click") || key == QLatin1String("go")) {
            // A real click on the cell; `go`: a double click.
            const size_t i = (size_t)arg.toInt();
            c->imageForTest();
            const QPointF at = c->toWidget(c->xs().at(i), c->ys().at(i));
            const auto send = [&](QEvent::Type t, Qt::MouseButtons b) {
                QMouseEvent e(t, at, c->mapToGlobal(at), Qt::LeftButton, b, Qt::NoModifier);
                QCoreApplication::sendEvent(c, &e);
            };
            send(QEvent::MouseButtonPress, Qt::LeftButton);
            send(QEvent::MouseButtonRelease, Qt::NoButton);
            if (key == QLatin1String("go")) send(QEvent::MouseButtonDblClick, Qt::LeftButton);
            waitIdleForTest();
            QStringList row;
            for (int r = 0; detail_ && r < std::min(3, detail_->rowCount()); ++r)
                row << detail_->item(r, 0)->text() + QLatin1Char('=') + detail_->item(r, 1)->text();
            out << QStringLiteral("cell tab=%1 %2").arg(tabs_->label(tabs_->currentIndex()), row.join(QLatin1Char(' ')));
            if (key == QLatin1String("go")) break;       // on the obs tab now
        } else if (key == QLatin1String("png")) {
            waitIdleForTest();
            grab().save(arg);
        } else if (key == QLatin1String("ms")) {
            std::vector<qint64> ns;
            for (int i = 0; i < 9; ++i) ns.push_back(c->renderNsForTest());
            std::sort(ns.begin(), ns.end());
            out << QStringLiteral("ms=%1").arg((double)ns[4] / 1e6, 0, 'f', 1);
        }
    }
    waitIdleForTest();
    return out.join(QStringLiteral("\nplot "));
}

int MainWindow::activeRowsForTest() {
    waitIdleForTest();
    const auto* m = activeModel();
    return m ? m->rowCount() : -1;
}

int  MainWindow::builtTabsForTest() const {
    int n = 0;
    for (const auto& t : tabList_) n += t->model != nullptr;
    return n;
}

// Window self-test: shown at `w` px wide, do any two controls of the
// toolbar or of the strip under the tab bar overlap, or leave the window?
QString MainWindow::overlapsForTest(int w) {
    show();
    resize(w, 600);
    for (int i = 0; i < 20; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    int overlaps = 0;
    auto check = [&](QWidget* host) {
        QList<QRect> boxes;
        for (QWidget* c : host->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (!c->isVisible() || c->objectName() == QLatin1String("qt_toolbar_ext_button")) continue;
            if (qobject_cast<QMenu*>(c)) continue;
            const QRect g = c->geometry();
            if (g.isEmpty()) continue;
            for (const QRect& b : boxes) overlaps += b.intersects(g);
            if (!host->rect().contains(g)) ++overlaps;
            boxes << g;
        }
    };
    check(mainBar_);
    if (contextBar_->isVisible()) check(contextBar_);
    return QStringLiteral("width=%1 overlaps=%2").arg(width()).arg(overlaps);
}

// Window self-test: the active tab's first column header — its lines,
// height, name and type line.
QString MainWindow::headerForTest() {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    auto* th = v ? dynamic_cast<TypedHeaderView*>(v->horizontalHeader()) : nullptr;
    if (!m || !th || m->columnCount() == 0) return QStringLiteral("no header");
    const QString type = m->headerData(0, Qt::Horizontal, ArrowTableModel::TypeRole).toString();
    return QStringLiteral("lines=%1 height=%2 name='%3' type='%4'")
        .arg(th->showTypes() && !type.isEmpty() ? 2 : 1).arg(th->sizeHint().height())
        .arg(m->headerData(0, Qt::Horizontal, Qt::DisplayRole).toString(), type);
}

// Window self-test: shown with ~60 rows on screen, let the view read and
// repaint for `ms`; then whether reads stopped, how many batches were
// read in the last half of that time, and the visible rows still unread.
QString MainWindow::settleForTest(int ms) {
    show();
    resize(1100, 1600);
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("no table");
    QElapsedTimer t;
    t.start();
    int64_t half = -1;
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (half < 0 && t.elapsed() >= ms / 2) half = m->readBatches();
    }
    int unread = 0;
    const int first = v->rowAt(0), last = v->rowAt(v->viewport()->height() - 1);
    for (int r = std::max(0, first); r <= (last < 0 ? m->rowCount() - 1 : last); ++r)
        unread += m->data(m->index(r, 0), Qt::DisplayRole).toString() == QStringLiteral("\u2026");
    return QStringLiteral("idle=%1 late_batches=%2 rows=%3 unread=%4")
        .arg(m->hasPendingReads() ? 0 : 1).arg(m->readBatches() - std::max<int64_t>(0, half))
        .arg((last < 0 ? m->rowCount() - 1 : last) - std::max(0, first) + 1).arg(unread);
}

// Window self-test: Find `pattern` forward from the cursor; where the
// cursor lands (row, column, its name, the cell).
QString MainWindow::findForTest(const QString& pattern) {
    waitIdleForTest();
    findEdit_->setText(pattern);
    doFind(true);
    waitIdleForTest();
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("no table");
    const QModelIndex cur = v->currentIndex();
    if (!cur.isValid()) return QStringLiteral("none");
    ArrowTableModel::SyncReads now(m);
    return QStringLiteral("row=%1 col=%2 name=%3 cell=%4")
        .arg(cur.row()).arg(cur.column()).arg(m->columnName(cur.column()),
                                              m->data(cur, Qt::DisplayRole).toString());
}

// Window self-test: the File tab's rows (indented two spaces a level,
// "key: value"), the Column tab's storage block for the cursor column
// and its header tooltip, once the details have arrived.
QString MainWindow::fileDetailsForTest() {
    waitIdleForTest();
    auto* m = activeModel();
    if (!m) return QStringLiteral("no table");
    m->fileDetails();
    QElapsedTimer t;
    t.start();
    while (!m->fileDetails() && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    detailsDock_->show();   // as a user opens it (and a VVG_SCREENSHOT shows it)
    detailTabs_->setCurrentWidget(filePanel_);
    refreshFileTab(/*force=*/true);
    QString out;
    std::function<void(QTreeWidgetItem*, int)> walk = [&](QTreeWidgetItem* it, int depth) {
        out += QString(2 * depth, QLatin1Char(' ')) + it->text(0) +
               (it->text(1).isEmpty() ? QString() : QStringLiteral(": ") + it->text(1)) + "\n";
        for (int k = 0; k < it->childCount(); ++k) walk(it->child(k), depth + 1);
    };
    for (int k = 0; k < filePanel_->topLevelItemCount(); ++k) walk(filePanel_->topLevelItem(k), 0);
    updateColumnLocation();
    out += "storage: " + colPanel_->storageForTest() + "\n";
    out += "tooltip: " + m->headerData(0, Qt::Horizontal, Qt::ToolTipRole).toString().replace('\n', " | ") + "\n";
    return out;
}

// Window self-test: the active tab shown at 1600 x 1000, scrolled to its
// last column, and let read. Whether it reads a column window, its
// columns, the window's size, the most columns a cached chunk holds, the
// visible cells still "…", the time to the last read, and row 0's value
// in the last column.
QString MainWindow::columnWindowForTest() {
    show();
    resize(1600, 1000);
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("no table");
    waitIdleForTest();
    QElapsedTimer t;
    t.start();
    v->horizontalScrollBar()->setValue(v->horizontalScrollBar()->maximum());
    for (int k = 0; k < 3; ++k) {               // paint, request, deliver, repaint
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        waitIdleForTest();
    }
    const qint64 ms = t.elapsed();
    auto* h = v->horizontalHeader();
    int unread = 0;
    const int r0 = std::max(0, v->rowAt(0)), r1 = v->rowAt(v->viewport()->height() - 1);
    const int c0 = std::max(0, h->visualIndexAt(0)), c1 = h->visualIndexAt(v->viewport()->width() - 1);
    for (int r = r0; r <= (r1 < 0 ? m->rowCount() - 1 : r1); ++r)
        for (int vis = c0; vis <= (c1 < 0 ? m->columnCount() - 1 : c1); ++vis)
            unread += m->data(m->index(r, h->logicalIndex(vis)), Qt::DisplayRole).toString() ==
                      QStringLiteral("\u2026");
    const int last = m->columnCount() - 1;
    return QStringLiteral("windowed=%1 cols=%2 window=%3 held=%4 unread=%5 ms=%6 last='%7'")
        .arg(m->columnWindowed() ? 1 : 0).arg(m->columnCount()).arg(m->columnWindow().size())
        .arg(m->maxHeldColumns()).arg(unread).arg(ms)
        .arg(m->data(m->index(0, last), Qt::DisplayRole).toString());
}

// A table with long cells (VVG_LONGCELLS=<pattern>): the first column
// whose row-0 value is over 1,000 characters, the lengths of its display / copy / tooltip
// text, whether a search for `pattern` highlights that cell, and the
// time to paint the view and to scroll it across in 40 steps and back.
QString MainWindow::longCellsForTest(const QString& pattern) {
    show();
    resize(1600, 1000);
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("no table");
    waitIdleForTest();
    int col = -1;
    for (int c = 0; c < m->columnCount() && col < 0; ++c)
        if (m->data(m->index(0, c), ArrowTableModel::RawTextRole).toString().size() > 1000)
            col = c;
    if (col < 0) return QStringLiteral("no long cell");
    const QModelIndex i0 = m->index(0, col);
    const QString disp = m->data(i0, Qt::DisplayRole).toString();
    const int raw = m->data(i0, ArrowTableModel::RawTextRole).toString().size();
    const int tip = m->data(i0, Qt::ToolTipRole).toString().size();
    m->setSearch(QRegularExpression(pattern));
    const bool hit = m->data(i0, Qt::BackgroundRole).isValid();
    m->clearSearch();
    QScrollBar* sb = v->horizontalScrollBar();
    QElapsedTimer t;
    t.start();
    v->viewport()->repaint();
    const qint64 paintMs = t.elapsed();
    t.restart();
    const int steps = 40;
    for (int k = 1; k <= 2 * steps; ++k) {
        const int at = k <= steps ? k : 2 * steps - k;
        sb->setValue((int)((int64_t)sb->maximum() * at / steps));
        v->viewport()->repaint();
    }
    return QStringLiteral("col=%1 disp=%2 raw=%3 tip=%4 tail='%5' hit=%6 paint_ms=%7 scroll_ms=%8 steps=%9")
        .arg(m->columnName(col)).arg(disp.size()).arg(raw).arg(tip).arg(disp.right(2))
        .arg(hit ? 1 : 0).arg(paintMs).arg(t.elapsed()).arg(2 * steps);
}

// Set the horizontal scroll bar and read it back, with its maximum:
// per-pixel scroll bars range over the table's pixel width and keep any
// offset (mid-column); per-item bars range over the columns.
std::pair<int, int> MainWindow::hscrollForTest(int value) {
    auto* v = activeView();
    if (!v) return {-1, -1};
    // Fixed geometry, so the result does not depend on the fonts
    // installed: 100-px columns in a 200-px view.
    for (int c = 0; c < v->model()->columnCount(); ++c)
        v->horizontalHeader()->resizeSection(c, 100);
    v->resize(200, 300);
    QCoreApplication::processEvents();
    v->horizontalScrollBar()->setValue(value);
    return {v->horizontalScrollBar()->value(), v->horizontalScrollBar()->maximum()};
}

// Choose `fasta` as the active file's reference (no dialog; a mismatch
// is used anyway): the reference used, the first tab's rows, the strip.
QString MainWindow::referenceForTest(const QString& fasta) {
    waitIdleForTest();
    const OpenFile* f = activeFile();
    if (!f) return QStringLiteral("none");
    chooseReference(f->id, fasta);
    waitIdleForTest();
    f = activeFile();
    auto* m = activeModel();
    for (int g = 0; m && !m->isReady() && g < 2000000; ++g) QCoreApplication::processEvents();
    return QStringLiteral("ref=%1 rows=%2 context=%3")
        .arg(f ? QFileInfo(QString::fromStdString(f->opts.reference)).fileName() : QString())
        .arg(m ? m->rowCount() : -1).arg(contextForTest());
}

// Build the active file's index (buildIndex), wait for it, then query
// `region`: where the index went and the rows the region shows.
QString MainWindow::buildIndexForTest(const QString& region) {
    waitIdleForTest();                // the tab's traits, then the strip
    syncFileControls();
    const OpenFile* f = activeFile();
    if (!f) return QStringLiteral("none");
    const int id = f->id;
    const bool offered = contextBar_->describeForTest().contains(QLatin1String("build-index"));
    buildIndex(id);
    QElapsedTimer t;
    t.start();
    while (indexBuilds_.contains(id) && t.elapsed() < 30 * 60 * 1000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    f = fileById(id);
    const QString where = f->opts.index.empty() ? QStringLiteral("beside") : QStringLiteral("cache");
    if (f->feat.region != FileFeatures::Region::Ready) return QStringLiteral("built=0 %1").arg(statusBar()->currentMessage());
    FileOptions o = f->opts;
    o.region = region.toStdString();
    if (!reopenFile(id, o)) return QStringLiteral("built=1 where=%1 region failed").arg(where);
    auto* m = activeModel();
    for (int g = 0; m && !m->isReady() && g < 2000000; ++g) QCoreApplication::processEvents();
    return QStringLiteral("offered=%1 built=1 where=%2 rows=%3").arg(offered ? 1 : 0).arg(where)
        .arg(m ? m->rowCount() : -1);
}

// Under the limits `rows` / `bytes`, with every question answered
// `answer`: a header click's sort, a filter, a find and a view state's
// sort on the active tab — whether each asked ("asked" / "ran") and
// whether it took effect.
QString MainWindow::fullPassForTest(qint64 rows, qint64 bytes, bool answer) {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("none");
    passRows_ = rows;
    passBytes_ = bytes;
    passAnswer_ = answer ? 1 : 0;
    auto wait = [m] {
        for (int g = 0; (m->isComputing() || !m->isReady()) && g < 2000000; ++g)
            QCoreApplication::processEvents();
    };
    wait();
    QStringList out;
    auto note = [&](const char* what, int before, int effect) {
        out << QStringLiteral("%1=%2,%3").arg(QLatin1String(what),
                   passAsked_ > before ? QStringLiteral("asked") : QStringLiteral("ran")).arg(effect);
    };
    int before = passAsked_;
    headerSortClick(m, v, 0, false);
    wait();
    note("sort", before, (int)m->sortKeys().size());
    if (!m->sortKeys().empty()) { setSortKeys(m, v, {}, false); wait(); }
    before = passAsked_;
    filterEdit_->setText(QStringLiteral("%1 is not null").arg(m->columnName(0)));
    applyFilter();
    wait();
    note("filter", before, m->hasFilter() ? 1 : 0);
    if (m->hasFilter()) { filterEdit_->clear(); applyFilter(); wait(); }
    before = passAsked_;
    const QRegularExpression re(QStringLiteral("."), QRegularExpression::CaseInsensitiveOption);
    findEdit_->setText(re.pattern());
    doFind(true);
    wait();
    note("find", before, m->findResultsValid(re) ? 1 : 0);
    m->clearSearch();
    TabViewState st;
    st.label = QString::fromStdString(m->tabLabel());
    st.sort = {{m->columnName(0), false}};
    applyViewState(m, v, st);
    wait();
    out << QStringLiteral("restore=%1").arg(m->sortKeys().size());
    passAnswer_ = -1;
    return out.join(QLatin1Char(' '));
}

// Sort the active tab by its first column (unasked), cancel after `ms`
// and wait for what follows: the rows the sort read let go by a re-read
// of the file ("reloaded=1") when it had read past the view's rows.
// With `ms` 0 the owner thread is held until the cancel, so the sort
// reads nothing (no race with the thread starting it).
QString MainWindow::cancelForTest(int ms) {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return QStringLiteral("none");
    for (int g = 0; !m->isReady() && g < 2000000; ++g) QCoreApplication::processEvents();
    const QString label = QString::fromStdString(m->tabLabel());
    const QPointer<ArrowTableModel> old(m);   // the re-read deletes it
    bool held = false;
    connect(m, &ArrowTableModel::heldAfterCancel, this, [&held](qint64) { held = true; });
    auto gate = std::make_shared<std::promise<void>>();
    if (ms == 0) m->postToOwnerForTest([f = gate->get_future().share()] { f.wait(); });
    setSortKeys(m, v, {{0, Qt::AscendingOrder}}, /*ask=*/false);
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    const bool running = m->isComputing();
    m->cancelRecompute();
    if (ms == 0) gate->set_value();
    t.restart();
    // The re-read replaces the tab's model.
    while (t.elapsed() < 3000 && old) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    auto* now = activeModel();
    for (int g = 0; now && !now->isReady() && g < 2000000; ++g) QCoreApplication::processEvents();
    return QStringLiteral("running=%1 reloaded=%2 tab=%3 rows=%4")
        .arg(running ? 1 : 0).arg(held && !old ? 1 : 0)
        .arg(now ? QString::fromStdString(now->tabLabel()) == label : false).arg(now ? now->rowCount() : -1);
}

// Go to row `row` (0-based), with the first `frozen` columns frozen, and
// scroll five rows down: the top row after the jump and after the scroll.
QString MainWindow::gotoForTest(int row, int frozen) {
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return QStringLiteral("none");
    v->resize(400, 300);
    if (frozen > 0) setFrozenColumns(v, frozen);
    QCoreApplication::processEvents();
    if (row >= m->rowCount()) return QStringLiteral("rows=%1").arg(m->rowCount());
    goToRow(v, row);
    QCoreApplication::processEvents();
    const int top = v->rowAt(0);
    // Five rows on, as a wheel turn does (the self-test's window is not
    // shown, so its page step is 0).
    QScrollBar* vs = v->verticalScrollBar();
    vs->setValue(vs->value() + (vs->maximum() > m->rowCount() ? 5 * v->rowHeight(row) : 5));
    QCoreApplication::processEvents();
    return QStringLiteral("top=%1 scrolled=%2").arg(top).arg(v->rowAt(0));
}

// Read the active stream tab as a user scrolling to the end would, up to
// the load budget (and once more after Load More), then sample its rows
// twice over: a batch the source let go reads empty.
QString MainWindow::streamForTest() {
    auto* m = activeModel();
    if (!m) return QStringLiteral("none");
    QElapsedTimer t;
    t.start();
    while (!m->isReady() && t.elapsed() < 10000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    auto toEnd = [&] {
        while (t.elapsed() < 20000) {
            while (m->isFetching() && t.elapsed() < 20000)
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m->canFetchMore({})) break;
            m->fetchMore({});
        }
    };
    toEnd();
    QString more;
    if (m->budgetReached()) {   // Load More reads one budget's worth on
        const int before = m->rowCount();
        loadMoreRows();
        toEnd();
        more = QStringLiteral(" more=%1").arg(m->rowCount() - before);
    }
    syncFileControls();
    // Every 1000th row, as a scroll to the end and back paints them.
    int blank = 0;
    {
        ArrowTableModel::SyncReads sync(m);
        for (int pass = 0; pass < 2; ++pass)
            for (int r = 0; r < m->rowCount(); r += 1000)
                if (m->data(m->index(r, 0), Qt::DisplayRole).toString().isEmpty()) ++blank;
    }
    return QStringLiteral("rows=%1 partial=%2 bar=%3 blank=%4%5")
        .arg(m->rowCount()).arg(m->budgetReached() ? 1 : 0)
        .arg(contextBar_->partialShownForTest() ? 1 : 0).arg(blank).arg(more);
}

const char* MainWindow::scrollModeForTest() const {
    auto* v = activeView();
    if (!v) return "none";
    const bool px = v->horizontalScrollMode() == QAbstractItemView::ScrollPerPixel &&
                    v->verticalScrollMode()   == QAbstractItemView::ScrollPerPixel;
    return px ? "pixel" : "item";
}

void MainWindow::setExpandForTest(bool on) {
    newFileOptions_.expand = on;
}

// Every window-level shortcut key with the actions bound to it, and the
// number of keys bound more than once (Qt treats those as ambiguous and
// triggers none of the actions).
// Window self-test: every leaf of the menu bar and of the ≡ menu, one
// line each ("menubar File/Open…", "appmenu Open…"), and whether the
// menu bar shows. Open Recent's entries and View ▸ Columns change with
// the files, so only the submenus themselves are listed.
void MainWindow::dumpMenusForTest() const {
    std::function<void(const char*, const QString&, const QList<QAction*>&)> walk =
        [&](const char* tree, const QString& at, const QList<QAction*>& actions) {
            for (QAction* a : actions) {
                if (a->isSeparator()) continue;
                QString name = a->text();
                name.remove(QLatin1Char('&'));
                const QString path = at.isEmpty() ? name : at + QLatin1Char('/') + name;
                QMenu* sub = a->menu();
                if (sub && sub != recentMenu_ && sub != columnsMenu_) walk(tree, path, sub->actions());
                else std::printf("%s %s\n", tree, path.toUtf8().constData());
            }
        };
    walk("menubar", QString(), menuBar()->actions());
    walk("appmenu", QString(), appMenu_->actions());
    std::printf("menubar_visible=%d\n", menuBar()->isVisibleTo(this) ? 1 : 0);
}

int MainWindow::dumpShortcutsForTest() const {
    QMap<QString, QStringList> byKey;
    for (auto* a : findChildren<QAction*>()) {
        if (a->shortcutContext() == Qt::WidgetShortcut) continue;
        for (const auto& k : a->shortcuts())
            byKey[k.toString()] << a->text().remove(QLatin1Char('&'));
    }
    for (auto* sc : findChildren<QShortcut*>())
        for (const auto& k : sc->keys())
            byKey[k.toString()] << QStringLiteral("<QShortcut>");
    int conflicts = 0;
    for (auto it = byKey.cbegin(); it != byKey.cend(); ++it) {
        std::printf("shortcut %s -> %s\n", qPrintable(it.key()),
                    qPrintable(it.value().join(QStringLiteral(" | "))));
        if (it.value().size() > 1) ++conflicts;
    }
    std::printf("shortcut_conflicts=%d\n", conflicts);
    return conflicts;
}

// Self-test (VVG_RUN="Next Tab;col=Score;Hide Column;goto=sco;tab=9;
// focus=find"): each step triggers the command of that name, or moves
// the cursor to a column (col=<name>), does what Go to Column does with
// a text (goto=<text>), presses Alt+<n> (tab=<n>), types a regular
// expression into Find and presses Enter (find=<regex>) or puts the focus
// in a box (focus=filter|find). After each: the tab, its view state, the
// cursor column's width, full screen and where the focus is.
void MainWindow::runForTest(const QString& steps) {
    show();
    activateWindow();
    QCoreApplication::processEvents();
    auto report = [this](const QString& step) {
        waitIdleForTest();
        QCoreApplication::processEvents();
        const int i = tabs_->currentIndex();
        const TabViewState st = captureViewState(i);
        int w = -1;
        TableView* v; ArrowTableModel* m; int col;
        if (cursorColumn(&v, &m, &col)) w = v->columnWidth(col);
        const QWidget* fw = QApplication::focusWidget();
        const QString focus = !fw ? QStringLiteral("none")
            : fw == filterEdit_ ? QStringLiteral("filter") : fw == findEdit_ ? QStringLiteral("find")
            : fw == activeView() ? QStringLiteral("table") : QString::fromLatin1(fw->metaObject()->className());
        std::printf("run %s: tab=%d/%d state=%s col_w=%d fullscreen=%d focus=%s\n",
                    step.toUtf8().constData(), i + 1, tabs_->count(),
                    QJsonDocument(st.toJson()).toJson(QJsonDocument::Compact).constData(), w,
                    isFullScreen() ? 1 : 0, focus.toUtf8().constData());
    };
    auto columnNames = [this] {
        QStringList names;
        if (auto* m = activeModel())
            for (int c = 0; c < m->displayColumnCount(); ++c) names << m->columnName(c);
        return names;
    };
    report(QStringLiteral("start"));
    for (const QString& step : steps.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString arg = step.section(QLatin1Char('='), 1);
        if (step.startsWith(QLatin1String("col="))) goToColumn(columnNames().indexOf(arg));
        else if (step.startsWith(QLatin1String("goto="))) goToColumn(matchColumn(columnNames(), arg));
        else if (step.startsWith(QLatin1String("tab="))) goToTabNumber(arg.toInt());
        else if (step.startsWith(QLatin1String("find="))) { findEdit_->setText(arg); doFind(true); }
        else if (step == QLatin1String("focus=filter")) filterEdit_->setFocus();
        else if (step == QLatin1String("focus=find")) findEdit_->setFocus();
        else {
            QAction* hit = nullptr;
            for (QAction* a : findChildren<QAction*>()) {
                QString name = a->text();
                name.remove(QLatin1Char('&'));
                if (name.endsWith(QChar(0x2026))) name.chop(1);
                if (name == step) { hit = a; break; }
            }
            if (hit) hit->trigger();
            else std::printf("run %s: no such command\n", step.toUtf8().constData());
        }
        report(step);
    }
}

// Self-test (VVG_ZOOM="in,out,reset,<percent>"): after each step, the
// zoom level and what follows it on the active tab — the cells' and the
// header's font size, the row height, the column widths, a sequence
// ruler's character advance — beside the toolbar's font, which does not.
void MainWindow::zoomForTest(const QString& steps) {
    auto report = [this](const QString& step) {
        waitIdleForTest();
        QString line = QStringLiteral("zoom step=%1 level=%2").arg(step).arg(zoom_);
        auto pt = [](const QWidget* w) {
            const QFont f = w->font();
            return QString::number(f.pointSizeF() > 0 ? f.pointSizeF() : f.pixelSize(), 'f', 2);
        };
        if (auto* v = qobject_cast<TableView*>(activeView())) {
            QStringList w;
            for (int c = 0; c < v->horizontalHeader()->count() && c < 12; ++c)
                w << QString::number(v->horizontalHeader()->sectionSize(c));
            int ruler = 0;
            if (auto* th = dynamic_cast<TypedHeaderView*>(v->horizontalHeader()))
                for (int c : th->rulerColumns()) {
                    const auto marks = th->rulerMarks(c, 4000);
                    if (marks.size() > 2) ruler = marks[2].second - marks[1].second;
                }
            line += QStringLiteral(" cell_pt=%1 header_pt=%2 frozen_pt=%3 row_px=%4 frozen_row_px=%5 widths=%6 ruler=%7")
                .arg(pt(v), pt(v->horizontalHeader()), pt(v->frozenView()))
                .arg(v->verticalHeader()->defaultSectionSize())
                .arg(v->frozenView()->verticalHeader()->defaultSectionSize())
                .arg(w.join(QLatin1Char(','))).arg(ruler);
        } else if (JsonTab* jt = activeJsonTab()) {
            line += QStringLiteral(" tree_pt=%1 key_w=%2").arg(pt(jt->view))
                .arg(jt->view->columnWidth(JsonTreeModel::Key));
        }
        line += QStringLiteral(" detail_pt=%1 detail_row_px=%2 toolbar_pt=%3 tabbar_pt=%4")
            .arg(pt(detail_)).arg(detail_->verticalHeader()->defaultSectionSize())
            .arg(pt(mainBar_), pt(tabs_->tabBar()));
        std::printf("%s\n", line.toLocal8Bit().constData());
    };
    report(QStringLiteral("start"));
    for (const QString& step : steps.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        if (step == QLatin1String("in")) zoomInAct_->trigger();
        else if (step == QLatin1String("out")) zoomOutAct_->trigger();
        else if (step == QLatin1String("reset")) zoomResetAct_->trigger();
        else if (step == QLatin1String("wheel")) {
            QWheelEvent we(QPointF(5, 5), QPointF(5, 5), QPoint(), QPoint(0, 120), Qt::NoButton,
                           Qt::ControlModifier, Qt::NoScrollPhase, false);
            if (auto* v = activeView()) QCoreApplication::sendEvent(v->viewport(), &we);
        } else setZoom(step.toInt());
        report(step);
    }
}

// Self-test (VVG_SETTINGS="ui/rowSpacing=compact;cell=Start;dialog;…"):
// each step is one of
//   <key>=<value>          a setting, through applySettings()
//   cell=<column>          the column whose second cell the lines report
//   dialog                 build the Settings dialog and print its controls
//   dialog:<control>=<v>   change one of its controls (its object name)
//   reset                  the dialog's Restore Defaults button
//   widths                 View ▸ Reset Column Widths
//   write=<file>=<source>  write <source>'s bytes over <file>, then look
//                          for changed files
//   show                   nothing
// After each: what follows the settings on the active tab.
void MainWindow::settingsForTest(const QString& steps) {
    QString cellCol;
    auto report = [this, &cellCol](const QString& step) {
        waitIdleForTest();
        QString line = QStringLiteral("settings %1:").arg(step);
        auto* v = qobject_cast<TableView*>(activeView());
        auto* m = activeModel();
        if (v && m) {
            const double ch = std::max(1, v->fontMetrics().horizontalAdvance(QLatin1Char('0')));
            QStringList w;
            for (int c = 0; c < m->columnCount() && c < 12; ++c)
                w << QString::number(v->horizontalHeader()->sectionSize(c) / ch, 'f', 0);
            const bool fixed = v->font().family() ==
                               QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
            line += QStringLiteral(" row_px=%1 frozen_row_px=%2 font_h=%3 own_font=%4 fixed_family=%5 "
                                   "family=%6 alt=%7 rows=%8")
                .arg(v->verticalHeader()->defaultSectionSize())
                .arg(v->frozenView()->verticalHeader()->defaultSectionSize())
                .arg(v->fontMetrics().height())
                .arg(v->testAttribute(Qt::WA_SetFont) && v->font() != QApplication::font(v) ? 1 : 0)
                .arg(fixed ? 1 : 0).arg(v->font().family())
                .arg(v->alternatingRowColors() ? 1 : 0)
                .arg(m->rowCount());
            line += QStringLiteral(" widths=%1").arg(w.join(QLatin1Char(',')));
            int col = -1;
            for (int c = 0; c < m->displayColumnCount(); ++c)
                if (m->columnName(c) == cellCol) col = c;
            if (col >= 0 && m->rowCount() > 1) {
                const QModelIndex idx = m->index(1, col);
                line += QStringLiteral(" cell='%1' raw='%2'")
                    .arg(idx.data(Qt::DisplayRole).toString(),
                         idx.data(ArrowTableModel::RawTextRole).toString());
                v->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect);
                QCoreApplication::processEvents();
                for (int r = 0; r < detail_->rowCount(); ++r)
                    if (detail_->item(r, 0) && detail_->item(r, 0)->text() == cellCol && detail_->item(r, 1))
                        line += QStringLiteral(" row_page='%1'").arg(detail_->item(r, 1)->text());
            }
        } else if (JsonTab* jt = activeJsonTab()) {
            line += QStringLiteral(" tree_alt=%1 tree_family=%2")
                .arg(jt->view->alternatingRowColors() ? 1 : 0).arg(jt->view->font().family());
        }
        const OpenFile* f = activeFile();
        line += QStringLiteral(" bar=%1 smooth=%2 types=%3 menubar=%4 load=%5 pass_rows=%6 sep=%7")
            .arg(f && changedFiles_.contains(f->id) ? 1 : 0).arg(smoothScroll_ ? 1 : 0)
            .arg(showTypes_ ? 1 : 0).arg(menuBar()->isVisibleTo(this) ? 1 : 0)
            .arg(loadBudget_).arg(passRows_)
            .arg(digit_separator() ? QString(QLatin1Char(digit_separator())) : QStringLiteral("none"));
        std::printf("%s\n", line.toUtf8().constData());
    };
    // One control of the dialog set as a user would: a combo box by its
    // item's value, a check box by true / false, a number box by a number.
    auto setControl = [](SettingsDialog& dlg, const QString& name, const QString& value) {
        QWidget* w = dlg.findChild<QWidget*>(name);
        if (auto* cb = qobject_cast<QFontComboBox*>(w)) cb->setCurrentFont(QFont(value));
        else if (auto* cb = qobject_cast<QComboBox*>(w)) {
            int at = cb->findData(value);
            if (at < 0) at = cb->findData(value.toInt());
            if (at < 0) return false;
            cb->setCurrentIndex(at);
        } else if (auto* ck = qobject_cast<QCheckBox*>(w)) ck->setChecked(value == QLatin1String("true"));
        else if (auto* sp = qobject_cast<QSpinBox*>(w)) sp->setValue(value.toInt());
        else return false;
        return true;
    };
    report(QStringLiteral("start"));
    for (const QString& step : steps.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString key = step.section(QLatin1Char('='), 0, 0);
        const QString value = step.section(QLatin1Char('='), 1);
        if (key == QLatin1String("cell")) cellCol = value;
        else if (step == QLatin1String("show")) {}
        else if (step == QLatin1String("widths")) resetColumnWidths();
        else if (key == QLatin1String("write")) {
            QFile src(value.section(QLatin1Char('='), 1)), dst(value.section(QLatin1Char('='), 0, 0));
            if (src.open(QIODevice::ReadOnly) && dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                dst.write(src.readAll());
                dst.close();
            }
            checkChangedFiles();
            QCoreApplication::processEvents();
        } else if (step == QLatin1String("dialog") || step == QLatin1String("reset") ||
                   step.startsWith(QLatin1String("dialog:"))) {
            SettingsDialog dlg(currentSettings(), defaultSettings(), menuBar()->isNativeMenuBar(), this);
            int changes = 0;
            connect(&dlg, &SettingsDialog::changed, this, [this, &changes](const UiSettings& s) {
                ++changes;
                applySettings(s);
            });
            bool found = true;
            if (step == QLatin1String("reset")) {
                if (auto* bb = dlg.findChild<QDialogButtonBox*>())
                    bb->button(QDialogButtonBox::RestoreDefaults)->click();
            } else if (step != QLatin1String("dialog")) {
                found = setControl(dlg, key.mid(7), value);
            }
            std::printf("settings dialog: found=%d changes=%d same=%d %s\n", found ? 1 : 0, changes,
                        dlg.shown() == currentSettings() ? 1 : 0, dlg.shown().toText().toUtf8().constData());
        } else {
            UiSettings s = currentSettings();
            if (s.set(key, value)) applySettings(s);
            else std::printf("settings %s: not a setting\n", step.toUtf8().constData());
        }
        report(step);
    }
}

// Self-test: the active tab's column widths, in multiples of the width
// of '0' (font-independent), e.g. "ch=8 widths=14.0,62.5".
QString MainWindow::colWidthsForTest() {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return QStringLiteral("no table");
    const double ch = std::max(1, v->fontMetrics().horizontalAdvance(QLatin1Char('0')));
    QStringList w;
    for (int c = 0; c < m->columnCount(); ++c)
        w << QString::number(v->horizontalHeader()->sectionSize(c) / ch, 'f', 1);
    return QStringLiteral("widths=") + w.join(QLatin1Char(','));
}

// Self-test: Filter to / Exclude the cells "row,col[,row,col…]" of the
// active tab; the expression and the rows left.
QString MainWindow::cellFilterForTest(const QString& spec, bool exclude) {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return QStringLiteral("no table");
    const QStringList n = spec.split(QLatin1Char(','));
    QList<QModelIndex> cells;
    for (int i = 0; i + 1 < n.size(); i += 2) cells << m->index(n[i].toInt(), n[i + 1].toInt());
    const QString expr = applyCellFilter(m, cells, exclude);
    waitIdleForTest();
    return QStringLiteral("%1 -> rows=%2").arg(expr).arg(m->rowCount());
}

// Self-test: header clicks "3,+0,+0" ('+' = with Shift) on the active
// tab; after each, the sort keys and the header marks.
void MainWindow::headerSortForTest(const QString& clicks) {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return;
    for (QString c : clicks.split(QLatin1Char(','))) {
        const bool add = c.startsWith(QLatin1Char('+'));
        if (add) c.remove(0, 1);
        headerSortClick(m, v, c.toInt(), add);
        waitIdleForTest();
        QStringList keys, marks;
        for (const auto& k : m->sortKeys())
            keys << m->columnName(k.col) + (k.order == Qt::DescendingOrder ? QStringLiteral(":desc")
                                                                           : QStringLiteral(":asc"));
        for (int col = 0; col < m->columnCount(); ++col) {
            const QString mk = m->headerData(col, Qt::Horizontal, ArrowTableModel::SortMarkRole).toString();
            if (!mk.isEmpty()) marks << m->columnName(col) + QLatin1Char('=') + mk;
        }
        ArrowTableModel::SyncReads sync(m);
        std::printf("headersort %s keys=%s marks=%s indicator=%d first=%s\n", c.toUtf8().constData(),
                    keys.join(QLatin1Char(',')).toUtf8().constData(),
                    marks.join(QLatin1Char(',')).toUtf8().constData(),
                    v->horizontalHeader()->isSortIndicatorShown() ? 1 : 0,
                    m->data(m->index(0, 3), Qt::DisplayRole).toString().toUtf8().constData());
    }
}

// Self-test: select rows r0..r1 × columns c0..c1 of the active tab.
bool MainWindow::selectForTest(int r0, int c0, int r1, int c1) {
    waitIdleForTest();
    auto* v = activeView();
    if (!v) return false;
    QItemSelection sel(v->model()->index(r0, c0), v->model()->index(r1, c1));
    v->selectionModel()->select(sel, QItemSelectionModel::ClearAndSelect);
    return true;
}

// Self-test: Copy As `fmt` (tsv, tsvh, csv, md, rows) of the selection.
QString MainWindow::copyAsForTest(const QString& fmt) {
    if (fmt == QLatin1String("rows")) copyRows();
    else copySelectionAs(fmt == QLatin1String("csv") ? CopyFormat::Csv
                         : fmt == QLatin1String("md") ? CopyFormat::Markdown
                         : fmt == QLatin1String("tsvh") ? CopyFormat::TsvHeader : CopyFormat::Tsv,
                         false);
    return QApplication::clipboard()->text();
}

// Self-test: Export Selection to `out`; "" or the error, and the rows.
QString MainWindow::exportSelectionForTest(const QString& out, qint64* rows) {
    VvCommandSpec s;
    if (!specForActiveTab(&s) || !restrictToSelection(&s)) return QStringLiteral("no selection");
    ExportFormat f;
    if (!exportFormatForPath(out, &f)) return QStringLiteral("unknown extension");
    startExport(s, out, f);
    while (exportWatcher_) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    *rows = lastExportRows_;
    return lastExportError_;
}

// Self-test: whether File ▸ Open URL is enabled, and the schemes.
QString MainWindow::openUrlStateForTest() const {
    return QStringLiteral("enabled=%1 schemes=%2").arg(openUrlAct_->isEnabled() ? 1 : 0)
        .arg(QString::fromStdString(remote_schemes()));
}

// Self-test: apply each filter of `exprs` through the Filter box, save
// the last as `saveAs` (unless empty); then the family's lists.
QString MainWindow::filterHistoryForTest(const QStringList& exprs, const QString& saveAs) {
    waitIdleForTest();
    auto* m = activeModel();
    for (const QString& e : exprs) {
        useFilter(e);
        for (int g = 0; m && m->isComputing() && g < 2000000; ++g) QCoreApplication::processEvents();
    }
    if (!saveAs.isEmpty()) saveFilter(saveAs, filterEdit_->text().trimmed());
    const QString key = filterFamilyKey();
    QStringList saved;
    const QVariantMap sm = savedFilters_.value(key);
    for (auto it = sm.cbegin(); it != sm.cend(); ++it) saved << it.key() + QLatin1Char('=') + it.value().toString();
    return QStringLiteral("key=%1 recent=%2 saved=%3 completions=%4")
        .arg(key, recentFilters_.value(key).join(QLatin1Char('|')), saved.join(QLatin1Char('|')))
        .arg(filterHistModel_->rowCount());
}

// Self-test of Reload on the active tab's (local, text) file: apply
// "filter;COL[:desc];HIDDEN", append `line` to the file, wait for the
// changed-on-disk bar, reload; the rows and view state before and after.
QString MainWindow::reloadForTest(const QString& spec, const QString& line) {
    waitIdleForTest();
    const QStringList p = spec.split(QLatin1Char(';'));
    auto* m = activeModel();
    auto* v = activeView();
    const OpenFile* f = activeFile();
    if (!m || !v || !f || p.size() != 3) return QStringLiteral("no table");
    const int id = f->id;
    useFilter(p[0]);
    sortActiveByNames({p[1]});
    hideActiveColumnForTest(p[2]);
    waitIdleForTest();
    auto state = [this](ArrowTableModel* mm) {
        const TabViewState st = captureViewState(tabs_->currentIndex());
        QStringList keys;
        for (const auto& [c, d] : st.sort) keys << c + (d ? QStringLiteral(":desc") : QStringLiteral(":asc"));
        return QStringLiteral("rows=%1 filter=%2 sort=%3 hidden=%4")
            .arg(mm->viewRows()).arg(st.filter, keys.join(QLatin1Char(',')), st.hidden.join(QLatin1Char(',')));
    };
    QString out = QStringLiteral("before ") + state(m);
    {
        QFile file(f->path);
        if (!file.open(QIODevice::Append)) return QStringLiteral("cannot append");
        file.write((line + QLatin1Char('\n')).toUtf8());
    }
    QElapsedTimer t;
    t.start();
    while (!contextBar_->changedShownForTest() && t.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    out += QStringLiteral(" | bar=%1").arg(contextBar_->changedShownForTest() ? 1 : 0);
    reloadFile(id);
    waitIdleForTest();
    auto* m2 = activeModel();
    for (int g = 0; m2 && m2->isComputing() && g < 2000000; ++g) QCoreApplication::processEvents();
    out += QStringLiteral(" | after ") + (m2 ? state(m2) : QStringLiteral("no table")) +
           QStringLiteral(" bar=%1").arg(contextBar_->changedShownForTest() ? 1 : 0);
    return out;
}

// Self-test: filter, sort and hide as reloadForTest, then with every read
// slow: reload twice before the tab is read, type a filter without applying
// it and reload once more. The view state after each, the text in the box, and
// whether the columns were sized to their cells.
QString MainWindow::doubleReloadForTest(const QString& spec) {
    resize(900, 500);
    show();
    waitIdleForTest();
    const QStringList p = spec.split(QLatin1Char(';'));
    const OpenFile* f = activeFile();
    if (!activeModel() || !f || p.size() != 3) return QStringLiteral("no table");
    const int id = f->id;
    useFilter(p[0]);
    sortActiveByNames({p[1]});
    hideActiveColumnForTest(p[2]);
    waitIdleForTest();
    auto state = [this] {
        const TabViewState st = captureViewState(tabs_->currentIndex());
        QStringList keys;
        for (const auto& [c, d] : st.sort) keys << c + (d ? QStringLiteral(":desc") : QStringLiteral(":asc"));
        return QStringLiteral("%1/%2/%3").arg(st.filter, keys.join(QLatin1Char(',')), st.hidden.join(QLatin1Char(',')));
    };
    reloadFile(id);
    const bool loading = activeModel() && !activeModel()->isReady();
    reloadFile(id);
    QString out = QStringLiteral("loading=%1 waiting=%2").arg(loading ? 1 : 0).arg(state());
    waitIdleForTest();
    out += QStringLiteral(" after=%1 rows=%2").arg(state()).arg(activeModel()->rowCount());
    QStringList widths;
    for (int c = 0; c < activeModel()->columnCount(); ++c)
        if (!activeView()->isColumnHidden(c)) widths << QString::number(activeView()->columnWidth(c) == 100 ? 0 : 1);
    filterEdit_->setText(QStringLiteral("typed"));
    reloadFile(id);
    waitIdleForTest();
    return out + QStringLiteral(" sized=%1 box=%2").arg(widths.join(QString()), filterEdit_->text());
}

// Self-test: a filter running in the active tab and one in tab `other`, both
// held back. Whether Cancel shows while both run, once the active tab's is
// done, and once both are.
QString MainWindow::busyForTest(int other) {
    waitIdleForTest();
    const int first = tabs_->currentIndex();
    materializeTab(other, false);
    waitIdleForTest();
    std::promise<void> ga, gb;
    ArrowTableModel* a = tabAt(first)->model;
    ArrowTableModel* b = tabAt(other)->model;
    if (!a || !b || a == b) return QStringLiteral("no second table");
    b->postToOwnerForTest([f = gb.get_future().share()] { f.wait(); });
    a->postToOwnerForTest([f = ga.get_future().share()] { f.wait(); });
    a->sortAsyncByKeys({{0, Qt::DescendingOrder}});
    b->sortAsyncByKeys({{0, Qt::DescendingOrder}});
    QString out = QStringLiteral("both=%1").arg(cancelBtn_->isHidden() ? 0 : 1);
    ga.set_value();
    QElapsedTimer t;
    t.start();
    while (a->isComputing() && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    out += QStringLiteral(" one=%1").arg(cancelBtn_->isHidden() ? 0 : 1);
    gb.set_value();
    while (b->isComputing() && t.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return out + QStringLiteral(" none=%1").arg(cancelBtn_->isHidden() ? 0 : 1);
}

// Self-test: each tab's label and view state, one line each.
void MainWindow::dumpViewStatesForTest() {
    waitIdleForTest();
    for (int i = 0; i < tabs_->count(); ++i) materializeTab(i, false);
    waitIdleForTest();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* m = tabAt(i) ? tabAt(i)->model : nullptr)
            for (int g = 0; m->isComputing() && g < 2000000; ++g) QCoreApplication::processEvents();
        const TabViewState st = captureViewState(i);
        QStringList keys;
        for (const auto& [c, d] : st.sort) keys << c + (d ? QStringLiteral(":desc") : QStringLiteral(":asc"));
        std::printf("state %s%s filter=%s sort=%s hidden=%s cursor=%s:%lld frozen=%d\n",
                    i == tabs_->currentIndex() ? "*" : "", st.label.toUtf8().constData(),
                    st.filter.toUtf8().constData(), keys.join(QLatin1Char(',')).toUtf8().constData(),
                    st.hidden.join(QLatin1Char(',')).toUtf8().constData(),
                    st.curColumn.toUtf8().constData(), (long long)st.curRow, st.frozen);
    }
}

// Self-test of frozen columns: shown `width` px wide, freeze `n` columns
// of the active tab and scroll right to the end; the overlay's columns,
// whether it sits at the table's left edge with their width, and whether
// putting the cursor in a frozen cell scrolls the table.
QString MainWindow::freezeForTest(int n, int width) {
    waitIdleForTest();
    auto* v = dynamic_cast<TableView*>(activeView());
    auto* m = activeModel();
    if (!v || !m) return QStringLiteral("no table");
    resize(width, 500);
    show();
    auto pump = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    };
    pump(200);
    v->setFrozenColumns(n);
    pump(100);
    QScrollBar* hs = v->horizontalScrollBar();
    hs->setValue(hs->maximum());
    pump(100);
    QTableView* o = v->frozenView();
    QStringList names;
    int w = 0;
    for (int c : v->frozenLogical()) { names << m->columnName(c); w += v->columnWidth(c); }
    const bool atLeft = o->x() == v->verticalHeader()->width() + v->frameWidth();
    const int before = hs->value();
    v->selectionModel()->setCurrentIndex(m->index(3, v->frozenLogical().value(0)),
                                         QItemSelectionModel::ClearAndSelect);
    pump(100);
    // The cursor column's tint, on a plain row and on a shaded one.
    const int fc = v->frozenLogical().value(0);
    const auto corner = [&](int row) {
        const QRect r = o->visualRect(m->index(row, fc));
        return o->viewport()->grab().toImage().pixelColor(r.right() - 2, r.top() + 2);
    };
    const QColor on0 = corner(0), on1 = corner(1);
    v->selectionModel()->setCurrentIndex(m->index(3, m->columnCount() - 1), QItemSelectionModel::ClearAndSelect);
    pump(50);
    const int plain = on0 != corner(0), shaded = on1 != corner(1);
    // A message shown for a moment gives the bar back to the tab's line.
    refreshStatus();
    const QString line = statusBar()->currentMessage();
    statusBar()->showMessage(QStringLiteral("x"), 1);
    pump(100);
    std::printf("tint=%d,%d status-back=%d\n", plain, shaded, !line.isEmpty() && statusBar()->currentMessage() == line);
    v->selectionModel()->setCurrentIndex(m->index(3, fc), QItemSelectionModel::ClearAndSelect);
    hs->setValue(before);
    pump(50);
    return QStringLiteral("frozen=%1 visible=%2 at-left=%3 width-ok=%4 scrolled=%5 kept=%6")
        .arg(names.join(QLatin1Char(','))).arg(o->isVisible() ? 1 : 0).arg(atLeft ? 1 : 0)
        .arg(o->width() == std::min(w, v->viewport()->width()) ? 1 : 0)
        .arg(before > 0 ? 1 : 0).arg(hs->value() == before ? 1 : 0);
}

// Self-test: the active tab's columns drawn as bases or qualities, and
// the colours of the first characters of row 0 in the first of each.
QString MainWindow::seqRenderForTest() {
    waitIdleForTest();
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return QStringLiteral("no table");
    QStringList out;
    ArrowTableModel::SyncReads sync(m);
    for (int c = 0; c < m->columnCount(); ++c) {
        auto* sd = dynamic_cast<SequenceDelegate*>(v->itemDelegateForColumn(c));
        if (!sd) continue;
        const QString text = m->index(0, c).data(Qt::DisplayRole).toString().left(4);
        QStringList cols;
        for (QChar ch : text)
            cols << (sd->kind() == SequenceDelegate::Kind::Bases      ? SequenceDelegate::baseColor(ch, false).name()
                     : sd->kind() == SequenceDelegate::Kind::Residues ? SequenceDelegate::residueColor(ch, false).name()
                                                                     : SequenceDelegate::qualityColor(ch.unicode() - 33).name());
        out << QStringLiteral("%1:%2[%3=%4]").arg(m->columnName(c),
                   sd->kind() == SequenceDelegate::Kind::Bases      ? QStringLiteral("bases")
                   : sd->kind() == SequenceDelegate::Kind::Residues ? QStringLiteral("residues")
                                                                   : QStringLiteral("qual"),
                   text, cols.join(QLatin1Char(',')));
        // An alignment: its ruler's first positions, and the width it got.
        if (auto* th = dynamic_cast<TypedHeaderView*>(v->horizontalHeader()); th && sd->isAlignment()) {
            QStringList marks;
            for (const auto& [pos, x] : th->rulerMarks(c, v->columnWidth(c)))
                if (marks.size() < 3) marks << QString::number(pos);
            out << QStringLiteral("ruler=%1 chars=%2").arg(marks.join(QLatin1Char(',')))
                       .arg(v->columnWidth(c) / SequenceDelegate::charAdvance(v));
        }
    }
    return out.isEmpty() ? QStringLiteral("none") : out.join(QLatin1Char(' '));
}

// Self-test: gg's arguments for row `row` of the active tab (gg need not
// be installed), and whether gg was found.
QString MainWindow::ggCommandForTest(int row) {
    waitIdleForTest();
    auto* m = activeModel();
    const OpenFile* f = activeFile();
    if (!m || !f) return QStringLiteral("no table");
    if (ggRole(f->feat.format) == GgRole::None) return QStringLiteral("not for gg");
    QStringList a = ggArguments(*f, row >= 0 ? rowLocus(m, row, f->feat.format) : QString());
    a.last() = QFileInfo(a.last()).fileName();
    return QStringLiteral("gg %1").arg(a.join(QLatin1Char(' ')));
}

// Self-test: the palette's rows for `query`, in order.
void MainWindow::dumpPaletteForTest(const QString& query) {
    ActionPalette* p = openPalette(query);
    for (const QString& n : p->shown()) std::printf("palette %s\n", n.toUtf8().constData());
    p->close();
}

// Self-test: the Keyboard Shortcuts rows and the Field Reference sections.
void MainWindow::dumpHelpForTest() {
    auto* d = ShortcutsDialog::showFor(this, commandsForHelp());
    std::printf("shortcuts rows=%d\n", d->rowCount());
    for (int r = 0; r < d->rowCount(); ++r) std::printf("shortcut-row %s\n", d->rowText(r).toUtf8().constData());
    d->close();
    std::printf("reference sections=%s\n", HelpDialog::sections().join(QLatin1Char(',')).toUtf8().constData());
    std::printf("reference anchor QUAL=%s obsp=%s AF_nfe=%s\n",
                HelpDialog::anchorFor(QStringLiteral("QUAL")).toUtf8().constData(),
                HelpDialog::anchorFor(QStringLiteral("obsp")).toUtf8().constData(),
                HelpDialog::anchorFor(QStringLiteral("AF_nfe")).toUtf8().constData());
}

// Self-test: each tab's text and file group (files numbered in tab
// order), then "groups=N" and the window title.
void MainWindow::dumpTabLabelsForTest() {
    waitIdleForTest();
    QHash<int, int> order;
    for (int i = 0; i < tabs_->count(); ++i) {
        const int id = fileOfTab(i);
        if (id && !order.contains(id)) order.insert(id, order.size() + 1);
        std::printf("tab %s|%d\n", tabs_->tabText(i).toUtf8().constData(), order.value(id, 0));
    }
    std::printf("groups=%d\n", (int)order.size());
    std::printf("title=%s\n", windowTitle().toUtf8().constData());
    std::printf("strip=%s\n", contextBar_ && contextBar_->isVisibleTo(tabs_)
                                   ? contextBar_->fileForTest().toUtf8().constData() : "");
}

// Self-test: the Open dialog's types, one per line.
void MainWindow::dumpOpenFiltersForTest() {
    const QStringList filters = openNameFilters();
    std::printf("filters=%d\n", (int)filters.size());
    for (const QString& f : filters) std::printf("filter %s\n", f.toUtf8().constData());
}

// Self-test: toggle View ▸ Column Types and time the slot.
qint64 MainWindow::toggleTypesForTest() {
    waitIdleForTest();
    QElapsedTimer t;
    t.start();
    typesAct_->toggle();
    return t.elapsed();
}

int runModelSelfTest(const QStringList& paths) {
    if (!checkWidthPlan()) return 1;
    if (!checkVvCommand()) return 1;
    // App identity: the desktop file name must match the installed .desktop
    // (Wayland taskbar icon), and the window icon must resolve — the themed
    // "vv" or, uninstalled, the copy embedded via vvg.qrc.
    if (QGuiApplication::desktopFileName() != QStringLiteral("org.vv.Viewer")) {
        std::fprintf(stderr, "vvg: desktop file name not set\n"); return 1;
    }
    if (QGuiApplication::windowIcon().isNull()) {
        std::fprintf(stderr, "vvg: window icon did not resolve\n"); return 1;
    }
    std::printf("widthplan=ok vvcommand=ok icon=ok\n");
    // Model-level self-test (CI path): needs a file on the command line.
    if (paths.isEmpty()) { std::fprintf(stderr, "usage: vvg <file>\n"); return 2; }
    Config cfg;
    cfg.path = paths.first().toStdString();
    cfg.on_bad_row = FileOptions{}.config().on_bad_row;
    std::unique_ptr<TabularSource> src;
    std::string err = open_source(cfg.path, cfg, &src);
    if (!err.empty()) { std::fprintf(stderr, "vvg: %s\n", err.c_str()); return 1; }
    std::vector<std::unique_ptr<TabularSource>> sources;
    auto siblings = src->expand_tabs();
    sources.push_back(std::move(src));
    for (auto& s : siblings) sources.push_back(std::move(s));

    ArrowTableModel m(std::move(sources.front()));
    std::printf("tabs=%zu rows=%d cols=%d\n", sources.size(),
                m.rowCount(), m.columnCount());
    std::printf("footer=%s\n", m.footer().toStdString().c_str());
    if (m.columnCount() > 0) {
        // Exercise the typed sort path on column 0. Emit the first row for
        // both directions: a working sort makes them differ (unless column 0
        // is constant), so CI can assert the rows actually reorder rather
        // than the header indicator just toggling.
        auto row0 = [&]() {
            std::string s;
            for (int c = 0; c < m.columnCount(); ++c) {
                if (c) s += " | ";
                s += m.data(m.index(0, c), Qt::DisplayRole).toString().toStdString();
            }
            return s;
        };
        m.sortByDisplayColumn(0, Qt::AscendingOrder);
        std::printf("sorted_row0=%s\n", row0().c_str());
        m.sortByDisplayColumn(0, Qt::DescendingOrder);
        std::printf("sorted_row0_desc=%s\n", row0().c_str());
        m.sortByDisplayColumn(-1, Qt::AscendingOrder);   // reset
    }
    // Clipboard copy uses RawTextRole (the value without digit grouping),
    // so a grouped integer like "11_200" is copied as "11200". Verify the
    // raw role differs from the display role on any grouped cell, and that a
    // full row's raw TSV has one field per column.
    {
        int grouped = 0, mismatch = 0;
        for (int r = 0; r < m.rowCount() && r < 200; ++r)
            for (int c = 0; c < m.columnCount(); ++c) {
                QString disp = m.index(r, c).data(Qt::DisplayRole).toString();
                QString raw  = m.index(r, c).data(ArrowTableModel::RawTextRole).toString();
                if (disp.contains(QLatin1Char('_')) && !disp.contains(QLatin1Char(' '))) {
                    ++grouped;
                    QString ungrouped = disp; ungrouped.remove(QLatin1Char('_'));
                    if (raw == ungrouped) ++mismatch;
                }
            }
        std::printf("copy_raw_grouped=%d copy_raw_ungrouped=%d\n", grouped, mismatch);
        if (grouped > 0 && mismatch != grouped) {
            std::fprintf(stderr, "copy: RawTextRole failed to ungroup "
                         "%d of %d cells\n", grouped - mismatch, grouped);
            return 1;
        }
        if (m.columnCount() > 0) {
            QString rowtsv;
            for (int c = 0; c < m.columnCount(); ++c) {
                if (c) rowtsv += QLatin1Char('\t');
                rowtsv += m.index(0, c).data(ArrowTableModel::RawTextRole).toString();
            }
            std::printf("copy_row_fields=%lld\n",
                        (long long)(rowtsv.count(QLatin1Char('\t')) + 1));
        }
    }
    // Optional filter check: VVG_FILTER="<expr>".
    if (const char* fe = std::getenv("VVG_FILTER"); fe && *fe) {
        FilterExpr fx; std::string err;
        if (parse_filter_expr(fe, *m.schema(), &fx, &err)) {
            m.setFilter(fx);
            std::printf("filter '%s' -> %lld/%lld rows\n", fe,
                        (long long)m.viewRows(), (long long)m.sourceTotal());
            // Sorting within the filter keeps exactly the filtered rows.
            if (m.columnCount() > 0) {
                m.sortByDisplayColumn(m.columnCount() - 1, Qt::DescendingOrder);
                std::string r0;
                for (int c = 0; c < m.columnCount(); ++c)
                    r0 += (c ? " | " : "") + m.data(m.index(0, c), Qt::DisplayRole).toString().toStdString();
                std::printf("filter_sorted_desc rows=%lld row0=%s\n",
                            (long long)m.viewRows(), r0.c_str());
                m.sortByDisplayColumn(-1, Qt::AscendingOrder);
            }
        } else {
            std::printf("filter parse error: %s\n", err.c_str());
        }
    }
    // Optional search check: VVG_FIND="<regex>".
    if (const char* se = std::getenv("VVG_FIND"); se && *se) {
        m.setSearch(QRegularExpression(se, QRegularExpression::CaseInsensitiveOption));
        QModelIndex hit = m.findNext(QModelIndex(), true);
        if (hit.isValid()) {
            // The hit is highlighted, row 0 / column 0 only if it matches.
            auto lit = [&](const QModelIndex& i) {
                m.data(i, Qt::DisplayRole);
                return m.data(i, Qt::BackgroundRole).isValid() ? 1 : 0;
            };
            std::printf("find '%s' -> row %d col %d = %s highlight=%d first=%d\n", se,
                        hit.row(), hit.column(),
                        m.data(hit, Qt::DisplayRole).toString().toStdString().c_str(),
                        lit(hit), lit(m.index(0, 0)));
        } else
            std::printf("find '%s' -> no match\n", se);
    }
    return 0;
}

// Window-level offscreen smoke test: build the shell and open the file(s)
// headlessly (quiet = no blocking modal dialogs). Exercises the
// addSourceTab / loadSources path the menus and drag-and-drop also use.
int runWindowSelfTest(const QStringList& paths, const MainWindow::ViewOptions& view) {
    MainWindow win;
    win.setHeadless(true);
    if (const char* ex = std::getenv("VVG_EXPAND"); ex && *ex == '0')
        win.setExpandForTest(false);
    win.setJsonAsTable(!view.filter.isEmpty() || !view.select.isEmpty() ||
                       !view.sort.isEmpty() || !view.tab.isEmpty());
    win.openPaths(paths, /*quiet=*/true);
    for (const QString& e : win.applyViewOptions(view))
        std::fprintf(stderr, "vvg: %s\n", e.toLocal8Bit().constData());
    win.waitIdleForTest();
    std::printf("win_tabs=%d\n", win.tabCount());
    if (const char* sm = std::getenv("VVG_SCROLLMODE"); sm && *sm && *sm != '0')
        std::printf("scroll=%s\n", win.scrollModeForTest());
    // Optional shortcut dump: VVG_SHORTCUTS=1 lists each key and its
    // action(s), then shortcut_conflicts=N.
    if (const char* sk = std::getenv("VVG_SHORTCUTS"); sk && *sk && *sk != '0')
        win.dumpShortcutsForTest();
    // Optional menu dump: VVG_MENU_DUMP=1 (the menu bar and ≡ trees).
    if (const char* md = std::getenv("VVG_MENU_DUMP"); md && *md && *md != '0')
        win.dumpMenusForTest();
    // Optional stream check: VVG_STREAM_TEST=1 (streamForTest), with
    // VVG_STREAM_BUDGET=<bytes> read at start.
    if (const char* sr = std::getenv("VVG_STREAM_TEST"); sr && *sr && *sr != '0')
        std::printf("stream %s\n", win.streamForTest().toStdString().c_str());
    // Optional large-file question check: VVG_FULLPASS="<rows>,<bytes>,yes|no"
    // (fullPassForTest).
    if (const char* fp = std::getenv("VVG_FULLPASS"); fp && *fp) {
        const QStringList p = QString::fromLocal8Bit(fp).split(QLatin1Char(','));
        std::printf("fullpass %s\n", win.fullPassForTest(p.value(0).toLongLong(), p.value(1).toLongLong(),
                                                          p.value(2) == QLatin1String("yes"))
                                          .toStdString().c_str());
    }
    // Optional cancel check: VVG_CANCEL_TEST=<ms> (cancelForTest).
    if (const char* ct = std::getenv("VVG_CANCEL_TEST"); ct && *ct)
        std::printf("cancel %s\n", win.cancelForTest(std::atoi(ct)).toStdString().c_str());
    // Optional reference check: VVG_REFERENCE=<fasta> (referenceForTest).
    if (const char* rf = std::getenv("VVG_REFERENCE"); rf && *rf)
        std::printf("reference %s\n", win.referenceForTest(QString::fromLocal8Bit(rf)).toStdString().c_str());
    // Optional index build check: VVG_BUILD_INDEX=<region> (buildIndexForTest).
    if (const char* bi = std::getenv("VVG_BUILD_INDEX"); bi && *bi)
        std::printf("index %s\n", win.buildIndexForTest(QString::fromLocal8Bit(bi)).toStdString().c_str());
    // Optional vertical jump check: VVG_GOTO="<0-based row>[,<frozen columns>]".
    if (const char* gt = std::getenv("VVG_GOTO"); gt && *gt) {
        const QStringList p = QString::fromLocal8Bit(gt).split(QLatin1Char(','));
        std::printf("goto %s\n", win.gotoForTest(p.value(0).toInt(), p.value(1).toInt())
                                      .toStdString().c_str());
    }
    // Optional file details check: VVG_DETAILS=1 (fileDetailsForTest).
    if (const char* fd = std::getenv("VVG_DETAILS"); fd && *fd && *fd != '0')
        std::printf("details\n%s", win.fileDetailsForTest().toUtf8().constData());
    // Optional column-window check: VVG_HWINDOW=1 (columnWindowForTest).
    if (const char* hw = std::getenv("VVG_HWINDOW"); hw && *hw && *hw != '0')
        std::printf("hwindow %s\n", win.columnWindowForTest().toUtf8().constData());
    if (const char* lc = std::getenv("VVG_LONGCELLS"); lc && *lc)
        std::printf("longcells %s\n", win.longCellsForTest(QString::fromUtf8(lc)).toUtf8().constData());
    if (const char* hs = std::getenv("VVG_HSCROLL"); hs && *hs)
        {
            auto [val, max] = win.hscrollForTest(std::atoi(hs));
            std::printf("hscroll=%d max=%d\n", val, max);
        }
    // Optional per-tab dimension dump: VVG_TABDIMS=1 (verifies dense 2-D
    // matrix previews are capped, not fully densified).
    if (const char* td = std::getenv("VVG_TABDIMS"); td && *td && *td != '0')
        win.dumpTabDims();
    // Optional tab close before the re-open check: VVG_CLOSE=<tab index>
    // (a closed file must stay closed when another file re-opens).
    if (const char* cl = std::getenv("VVG_CLOSE"); cl && *cl)
        win.closeTabForTest(std::atoi(cl));
    // Optional region/pileup re-open check: VVG_REGION="chr1:…" [VVG_NCBI=1]
    // [VVG_PILEUP=1]. It re-opens the active tab's file only;
    // VVG_TABDIMS_AFTER=1 then prints every tab.
    const char* rg = std::getenv("VVG_REGION");
    bool pileup = std::getenv("VVG_PILEUP") != nullptr;
    const char* tg = std::getenv("VVG_TAGS");
    bool gtStats = std::getenv("VVG_GTSTATS") != nullptr;
    bool contigs = std::getenv("VVG_CONTIGS") != nullptr;
    if ((rg && *rg) || pileup || (tg && *tg) || gtStats || contigs) {
        win.applyRegionQuery(QString::fromLocal8Bit(rg ? rg : ""),
                             std::getenv("VVG_NCBI") != nullptr, 0, pileup,
                             QString::fromLocal8Bit(tg ? tg : ""), gtStats, contigs);
        win.waitIdleForTest();
        std::printf("region '%s' pileup=%d tags='%s' gtstats=%d contigs=%d "
                    "-> tabs=%d rows=%d cols=%d\n",
                    rg ? rg : "", pileup ? 1 : 0, tg ? tg : "", gtStats ? 1 : 0,
                    contigs ? 1 : 0,
                    win.tabCount(), win.firstTabRows(), win.firstTabCols());
        if (const QString note = win.regionNoteForTest(); !note.isEmpty())
            std::printf("region-note %s\n", note.toUtf8().constData());
        if (const char* ta = std::getenv("VVG_TABDIMS_AFTER"); ta && *ta && *ta != '0')
            win.dumpTabDims();
    }
    // Optional async-filter check: VVG_AFILTER="<expr>" (off-thread + pump).
    if (const char* af = std::getenv("VVG_AFILTER"); af && *af) {
        int rows = win.applyFilterAsyncForTest(QString::fromLocal8Bit(af));
        std::printf("afilter '%s' -> rows=%d\n", af, rows);
    }
    // Optional async-find check: VVG_AFIND="<regex>" (off-thread + pump).
    if (const char* fa = std::getenv("VVG_AFIND"); fa && *fa) {
        qint64 n = win.findAsyncForTest(QString::fromLocal8Bit(fa));
        std::printf("afind '%s' -> matches=%lld\n", fa, (long long)n);
    }
    // Optional tab / sort / hidden-column setup and the Copy-as-vv-command
    // result: VVG_TAB=<index>, VVG_SORT="COL[:desc]", VVG_HIDE="A,B",
    // VVG_COPYCMD=1 prints "cmd=<command line>".
    if (const char* ti = std::getenv("VVG_TAB"); ti && *ti)
        win.selectTabForTest(std::atoi(ti));
    // Optional Find check: VVG_WFIND="<regex>[;<regex>…]" runs Find (as the
    // find bar's Enter does) for each, from where the last one landed.
    if (const char* wf = std::getenv("VVG_WFIND"); wf && *wf)
        for (const QString& q : QString::fromLocal8Bit(wf).split(QLatin1Char(';')))
            std::printf("wfind '%s' -> %s\n", q.toUtf8().constData(),
                        win.findForTest(q).toUtf8().constData());
    // Optional context-bar dump: VVG_CONTEXT=1 prints the active tab's
    // format options, e.g. "context: region pileup tags contigs".
    if (const char* cx = std::getenv("VVG_CONTEXT"); cx && *cx && *cx != '0')
        std::printf("context: %s\n", win.contextForTest().toUtf8().constData());
    // Optional header check: VVG_HEADER=1 (the first column's header).
    if (const char* hd = std::getenv("VVG_HEADER"); hd && *hd && *hd != '0')
        std::printf("header %s\n", win.headerForTest().toUtf8().constData());
    // Optional cell-filter check: VVG_CELLFILTER="row,col,…" (Filter to)
    // or VVG_CELLEXCLUDE (Exclude) on the active tab.
    if (const char* cf = std::getenv("VVG_CELLFILTER"); cf && *cf)
        std::printf("cellfilter %s\n", win.cellFilterForTest(QString::fromLocal8Bit(cf), false).toUtf8().constData());
    if (const char* ce = std::getenv("VVG_CELLEXCLUDE"); ce && *ce)
        std::printf("cellexclude %s\n", win.cellFilterForTest(QString::fromLocal8Bit(ce), true).toUtf8().constData());
    // Optional sort-click check: VVG_HEADERSORT="3,+0,…" (headerSortForTest).
    if (const char* hs = std::getenv("VVG_HEADERSORT"); hs && *hs)
        win.headerSortForTest(QString::fromLocal8Bit(hs));
    // Optional Open URL check: VVG_OPENURL_STATE=1.
    if (const char* ou = std::getenv("VVG_OPENURL_STATE"); ou && *ou && *ou != '0')
        std::printf("openurl %s\n", win.openUrlStateForTest().toUtf8().constData());
    // Optional filter-history check: VVG_FILTERHIST="expr;expr…" applies
    // each through the Filter box, VVG_SAVEFILTER=<name> saves the last.
    if (const char* fh = std::getenv("VVG_FILTERHIST"); fh) {
        const char* sv = std::getenv("VVG_SAVEFILTER");
        std::printf("filterhist %s\n", win.filterHistoryForTest(
            QString::fromLocal8Bit(fh).split(QLatin1Char(';'), Qt::SkipEmptyParts),
            sv ? QString::fromLocal8Bit(sv) : QString()).toUtf8().constData());
    }
    // Optional reload check: VVG_RELOAD_TEST="filter;COL[:desc];HIDDEN"
    // with VVG_RELOAD_APPEND=<line> (reloadForTest).
    if (const char* rt = std::getenv("VVG_RELOAD_TEST"); rt && *rt) {
        const char* ap = std::getenv("VVG_RELOAD_APPEND");
        std::printf("reload %s\n", win.reloadForTest(QString::fromLocal8Bit(rt),
                                                     ap ? QString::fromLocal8Bit(ap) : QString())
                                       .toUtf8().constData());
    }
    // Optional palette check: VVG_PALETTE="<query>" (the commands it lists).
    if (const char* pq = std::getenv("VVG_PALETTE"); pq)
        win.dumpPaletteForTest(QString::fromLocal8Bit(pq));
    // Optional help check: VVG_HELP=1 (dumpHelpForTest).
    if (const char* hp = std::getenv("VVG_HELP"); hp && *hp && *hp != '0')
        win.dumpHelpForTest();
    // Optional tab-label check: VVG_TABLABELS=1 (dumpTabLabelsForTest).
    if (const char* tl = std::getenv("VVG_TABLABELS"); tl && *tl && *tl != '0')
        win.dumpTabLabelsForTest();
    // Optional command check: VVG_RUN="<command>;col=<name>;…" (runForTest).
    if (const char* rn = std::getenv("VVG_RUN"); rn && *rn)
        win.runForTest(QString::fromUtf8(rn));
    // Optional zoom check: VVG_ZOOM="in,in,out,reset" (zoomForTest).
    if (const char* zm = std::getenv("VVG_ZOOM"); zm && *zm)
        win.zoomForTest(QString::fromLocal8Bit(zm));
    // Optional settings check: VVG_SETTINGS="<key>=<value>;dialog;…"
    // (settingsForTest).
    if (const char* se = std::getenv("VVG_SETTINGS"); se && *se)
        win.settingsForTest(QString::fromUtf8(se));
    // Optional width check: VVG_COLWIDTHS=1 (the active tab's columns).
    if (const char* cw = std::getenv("VVG_COLWIDTHS"); cw && *cw && *cw != '0')
        std::printf("colwidths %s\n", win.colWidthsForTest().toUtf8().constData());
    // Optional Open-dialog check: VVG_FILTERS=1 prints its file types.
    if (const char* fl = std::getenv("VVG_FILTERS"); fl && *fl && *fl != '0')
        MainWindow::dumpOpenFiltersForTest();
    // Optional settings check: VVG_TOGGLE_TYPES=1 toggles View ▸ Column
    // Types, prints how long the action took and the header after it.
    if (const char* tt = std::getenv("VVG_TOGGLE_TYPES"); tt && *tt && *tt != '0') {
        const qint64 ms = win.toggleTypesForTest();
        std::printf("toggle_ms=%lld header %s\n", (long long)ms,
                    win.headerForTest().toUtf8().constData());
    }
    // Optional layout check: VVG_WIDTH=<px> shows the window that wide and
    // prints "width=<actual> overlaps=<n>" for the toolbar and the strip.
    if (const char* wd = std::getenv("VVG_WIDTH"); wd && *wd)
        std::printf("%s\n", win.overlapsForTest(std::atoi(wd)).toUtf8().constData());
    // Optional lazy-tab check: VVG_BUILT=1 prints "built=N/M", the tabs
    // whose model exists (has read the source) of all tabs.
    if (const char* bt = std::getenv("VVG_BUILT"); bt && *bt && *bt != '0')
        std::printf("built=%d/%d\n", win.builtTabsForTest(), win.tabCountForTest());
    // Optional asynchronous-read checks: VVG_CELLS="row:col,…" (cellsForTest),
    // VVG_CLOSE_LOADING=<tab> (closeLoadingForTest).
    if (const char* ce = std::getenv("VVG_CELLS"); ce && *ce)
        std::printf("cells %s\n", win.cellsForTest(QString::fromLocal8Bit(ce)).toUtf8().constData());
    if (const char* cl = std::getenv("VVG_CLOSE_LOADING"); cl && *cl)
        std::printf("close-loading %s\n", win.closeLoadingForTest(std::atoi(cl)).toUtf8().constData());
    // Input on a busy tab: VVG_EARLY="<tab>;<filter>;<find>" with
    // VVG_TEST_READ_DELAY_MS, VVG_CANCEL_STATE="<filter>;<filter>",
    // VVG_MENU_RELOAD=<line>.
    if (const char* ea = std::getenv("VVG_EARLY"); ea && *ea) {
        const QStringList q = QString::fromLocal8Bit(ea).split(QLatin1Char(';'));
        std::printf("early %s\n", win.earlyInputForTest(q.value(0).toInt(), q.value(1), q.value(2)).toUtf8().constData());
    }
    if (const char* cs = std::getenv("VVG_CANCEL_STATE"); cs && *cs) {
        const QStringList q = QString::fromLocal8Bit(cs).split(QLatin1Char(';'));
        std::printf("cancel-state %s\n", win.cancelStateForTest(q.value(0), q.value(1)).toUtf8().constData());
    }
    // VVG_DOUBLE_RELOAD="<filter>;<COL[:desc]>;<hidden>" with
    // VVG_TEST_READ_DELAY_MS, VVG_BUSY=<second tab>.
    if (const char* dr = std::getenv("VVG_DOUBLE_RELOAD"); dr && *dr)
        std::printf("double-reload %s\n", win.doubleReloadForTest(QString::fromLocal8Bit(dr)).toUtf8().constData());
    if (const char* bs = std::getenv("VVG_BUSY"); bs && *bs)
        std::printf("busy %s\n", win.busyForTest(std::atoi(bs)).toUtf8().constData());
    if (const char* mr = std::getenv("VVG_MENU_RELOAD"); mr && *mr)
        std::printf("menu-reload %s\n", win.menuReloadForTest(QString::fromLocal8Bit(mr)).toUtf8().constData());
    // Optional superseded-jobs check: VVG_RACE="<filter>" (raceForTest).
    if (const char* rc = std::getenv("VVG_RACE"); rc && *rc)
        std::printf("race %s\n", win.raceForTest(QString::fromLocal8Bit(rc)).toUtf8().constData());
    // VVG_SORT="COL[:desc][,COL2[:desc]…]": sort keys, the first deciding.
    if (const char* so = std::getenv("VVG_SORT"); so && *so) {
        const QString bad = win.sortActiveByNames(QString::fromLocal8Bit(so).split(QLatin1Char(',')));
        if (!bad.isEmpty()) std::fprintf(stderr, "vvg: no column '%s' to sort\n", bad.toLocal8Bit().constData());
    }
    // Optional paint check: VVG_SETTLE=<ms> (after VVG_SORT): the shown
    // view must stop reading with every visible row loaded.
    if (const char* st = std::getenv("VVG_SETTLE"); st && *st)
        std::printf("settle %s\n", win.settleForTest(std::atoi(st)).toUtf8().constData());
    if (const char* hd = std::getenv("VVG_HIDE"); hd && *hd)
        for (const QString& c : QString::fromLocal8Bit(hd).split(QLatin1Char(',')))
            if (!win.hideActiveColumnForTest(c))
                std::fprintf(stderr, "vvg: no column '%s' to hide\n", c.toLocal8Bit().constData());
    // Optional Genome Goggles check: VVG_GG_CMD=<row> (-1: the file).
    if (const char* gc = std::getenv("VVG_GG_CMD"); gc && *gc)
        std::printf("ggcmd %s\n", win.ggCommandForTest(std::atoi(gc)).toUtf8().constData());
    // Optional sequence-colour check: VVG_SEQRENDER=1.
    if (const char* sr = std::getenv("VVG_SEQRENDER"); sr && *sr && *sr != '0')
        std::printf("seqrender %s\n", win.seqRenderForTest().toUtf8().constData());
    // Optional frozen-column check: VVG_FREEZE="<n>,<window width>".
    if (const char* fz = std::getenv("VVG_FREEZE"); fz && *fz) {
        const QStringList q = QString::fromLocal8Bit(fz).split(QLatin1Char(','));
        std::printf("freeze %s\n", win.freezeForTest(q.value(0).toInt(), q.value(1, QStringLiteral("420")).toInt())
                                       .toUtf8().constData());
        if (const char* ff = std::getenv("VVG_FREEZE_FOLLOW"); ff && *ff)
            std::printf("freeze-follow %s\n", win.freezeFollowForTest().toUtf8().constData());
    }
    // Optional session checks: VVG_REOPEN_CLOSED=<tab> closes that tab
    // and reopens it; VVG_SESSION_SAVE=1 saves the session as closing the
    // window does; VVG_RESTORE=1 (with no files) restores it;
    // VVG_VIEWSTATES=1 prints each tab's view state.
    if (const char* rc = std::getenv("VVG_REOPEN_CLOSED"); rc && *rc) {
        win.closeTabForTest(std::atoi(rc));
        const bool ok = win.reopenClosedTab();
        std::printf("reopen-closed %d\nreopened rows=%d\n", ok ? 1 : 0, win.activeRowsForTest());
    }
    if (const char* sr = std::getenv("VVG_RESTORE"); sr && *sr && *sr != '0' && paths.isEmpty())
        std::printf("restored files=%d\n", win.restoreSession());
    // Optional slice step: VVG_SLICE=<delta> clicks the slice stepper of an
    // array of 3+ axes and prints the first column's statistics before and
    // after, the tab's command, and where a reload of the file leaves it.
    if (const char* sl = std::getenv("VVG_SLICE"); sl && *sl)
        std::printf("slice %s\n", win.sliceForTest(std::atoi(sl)).toUtf8().constData());
    // VVG_STEPS="step;…": what a user does in the active table (stepsForTest).
    if (const char* st = std::getenv("VVG_STEPS"); st && *st)
        std::printf("%s\n", win.stepsForTest(QString::fromUtf8(st)).toUtf8().constData());
    // VVG_PLOT="step;…": the active obsm tab's plot (plotForTest).
    if (const char* pl = std::getenv("VVG_PLOT"); pl && *pl)
        std::printf("plot %s\n", win.plotForTest(QString::fromUtf8(pl)).toUtf8().constData());
    if (const char* vs = std::getenv("VVG_VIEWSTATES"); vs && *vs && *vs != '0')
        win.dumpViewStatesForTest();
    if (const char* ss = std::getenv("VVG_SESSION_SAVE"); ss && *ss && *ss != '0') {
        win.saveSessionForTest();
        std::printf("session saved\n");
    }
    // Optional copy / export-selection checks: VVG_SELECT="r0,c0,r1,c1"
    // selects a block (after VVG_SORT / VVG_HIDE), then VVG_COPYAS=<fmt>
    // prints the clipboard and VVG_EXPORT_SEL=<path> exports it.
    if (const char* se = std::getenv("VVG_SELECT"); se && *se) {
        const QStringList q = QString::fromLocal8Bit(se).split(QLatin1Char(','));
        if (q.size() == 4) win.selectForTest(q[0].toInt(), q[1].toInt(), q[2].toInt(), q[3].toInt());
        if (const char* ca = std::getenv("VVG_COPYAS"); ca && *ca)
            std::printf("copyas:\n%s\n", win.copyAsForTest(QString::fromLocal8Bit(ca)).toUtf8().constData());
        if (const char* es = std::getenv("VVG_EXPORT_SEL"); es && *es) {
            qint64 rows = 0;
            const QString err = win.exportSelectionForTest(QString::fromLocal8Bit(es), &rows);
            if (err.isEmpty()) std::printf("export-selection -> rows=%lld\n", (long long)rows);
            else std::printf("export-selection -> error: %s\n", err.toUtf8().constData());
        }
    }
    if (const char* ex = std::getenv("VVG_EXPORT"); ex && *ex) {
        qint64 rows = 0;
        const char* ec = std::getenv("VVG_EXPORT_CANCEL_AFTER");
        QString err = win.exportActiveForTest(QString::fromLocal8Bit(ex), &rows,
                                              ec && *ec ? std::atoll(ec) : -1);
        if (err.isEmpty()) std::printf("export -> rows=%lld\n", (long long)rows);
        else               std::printf("export -> error: %s\n", err.toStdString().c_str());
    }
    if (const char* cc = std::getenv("VVG_COPYCMD"); cc && *cc && *cc != '0')
        std::printf("cmd=%s\n", win.commandForActiveTab().toLocal8Bit().constData());
    // Optional detail-dock check: VVG_DETAIL="r,c;r,c;…" moves the cursor
    // and prints "detail r,c -> row=… rows=… first=… reused=…" per step.
    if (const char* dt = std::getenv("VVG_DETAIL"); dt && *dt)
        for (const QString& step : QString::fromLocal8Bit(dt).split(QLatin1Char(';'))) {
            const QStringList rc = step.split(QLatin1Char(','));
            if (rc.size() != 2) continue;
            std::printf("detail %s -> %s\n", step.toLocal8Bit().constData(),
                        win.detailForTest(rc[0].toInt(), rc[1].toInt()).toLocal8Bit().constData());
        }
    // Optional Column tab: VVG_COLSTATS=<display column> prints
    // "colstats <statistic=value …> top=… scope=…".
    // VVG_STATS_AUTO_ROWS=N: summarise only on request above N rows
    // (default 10,000,000); VVG_COLSTATS_COMPUTE=<display column> then
    // clicks the Compute button and prints "colstats-compute …".
    if (const char* ar = std::getenv("VVG_STATS_AUTO_ROWS"); ar && *ar)
        win.setStatsAutoRowsForTest(std::atoll(ar));
    if (const char* cs = std::getenv("VVG_COLSTATS"); cs && *cs)
        std::printf("colstats %s\n", win.columnStatsForTest(std::atoi(cs)).toUtf8().constData());
    if (const char* cc = std::getenv("VVG_COLSTATS_COMPUTE"); cc && *cc)
        std::printf("colstats-compute %s\n",
                    win.computeColumnStatsForTest(std::atoi(cc)).toUtf8().constData());
    // Optional header click: VVG_HEADERCLICK=<display column> clicks
    // that column's header and prints "headerclick sort=… cursor=r,c
    // title=… where=… <Column tab>".
    if (const char* hc = std::getenv("VVG_HEADERCLICK"); hc && *hc)
        std::printf("headerclick %s\n", win.headerClickForTest(std::atoi(hc)).toUtf8().constData());
    // Optional Column-tab location: VVG_SHOWCOL=<display column> prints
    // "showcol before=… after=… x=… visible=…".
    if (const char* sc = std::getenv("VVG_SHOWCOL"); sc && *sc)
        std::printf("showcol %s\n", win.showColumnForTest(std::atoi(sc)).toUtf8().constData());
    // Optional selection summary: VVG_SELSUM="r0,c0,r1,c1" selects that
    // block and prints "selsum <status-bar text>".
    if (const char* ss = std::getenv("VVG_SELSUM"); ss && *ss) {
        const QStringList q = QString::fromLocal8Bit(ss).split(QLatin1Char(','));
        if (q.size() == 4)
            std::printf("selsum %s\n", win.selectionSummaryForTest(
                q[0].toInt(), q[1].toInt(), q[2].toInt(), q[3].toInt()).toUtf8().constData());
    }
    // Optional JSON tree check: VVG_TREE=<jq path> selects it in the
    // active tree tab and prints it; VVG_TREE_TABLE=1 then opens the
    // records there as a table tab and prints its size.
    if (const char* tp = std::getenv("VVG_TREE"); tp && *tp)
        win.jsonTreeForTest(QString::fromLocal8Bit(tp), std::getenv("VVG_TREE_TABLE") != nullptr);
    // Optional tree find: VVG_TREE_FIND="q1;q2;…" runs Find (forward;
    // a query starting with "?" backward) from the selection, one after
    // another, printing where each lands.
    if (const char* tf = std::getenv("VVG_TREE_FIND"); tf && *tf)
        for (const QString& q : QString::fromLocal8Bit(tf).split(QLatin1Char(';')))
            win.jsonFindForTest(q.startsWith(QLatin1Char('?')) ? q.mid(1) : q, !q.startsWith(QLatin1Char('?')));
    // Optional screenshot for the docs: VVG_SCREENSHOT=out.png, after the
    // options above (tab, sort, detail row, ...); VVG_SCREENSHOT_SIZE=WxH
    // (default 1100x700). Works headless (QT_QPA_PLATFORM=offscreen).
    if (const char* sh = std::getenv("VVG_SCREENSHOT"); sh && *sh) {
        int w = 1100, h = 700;
        if (const char* sz = std::getenv("VVG_SCREENSHOT_SIZE"); sz && *sz)
            std::sscanf(sz, "%dx%d", &w, &h);
        win.resize(std::max(320, w), std::max(240, h));
        win.show();
        // Let layout and short animations (the filter field's clear
        // button fades in) finish, so the image is the same every run.
        QElapsedTimer settle;
        settle.start();
        while (settle.elapsed() < 400) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        win.waitIdleForTest();
        if (win.grab().save(QString::fromLocal8Bit(sh)))
            std::printf("screenshot -> %s\n", sh);
        else {
            std::fprintf(stderr, "vvg: cannot write %s\n", sh);
            return 1;
        }
    }
    return 0;
}
