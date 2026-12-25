// What is done with a table tab (see mainwindow.h).
#include "mainwindow.h"

// A highlight over `r` of `host` that fades out, drawing the eye to a column
// just scrolled into view.
static void flashRect(QWidget* host, const QRect& r) {
    auto* w = new QWidget(host);
    w->setAttribute(Qt::WA_TransparentForMouseEvents);
    w->setAutoFillBackground(true);
    QPalette pal = w->palette();
    QColor c = host->palette().color(QPalette::Highlight);
    c.setAlpha(110);
    pal.setColor(QPalette::Window, c);
    w->setPalette(pal);
    w->setGeometry(r);
    auto* eff = new QGraphicsOpacityEffect(w);
    w->setGraphicsEffect(eff);
    auto* anim = new QPropertyAnimation(eff, "opacity", w);
    anim->setDuration(900);
    anim->setStartValue(1.0);
    anim->setEndValue(0.0);
    anim->setEasingCurve(QEasingCurve::InQuad);
    QObject::connect(anim, &QPropertyAnimation::finished, w, &QObject::deleteLater);
    w->show();
    anim->start();
}

// A column header's right-click menu (`h`: the table's header or the
// frozen columns').
void MainWindow::headerMenu(ArrowTableModel* model, TableView* view, QHeaderView* h, const QPoint& p) {
    const int section = h->logicalIndexAt(p);
    QMenu menu(this);
    // The tab can be replaced while the menu is open.
    auto add = [&, m = QPointer(model), v = QPointer(view)](const QString& text, auto fn) {
        QAction* a = menu.addAction(text);
        connect(a, &QAction::triggered, this, [m, v, fn] { if (m && v) fn(); });
        return a;
    };
    if (section >= 0) {
        add(tr("Sort &Ascending"),
                [=, this] { sortByColumn(model, view, section, Qt::AscendingOrder); });
        add(tr("Sort &Descending"),
                [=, this] { sortByColumn(model, view, section, Qt::DescendingOrder); });
    }
    if (section >= 0 && !model->sortKeys().empty() && model->sortColumn() != section) {
        add(tr("Then Sort Ascending"),
                [=, this] { addSortKey(model, view, section, Qt::AscendingOrder); });
        add(tr("Then Sort Descending"),
                [=, this] { addSortKey(model, view, section, Qt::DescendingOrder); });
    }
    add(tr("Clear &Sort"), [=, this] { clearSortOf(model, view); })->setEnabled(model->sortColumn() >= 0);
    if (section >= 0) {
        menu.addSeparator();
        add(tr("&Hide Column"),
                [=, this] { view->setColumnHidden(section, true); refreshColumnsMenu(); });
        // Coloured bases / qualities can be turned off for the column.
        if (auto* sd = dynamic_cast<SequenceDelegate*>(view->itemDelegateForColumn(section))) {
            const QString plain = (sd->kind() == SequenceDelegate::Kind::Bases      ? tr("Plain Bases")
                                            : sd->kind() == SequenceDelegate::Kind::Residues ? tr("Plain Residues")
                                                                                             : tr("Plain Qualities"));
            add(plain, [view, section] {
                view->setItemDelegateForColumn(section, nullptr);
                // The ruler counts fixed-width characters: gone with them.
                if (auto* th = dynamic_cast<TypedHeaderView*>(view->horizontalHeader()))
                    th->setRuler(section, 0, 0);
                view->viewport()->update();
            });
        }
        // Freeze the visible columns up to this one (on-screen order).
        int upTo = 0;
        for (int vis = 0; vis <= view->horizontalHeader()->visualIndex(section); ++vis)
            upTo += !view->isColumnHidden(view->horizontalHeader()->logicalIndex(vis));
        add(upTo == 1 ? tr("&Freeze This Column") : tr("&Freeze Columns up to Here"),
            [this, view, upTo] { setFrozenColumns(view, upTo); });
        if (view->frozenColumns() > 0)
            add(tr("&Unfreeze Columns"),
                [this, view] { setFrozenColumns(view, 0); });
        // The field reference's entry for this column, when it has one.
        const QString name = model->headerData(section, Qt::Horizontal, Qt::DisplayRole).toString();
        if (const QString anchor = HelpDialog::anchorFor(name); !anchor.isEmpty())
            connect(menu.addAction(tr("Field Reference: %1").arg(name)), &QAction::triggered,
                    this, [this, anchor] { HelpDialog::showReference(this, anchor); });
    }
    menu.exec(h->mapToGlobal(p));
}

// The active table, its model and the cursor's column; false on a tab
// that is not a table or has no columns yet.
bool MainWindow::cursorColumn(TableView** v, ArrowTableModel** m, int* col) const {
    *v = qobject_cast<TableView*>(activeView());
    *m = activeModel();
    if (!*v || !*m || !(*m)->isReady() || (*m)->displayColumnCount() == 0) return false;
    *col = std::clamp(currentColumn(*v), 0, (*m)->displayColumnCount() - 1);
    return true;
}

void MainWindow::sortCursorColumn(Qt::SortOrder ord, bool add) {
    TableView* v; ArrowTableModel* m; int col;
    if (!cursorColumn(&v, &m, &col)) return;
    activeTab()->keepCol = col;
    if (add && !m->sortKeys().empty()) addSortKey(m, v, col, ord);
    else sortByColumn(m, v, col, ord);
}

// Hide the cursor's column; the cursor moves to the next column shown
// (the previous one at the right edge).
void MainWindow::hideCursorColumn() {
    TableView* v; ArrowTableModel* m; int col;
    if (!cursorColumn(&v, &m, &col)) return;
    QHeaderView* h = v->horizontalHeader();
    int next = -1;
    for (int vis = h->visualIndex(col) + 1; vis < h->count() && next < 0; ++vis)
        if (!h->isSectionHidden(h->logicalIndex(vis))) next = h->logicalIndex(vis);
    for (int vis = h->visualIndex(col) - 1; vis >= 0 && next < 0; --vis)
        if (!h->isSectionHidden(h->logicalIndex(vis))) next = h->logicalIndex(vis);
    if (next < 0) {
        statusBar()->showMessage(tr("The last column shown stays"), 3000);
        return;
    }
    const int row = std::max(0, v->currentIndex().row());
    v->setColumnHidden(col, true);
    if (m->rowCount() > 0)
        v->selectionModel()->setCurrentIndex(m->index(std::min(row, m->rowCount() - 1), next),
                                             QItemSelectionModel::ClearAndSelect);
    else activeTab()->keepCol = next;
    refreshColumnsMenu();
}

void MainWindow::showAllColumns() {
    auto* v = activeView();
    if (!v) return;
    QHeaderView* h = v->horizontalHeader();
    for (int c = 0; c < h->count(); ++c)
        if (h->isSectionHidden(c)) v->setColumnHidden(c, false);
    refreshColumnsMenu();
}

// Freeze the visible columns up to the cursor's; the same key on the
// last frozen column unfreezes.
void MainWindow::freezeToCursorColumn() {
    TableView* v; ArrowTableModel* m; int col;
    if (!cursorColumn(&v, &m, &col)) return;
    QHeaderView* h = v->horizontalHeader();
    int upTo = 0;
    for (int vis = 0; vis <= h->visualIndex(col); ++vis)
        upTo += !v->isColumnHidden(h->logicalIndex(vis));
    setFrozenColumns(v, v->frozenColumns() == upTo ? 0 : upTo);
}

// The cursor column as wide as the widest of its cells read so far (the
// first 2,000 rows at most) and its header, up to the table's width: the
// 50-character cap of a tab's first layout does not apply.
void MainWindow::fitCursorColumn() {
    TableView* v; ArrowTableModel* m; int col;
    if (!cursorColumn(&v, &m, &col)) return;
    auto* th = dynamic_cast<TypedHeaderView*>(v->horizontalHeader());
    const QFontMetrics typeFm(th ? th->typeFont() : v->font());
    int w = columnHeaderFloor(m, col, v->fontMetrics(), th && th->showTypes() ? &typeFm : nullptr);
    const bool seq = dynamic_cast<SequenceDelegate*>(v->itemDelegateForColumn(col)) != nullptr;
    const int ch = seq ? SequenceDelegate::charAdvance(v)
                       : std::max(1, v->fontMetrics().horizontalAdvance(QLatin1Char('0')));
    const int rows = (int)std::min<int64_t>({m->loadedPrefixRows(), (int64_t)m->rowCount(), 2000});
    for (int r = 0; r < rows; ++r) {
        const QString t = m->index(r, col).data(Qt::DisplayRole).toString();
        if (t.isEmpty()) continue;
        w = std::max(w, (seq ? (int)t.size() * ch : v->fontMetrics().horizontalAdvance(t)) + 2 * ch);
    }
    v->horizontalHeader()->resizeSection(col, std::min(w, std::max(8 * ch, v->viewport()->width())));
    activeTab()->zoomWidths.remove(col);
}

// Every column sized again as when the tab opened.
void MainWindow::resetColumnWidths() {
    TableView* v; ArrowTableModel* m; int col;
    if (!cursorColumn(&v, &m, &col)) return;
    activeTab()->zoomWidths.clear();
    autosizeColumns(v, m, maxColumnChars_);
}

// The column `text` names: its exact name, else the same ignoring case,
// else the first name that contains it; -1 for none.
int MainWindow::matchColumn(const QStringList& names, const QString& text) {
    const QString t = text.trimmed();
    if (t.isEmpty()) return -1;
    int at = names.indexOf(t);
    for (int c = 0; at < 0 && c < names.size(); ++c)
        if (names[c].compare(t, Qt::CaseInsensitive) == 0) at = c;
    for (int c = 0; at < 0 && c < names.size(); ++c)
        if (names[c].contains(t, Qt::CaseInsensitive)) at = c;
    return at;
}

// Move the cursor to display column `col`, in its row, and scroll there;
// a hidden column is shown first.
void MainWindow::goToColumn(int col) {
    TableView* v; ArrowTableModel* m; int cur;
    if (!cursorColumn(&v, &m, &cur) || col < 0 || col >= m->displayColumnCount()) return;
    if (v->isColumnHidden(col)) { v->setColumnHidden(col, false); refreshColumnsMenu(); }
    if (m->rowCount() > 0) {
        const int row = v->currentIndex().isValid() ? v->currentIndex().row() : std::max(0, v->rowAt(0));
        v->selectionModel()->setCurrentIndex(m->index(row, col), QItemSelectionModel::ClearAndSelect);
    } else {
        activeTab()->keepCol = col;
    }
    showCursorColumn();
    v->setFocus();
}

void MainWindow::gotoColumnDialog() {
    TableView* v; ArrowTableModel* m; int cur;
    if (!cursorColumn(&v, &m, &cur)) return;
    QStringList names;
    for (int c = 0; c < m->displayColumnCount(); ++c) names << m->columnName(c);
    QInputDialog dlg(this);
    dlg.setWindowTitle(tr("Go to column"));
    dlg.setInputMode(QInputDialog::TextInput);
    dlg.setLabelText(tr("Column (a name, or part of one; %L1 columns):").arg(names.size()));
    if (auto* edit = dlg.findChild<QLineEdit*>()) {
        auto* completer = new QCompleter(names, edit);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setFilterMode(Qt::MatchContains);
        edit->setCompleter(completer);
    }
    if (dlg.exec() != QDialog::Accepted) return;
    const int col = matchColumn(names, dlg.textValue());
    if (col < 0) statusBar()->showMessage(tr("No column named like \"%1\"").arg(dlg.textValue().trimmed()), 4000);
    else goToColumn(col);
}

// Rebuild the View ▸ Columns checkable list for the active table.
void MainWindow::refreshColumnsMenu() {
    if (!columnsMenu_) return;
    columnsMenu_->clear();
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v || m->displayColumnCount() == 0) {
        columnsMenu_->addAction(tr("(no columns)"))->setEnabled(false);
        return;
    }
    // At most kColumnsMenuMax entries: a menu of 62,710 genes is built
    // for nothing (the header menu hides any column).
    constexpr int kColumnsMenuMax = 500;
    const int shown = std::min(m->displayColumnCount(), kColumnsMenuMax);
    for (int c = 0; c < shown; ++c) {
        QAction* a = columnsMenu_->addAction(m->columnName(c));
        a->setCheckable(true);
        a->setChecked(!v->isColumnHidden(c));
        connect(a, &QAction::toggled, this, [v, c](bool on){
            v->setColumnHidden(c, !on);
        });
    }
    if (m->displayColumnCount() > shown)
        columnsMenu_->addAction(tr("%L1 more columns (the column header's menu hides one)")
                                    .arg(m->displayColumnCount() - shown))->setEnabled(false);
}

void MainWindow::gotoRow() {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v || m->rowCount() == 0) return;
    bool ok = false;
    // A stream's rows count up as they are read: say the range there is.
    const int64_t total = m->totalRows();
    const int last = (int)std::min<int64_t>(total >= 0 ? total : m->rowCount(), INT_MAX) - 1;
    const QString label = (total < 0 ? tr("Row number (0 to %1, the rows read so far):")
                                     : tr("Row number (0 to %1):")).arg(QLocale().toString(last));
    const QModelIndex cur = v->currentIndex();
    const int at = cur.isValid() ? (int)std::min<int64_t>(m->sourceRowOf(cur.row()), last) : 0;
    const int row = QInputDialog::getInt(this, tr("Go to row"), label, at, 0, last, 1, &ok);
    if (ok) goToRowNumber(m, v, row);
}

// Go to the row numbered `row` in the row header, wherever a sort put it.
bool MainWindow::goToRowNumber(ArrowTableModel* m, QTableView* v, qint64 row) {
    const int at = m->viewRowOf(row);
    if (at < 0) {
        statusBar()->showMessage(m->hasFilter() ? tr("The filter hides row %1").arg(row)
                                                : tr("Row %1 is not in the table").arg(row), 5000);
        return false;
    }
    goToRow(v, at);
    return true;
}

void MainWindow::goToRow(QTableView* v, int row) {
    const QModelIndex idx = v->model()->index(row, 0);
    v->setCurrentIndex(idx);
    v->scrollTo(idx, QAbstractItemView::PositionAtTop);
}

// Re-open file `id` with `opts`, its new tabs where its old ones were;
// the other files' tabs keep their filters, sorts and columns. When the
// file does not open with `opts` (a region on an un-indexed file, …) its
// tabs and options stay and the reason goes to the status bar.
// The frozen leading columns of a table view (TableView).
int MainWindow::frozenColumns(QTableView* v) {
    auto* t = dynamic_cast<TableView*>(v);
    return t ? t->frozenColumns() : 0;
}

void MainWindow::setFrozenColumns(QTableView* v, int n) {
    if (auto* t = dynamic_cast<TableView*>(v)) t->setFrozenColumns(n);
    scheduleColumnWindow(v, qobject_cast<ArrowTableModel*>(v->model()));
}

bool MainWindow::statsOnRequest(ArrowTableModel* m) const {
    return m->fullPassCost(pathOf(m), statsAutoRows_, passBytes_).over;
}

// Before a sort, filter or find of `m` that reads every row of its file:
// over the limits the user is asked first. `what` names the job
// ("Sorting by QNAME"). False: the view stays as it is.
bool MainWindow::confirmFullPass(ArrowTableModel* m, const QString& what) {
    const QString path = pathOf(m);
    const auto c = m->fullPassCost(path, passRows_, passBytes_);
    if (!c.over) return true;
    ++passAsked_;
    if (passAnswer_ >= 0) return passAnswer_ == 1;
    const QString size = c.rows >= 0 ? tr("%L1 rows").arg(c.rows)
                       : c.remote    ? tr("a remote file")
                                     : QLocale().formattedDataSize(c.fileBytes, 1,
                                           QLocale::DataSizeTraditionalFormat);
    QMessageBox box(QMessageBox::Warning, tr("Read the Whole File?"),
                    tr("%1 reads all of %2 (%3) into memory.")
                        .arg(what, QFileInfo(path).fileName(), size),
                    QMessageBox::NoButton, this);
    box.setInformativeText(
        tr("On a file read front to back (BAM, CRAM, FASTQ, text, …) the rows it reads stay in "
           "memory until the tab is closed, and a large file can take minutes and more memory "
           "than the computer has. To look at a place in an indexed BAM, CRAM or VCF, a region "
           "is faster.\n\nvvg asks above %L1 rows or, while a file's row count is not known, "
           "above a %2 file (Edit \u25b8 Settings… \u25b8 Memory).")
            .arg(passRows_)
            .arg(QLocale().formattedDataSize(passBytes_, 1, QLocale::DataSizeTraditionalFormat)));
    QPushButton* go = box.addButton(tr("Continue"), QMessageBox::AcceptRole);
    QPushButton* cancel = box.addButton(QMessageBox::Cancel);
    QPushButton* limits = box.addButton(tr("Change Limits…"), QMessageBox::ActionRole);
    box.setDefaultButton(cancel);
    box.exec();
    if (box.clickedButton() == limits)
        return editMemoryLimits() && confirmFullPass(m, what);
    return box.clickedButton() == go;
}

// The cursor column; while a job has the model blank, the column the
// cursor will come back in.
int MainWindow::currentColumn(QTableView* v) const {
    const QModelIndex cur = v->selectionModel() ? v->selectionModel()->currentIndex()
                                                : QModelIndex();
    if (cur.isValid()) return cur.column();
    auto* m = qobject_cast<ArrowTableModel*>(v->model());
    const Tab* t = tabOf(m);
    return t ? t->keepCol.value_or(0) : 0;
}

// A windowed tab (ArrowTableModel::columnWindowed) reads the columns on
// screen, a screen's width of columns on either side (at least 16), the
// frozen columns and the cursor's. Set after a scroll, a resize or a
// column change, posted so a burst of scroll events sets it once.
void MainWindow::scheduleColumnWindow(QTableView* v, ArrowTableModel* m) {
    if (!v || !m || !m->columnWindowed() || v->property("vvWindowPending").toBool()) return;
    v->setProperty("vvWindowPending", true);
    QTimer::singleShot(0, v, [this, v, m = QPointer<ArrowTableModel>(m)] {
        v->setProperty("vvWindowPending", false);
        if (m && v->model() == m) updateColumnWindow(v, m);
    });
}

void MainWindow::updateColumnWindow(QTableView* v, ArrowTableModel* m) {
    const int n = m->columnCount();
    if (n == 0) return;
    auto* h = v->horizontalHeader();
    int first = h->visualIndexAt(0);
    int last  = h->visualIndexAt(std::max(0, v->viewport()->width() - 1));
    if (first < 0) first = 0;
    if (last < 0) last = n - 1;                 // the columns end inside the view
    const int span = std::max(16, last - first + 1);
    std::vector<int> cols;
    for (int vis = std::max(0, first - span); vis <= std::min(n - 1, last + span); ++vis)
        if (const int c = h->logicalIndex(vis); c >= 0 && !v->isColumnHidden(c)) cols.push_back(c);
    if (auto* tv = dynamic_cast<TableView*>(v))
        for (int c : tv->frozenLogical()) cols.push_back(c);
    if (v->currentIndex().isValid()) cols.push_back(v->currentIndex().column());
    m->setColumnWindow(std::move(cols));
    sizeWindowColumns(v, m);
}

// Fill the File tab from the active tab's details (asking for them the
// first time; fileDetailsReady calls back). `force`: also when hidden.
void MainWindow::refreshFileTab(bool force) {
    if (!filePanel_ || (!force && !(detailsDock_->isVisible() &&
                                    detailTabs_->currentWidget() == filePanel_)))
        return;
    auto* m = activeModel();
    if (!m) {
        filePanel_->showMessage(activeJsonTab() ? tr("A JSON document") : activePlot() ? tr("A plot") : tr("No file"));
        return;
    }
    if (const auto d = m->fileDetails()) filePanel_->setDetails(*d);
    else                                 filePanel_->showMessage(tr("Reading…"));
}

// Tell the Column tab where its column is: its position, and whether it
// is hidden or scrolled out of the view.
void MainWindow::updateColumnLocation() {
    if (!colPanel_) return;
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v || m->displayColumnCount() == 0) { colPanel_->setLocation(-1, 0, false); return; }
    const int col = std::min(currentColumn(v), m->displayColumnCount() - 1);
    const bool hidden = v->isColumnHidden(col);
    const int x = v->columnViewportPosition(col);
    const bool out = hidden || x + v->columnWidth(col) <= 0 || x >= v->viewport()->width();
    colPanel_->setLocation(col, m->displayColumnCount(), out, hidden);
    if (colPanel_->isVisible()) m->fileDetails();   // the storage block below
    colPanel_->setStorage(m->columnDetails(col));
}

// Scroll the Column tab's column into view (keeping the rows in view)
// and flash it.
void MainWindow::showCursorColumn() {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v || m->displayColumnCount() == 0) return;
    const int col = std::min(currentColumn(v), m->displayColumnCount() - 1);
    if (v->isColumnHidden(col)) return;
    QHeaderView* h = v->horizontalHeader();
    if (m->rowCount() > 0)
        v->scrollTo(m->index(std::max(0, v->rowAt(0)), col), QAbstractItemView::EnsureVisible);
    else   // no rows to scroll to: move the header's scroll bar
        v->horizontalScrollBar()->setValue(
            v->horizontalScrollMode() == QAbstractItemView::ScrollPerPixel
                ? h->sectionPosition(col) : h->visualIndex(col));
    flashRect(v->viewport(), QRect(v->columnViewportPosition(col), 0,
                                   v->columnWidth(col), v->viewport()->height()));
    flashRect(h->viewport(), QRect(h->sectionViewportPosition(col), 0,
                                   h->sectionSize(col), h->height()));
    v->setFocus();
    updateColumnLocation();
}

QString MainWindow::activeFilterText(const ArrowTableModel* m) const {
    const Tab* t = tabOf(m);
    if (t && t->waiting && !t->waiting->filter.isEmpty()) return t->waiting->filter;
    if (t && t->state) return t->state->filter;
    return m->filterText();
}

void MainWindow::cancelColumnStats() {
    if (statsProg_) statsProg_->cancel = true;
    statsProg_.reset();
    statsModel_ = nullptr;
    statsPoll_->stop();
}

// Show the cursor column's summary: from the cache, from the scan in
// progress, or by starting one. `force` runs even with the dock hidden
// (the window self-test).
void MainWindow::refreshColumnStats(bool force) {
    if (!colPanel_ || (!force && !colPanel_->isVisible())) return;
    updateColumnLocation();
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) {
        colPanel_->showNote(tr("Column"), activeJsonTab()
            ? tr("A JSON tree has no columns. Right-click a list of records and open it as a table to summarise it.")
            : QString());
        return;
    }
    if (m->displayColumnCount() == 0) { colPanel_->showNote(tr("Column"), tr("No columns.")); return; }
    const int col = std::min(currentColumn(v), m->displayColumnCount() - 1);
    const int sc = m->sourceColumn(col);
    const QString title = m->columnName(col);
    const QString filter = activeFilterText(m);
    if (m->isComputing()) {
        colPanel_->showNote(title, tr("Waiting for the table's filter or sort to finish…"));
        return;
    }
    const Tab* t = activeTab();
    if (t->stats && t->stats->filter == filter) {
        auto s = t->stats->bySrcCol.find(sc);
        if (s != t->stats->bySrcCol.end()) {
            colPanel_->showSummary(s->second, m->summableDigits(col),
                                   m->schema()->field(sc)->type(),
                                   statsScope(m, *t->stats, s->second));
            return;
        }
    }
    if (statsProg_ && statsModel_ == m && statsFilter_ == filter &&
        std::find(statsCols_.begin(), statsCols_.end(), sc) != statsCols_.end()) {
        showColumnStatsProgress();
        return;
    }
    if (!t->reopen) {
        cancelColumnStats();
        colPanel_->showNote(title,
            tr("This tab was read from a pipe or from a node of a JSON document, so it "
               "cannot be read again in the background. Compute summarises it here; "
               "the window waits until it is done."), true);
        return;
    }
    if (statsOnRequest(m)) {
        // A scan of another column, if one runs, goes on and fills the cache.
        const int64_t rows = m->totalRows();
        const QString size = rows >= 0
            ? tr("This table has %L1 rows.").arg(rows)
            : tr("This file is %1.").arg(QLocale().formattedDataSize(
                  QFileInfo(t->path).size()));
        colPanel_->showNote(title,
            size + QLatin1Char(' ') +
            tr("Statistics read every row of the column, so on a table this large "
               "they are computed only when asked, one column at a time."),
            true, tr("Compute Column Statistics"));
        return;
    }
    cancelColumnStats();
    startColumnStats(m, col, filter);
}

// The Column tab's Compute button: a tab that can be read again is
// summarised in the background, the cursor column only; any other tab
// here, with the window waiting.
void MainWindow::computeColumnStatsRequested() {
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v || m->isComputing() || m->displayColumnCount() == 0) return;
    if (!activeTab()->reopen) { computeColumnStatsHere(); return; }
    const int col = std::min(currentColumn(v), m->displayColumnCount() - 1);
    cancelColumnStats();
    startColumnStats(m, col, activeFilterText(m), /*cursorOnly=*/true);
}

void MainWindow::startColumnStats(ArrowTableModel* m, int col, const QString& filter,
                                  bool cursorOnly) {
    VvCommandSpec spec;
    if (!specForModel(m, viewOf(m), &spec)) return;
    Config cfg = vvCommandConfig(spec);
    cfg.describe = true;          // an AnnData frame is read in full
    cfg.select_cols.clear();
    cfg.sort_col.clear();
    cfg.sort_then.clear();
    cfg.filter_expr.clear();      // applied while summarising
    std::vector<int> cols;
    if (!cursorOnly && m->displayColumnCount() <= kStatsAllColumns)
        for (int c = 0; c < m->displayColumnCount(); ++c) cols.push_back(m->sourceColumn(c));
    else
        cols.push_back(m->sourceColumn(col));
    statsFutures_.erase(std::remove_if(statsFutures_.begin(), statsFutures_.end(),
                                       [](const QFuture<StatsResult>& f) { return f.isFinished(); }),
                        statsFutures_.end());
    auto prog = std::make_shared<ExportProgress>();
    statsProg_   = prog;
    statsModel_  = m;
    statsFilter_ = filter;
    statsCols_   = cols;
    auto schema = m->schema();
    const std::string ftext = filter.toStdString();
    QFuture<StatsResult> f = QtConcurrent::run([cfg, cols, schema, ftext, prog] {
        StatsResult r;
        r.cols = cols;
        std::unique_ptr<TabularSource> src;
        r.error = open_view_source(cfg, &src);
        if (!r.error.empty()) return r;
        if (!src->schema()->Equals(*schema)) {
            r.error = "the file has changed since it was opened; reopen it";
            return r;
        }
        FilterExpr fx;
        if (!ftext.empty() && !parse_filter_expr(ftext, *src->schema(), &fx, &r.error))
            return r;
        SummaryOptions opt;
        opt.cols         = cols;
        opt.filter       = ftext.empty() ? nullptr : &fx;
        opt.distinct_cap = 10000;
        opt.value_counts = true;
        opt.hist_bins    = 32;        // the Column tab's histogram
        opt.cancel       = &prog->cancel;
        opt.rows_done    = &prog->rows;
        r.error = summarize_columns(*src, opt, &r.sums);
        r.totalRows = src->total_rows();
        r.limit     = src->preview_limit();
        return r;
    });
    statsFutures_.append(f);
    statsWatcher_->setFuture(f);
    statsPoll_->start();
    showColumnStatsProgress();
}

void MainWindow::showColumnStatsProgress() {
    auto* m = activeModel();
    if (!statsProg_ || !m || statsModel_ != m) return;
    const PreviewLimit lim = m->previewLimit();
    const qint64 total = lim.rows_capped() ? lim.full_rows : m->totalRows();
    auto* v = activeView();
    const int col = v ? std::min(currentColumn(v), m->displayColumnCount() - 1) : 0;
    colPanel_->showBusy(m->columnName(col),
                        statsCols_.size() > 1 ? tr("Summarising every column… %1 rows read")
                                              : tr("Summarising… %1 rows read"),
                        statsProg_->rows.load(), total);
}

void MainWindow::onColumnStatsDone() {
    // A superseded or canceled scan: its result is dropped.
    if (!statsProg_ || statsProg_->cancel) return;
    StatsResult r = statsWatcher_->result();
    ArrowTableModel* m = statsModel_;
    const QString filter = statsFilter_;
    statsProg_.reset();
    statsModel_ = nullptr;
    statsPoll_->stop();
    statsFutures_.erase(std::remove_if(statsFutures_.begin(), statsFutures_.end(),
                                       [](const QFuture<StatsResult>& f) { return f.isFinished(); }),
                        statsFutures_.end());
    Tab* t = tabOf(m);
    if (!t) return;
    if (!r.error.empty()) {
        if (m == activeModel())
            colPanel_->showNote(tr("Column"), tr("Cannot summarise this tab: %1")
                                                  .arg(QString::fromStdString(r.error)));
        return;
    }
    if (!t->stats || t->stats->filter != filter) t->stats.emplace();
    StatsCache& c = *t->stats;
    c.filter    = filter;
    c.totalRows = r.totalRows;
    c.limit     = r.limit;
    for (size_t i = 0; i < r.sums.size(); ++i) c.bySrcCol[r.cols[i]] = std::move(r.sums[i]);
    if (m == activeModel()) refreshColumnStats(true);
}

// A tab that cannot be re-read (stdin, a JSON node): summarise the
// table's own source here, with the window waiting.
void MainWindow::computeColumnStatsHere() {
    auto* m = activeModel();
    if (!m || m->isComputing()) return;
    std::vector<int> cols;
    for (int c = 0; c < m->displayColumnCount(); ++c) cols.push_back(c);
    std::vector<ColumnSummary> sums;
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = m->summarize(cols, &sums, &err);
    QApplication::restoreOverrideCursor();
    if (!ok) { colPanel_->showNote(tr("Column"), tr("Cannot summarise this tab: %1").arg(err)); return; }
    StatsCache& c = activeTab()->stats.emplace();
    c.filter    = activeFilterText(m);
    c.totalRows = m->totalRows();
    c.limit     = m->previewLimit();
    for (size_t i = 0; i < sums.size(); ++i) c.bySrcCol[m->sourceColumn(cols[i])] = std::move(sums[i]);
    refreshColumnStats(true);
}

QString MainWindow::statsScope(ArrowTableModel* m, const StatsCache& c, const ColumnSummary& s) const {
    const qint64 rows = s.count + s.nulls;
    QString scope = c.filter.isEmpty()
        ? tr("All %L1 rows").arg(rows)
        : (c.totalRows >= 0 ? tr("Filter: %1 — %L2 of %L3 rows").arg(c.filter).arg(rows).arg(c.totalRows)
                            : tr("Filter: %1 — %L2 rows").arg(c.filter).arg(rows));
    if (c.limit.capped())
        scope += tr(". A preview: the first %L1 rows × %L2 columns of %L3 × %L4.")
                     .arg(c.limit.shown_rows).arg(c.limit.shown_cols)
                     .arg(c.limit.full_rows).arg(c.limit.full_cols);
    else if (m->previewLimit().rows_capped())
        scope += tr(" (the table shows the first %L1).").arg(m->previewLimit().shown_rows);
    return scope;
}

// Double-click on a value: narrow the filter to it.
void MainWindow::filterToValue(int i) {
    auto* m = activeModel();
    const ColumnSummary* s = colPanel_->summary();
    if (!m || !s || i < 0 || i >= (int)s->values.size()) return;
    int sc = -1;
    for (int c = 0; c < m->displayColumnCount(); ++c)
        if (m->columnName(c).toStdString() == s->name) { sc = m->sourceColumn(c); break; }
    std::string expr, why;
    if (sc < 0 || !narrow_filter_to_value(activeFilterText(m).toStdString(), *m->schema(),
                                          sc, s->values[i], &expr, &why)) {
        statusBar()->showMessage(tr("filter: %1").arg(QString::fromStdString(why)), 4000);
        return;
    }
    filterEdit_->setText(QString::fromStdString(expr));
    applyFilter();
}

void MainWindow::copyColumnCommand() {
    auto* m = activeModel();
    auto* v = activeView();
    VvCommandSpec spec;
    if (!m || !v || !specForModel(m, v, &spec)) return;
    spec.select     = {selectTerm(m, std::min(currentColumn(v), m->displayColumnCount() - 1))};
    spec.sort.clear();
    spec.describe   = true;
    QApplication::clipboard()->setText(vvCommandLine(spec));
    statusBar()->showMessage(tr("Copied the vv command"), 2000);
}

void MainWindow::sortByColumn(ArrowTableModel* m, QTableView* v, int section, Qt::SortOrder ord) {
    setSortKeys(m, v, {{section, ord}});
}

void MainWindow::clearSortOf(ArrowTableModel* m, QTableView* v) {
    if (m->sortKeys().empty()) return;
    setSortKeys(m, v, {});
}

// Make `section` a further sort key with `ord` (moved to the end when it
// is one already).
void MainWindow::addSortKey(ArrowTableModel* m, QTableView* v, int section, Qt::SortOrder ord) {
    std::vector<ArrowTableModel::SortKey> keys;
    for (const auto& k : m->sortKeys()) if (k.col != section) keys.push_back(k);
    keys.push_back({section, ord});
    setSortKeys(m, v, std::move(keys));
}

// A header click: the column alone (ascending, descending, off), or with
// Shift that column as a further key (added ascending; a key cycles to
// descending, then is removed).
void MainWindow::headerSortClick(ArrowTableModel* m, QTableView* v, int section, bool add) {
    std::vector<ArrowTableModel::SortKey> keys = m->sortKeys();
    auto it = std::find_if(keys.begin(), keys.end(),
                           [section](const auto& k) { return k.col == section; });
    if (!add) {
        if (keys.size() == 1 && it != keys.end()) {
            if (it->order == Qt::DescendingOrder) keys.clear();
            else it->order = Qt::DescendingOrder;
        } else {
            keys = {{section, Qt::AscendingOrder}};
        }
    } else if (it == keys.end()) {
        keys.push_back({section, Qt::AscendingOrder});
    } else if (it->order == Qt::AscendingOrder) {
        it->order = Qt::DescendingOrder;
    } else {
        keys.erase(it);
    }
    setSortKeys(m, v, std::move(keys));
}

// Sort `m` by `keys`; the header shows Qt's arrow for one key, and each
// key's rank and direction (TypedHeaderView) for several.
// `ask`: a sort the user started is confirmed when the file is large
// (confirmFullPass); one given on the command line is not.
void MainWindow::setSortKeys(ArrowTableModel* m, QTableView* v, std::vector<ArrowTableModel::SortKey> keys,
                             bool ask) {
    if (ask && !keys.empty()) {
        QStringList names;
        for (const auto& k : keys) names << m->columnName(k.col);
        if (!confirmFullPass(m, tr("Sorting by %1").arg(names.join(QStringLiteral(", "))))) return;
    }
    m->sortAsyncByKeys(keys);
    if (v) showSortKeys(m, v);
}

void MainWindow::showSortKeys(ArrowTableModel* m, QTableView* v) {
    const auto& keys = m->sortKeys();
    QHeaderView* h = v->horizontalHeader();
    h->setSortIndicatorShown(keys.size() == 1);
    if (keys.size() == 1) h->setSortIndicator(keys.front().col, keys.front().order);
    h->viewport()->update();
}

QTableView* MainWindow::viewOf(ArrowTableModel* m) const {
    const Tab* t = tabOf(m);
    return t ? t->view : nullptr;
}

QString MainWindow::pathOf(ArrowTableModel* m) const {
    const Tab* t = tabOf(m);
    return t ? t->path : QString();
}

// The Details dock, on its Column tab.
void MainWindow::showColumnTab() {
    detailsDock_->show();
    detailsDock_->raise();
    detailTabs_->setCurrentWidget(colPanel_);
}

void MainWindow::applyFilter(bool ask) {
    auto* m = activeModel();
    if (!m) return;
    QString text = filterEdit_->text().trimmed();
    if (!m->isReady()) {   // no schema to read it against yet: applyWaiting()
        Tab* t = activeTab();
        if (!t->waiting) t->waiting.emplace();
        t->waiting->filter = text;
        filterEdit_->setStyleSheet({});
        statusBar()->showMessage(tr("The filter is applied once the tab has loaded"), 4000);
        return;
    }
    if (text.isEmpty()) {
        filterEdit_->setStyleSheet({});
        m->clearFilterAsync();   // status updates on recomputeFinished
        return;
    }
    FilterExpr fx;
    std::string err;
    if (!parse_filter_expr(text.toStdString(), *m->schema(),
                           &fx, &err)) {
        filterEdit_->setStyleSheet("background:#ffd6d6;");
        statusBar()->showMessage(tr("filter: %1").arg(QString::fromStdString(err)));
        return;
    }
    filterEdit_->setStyleSheet({});
    if (ask && !confirmFullPass(m, tr("Filtering"))) {
        statusBar()->showMessage(tr("The filter was not applied"), 4000);
        return;
    }
    m->setFilterAsync(fx, text);       // runs off the UI thread; result on finish
    rememberFilter(text);
}

// What was entered in the Filter and Find boxes while `m` was loading (or,
// for Find, being filtered or sorted), once it can be done. Only for the
// tab on screen: elsewhere it is dropped.
void MainWindow::applyWaiting(ArrowTableModel* m) {
    Tab* t = tabOf(m);
    if (!t || !t->waiting) return;
    const Waiting w = *std::exchange(t->waiting, std::nullopt);
    if (m != activeModel()) return;
    if (!w.filter.isEmpty()) {
        filterEdit_->setText(w.filter);
        applyFilter();
    }
    if (w.find) doFind(w.forward);      // waits again behind that filter
}

// The settings key of the active tab's format family ("alignments",
// "hdf5", …; "other" for a file of no known family).
QString MainWindow::filterFamilyKey() const {
    const OpenFile* f = activeFile();
    QString k = f ? QString::fromStdString(f->feat.family).section(QLatin1Char(' '), 0, 0).toLower()
                  : QString();
    k.remove(QRegularExpression(QStringLiteral("[^a-z0-9]")));
    return k.isEmpty() ? QStringLiteral("other") : k;
}

// An applied filter heads the family's recent list (15 kept).
void MainWindow::rememberFilter(const QString& text) {
    const QString key = filterFamilyKey();
    QStringList& r = recentFilters_[key];
    r.removeAll(text);
    r.prepend(text);
    while (r.size() > 15) r.removeLast();
    saveSetting(QStringLiteral("filters/recent/") + key, r);
    syncFilterCompletions();
}

void MainWindow::syncFilterCompletions() {
    if (filterHistModel_) filterHistModel_->setStringList(recentFilters_.value(filterFamilyKey()));
}

void MainWindow::saveFilter(const QString& name, const QString& expr) {
    const QString key = filterFamilyKey();
    savedFilters_[key][name] = expr;
    saveSetting(QStringLiteral("filters/saved/") + key, savedFilters_[key]);
}

void MainWindow::useFilter(const QString& expr) {
    filterEdit_->setText(expr);
    applyFilter();
}

// The clock menu of the Filter box: this family's recent and saved
// filters, Save Current Filter…, Manage Saved Filters…, Clear Recent.
void MainWindow::filterHistoryMenu() {
    const QString key = filterFamilyKey();
    const OpenFile* f = activeFile();
    const QString family = f && !f->feat.family.empty()
                               ? QString::fromStdString(f->feat.family).section(QLatin1String(" ("), 0, 0)
                               : tr("other files");
    QMenu menu(this);
    menu.setToolTipsVisible(true);
    auto item = [&](const QString& text, const QString& expr) {
        QAction* a = menu.addAction(fontMetrics().elidedText(text, Qt::ElideMiddle, 420));
        a->setToolTip(expr);
        connect(a, &QAction::triggered, this, [this, expr] { useFilter(expr); });
    };
    menu.addSection(tr("Recent: %1").arg(family));
    const QStringList recent = recentFilters_.value(key);
    for (const QString& e : recent) item(e, e);
    if (recent.isEmpty()) menu.addAction(tr("(none)"))->setEnabled(false);
    menu.addSection(tr("Saved: %1").arg(family));
    const QVariantMap saved = savedFilters_.value(key);
    for (auto it = saved.cbegin(); it != saved.cend(); ++it)
        item(it.key() + QStringLiteral("  \u2014  ") + it.value().toString(), it.value().toString());
    if (saved.isEmpty()) menu.addAction(tr("(none)"))->setEnabled(false);
    menu.addSeparator();
    QAction* save = menu.addAction(tr("Save Current Filter…"));
    save->setEnabled(!filterEdit_->text().trimmed().isEmpty());
    connect(save, &QAction::triggered, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save Filter"), tr("Name:"),
                                                   QLineEdit::Normal, {}, &ok).trimmed();
        if (ok && !name.isEmpty()) saveFilter(name, filterEdit_->text().trimmed());
    });
    QAction* manage = menu.addAction(tr("Manage Saved Filters…"));
    manage->setEnabled(!saved.isEmpty());
    connect(manage, &QAction::triggered, this, [this] { manageSavedFilters(); });
    QAction* clear = menu.addAction(tr("Clear Recent"));
    clear->setEnabled(!recent.isEmpty());
    connect(clear, &QAction::triggered, this, [this, key] {
        recentFilters_.remove(key);
        saveSetting(QStringLiteral("filters/recent/") + key, {});
        syncFilterCompletions();
    });
    menu.exec(filterEdit_->mapToGlobal(QPoint(filterEdit_->width() - menu.sizeHint().width(),
                                              filterEdit_->height())));
}

// Rename or delete this family's saved filters.
void MainWindow::manageSavedFilters() {
    const QString key = filterFamilyKey();
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Saved Filters"));
    dlg.resize(560, 360);
    auto* lay = new QVBoxLayout(&dlg);
    auto* list = new QListWidget(&dlg);
    auto fill = [&] {
        list->clear();
        const QVariantMap saved = savedFilters_.value(key);
        for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
            auto* li = new QListWidgetItem(it.key() + QStringLiteral("  \u2014  ") + it.value().toString(), list);
            li->setData(Qt::UserRole, it.key());
        }
    };
    fill();
    lay->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    QPushButton* rename = buttons->addButton(tr("Rename…"), QDialogButtonBox::ActionRole);
    QPushButton* del = buttons->addButton(tr("Delete"), QDialogButtonBox::ActionRole);
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(rename, &QPushButton::clicked, &dlg, [&] {
        QListWidgetItem* li = list->currentItem();
        if (!li) return;
        const QString old = li->data(Qt::UserRole).toString();
        bool ok = false;
        const QString name = QInputDialog::getText(&dlg, tr("Rename Filter"), tr("Name:"),
                                                   QLineEdit::Normal, old, &ok).trimmed();
        if (!ok || name.isEmpty() || name == old) return;
        QVariantMap& m = savedFilters_[key];
        m[name] = m.take(old);
        saveSetting(QStringLiteral("filters/saved/") + key, m);
        fill();
    });
    connect(del, &QPushButton::clicked, &dlg, [&] {
        QListWidgetItem* li = list->currentItem();
        if (!li) return;
        QVariantMap& m = savedFilters_[key];
        m.remove(li->data(Qt::UserRole).toString());
        saveSetting(QStringLiteral("filters/saved/") + key, m.isEmpty() ? QVariant() : QVariant(m));
        fill();
    });
    dlg.exec();
}

void MainWindow::doFind(bool forward) {
    if (JsonTab* jt = activeJsonTab()) { doJsonFind(jt, forward); return; }
    auto* m = activeModel();
    auto* v = activeView();
    if (!m || !v) return;
    if (!m->isReady() || m->isReordering()) {
        Tab* t = activeTab();
        if (!t->waiting) t->waiting.emplace();
        Waiting& w = *t->waiting;
        w.find = !findEdit_->text().isEmpty();
        w.forward = forward;
        return;
    }
    if (m->isComputing()) return;        // a find already runs
    std::vector<int> hidden;
    for (int c = 0; c < m->columnCount(); ++c) if (v->isColumnHidden(c)) hidden.push_back(c);
    m->setFindHidden(std::move(hidden));
    QString pat = findEdit_->text();
    if (pat.isEmpty()) { m->clearSearch(); return; }
    QRegularExpression re(pat, QRegularExpression::CaseInsensitiveOption);
    m->setSearch(re);                       // live cell highlight
    // A matrix tab: a gene name (column) first; its row labels only when
    // no name matches.
    if (m->tabTraits().matrix_tab) {
        const QModelIndex cur = v->currentIndex();
        if (m->findColumnName(cur.isValid() ? cur.column() : -1, forward) >= 0) {
            jumpToFind(m, v, cur, forward);    // findNext answers from the names
            return;
        }
    }
    if (m->findResultsValid(re)) {
        jumpToFind(m, v, v->currentIndex(), forward);   // instant (F3 replay)
        return;
    }
    // Stale/new pattern: scan off the UI thread, jump when findReady fires.
    QModelIndex cur = v->currentIndex();
    pendingFindRow_     = cur.isValid() ? cur.row() : -1;
    pendingFindCol_     = cur.isValid() ? cur.column() : -1;
    pendingFindForward_ = forward;
    pendingFindModel_   = m;
    if (!confirmFullPass(m, tr("Finding"))) return;
    m->findAsync(re);
}

// Jump the view to the next/previous match relative to `from`.
void MainWindow::jumpToFind(ArrowTableModel* m, QTableView* v,
                            const QModelIndex& from, bool forward) {
    QModelIndex hit = m->findNext(from, forward);
    if (hit.isValid()) {
        v->setCurrentIndex(hit);
        v->scrollTo(hit, QAbstractItemView::PositionAtCenter);
    } else {
        statusBar()->showMessage(tr("find: no match"), 2000);
    }
}

void MainWindow::onFindReady(ArrowTableModel* m, qint64 matches) {
    syncBusy();
    if (m == activeModel()) syncFileControls();       // a stream was read to its end
    if (m != activeModel() || m != pendingFindModel_) return;
    pendingFindModel_ = nullptr;
    if (matches == 0) {
        statusBar()->showMessage(tr("find: no match"), 2000);
        return;
    }
    auto* v = activeView();
    if (!v) return;
    QModelIndex from = (pendingFindRow_ >= 0 && pendingFindCol_ >= 0)
        ? m->index(pendingFindRow_, pendingFindCol_)
        : QModelIndex();   // no prior selection → search from the start
    statusBar()->showMessage(tr("find: %1 match(es)").arg(matches), 3000);
    jumpToFind(m, v, from, pendingFindForward_);
}

void MainWindow::stepSlice(int delta) {
    if (auto* m = activeModel()) changeSlice(m, delta, /*absolute=*/false, 0);
}

// Show another slice of `m`'s array. The column statistics were the last one's.
bool MainWindow::changeSlice(ArrowTableModel* m, int delta, bool absolute, int64_t target) {
    if (!m->changeSlice(delta, absolute, target)) return false;
    if (m == statsModel_) cancelColumnStats();
    if (Tab* t = tabOf(m)) t->stats.reset();
    if (m == activeModel()) {
        refreshColumnStats();
        refreshStatus();
    }
    return true;
}

void MainWindow::updateDetail(const QModelIndex& cur) {
    if (!detail_) return;
    if (JsonTab* jt = activeJsonTab()) { updateJsonDetail(jt, jt->view->currentIndex()); return; }
    auto* m = activeModel();
    if (!m || !cur.isValid()) {
        detail_->setRowCount(0);
        detailModel_ = nullptr; detailRow_ = -1;
        return;
    }
    showDetailRow(m, cur.row());
}

// The Row page lists view row `row` of `m`.
void MainWindow::showDetailRow(ArrowTableModel* m, int row) {
    if (!detail_) return;
    // A windowed tab lists the window's columns (the ones near the view)
    // and a last line for the rest: one item per column of a 62,710-gene
    // row would be rebuilt on every cursor move.
    std::vector<int> show;
    if (m->columnWindowed()) show = m->columnWindow();
    else for (int c = 0; c < m->displayColumnCount(); ++c) show.push_back(c);
    const int more = m->displayColumnCount() - (int)show.size();
    const int rows = (int)show.size() + (more > 0 ? 1 : 0);
    const bool relabel = m != detailModel_ || detail_->rowCount() != rows || show != detailCols_;
    if (!relabel && row == detailRow_) return;
    detail_->setRowCount(rows);
    auto put = [&](int r, int c, const QString& text) {
        if (QTableWidgetItem* it = detail_->item(r, c)) it->setText(text);
        else detail_->setItem(r, c, new QTableWidgetItem(text));
    };
    for (int k = 0; k < (int)show.size(); ++k) {
        if (relabel) put(k, 0, m->columnName(show[(size_t)k]));
        put(k, 1, m->data(m->index(row, show[(size_t)k]), Qt::DisplayRole).toString());
    }
    if (more > 0) {
        put(rows - 1, 0, QStringLiteral("\u2026"));
        put(rows - 1, 1, tr("%L1 more columns: scroll the table to them").arg(more));
    }
    if (relabel) {
        // A long name leaves the values half the panel; its tooltip is whole.
        detail_->resizeColumnToContents(0);
        // (The panel may not be laid out yet, hence 16 characters at least.)
        const int most = std::max(detail_->viewport()->width() / 2, 16 * detail_->fontMetrics().averageCharWidth());
        if (detail_->columnWidth(0) > most) detail_->setColumnWidth(0, most);
        for (int r = 0; r < rows; ++r)
            if (auto* it = detail_->item(r, 0)) it->setToolTip(it->text());
    }
    detailModel_ = m; detailRow_ = row; detailCols_ = std::move(show);
}

void MainWindow::copySelection() {
    if (filePanel_ && filePanel_->isAncestorOf(QApplication::focusWidget())) {
        if (filePanel_->copySelected()) statusBar()->showMessage(tr("Copied"), 2000);
        return;
    }
    if (colPanel_ && colPanel_->isAncestorOf(QApplication::focusWidget())) {
        if (colPanel_->copySelection())
            statusBar()->showMessage(tr("Copied"), 2000);
        return;
    }
    copySelectionAs(CopyFormat::Tsv, false);
}

MainWindow::SelectionGrid MainWindow::selectionGrid(QTableView* v, ArrowTableModel* m, bool wholeRows) const {
    SelectionGrid g;
    const QModelIndexList sel = v->selectionModel()->selectedIndexes();
    std::set<int> rows, cols;
    for (const QModelIndex& i : sel) {
        if (v->isColumnHidden(i.column())) continue;
        rows.insert(i.row());
        cols.insert(i.column());
        g.cells.insert(((quint64)i.row() << 32) | (quint32)i.column());
    }
    if (rows.empty() && v->currentIndex().isValid()) {
        rows.insert(v->currentIndex().row());
        cols.insert(v->currentIndex().column());
        g.cells.insert(((quint64)v->currentIndex().row() << 32) | (quint32)v->currentIndex().column());
    }
    g.rows.assign(rows.begin(), rows.end());
    auto* h = v->horizontalHeader();
    for (int vis = 0; vis < m->columnCount(); ++vis) {
        const int c = h->logicalIndex(vis);
        if (v->isColumnHidden(c)) continue;
        if (wholeRows || cols.count(c)) g.cols.push_back(c);
    }
    g.all = wholeRows;
    return g;
}

// `g` as text: TSV (no header, what Ctrl+C copies), TSV with a header
// row, CSV (RFC 4180 quoting) or a Markdown table (numbers right-aligned).
QString MainWindow::gridText(ArrowTableModel* m, const SelectionGrid& g, CopyFormat f) {
    auto csv = [](QString t) {
        if (t.contains(QLatin1Char(',')) || t.contains(QLatin1Char('"')) || t.contains(QLatin1Char('\n')) ||
            t.contains(QLatin1Char('\r')) || t != t.trimmed()) {
            t.replace(QLatin1String("\""), QLatin1String("\"\""));
            t = QLatin1Char('"') + t + QLatin1Char('"');
        }
        return t;
    };
    // Quoted when it would break the row, as spreadsheets write and read it.
    auto tsv = [](QString t) {
        if (t.contains(QLatin1Char('\t')) || t.contains(QLatin1Char('\n')) || t.contains(QLatin1Char('\r')) ||
            t.startsWith(QLatin1Char('"'))) {
            t.replace(QLatin1String("\""), QLatin1String("\"\""));
            t = QLatin1Char('"') + t + QLatin1Char('"');
        }
        return t;
    };
    const bool one = g.rows.size() == 1 && g.cols.size() == 1;       // a cell alone: its text
    auto md = [](QString t) {
        t.replace(QLatin1Char('|'), QLatin1String("\\|"));
        t.replace(QLatin1String("\r\n"), QLatin1String("<br>"));
        t.replace(QLatin1Char('\n'), QLatin1String("<br>"));
        return t;
    };
    auto cell = [&](const QString& t) {
        return f == CopyFormat::Csv ? csv(t) : f == CopyFormat::Markdown ? md(t) : one ? t : tsv(t);
    };
    const QString sep = f == CopyFormat::Csv ? QStringLiteral(",")
                      : f == CopyFormat::Markdown ? QStringLiteral(" | ") : QStringLiteral("\t");
    auto line = [&](const QStringList& fields) {
        return f == CopyFormat::Markdown ? QStringLiteral("| ") + fields.join(sep) + QStringLiteral(" |")
                                         : fields.join(sep);
    };
    QStringList lines;
    if (f != CopyFormat::Tsv) {
        QStringList head, rule;
        for (int c : g.cols) {
            head << cell(m->columnName(c));
            const bool num = m->summableDigits(c) > 0;
            rule << (num ? QStringLiteral("---:") : QStringLiteral("---"));
        }
        lines << line(head);
        if (f == CopyFormat::Markdown) lines << line(rule);
    }
    ArrowTableModel::SyncReads now(m, g.cols);   // rows not on screen are read here
    for (int r : g.rows) {
        QStringList fields;
        for (int c : g.cols) {
            const bool in = g.all || g.cells.contains(((quint64)r << 32) | (quint32)c);
            fields << (in ? cell(m->index(r, c).data(ArrowTableModel::RawTextRole).toString()) : QString());
        }
        lines << line(fields);
    }
    return lines.join(QLatin1Char('\n'));
}

void MainWindow::copySelectionAs(CopyFormat f, bool wholeRows) {
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return;
    const SelectionGrid g = selectionGrid(v, m, wholeRows);
    if (g.rows.empty() || g.cols.empty()) return;
    QApplication::clipboard()->setText(gridText(m, g, f));
    statusBar()->showMessage(wholeRows ? tr("Copied %n row(s)", nullptr, (int)g.rows.size())
                                       : tr("Copied %1 × %2 cells").arg(g.rows.size()).arg(g.cols.size()),
                             2000);
}

QString MainWindow::commandForActiveTab() const {
    VvCommandSpec s;
    return specForActiveTab(&s) ? vvCommandLine(s) : QString();
}

// The active tab's state as command options (file, tab, session region
// options, filter, sort, visible columns). False when no tab is open.
bool MainWindow::specForActiveTab(VvCommandSpec* out) const {
    return specForModel(activeModel(), activeView(), out);
}

bool MainWindow::specForModel(ArrowTableModel* m, QTableView* v, VvCommandSpec* out) const {
    if (!m || !v) return false;
    VvCommandSpec& s = *out;
    s = VvCommandSpec{};
    const Tab* t = tabOf(m);
    if (!t) return false;
    s.path = t->path.contains(QLatin1String("://")) ? t->path : QFileInfo(t->path).absoluteFilePath();
    if (!t->primary) s.tab = QString::fromStdString(m->tabLabel());
    // The format options of the tab's file (none for a table made from a
    // JSON tree node).
    const OpenFile* f = fileById(t->fileId);
    const FileOptions fo = f ? f->opts : FileOptions{};
    s.region  = QString::fromStdString(fo.region);
    s.index   = QString::fromStdString(fo.index);
    s.reference = QString::fromStdString(fo.reference);
    s.ncbi    = fo.ncbi;
    s.slop    = (int)fo.slop;
    s.pileup  = fo.pileup;
    s.tags    = QString::fromStdString(fo.tags);
    s.gtStats = fo.gtStats;
    s.contigs = fo.contigs;
    s.text    = fo.text;
    s.expand  = t->expand;
    s.perTranscript = fo.perTranscript && !fo.annotation.empty() && !fo.contigs;
    s.samples = QString::fromStdString(fo.samples);
    s.matrix  = QString::fromStdString(fo.matrix);
    s.types   = QString::fromStdString(fo.types);
    s.slice   = m->tabTraits().slices ? m->tabTraits().slice : -1;
    s.filter = m->filterText();
    for (const auto& k : m->sortKeys())
        s.sort.append({selectTerm(m, k.col), k.order == Qt::DescendingOrder});
    // Hidden columns: name the visible ones. --select takes an exact name
    // as-is, but splits on commas and trims spaces, so such a name is
    // given by its 1-based source position ("N-N") instead.
    // In on-screen order, so a reordered view (--select Score,Chr) copies
    // as it shows.
    const int ncols = m->displayColumnCount();
    QStringList visible;
    bool anyHidden = false, reordered = false;
    auto* h = v->horizontalHeader();
    for (int vis = 0; vis < ncols; ++vis) {
        const int c = h->logicalIndex(vis);
        if (c != vis) reordered = true;
        if (v->isColumnHidden(c)) { anyHidden = true; continue; }
        visible << selectTerm(m, c);
    }
    if (anyHidden || reordered) s.select = visible;
    return true;
}

// Sort / hide on the active tab, as the header click and View > Columns
// do (used by --sort and the VVG_WINTEST hooks).
bool MainWindow::sortActiveByName(const QString& column, bool desc) {
    return sortActiveByNames({column + (desc ? QStringLiteral(":desc") : QStringLiteral(":asc"))}).isEmpty();
}

// Sort the active tab by "COL[:asc|:desc]" keys, the first deciding.
// Returns the first unknown column, or "" when sorted.
QString MainWindow::sortActiveByNames(const QStringList& specs) {
    auto* m = activeModel();
    if (!m) return specs.value(0);
    std::vector<ArrowTableModel::SortKey> keys;
    for (QString col : specs) {
        Qt::SortOrder ord = Qt::AscendingOrder;
        if (col.endsWith(QStringLiteral(":desc"))) { ord = Qt::DescendingOrder; col.chop(5); }
        else if (col.endsWith(QStringLiteral(":asc"))) col.chop(4);
        int found = -1;
        const int sc = sort_field_index(*m->schema(), col.toStdString());
        for (int c = 0; c < m->displayColumnCount() && found < 0 && sc >= 0; ++c)
            if (m->sourceColumn(c) == sc) found = c;
        if (found < 0) return col;
        keys.push_back({found, ord});
    }
    setSortKeys(m, viewOf(m), std::move(keys), /*ask=*/false);
    for (int g = 0; m->isComputing() && g < 2000000; ++g)
        QCoreApplication::processEvents();
    return {};
}

// Output format from the file extension (.parquet/.pq, .arrow/.feather/
// .ipc, .tsv/.tab/.txt, .csv, .json, .ndjson/.jsonl).
bool MainWindow::exportFormatForPath(const QString& path, ExportFormat* f) {
    return export_format_for_path(path.toStdString(), f);
}

void MainWindow::exportViewDialog(bool selection) {
    if (exportWatcher_) return;                 // one export at a time
    VvCommandSpec s;
    if (!specForActiveTab(&s)) return;
    if (selection && !restrictToSelection(&s)) return;
    struct Choice { QString filter, ext; };
    const Choice choices[] = {
        {tr("Parquet (*.parquet)"),          QStringLiteral("parquet")},
        {tr("Arrow IPC / Feather (*.arrow)"), QStringLiteral("arrow")},
        {tr("Tab-separated (*.tsv)"),         QStringLiteral("tsv")},
        {tr("Comma-separated (*.csv)"),       QStringLiteral("csv")},
        {tr("JSON array (*.json)"),           QStringLiteral("json")},
        {tr("JSON lines (*.ndjson)"),         QStringLiteral("ndjson")},
    };
    QStringList filters;
    for (const auto& c : choices) filters << c.filter;
    QString chosen = filters.first();
    const QString base = QFileInfo(s.path).completeBaseName()
                         + (s.tab.isEmpty() ? QString() : QLatin1Char('.') + s.tab)
                         + (selection ? QStringLiteral(".selection") : QString());
    QString out = QFileDialog::getSaveFileName(
        this, selection ? tr("Export selection") : tr("Export view"),
        QDir(lastDir_.isEmpty() ? QDir::currentPath() : lastDir_)
            .filePath(base + QStringLiteral(".parquet")),
        filters.join(QStringLiteral(";;")), &chosen);
    if (out.isEmpty()) return;
    ExportFormat f;
    if (!exportFormatForPath(out, &f)) {   // no / unknown extension: the chosen filter's
        for (const auto& c : choices)
            if (c.filter == chosen) { out += QLatin1Char('.') + c.ext; break; }
        if (!exportFormatForPath(out, &f)) return;
    }
    startExport(s, out, f);
}

// Limit an export of the active tab to the selection: its rows (as source
// rows) and, when it does not span every visible column, its columns.
bool MainWindow::restrictToSelection(VvCommandSpec* s) const {
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m) return false;
    const SelectionGrid g = selectionGrid(v, m, false);
    if (g.rows.empty()) return false;
    for (int r : g.rows) s->rows.push_back(m->sourceRowOf(r));
    int visible = 0;
    for (int c = 0; c < m->columnCount(); ++c) visible += !v->isColumnHidden(c);
    if ((int)g.cols.size() < visible) {
        s->select.clear();
        for (int c : g.cols) s->select << selectTerm(m, c);
    }
    return true;
}

// A display column as a --select term: its name, or its 1-based source
// position ("N-N") when another column has the name or --select would split
// or trim it.
QString MainWindow::selectTerm(ArrowTableModel* m, int c) {
    return QString::fromStdString(field_term(*m->schema(), m->sourceColumn(c)));
}

// Run export_view on a worker thread; the status bar shows the rows written
// and the Cancel button stops it (the partial file is removed).
void MainWindow::startExport(const VvCommandSpec& spec, const QString& out, ExportFormat f) {
    exportProgress_ = std::make_shared<ExportProgress>();
    exportPath_ = out;
    const Config cfg = vvCommandConfig(spec);
    const std::string outPath = out.toStdString();
    auto prog = exportProgress_;
    exportWatcher_ = new QFutureWatcher<QString>(this);
    connect(exportWatcher_, &QFutureWatcher<QString>::finished, this, [this]{ onExportDone(); });
    exportWatcher_->setFuture(QtConcurrent::run([cfg, outPath, f, prog] {
        return QString::fromStdString(export_view(cfg, outPath, f, prog.get()));
    }));
    if (exportAction_) exportAction_->setEnabled(false);
    syncBusy();
    if (!exportTimer_) {
        exportTimer_ = new QTimer(this);
        exportTimer_->setInterval(250);
        connect(exportTimer_, &QTimer::timeout, this, [this]{
            if (exportProgress_)
                statusBar()->showMessage(tr("Exporting to %1 … %L2 rows")
                    .arg(exportPath_).arg((qlonglong)exportProgress_->rows.load()));
        });
    }
    exportTimer_->start();
    statusBar()->showMessage(tr("Exporting to %1 …").arg(exportPath_));
}

void MainWindow::onExportDone() {
    lastExportError_ = exportWatcher_->result();
    lastExportRows_  = exportProgress_ ? exportProgress_->rows.load() : 0;
    exportWatcher_->deleteLater();
    exportWatcher_ = nullptr;
    exportProgress_.reset();
    if (exportTimer_) exportTimer_->stop();
    if (exportAction_) exportAction_->setEnabled(true);
    syncBusy();
    if (lastExportError_.isEmpty()) {
        if (openExportDirAct_) openExportDirAct_->setEnabled(true);
        statusBar()->showMessage(tr("Exported %L1 rows to %2")
                                 .arg(lastExportRows_).arg(exportPath_), 8000);
    } else if (lastExportError_ == QLatin1String("canceled")) {
        statusBar()->showMessage(tr("Export canceled"), 4000);
    } else if (headless_) {
        std::fprintf(stderr, "vvg export: %s\n", lastExportError_.toStdString().c_str());
    } else {
        statusBar()->clearMessage();
        QMessageBox::warning(this, tr("vvg — export"), lastExportError_);
    }
}

void MainWindow::copyCommand() {
    const QString cmd = commandForActiveTab();
    if (cmd.isEmpty()) return;
    QApplication::clipboard()->setText(cmd);
    statusBar()->showMessage(tr("Copied: %1").arg(cmd), 4000);
}

// Right-click menu on the grid: Copy (cell/selection) and Copy Row.
void MainWindow::showTableContextMenu(QTableView* view, const QPoint& pos) {
    QModelIndex idx = view->indexAt(pos);
    // Right-clicking a cell outside the current selection acts on that cell.
    if (idx.isValid() && !view->selectionModel()->isSelected(idx)) {
        view->selectionModel()->select(idx, QItemSelectionModel::ClearAndSelect);
        view->setCurrentIndex(idx);
    }
    QMenu menu(this);
    QAction* copyCell = menu.addAction(tr("&Copy"));
    copyCell->setShortcut(QKeySequence::Copy);
    connect(copyCell, &QAction::triggered, this, [this]{ copySelection(); });
    QAction* copyRow = menu.addAction(tr("Copy &Row"));
    connect(copyRow, &QAction::triggered, this, [this]{ copyRows(); });
    menu.addSeparator();
    QAction* copyCmd = menu.addAction(tr("Copy as &vv Command"));
    connect(copyCmd, &QAction::triggered, this, [this]{ copyCommand(); });
    if (idx.isValid()) {
        // Filter by the selected values of the clicked column (that cell
        // alone when the selection spans other columns).
        auto* m = qobject_cast<ArrowTableModel*>(view->model());
        const QList<QModelIndex> cells = cellsForFilter(view, idx);
        const QString what = cellFilterLabel(m, cells);
        menu.addSeparator();
        connect(menu.addAction(tr("&Filter to %1").arg(what)), &QAction::triggered, this,
                [this, tab = QPointer(m), cells, at = QPersistentModelIndex(idx)] {
                    if (tab && at.isValid()) applyCellFilter(tab, cells, false);
                });
        connect(menu.addAction(tr("&Exclude %1").arg(what)), &QAction::triggered, this,
                [this, tab = QPointer(m), cells, at = QPersistentModelIndex(idx)] {
                    if (tab && at.isValid()) applyCellFilter(tab, cells, true);
                });
        connect(menu.addAction(tr("Column &Statistics")), &QAction::triggered, this,
                [this, tab = QPointer(view), at = QPersistentModelIndex(idx)] {
                    if (!tab || !at.isValid()) return;
                    tab->setCurrentIndex(at);
                    showColumnTab();
                });
        if (const OpenFile* f = activeFile(); f && m)
            addGgAction(menu, f, rowLocus(m, idx.row(), f->feat.format));
        menu.addSeparator();
        menu.addMenu(copyAsMenu_);
        menu.addAction(exportSelAct_);
    }
    menu.exec(view->viewport()->mapToGlobal(pos));
}

// The cells a cell filter takes: the selected cells of `clicked`'s
// column, or `clicked` alone when the selection spans other columns.
QList<QModelIndex> MainWindow::cellsForFilter(QTableView* view, const QModelIndex& clicked) {
    QList<QModelIndex> sel = view->selectionModel()->selectedIndexes();
    for (const QModelIndex& i : sel)
        if (i.column() != clicked.column()) return {clicked};
    return sel.isEmpty() ? QList<QModelIndex>{clicked} : sel;
}

// "“chr1”", "empty cells" or "3 values", for the menu.
QString MainWindow::cellFilterLabel(ArrowTableModel* m, const QList<QModelIndex>& cells) const {
    std::vector<ValueCount> vs = cellValues(m, cells);
    if (vs.size() == 1) {
        if (vs[0].null) return tr("Empty Cells");
        return QStringLiteral("\u201C%1\u201D").arg(
            fontMetrics().elidedText(QString::fromStdString(vs[0].value), Qt::ElideMiddle, 240));
    }
    if (vs.size() > kMaxFilterValues) return tr("More than %L1 Values").arg((qulonglong)kMaxFilterValues);
    return tr("%n Values", nullptr, (int)vs.size());
}

// The distinct values of `cells`, nulls once; one more than kMaxFilterValues
// when there are more than that.
std::vector<ValueCount> MainWindow::cellValues(ArrowTableModel* m, const QList<QModelIndex>& cells) {
    std::vector<ValueCount> out;
    std::unordered_set<std::string> seen;
    bool null = false;
    ArrowTableModel::SyncReads sync(m);
    for (const QModelIndex& i : cells) {
        bool ok = false;
        ValueCount v = m->filterValue(i.row(), i.column(), &ok);
        if (!ok) continue;
        if (v.null ? std::exchange(null, true) : !seen.insert(v.value).second) continue;
        out.push_back(std::move(v));
        if (out.size() > kMaxFilterValues) break;
    }
    return out;
}

// Filter to (or exclude) the values of `cells`, ANDed into the current
// filter. Returns the expression applied, or "" with the reason shown.
QString MainWindow::applyCellFilter(ArrowTableModel* m, const QList<QModelIndex>& cells, bool exclude) {
    if (!m || cells.isEmpty()) return {};
    const std::vector<ValueCount> vs = cellValues(m, cells);
    std::string expr, why;
    if (vs.size() > kMaxFilterValues) {
        statusBar()->showMessage(tr("filter: more than %L1 different values selected; select fewer rows")
                                     .arg((qulonglong)kMaxFilterValues), 6000);
        return {};
    }
    if (vs.empty() || !narrow_filter_by_values(activeFilterText(m).toStdString(), *m->schema(),
                                               m->sourceColumn(cells.first().column()), vs,
                                               exclude, &expr, &why)) {
        statusBar()->showMessage(tr("filter: %1").arg(
            QString::fromStdString(why.empty() ? std::string("the rows are not loaded") : why)), 4000);
        return {};
    }
    filterEdit_->setText(QString::fromStdString(expr));
    applyFilter();
    return QString::fromStdString(expr);
}

// Σ of the numeric cells selected in the active table: sum, mean, min, max
// and how many numbers, from the cells themselves (hidden columns and
// text skipped). Shown for two or more selected cells.
void MainWindow::updateSelectionSummary() {
    auto hide = [this]{ selSum_->clear(); selSum_->setVisible(false); };
    auto* v = activeView();
    auto* m = activeModel();
    if (!v || !m || m->isComputing() || !v->selectionModel()) return hide();
    const QItemSelection sel = v->selectionModel()->selection();
    qint64 cells = 0;
    for (const auto& r : sel) cells += (qint64)r.width() * r.height();
    if (cells < 2) return hide();
    if (cells > kSelectionSumMaxCells) {
        selSum_->setText(tr("Σ: more than %L1 cells selected — see the Column tab")
                             .arg(kSelectionSumMaxCells));
        selSum_->setVisible(true);
        return;
    }
    std::vector<int> selCols;            // the selection's columns, read together
    for (const auto& r : sel)
        for (int c = r.left(); c <= r.right(); ++c) selCols.push_back(c);
    ArrowTableModel::SyncReads now(m, std::move(selCols));   // the selection's rows, loaded or not (capped above)
    long double sum = 0;
    double mn = 0, mx = 0;
    qint64 n = 0;
    int digits = 19;
    for (int i = 0; i < sel.size(); ++i) {
        const QItemSelectionRange& r = sel[i];
        for (int c = r.left(); c <= r.right(); ++c) {
            const int dg = m->summableDigits(c);
            if (dg == 0 || v->isColumnHidden(c)) continue;
            for (int row = r.top(); row <= r.bottom(); ++row) {
                // Ranges may overlap (Ctrl+click): count a cell once.
                bool seen = false;
                for (int j = 0; j < i && !seen; ++j)
                    seen = sel[j].contains(row, c, QModelIndex());
                if (seen) continue;
                const QVariant x = m->data(m->index(row, c), ArrowTableModel::NumericRole);
                if (!x.isValid()) continue;
                const double d = x.toDouble();
                if (n == 0 || d < mn) mn = d;
                if (n == 0 || d > mx) mx = d;
                sum += d;
                ++n;
                digits = std::min(digits, dg);
            }
        }
    }
    if (n == 0) return hide();
    auto num = [](long double x, int dg) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.*Lg", dg, x);
        return QString::fromLatin1(buf);
    };
    // An integer column's mean is not an integer: at most 15 digits.
    selSum_->setText(tr("Σ %1 · mean %2 · min %3 · max %4 · %L5 numbers")
                         .arg(num(sum, digits), num(sum / n, std::min(digits, 15)),
                              num(mn, digits), num(mx, digits))
                         .arg(n));
    selSum_->setVisible(true);
}

ArrowTableModel* MainWindow::computingModel() const {
    if (auto* m = activeModel(); m && m->isComputing()) return m;
    for (const auto& t : tabList_)
        if (t->model && t->model->isComputing()) return t->model;
    return nullptr;
}

void MainWindow::syncBusy() {
    if (!progress_ || !cancelBtn_) return;
    bool on = exportWatcher_ || computingModel();
    for (const auto& t : tabList_) on = on || (t->json && t->json->searching());
    progress_->setVisible(on);
    cancelBtn_->setVisible(on);
}

void MainWindow::onRecomputeStarted(ArrowTableModel*) {
    selSum_->setVisible(false);
    syncBusy();
    statusBar()->showMessage(tr("Working…"));
}

void MainWindow::onRecomputeFinished(ArrowTableModel* m) {
    if (colTimer_) colTimer_->start();
    syncBusy();
    if (const Tab* t = tabOf(m); t && t->waiting) QTimer::singleShot(0, this, [this, m = QPointer(m)] { if (m) applyWaiting(m); });
    if (m != activeModel()) return;
    syncFileControls();                               // a stream was read to its end
    if (auto* v = activeView(); v && !v->currentIndex().isValid()) updateDetail({});
    if (m->hasFilter())
        statusBar()->showMessage(tr("filter: %1 / %2 rows  —  %3")
            .arg((qlonglong)m->viewRows())
            .arg((qlonglong)m->sourceTotal())
            .arg(m->footer()));
    else
        refreshStatus();
}

// Canceled: the rows are the ones from before, and so are the Filter box
// and the header's sort marks.
void MainWindow::onRecomputeStopped(ArrowTableModel* m) {
    if (Tab* t = tabOf(m)) t->waiting.reset();
    if (m == activeModel()) {
        filterEdit_->setText(m->filterText());
        filterEdit_->setStyleSheet({});
    }
    if (auto* v = viewOf(m)) showSortKeys(m, v);
    syncBusy();
    statusBar()->showMessage(tr("canceled"), 2000);
}
