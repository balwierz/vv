// The window itself (see mainwindow.h).
#include "mainwindow.h"

static_assert(TypedHeaderView::TypeRole == ArrowTableModel::TypeRole);

// Toolbar icons where the icon theme has none: monochrome strokes in the
// window text colour, drawn on a 16-unit grid with gg's line weight (its
// bundled SVGs), so vvg needs no SVG module.
static QIcon glyphIcon(Glyph g, const QColor& color) {
    QIcon icon;
    for (int px : {16, 20, 22, 24, 32, 48}) {
        QPixmap pm(px, px);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(px / 16.0, px / 16.0);
        p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        switch (g) {
        case Glyph::Menu:                     // three bars
            for (double y : {4.0, 8.0, 12.0}) p.drawLine(QPointF(2.5, y), QPointF(13.5, y));
            break;
        case Glyph::Details:                  // a window with a panel on the right
            p.drawRoundedRect(QRectF(1.75, 2.75, 12.5, 10.5), 1.5, 1.5);
            p.drawLine(QPointF(10, 2.75), QPointF(10, 13.25));
            p.drawLine(QPointF(11.3, 5.5), QPointF(12.7, 5.5));
            p.drawLine(QPointF(11.3, 8), QPointF(12.7, 8));
            break;
        case Glyph::Export:                   // an arrow out of a tray
            p.drawPolyline(QPolygonF({QPointF(2.75, 9.5), QPointF(2.75, 13.25),
                                      QPointF(13.25, 13.25), QPointF(13.25, 9.5)}));
            p.drawLine(QPointF(8, 10.5), QPointF(8, 2.75));
            p.drawPolyline(QPolygonF({QPointF(5, 5.75), QPointF(8, 2.75), QPointF(11, 5.75)}));
            break;
        case Glyph::Filter:                   // a funnel
            p.drawPolygon(QPolygonF({QPointF(2.25, 3), QPointF(13.75, 3), QPointF(9.5, 8.25),
                                     QPointF(9.5, 13), QPointF(6.5, 11.5), QPointF(6.5, 8.25)}));
            break;
        case Glyph::Find:                     // a magnifier
            p.drawEllipse(QPointF(6.75, 6.75), 4.25, 4.25);
            p.drawLine(QPointF(9.9, 9.9), QPointF(13.5, 13.5));
            break;
        case Glyph::History:                  // a clock face
            p.drawEllipse(QPointF(8, 8), 5.75, 5.75);
            p.drawPolyline(QPolygonF({QPointF(8, 4.5), QPointF(8, 8), QPointF(10.5, 9.5)}));
            break;
        case Glyph::Open:                     // a sheet with a folded corner
            p.drawPolygon(QPolygonF({QPointF(3.25, 1.75), QPointF(9.5, 1.75), QPointF(12.75, 5),
                                     QPointF(12.75, 14.25), QPointF(3.25, 14.25)}));
            p.drawPolyline(QPolygonF({QPointF(9.5, 1.75), QPointF(9.5, 5), QPointF(12.75, 5)}));
            break;
        case Glyph::Directory:                // a folder
            p.drawPolygon(QPolygonF({QPointF(1.75, 3.25), QPointF(6, 3.25), QPointF(7.5, 4.75),
                                     QPointF(14.25, 4.75), QPointF(14.25, 12.75), QPointF(1.75, 12.75)}));
            p.drawLine(QPointF(1.75, 6.75), QPointF(14.25, 6.75));
            break;
        case Glyph::Copy:                     // two overlapping sheets
        case Glyph::CopyRow:                  // … the front one with a row marked
            p.drawRoundedRect(QRectF(1.75, 1.75, 8.5, 9.5), 1, 1);
            p.setBrush(QColor(0, 0, 0, 0));
            p.drawRoundedRect(QRectF(5.75, 4.75, 8.5, 9.5), 1, 1);
            if (g == Glyph::CopyRow) {
                p.setBrush(color);
                p.drawRect(QRectF(5.75, 8, 8.5, 2.5));
            }
            break;
        }
        p.end();
        icon.addPixmap(pm);
    }
    return icon;
}

MainWindow::MainWindow(std::vector<std::unique_ptr<TabularSource>> sources) {
    tabs_ = new TabPane(this);
    contextBar_ = new ContextBar;
    tabs_->setStrip(contextBar_);
    connect(contextBar_, &ContextBar::optionsChanged, this, [this](const FileOptions& o) {
        if (const OpenFile* f = activeFile()) reopenFile(f->id, o);
    });
    connect(contextBar_, &ContextBar::sliceStep, this, [this](int d) { stepSlice(d); });
    connect(contextBar_, &ContextBar::plotRequested, this, [this] { plotEmbedding(); });
    connect(contextBar_, &ContextBar::reloadRequested, this, [this] {
        if (const OpenFile* f = activeFile()) reloadFile(f->id);
    });
    connect(contextBar_, &ContextBar::ignoreChangeRequested, this, [this] {
        if (const OpenFile* f = activeFile()) ignoreChange(f->id);
    });
    connect(contextBar_, &ContextBar::loadMoreRequested, this, [this] { loadMoreRows(); });
    connect(contextBar_, &ContextBar::chooseReferenceRequested, this, [this] {
        if (const OpenFile* f = activeFile()) chooseReference(f->id);
    });
    connect(contextBar_, &ContextBar::clearReferenceRequested, this, [this] {
        if (const OpenFile* f = activeFile()) {
            FileOptions o = f->opts;
            o.reference.clear();
            reopenFile(f->id, o);
        }
    });
    connect(contextBar_, &ContextBar::buildIndexRequested, this, [this] {
        if (const OpenFile* f = activeFile()) buildIndex(f->id);
    });
    tabs_->setTabsClosable(true);
    tabs_->setDocumentMode(true);
    setCentralWidget(tabs_);
    setAcceptDrops(true);

    connect(tabs_, &TabPane::tabCloseRequested, this,
            [this](int i){ closeTab(i); });
    connect(tabs_, &TabPane::currentChanged, this, [this](int i) { onCurrentTab(i); });
    // Tabs of one file share a colour: a line under them in the tab bar
    // (with two files or more) and a square by the file's name in the strip.
    tabs_->setGroups([this](int i) { return fileOfTab(i); },
                     [this](int id) { return fileColor(id); });
    tabs_->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabs_->tabBar(), &QWidget::customContextMenuRequested, this,
            [this](const QPoint& p) { tabMenu(p); });

    // Settings are read here, once; writes go to a thread of their own
    // (saveSetting), because QSettings syncs the file with fdatasync()
    // and a rename, which took from 15 ms to seconds on a busy disk.
    settingsThread_ = new QThread(this);
    settingsCtx_ = new QObject;
    settingsCtx_->moveToThread(settingsThread_);
    connect(settingsThread_, &QThread::finished, settingsCtx_, &QObject::deleteLater);
    settingsThread_->start();
    {
        QSettings st(QStringLiteral("vv"), QStringLiteral("vvg"));
        showTypes_ = st.value(QStringLiteral("ui/showColumnTypes"), true).toBool();
        smoothScroll_ = st.value(QStringLiteral("smoothScroll"), true).toBool();
        zoom_ = nearestZoom(st.value(QStringLiteral("ui/zoom"), 100).toInt());
        // The values the Settings dialog writes; one it does not take
        // (a file edited by hand) leaves the default.
        UiSettings ui;
        for (const char* k : {"ui/font", "ui/rowSpacing", "ui/alternatingRows", "cells/digitGrouping",
                              "cells/maxColumnChars", "files/reloadChanged"}) {
            const QString key = QLatin1String(k);
            if (st.contains(key)) ui.set(key, st.value(key).toString());
        }
        fontChoice_ = ui.font;
        rowSpacing_ = ui.rowSpacing;
        alternatingRows_ = ui.alternatingRows;
        digitGrouping_ = ui.digitGrouping;
        maxColumnChars_ = ui.maxColumnChars;
        reloadChanged_ = ui.reloadChanged;
        set_digit_separator(separatorFor(digitGrouping_));
        recent_ = st.value(QStringLiteral("recentFiles")).toStringList();
        openFilter_ = st.value(QStringLiteral("ui/openFilter")).toString();
        restoreSession_ = st.value(QStringLiteral("ui/restoreSession"), true).toBool();
        loadBudget_ = st.value(QStringLiteral("limits/loadBytes"),
                               (qlonglong)ArrowTableModel::kDefaultLoadBudget).toLongLong();
        if (const char* e = std::getenv("VVG_STREAM_BUDGET"); e && *e)   // self-test
            loadBudget_ = std::atoll(e);
        passRows_ = st.value(QStringLiteral("limits/passRows"),
                             (qlonglong)ArrowTableModel::kDefaultPassRows).toLongLong();
        passBytes_ = st.value(QStringLiteral("limits/passBytes"),
                              (qlonglong)ArrowTableModel::kDefaultPassBytes).toLongLong();
        statsAutoRows_ = passRows_;
        knownRefs_ = st.value(QStringLiteral("references/known")).toStringList();
        if (const char* e = std::getenv("VVG_KNOWN_REFS"); e && *e)   // self-test
            knownRefs_ = QString::fromLocal8Bit(e).split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const char* kind : {"recent", "saved"}) {
            QSettings& rs = st;
            rs.beginGroup(QStringLiteral("filters/%1").arg(QLatin1String(kind)));
            for (const QString& k : rs.childKeys()) {
                if (!std::strcmp(kind, "recent")) recentFilters_[k] = rs.value(k).toStringList();
                else savedFilters_[k] = rs.value(k).toMap();
            }
            rs.endGroup();
        }
    }
    buildDetailDock();
    buildMenus();
    buildToolbar();
    buildProgressUI();

    for (auto& src : sources) {
        QString origin = QString::fromStdString(src->path());
        addSourceTab(std::move(src), origin, true);
    }

    resize(1100, 760);
    // The window's size and its dock / toolbar layout from the last run.
    const QSettings st(QStringLiteral("vv"), QStringLiteral("vvg"));
    restoreGeometry(st.value(QStringLiteral("geometry")).toByteArray());
    restoreState(st.value(QStringLiteral("windowState")).toByteArray());
    compactToolbar(true);
    refreshStatus();
}

// Per-pixel scrolling (the default), or Qt's per-item stepping, which
// snaps the leftmost column and top row to the viewport edge.
void MainWindow::applyScrollMode(QTableView* view) const {
    const auto mode = smoothScroll_ ? QAbstractItemView::ScrollPerPixel
                                    : QAbstractItemView::ScrollPerItem;
    view->setHorizontalScrollMode(mode);
    view->setVerticalScrollMode(mode);
}

// The window title: the current tab's file.
void MainWindow::updateTitle() {
    const OpenFile* f = activeFile();
    if (f) setWindowTitle(f->path + QStringLiteral(" — vv"));
    else if (tabs_->count() > 0) setWindowTitle(tabs_->tabText(tabs_->currentIndex()) + QStringLiteral(" — vv"));
    else setWindowTitle(QStringLiteral("vv"));
}

// ── Keyboard commands: tabs and the cursor's column ─────────────────────
// What the tab bar and a column header's menu do with the mouse.
void MainWindow::stepTab(int dir) {
    const int n = tabs_->count();
    if (n > 1) tabs_->setCurrentIndex((tabs_->currentIndex() + dir + n) % n);
}

// Alt+1 … Alt+8: that tab; Alt+9: the last one.
void MainWindow::goToTabNumber(int n) {
    if (n == 9) tabs_->setCurrentIndex(tabs_->count() - 1);
    else if (n <= tabs_->count()) tabs_->setCurrentIndex(n - 1);
}

// The keys move the table's cursor again (Esc in one of the boxes).
void MainWindow::focusData() {
    if (JsonTab* jt = activeJsonTab()) jt->view->setFocus();
    else if (auto* v = activeView()) v->setFocus();
}

// ── Zoom: the size of the text in the data views ────────────────────────
// The tables with their headers, the JSON trees and the Details panel
// follow it; menus, toolbar, tab bar and status bar keep the desktop's
// font. One level for every tab, saved as ui/zoom (percent; kZoomSteps).
// The same views take the font chosen in Settings (ui/font).
int MainWindow::nearestZoom(int pct) {
    int best = 100;
    for (int z : kZoomSteps)
        if (std::abs(z - pct) < std::abs(best - pct)) best = z;
    return best;
}

// `w`'s default font, or the chosen one at that size, at the zoom level.
// With neither set it has no font of its own, so nothing differs from a
// window that never zoomed.
void MainWindow::setZoomedFont(QWidget* w) const {
    if (plainDataFont()) { w->setFont(QFont()); return; }
    QFont f = QApplication::font(w);
    if (fontChoice_ == QLatin1String("fixed")) {
        QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (f.pointSizeF() > 0) fixed.setPointSizeF(f.pointSizeF());
        else fixed.setPixelSize(f.pixelSize());
        f = fixed;
    } else if (fontChoice_ != QLatin1String("system")) {
        f.setFamily(fontChoice_);
    }
    if (f.pointSizeF() > 0) f.setPointSizeF(f.pointSizeF() * zoom_ / 100.0);
    else f.setPixelSize(std::max(1, (int)std::lround(f.pixelSize() * zoom_ / 100.0)));
    w->setFont(f);
}

double MainWindow::digitAdvance(const QWidget* w) {
    return QFontMetricsF(w->font()).horizontalAdvance(QLatin1Char('0'));
}

// Header `hh`'s sections `cols` (and, with key -1, its default section
// size) times `ratio`. The exact width is kept beside the rounded one a
// section was given, so zooming in and back out returns every width that
// was not dragged meanwhile to the pixel.
int MainWindow::scaledWidth(Tab* t, int key, int now, double ratio) {
    auto& kept = t->zoomWidths;
    const auto it = kept.constFind(key);
    const double exact = (it != kept.cend() && it->first == now ? it->second : (double)now) * ratio;
    const int w = std::max(1, (int)std::lround(exact));
    kept.insert(key, {w, exact});
    return w;
}

void MainWindow::scaleColumnWidths(Tab* t, double ratio) {
    TableView* view = t->view;
    QHeaderView* hh = view->horizontalHeader();
    if (t->model->columnWindowed()) {
        // The columns sized one by one (autosizeColumns, sizeWindowColumns);
        // the tens of thousands of others share the default width.
        const QBitArray sized = view->property("vvSized").toBitArray();
        std::vector<std::pair<int, int>> widths;
        for (int c = 0; c < sized.size() && c < hh->count(); ++c)
            if (sized.testBit(c) && !hh->isSectionHidden(c)) widths.push_back({c, hh->sectionSize(c)});
        view->setDefaultColumnWidth(scaledWidth(t, -1, hh->defaultSectionSize(), ratio));
        for (const auto& [c, w] : widths) hh->resizeSection(c, scaledWidth(t, c, w, ratio));
        return;
    }
    for (int c = 0; c < hh->count(); ++c)
        if (!hh->isSectionHidden(c)) hh->resizeSection(c, scaledWidth(t, c, hh->sectionSize(c), ratio));
}

// VVG_MIN_ROW_PX: the self-test's stand-in for a style whose header
// sections have a larger minimum height (Breeze: 30 px).
int MainWindow::testMinRowPx() {
    static const int px = [] {
        const char* e = std::getenv("VVG_MIN_ROW_PX");
        return e ? std::max(0, std::atoi(e)) : 0;
    }();
    return px;
}

// A table's fonts, row height and row cap at the zoom level. `rescale`:
// its columns were sized under the previous font and follow the change.
void MainWindow::styleTable(Tab* t, bool rescale) {
    TableView* view = t->view;
    ArrowTableModel* model = t->model;
    const double before = digitAdvance(view);
    for (QWidget* w : std::initializer_list<QWidget*>{
             view, view->horizontalHeader(), view->verticalHeader(), view->frozenView(),
             view->frozenView()->horizontalHeader()})
        setZoomedFont(w);
    // Rows are the font's height plus a margin, unless the style sets a
    // taller minimum (Breeze: 30 px), which setDefaultSectionSize does not
    // go below. Compact rows (ui/rowSpacing) have a smaller margin and
    // that minimum lowered to them; roomy ones are 1.3 times the normal
    // height. The cap keeps rows × that height under Qt's int pixel
    // range: lowered before the rows grow, raised after they shrink.
    QHeaderView* vh = view->verticalHeader();
    const int fh = view->fontMetrics().height();
    const bool compact = rowSpacing_ == QLatin1String("compact");
    const int minPx = compact ? fh + 2 : testMinRowPx() > 0 ? testMinRowPx() : -1;
    // QHeaderView's own minimum for a header that was given none.
    const int floor = minPx >= 0 ? minPx
        : vh->fontMetrics().height() + 2 * vh->style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, vh);
    const int want = compact ? fh + 2
        : rowSpacing_ == QLatin1String("roomy") ? (int)std::lround(1.3 * std::max(fh + 6, floor)) : fh + 6;
    const auto capFor = [](int rowPx) { return (int64_t)std::numeric_limits<int>::max() / rowPx - 1; };
    model->setMaxViewRows(std::min(model->maxViewRows(), capFor(std::max(want, floor))));
    view->setRowHeight(want, minPx);
    model->setMaxViewRows(capFor(std::max(vh->defaultSectionSize(), vh->minimumSectionSize())));
    const double after = digitAdvance(view);
    if (rescale && before > 0 && after != before) scaleColumnWidths(t, after / before);
    // A sequence column's ruler counts characters of the new font.
    if (auto* th = dynamic_cast<TypedHeaderView*>(view->horizontalHeader()))
        for (int c : th->rulerColumns())
            th->setRuler(c, SequenceDelegate::charAdvance(view), SequenceDelegate::inset(view));
}

void MainWindow::styleTree(Tab* t, bool rescale) {
    QTreeView* view = t->json->view;
    const double before = digitAdvance(view);
    setZoomedFont(view);
    setZoomedFont(view->header());
    const double after = digitAdvance(view);
    if (!rescale || before <= 0 || after == before) return;
    for (int c : {(int)JsonTreeModel::Key, (int)JsonTreeModel::Type})
        view->setColumnWidth(c, scaledWidth(t, c, view->columnWidth(c), after / before));
}

// The Details panel: its three pages, and the Row page's row height (the
// style's default at 100%).
void MainWindow::styleDetails() {
    if (!detail_) return;
    for (QWidget* w : std::initializer_list<QWidget*>{detail_, colPanel_, filePanel_})
        if (w) setZoomedFont(w);
    detail_->verticalHeader()->setDefaultSectionSize(
        plainDataFont() ? detailRowPx_
                        : std::max((int)std::lround(detailRowPx_ * zoom_ / 100.0),
                                   detail_->fontMetrics().height() + 6));
}

void MainWindow::applyDataFont() {
    for (const auto& t : tabList_) {
        if (t->view) styleTable(t.get(), true);
        else if (t->json) styleTree(t.get(), true);
        else if (t->plot) { setZoomedFont(t->plot->canvas()); t->plot->canvas()->update(); }
    }
    styleDetails();
}

void MainWindow::setZoom(int pct) {
    pct = nearestZoom(pct);
    if (pct != zoom_) {
        zoom_ = pct;
        saveSetting(QStringLiteral("ui/zoom"), zoom_);
        applyDataFont();
    }
    if (zoomInAct_) zoomInAct_->setEnabled(zoom_ < kZoomSteps[std::size(kZoomSteps) - 1]);
    if (zoomOutAct_) zoomOutAct_->setEnabled(zoom_ > kZoomSteps[0]);
    if (zoomResetAct_) zoomResetAct_->setEnabled(zoom_ != 100);
    statusBar()->showMessage(tr("Zoom %1%").arg(zoom_), 2000);
}

// One step up (`dir` > 0) or down the levels.
void MainWindow::zoomStep(int dir) {
    const int n = (int)std::size(kZoomSteps);
    int i = 0;
    while (i < n - 1 && kZoomSteps[i] < zoom_) ++i;
    setZoom(kZoomSteps[std::clamp(i + (dir > 0 ? 1 : -1), 0, n - 1)]);
}

// Ctrl+wheel over a data view: a level per notch.
bool MainWindow::eventFilter(QObject* watched, QEvent* e) {
    if (e->type() == QEvent::Wheel) {
        auto* we = static_cast<QWheelEvent*>(e);
        if (we->modifiers() & Qt::ControlModifier) {
            wheelZoom_ += we->angleDelta().y();
            for (; wheelZoom_ >= 120; wheelZoom_ -= 120) zoomStep(+1);
            for (; wheelZoom_ <= -120; wheelZoom_ += 120) zoomStep(-1);
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, e);
}

// ── Actions, menus, toolbar (the layout of gg, the genome browser) ──────
// Every command is one QAction, added to the window so its shortcut works
// with the menu bar hidden; the menu bar and the ≡ menu hold the same
// actions and submenus. Tooltips read "Name (Shortcut)\nexplanation".
QAction* MainWindow::makeAction(const QString& text, const QKeySequence& key, const QString& explanation,
                                std::function<void()> fn) {
    auto* a = new QAction(text, this);
    if (!key.isEmpty()) a->setShortcut(key);
    if (fn) connect(a, &QAction::triggered, this, [fn = std::move(fn)] { fn(); });
    return reg(a, explanation);
}

QAction* MainWindow::reg(QAction* a, const QString& explanation) {
    addAction(a);
    QString name = a->text();
    name.remove(QLatin1Char('&'));
    if (name.endsWith(QChar(0x2026))) name.chop(1);
    QString tip = name;
    if (!a->shortcut().isEmpty())
        tip += QStringLiteral(" (%1)").arg(a->shortcut().toString(QKeySequence::NativeText));
    if (!explanation.isEmpty()) tip += QLatin1Char('\n') + explanation;
    a->setToolTip(tip);
    return a;
}

// The theme's icon, else the drawn glyph; redrawn when the palette changes.
QIcon MainWindow::themedIcon(const char* themeName, Glyph g) const {
    if (*themeName && QIcon::hasThemeIcon(QLatin1String(themeName)))
        return QIcon::fromTheme(QLatin1String(themeName));
    return glyphIcon(g, palette().color(QPalette::WindowText));
}

void MainWindow::setActionIcon(QAction* a, const char* themeName, Glyph g) {
    iconActions_.push_back({a, themeName, g});
    a->setIcon(themedIcon(themeName, g));
}

void MainWindow::refreshIcons() {
    for (const auto& ia : iconActions_) ia.action->setIcon(themedIcon(ia.themeName, ia.glyph));
}

void MainWindow::buildMenus() {
    openAct_ = makeAction(tr("&Open…"), QKeySequence::Open, tr("Open one or more data files"),
                               [this] { openFilesDialog(); });
    openDirAct_ = makeAction(tr("Open &Directory…"), {},
        tr("Open a directory as one dataset (Parquet / CSV / JSON parts; Hive key=value/ partitions)"),
        [this] { openDirectoryDialog(); });
    exportAction_ = makeAction(tr("&Export View As…"), QKeySequence(QStringLiteral("Ctrl+E")),
        tr("Write this tab's rows — with its filter, sort and visible columns — to Parquet, "
           "Arrow, TSV, CSV or JSON"),
        [this] { exportViewDialog(); });
    exportAction_->setIconText(tr("Export…"));
    setActionIcon(exportAction_, "document-export", Glyph::Export);
    openExportDirAct_ = makeAction(tr("Open Export &Directory"), {},
        tr("Show the directory of the last export"), [this] {
            if (!exportPath_.isEmpty())
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(exportPath_).absolutePath()));
        });
    openExportDirAct_->setEnabled(false);
    QAction* close = makeAction(tr("&Close Tab"), QKeySequence::Close, {},
                                [this] { closeTab(tabs_->currentIndex()); });
    closeFileAct_ = makeAction(tr("Close &File"), QKeySequence(QStringLiteral("Ctrl+Shift+W")),
        tr("Close every tab of the current tab's file"), [this] {
            if (int id = fileOfTab(tabs_->currentIndex())) closeFile(id);
            else closeTab(tabs_->currentIndex());
        });
    QAction* quit = makeAction(tr("&Quit"), QKeySequence::Quit, {}, [] { QApplication::quit(); });

    copyAct_ = makeAction(tr("&Copy"), QKeySequence::Copy, tr("Copy the selected cells"),
                             [this] { copySelection(); });
    copyRowAct_ = makeAction(tr("Copy &Row"), QKeySequence(QStringLiteral("Ctrl+Shift+C")),
                                tr("Copy the selected rows, every column"), [this] { copyRows(); });
    // Edit ▸ Copy As: the selection with a header row, as CSV or a Markdown table.
    copyAsMenu_ = new QMenu(tr("Copy &As"), this);
    copyAsMenu_->setToolTipsVisible(true);
    for (auto [text, fmt, tip] : std::initializer_list<std::tuple<QString, CopyFormat, QString>>{
             {tr("&TSV with Header"), CopyFormat::TsvHeader, tr("Tab-separated, the column names first")},
             {tr("&CSV"), CopyFormat::Csv, tr("Comma-separated with a header row, quoted as RFC 4180")},
             {tr("&Markdown Table"), CopyFormat::Markdown, tr("A GitHub-flavoured Markdown table")}}) {
        QAction* a = makeAction(text, {}, tip, [this, fmt] { copySelectionAs(fmt, false); });
        copyAsMenu_->addAction(a);
        copyAsActs_ << a;
    }
    openUrlAct_ = makeAction(tr("Open &URL…"), QKeySequence(QStringLiteral("Ctrl+Shift+O")),
        tr("Open a file over https, s3, gs or ftp (read through htslib)"), [this] { openUrlDialog(); });
    if (remote_schemes() == "none") {
        openUrlAct_->setEnabled(false);
        openUrlAct_->setToolTip(tr("This build of vvg reads no URLs: its htslib has no libcurl"));
    }
    exportSelAct_ = makeAction(tr("Export &Selection As…"), {},
        tr("Write the selected rows and columns (in the view's order) to Parquet, Arrow, TSV, "
           "CSV or JSON"), [this] { exportViewDialog(true); });
    openAct_->setIconText(tr("Open"));
    setActionIcon(openAct_, "document-open", Glyph::Open);
    setActionIcon(openDirAct_, "folder-open", Glyph::Directory);
    setActionIcon(copyAct_, "edit-copy", Glyph::Copy);
    setActionIcon(copyRowAct_, "", Glyph::CopyRow);
    copyAct_->setEnabled(false);       // until a table tab is shown
    copyRowAct_->setEnabled(false);
    copyCmdAct_ = makeAction(tr("Copy as &vv Command"), QKeySequence(QStringLiteral("Ctrl+Alt+C")),
        tr("Copy the vv command line that reproduces this tab: file, tab, format options, "
           "filter, sort and the visible columns"),
        [this] { copyCommand(); });
    // F3 alone: QKeySequence::FindNext also carries Ctrl+G on GNOME /
    // generic themes, which would collide with Go to Row. Two window
    // shortcuts on one key are ambiguous and Qt runs neither.
    QAction* focusRegion = makeAction(tr("&Region…"), QKeySequence(QStringLiteral("Ctrl+L")),
        tr("Type a region, e.g. chr1:1,000-2,000, on a tab whose file takes one"),
        [this] { contextBar_->focusRegion(); });
    QAction* findNext = makeAction(tr("Find &Next"), QKeySequence(Qt::Key_F3), tr("The next match of Find"),
                                   [this] { doFind(true); });
    QAction* focusFilter = makeAction(tr("&Filter…"), QKeySequence(QStringLiteral("Ctrl+Shift+F")),
        tr("Type a row filter, e.g. score > 5 and chrom == \"chr1\""),
        [this] { filterEdit_->setFocus(); filterEdit_->selectAll(); });
    QAction* focusFind = makeAction(tr("F&ind…"), QKeySequence(QStringLiteral("Ctrl+F")),
        tr("Type a regular expression to find in the cells"),
        [this] { findEdit_->setFocus(); findEdit_->selectAll(); });

    QAction* findPrev = makeAction(tr("Find &Previous"), QKeySequence(QStringLiteral("Shift+F3")),
        tr("The previous match of Find (Shift+Enter in the Find box)"), [this] { doFind(false); });
    QAction* backToTable = makeAction(tr("&Back to the Table"), QKeySequence(Qt::Key_Escape),
        tr("Leave the Filter, Find, Region or Tags box: the keys move the table's cursor again"),
        [this] { focusData(); });

    QAction* go = makeAction(tr("&Go to Row…"), QKeySequence(QStringLiteral("Ctrl+G")), {},
                             [this] { gotoRow(); });
    QAction* goCol = makeAction(tr("Go to Colu&mn…"), QKeySequence(QStringLiteral("Ctrl+Shift+G")),
        tr("Move the cursor to a column by its name or part of it; a hidden column is shown"),
        [this] { gotoColumnDialog(); });
    // Tabs, with a browser's keys. Alt+1 … Alt+8 show that tab, Alt+9 the
    // last one (QShortcuts: nine more commands would crowd the lists).
    QAction* nextTab = makeAction(tr("&Next Tab"), QKeySequence(QStringLiteral("Ctrl+Tab")), {},
                                  [this] { stepTab(+1); });
    nextTab->setShortcuts({QKeySequence(QStringLiteral("Ctrl+Tab")), QKeySequence(QStringLiteral("Ctrl+PgDown"))});
    QAction* prevTab = makeAction(tr("&Previous Tab"), QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), {},
                                  [this] { stepTab(-1); });
    prevTab->setShortcuts({QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), QKeySequence(QStringLiteral("Ctrl+PgUp"))});
    for (int n = 1; n <= 9; ++n)
        connect(new QShortcut(QKeySequence(QStringLiteral("Alt+%1").arg(n)), this), &QShortcut::activated,
                this, [this, n] { goToTabNumber(n); });
    // The cursor's column: what its header's right-click menu does.
    columnActs_ = {
        makeAction(tr("Sort &Ascending"), QKeySequence(QStringLiteral("Alt+Up")),
                   tr("Sort the table by the cursor's column, smallest first"),
                   [this] { sortCursorColumn(Qt::AscendingOrder, false); }),
        makeAction(tr("Sort &Descending"), QKeySequence(QStringLiteral("Alt+Down")),
                   tr("Sort the table by the cursor's column, largest first"),
                   [this] { sortCursorColumn(Qt::DescendingOrder, false); }),
        makeAction(tr("Then Sort A&scending"), QKeySequence(QStringLiteral("Alt+Shift+Up")),
                   tr("Add the cursor's column as a further sort key (Shift+click on its header)"),
                   [this] { sortCursorColumn(Qt::AscendingOrder, true); }),
        makeAction(tr("Then Sort D&escending"), QKeySequence(QStringLiteral("Alt+Shift+Down")),
                   tr("Add the cursor's column as a further sort key, largest first"),
                   [this] { sortCursorColumn(Qt::DescendingOrder, true); }),
        makeAction(tr("&Hide Column"), QKeySequence(QStringLiteral("Ctrl+H")),
                   tr("Hide the cursor's column (View ▸ Columns shows it again)"),
                   [this] { hideCursorColumn(); }),
        makeAction(tr("&Freeze Columns up to Here"), QKeySequence(QStringLiteral("Ctrl+P")),
                   tr("Keep the columns up to the cursor's at the left while the rest scrolls; "
                      "again on the last frozen column unfreezes"),
                   [this] { freezeToCursorColumn(); }),
        makeAction(tr("Fit Column &Width"), QKeySequence(QStringLiteral("Ctrl+Shift+A")),
                   tr("Make the cursor's column as wide as its widest cell read so far"),
                   [this] { fitCursorColumn(); }),
        makeAction(tr("Column S&tatistics"), QKeySequence(QStringLiteral("Ctrl+I")),
                   tr("The Details panel's Column page: counts, range, distribution, top values"),
                   [this] { if (activeModel()) showColumnTab(); }),
    };
    QAction* showAllCols = makeAction(tr("Show &All Columns"), {}, tr("Show every hidden column"),
                                      [this] { showAllColumns(); });
    QAction* resetWidths = makeAction(tr("&Reset Column Widths"), {},
        tr("Size every column to its content again, as when the tab opened"),
        [this] { resetColumnWidths(); });
    fullScreenAct_ = makeAction(tr("&Full Screen"), QKeySequence(Qt::Key_F11), {});
    fullScreenAct_->setCheckable(true);
    connect(fullScreenAct_, &QAction::triggered, this, [this](bool on) {
        setWindowState(on ? windowState() | Qt::WindowFullScreen : windowState() & ~Qt::WindowFullScreen);
    });
    QAction* clearSort = makeAction(tr("Clear &Sort"), {},
        tr("Back to the file's row order (a third click on the sorted header does the same)"),
        [this] { if (auto* m = activeModel()) clearSortOf(m, activeView()); });
    // Smooth (per-pixel) scrolling in both directions; off = Qt's default
    // per-item stepping, which keeps the leftmost column / top row aligned
    // to the edge. Saved in vvg's settings (key smoothScroll).
    smoothAct_ = makeAction(tr("&Smooth Scrolling"), {},
        tr("Scroll by pixels; off steps whole columns and rows"));
    smoothAct_->setCheckable(true);
    smoothAct_->setChecked(smoothScroll_);
    connect(smoothAct_, &QAction::toggled, this, [this](bool on) {
        smoothScroll_ = on;
        saveSetting(QStringLiteral("smoothScroll"), on);
        for (const auto& t : tabList_) if (t->view) applyScrollMode(t->view);
    });
    reopenClosedAct_ = makeAction(tr("Reopen Closed &Tab"), QKeySequence(QStringLiteral("Ctrl+Shift+T")),
        tr("Open the last closed tab again, with its filter, sort and columns"),
        [this] { reopenClosedTab(); });
    reopenClosedAct_->setEnabled(false);
    restoreSessionAct_ = makeAction(tr("Restore Session at &Start"), {},
        tr("When vvg starts without files, reopen the files, tabs and views of the last window"));
    restoreSessionAct_->setCheckable(true);
    restoreSessionAct_->setChecked(restoreSession_);
    connect(restoreSessionAct_, &QAction::toggled, this, [this](bool on) {
        restoreSession_ = on;
        saveSetting(QStringLiteral("ui/restoreSession"), on);
    });
    loadMoreAct_ = makeAction(tr("&Load More Rows"), {},
        tr("Read the next rows of a large file into memory; vvg stops at a limit so that scrolling cannot fill it"),
        [this] { loadMoreRows(); });
    loadMoreAct_->setEnabled(false);
    plotAct_ = makeAction(tr("Plot &Embedding"), {},
        tr("Draw the cells of an AnnData obsm tab (UMAP, PCA, …), coloured by a column of obs or a gene"),
        [this] { plotEmbedding(); });
    plotAct_->setEnabled(false);
    settingsAct_ = makeAction(tr("&Settings…"), QKeySequence(QStringLiteral("Ctrl+,")),
        tr("The font, zoom and row spacing of the data, how numbers are grouped, column widths, "
           "changed files and the memory limits"),
        [this] { openSettings(); });
    settingsAct_->setMenuRole(QAction::PreferencesRole);
    reloadAct_ = makeAction(tr("&Reload"), QKeySequence(Qt::Key_F5),
        tr("Read the current tab's file again; each tab keeps its filter, sort and columns"),
        [this] {
            if (const OpenFile* f = activeFile(); f && !reloadFile(f->id) && f->jsonTree)
                statusBar()->showMessage(tr("A JSON tree is not reloaded; close and open it again"), 4000);
        });
    reloadAct_->setShortcuts({QKeySequence(Qt::Key_F5), QKeySequence(QStringLiteral("Ctrl+R"))});
    typesAct_ = makeAction(tr("Column &Types"), {},
        tr("Each column's type under its name, in a smaller, dimmer font"));
    typesAct_->setCheckable(true);
    typesAct_->setChecked(showTypes_);
    connect(typesAct_, &QAction::toggled, this, [this](bool on) {
        showTypes_ = on;
        saveSetting(QStringLiteral("ui/showColumnTypes"), on);
        syncHeaderTypes(activeView());   // the other tabs when they are shown
    });
    showMenuBarAct_ = makeAction(tr("&Menu Bar"), {},
        tr("The classic File / Edit / View / Help bar; the ≡ button holds the same"));
    showMenuBarAct_->setCheckable(true);
    connect(showMenuBarAct_, &QAction::toggled, this, [this](bool on) {
        if (menuBar()->isNativeMenuBar()) return;
        menuBar()->setVisible(on);
        saveSetting(QStringLiteral("ui/showMenuBar"), on);
    });
    // Zoom, with a browser's keys. Ctrl++ needs Shift on most layouts, so
    // Ctrl+= zooms in too.
    zoomInAct_ = makeAction(tr("Zoom &In"), QKeySequence(QStringLiteral("Ctrl++")),
        tr("Larger text in the tables, the JSON tree and the Details panel (also Ctrl+= and Ctrl+wheel)"),
        [this] { zoomStep(+1); });
    zoomInAct_->setShortcuts({QKeySequence(QStringLiteral("Ctrl++")), QKeySequence(QStringLiteral("Ctrl+="))});
    zoomOutAct_ = makeAction(tr("Zoom &Out"), QKeySequence(QStringLiteral("Ctrl+-")),
        tr("Smaller text in the tables, the JSON tree and the Details panel (also Ctrl+wheel)"),
        [this] { zoomStep(-1); });
    zoomResetAct_ = makeAction(tr("&Actual Size"), QKeySequence(QStringLiteral("Ctrl+0")),
        tr("The desktop's text size again"), [this] { setZoom(100); });
    zoomInAct_->setEnabled(zoom_ < kZoomSteps[std::size(kZoomSteps) - 1]);
    zoomOutAct_->setEnabled(zoom_ > kZoomSteps[0]);
    zoomResetAct_->setEnabled(zoom_ != 100);
    showAppMenuAct_ = makeAction(tr("Me&nu"), QKeySequence(Qt::Key_F10),
                                 tr("Files, export, edit, view and help"), [this] {
        if (appButton_ && appButton_->isVisible()) appButton_->showMenu();
        else if (appMenu_) appMenu_->popup(mainBar_->mapToGlobal(QPoint(mainBar_->width() - 1, mainBar_->height())));
    });
    setActionIcon(showAppMenuAct_, "open-menu", Glyph::Menu);
    QAction* referenceAct = makeAction(tr("Field &Reference…"), QKeySequence(Qt::Key_F1),
        tr("How to use vvg, the Filter / Find / Region syntax, and what the columns and keys "
           "of AnnData, VCF, BED, SAM and other files mean"),
        [this] { HelpDialog::showReference(this); });
    QAction* shortcutsAct = makeAction(tr("&Keyboard Shortcuts…"), QKeySequence(QStringLiteral("Ctrl+/")),
        tr("Every command with its key"),
        [this] { ShortcutsDialog::showFor(this, commandsForHelp()); });
    QAction* paletteAct = makeAction(tr("Find &Action…"), QKeySequence(QStringLiteral("Ctrl+Shift+P")),
        tr("Run any command by typing part of its name, key or menu"), [this] { openPalette(); });
    QAction* about = makeAction(tr("&About vv"), {}, {}, [this] {
        QMessageBox::about(this, tr("About vv"),
            tr("<p><b>Vertical Viewer (vv)</b> %1<br>"
               "vvg, its graphical viewer</p>"
               "<p>Opens every format the vv command line reads (Parquet, Arrow, BAM / CRAM, "
               "VCF / BCF, BED / GFF, HDF5 / AnnData, Zarr, NumPy, xlsx / ods, SQLite, …) "
               "through the shared libvvcore reader core. <code>vh</code>, the viewer, "
               "horizontal, is the same program printing a transposed preview.</p>"
               "<p>© Piotr Balwierz — MIT licence<br>"
               "<a href=\"https://github.com/balwierz/vv\">github.com/balwierz/vv</a><br>"
               "Cite: <a href=\"https://doi.org/%2\">doi:%2</a> (<code>vv --cite</code>)</p>")
                .arg(QString::fromLatin1(vv_version()), QString::fromLatin1(vv_doi())));
    });
    about->setMenuRole(QAction::AboutRole);

    auto* file = menuBar()->addMenu(tr("&File"));
    file->setToolTipsVisible(true);
    file->addAction(openAct_);
    file->addAction(openDirAct_);
    file->addAction(openUrlAct_);
    recentMenu_ = file->addMenu(tr("Open &Recent"));
    rebuildRecentMenu();
    file->addSeparator();
    file->addAction(exportAction_);
    file->addAction(exportSelAct_);
    file->addSeparator();
    file->addAction(close);
    file->addAction(closeFileAct_);
    file->addAction(reopenClosedAct_);
    file->addSeparator();
    file->addAction(quit);

    auto* edit = menuBar()->addMenu(tr("&Edit"));
    edit->setToolTipsVisible(true);
    edit->addAction(copyAct_);
    edit->addAction(copyRowAct_);
    edit->addMenu(copyAsMenu_);
    edit->addSeparator();
    edit->addAction(copyCmdAct_);
    edit->addSeparator();
    edit->addAction(focusFilter);
    edit->addAction(focusFind);
    edit->addAction(focusRegion);
    edit->addAction(findNext);
    edit->addAction(findPrev);
    edit->addAction(backToTable);
    edit->addSeparator();
    edit->addAction(settingsAct_);

    auto* view = menuBar()->addMenu(tr("&View"));
    view->setToolTipsVisible(true);
    viewMenu_ = view;
    view->addAction(go);
    view->addAction(goCol);
    view->addAction(nextTab);
    view->addAction(prevTab);
    view->addSeparator();
    view->addAction(reloadAct_);
    view->addAction(loadMoreAct_);
    view->addAction(plotAct_);
    view->addSeparator();
    columnsMenu_ = view->addMenu(tr("&Columns"));
    refreshColumnsMenu();
    auto* cursorCol = view->addMenu(tr("C&ursor Column"));
    cursorCol->setToolTipsVisible(true);
    for (int i = 0; i < columnActs_.size(); ++i) {
        if (i == 4 || i == 7) cursorCol->addSeparator();
        cursorCol->addAction(columnActs_[i]);
    }
    // Greyed in the menu on a tab without a table; enabled otherwise, so
    // the keys always reach their command, which checks the tab itself.
    connect(cursorCol, &QMenu::aboutToShow, this, [this] {
        TableView* v; ArrowTableModel* m; int col;
        const bool on = cursorColumn(&v, &m, &col);
        for (QAction* a : columnActs_) a->setEnabled(on);
    });
    connect(cursorCol, &QMenu::aboutToHide, this, [this] {
        for (QAction* a : columnActs_) a->setEnabled(true);
    });
    view->addAction(showAllCols);
    view->addAction(resetWidths);
    view->addAction(clearSort);
    view->addSeparator();
    view->addAction(detailsAct_);
    view->addAction(typesAct_);
    view->addAction(smoothAct_);
    view->addAction(restoreSessionAct_);
    view->addSeparator();
    view->addAction(zoomInAct_);
    view->addAction(zoomOutAct_);
    view->addAction(zoomResetAct_);
    view->addSeparator();
    view->addAction(fullScreenAct_);
    view->addAction(showMenuBarAct_);

    auto* help = menuBar()->addMenu(tr("&Help"));
    help->setToolTipsVisible(true);
    help->addAction(referenceAct);
    help->addAction(shortcutsAct);
    help->addAction(paletteAct);
    help->addSeparator();
    help->addAction(about);

    // The menu bar is hidden unless asked for; a native one (macOS) always shows.
    const bool native = menuBar()->isNativeMenuBar();
    showMenuBarAct_->setEnabled(!native);
    showMenuBarAct_->setChecked(native || QSettings(QStringLiteral("vv"), QStringLiteral("vvg"))
                                              .value(QStringLiteral("ui/showMenuBar"), false).toBool());
    menuBar()->setVisible(showMenuBarAct_->isChecked());

    // The ≡ menu: the same actions and submenus.
    appMenu_ = new QMenu(tr("vvg"), this);
    appMenu_->setToolTipsVisible(true);
    appMenu_->addAction(openAct_);
    appMenu_->addAction(openDirAct_);
    appMenu_->addAction(openUrlAct_);
    appMenu_->addMenu(recentMenu_);
    appMenu_->addSeparator();
    appMenu_->addAction(exportAction_);
    appMenu_->addAction(exportSelAct_);
    appMenu_->addAction(close);
    appMenu_->addAction(closeFileAct_);
    appMenu_->addAction(reopenClosedAct_);
    appMenu_->addSeparator();
    appMenu_->addMenu(edit);
    appMenu_->addMenu(view);
    appMenu_->addAction(settingsAct_);
    appMenu_->addSeparator();
    appMenu_->addMenu(help);
    appMenu_->addSeparator();
    appMenu_->addAction(quit);

    exportMenu_ = new QMenu(this);
    exportMenu_->setToolTipsVisible(true);
    exportMenu_->addAction(exportAction_);
    exportMenu_->addAction(exportSelAct_);
    exportMenu_->addAction(copyCmdAct_);
    exportMenu_->addSeparator();
    exportMenu_->addAction(openExportDirAct_);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    QStringList paths;
    for (const QUrl& u : e->mimeData()->urls()) {
        if (u.isLocalFile()) paths << u.toLocalFile();
        else if (remote_supported(u.toString().toStdString())) paths << u.toString();
    }
    openPaths(paths);
}

void MainWindow::resizeEvent(QResizeEvent* e) {
    QMainWindow::resizeEvent(e);
    compactToolbar();
}

void MainWindow::closeEvent(QCloseEvent* e) {
    saveSession();
    saveSetting(QStringLiteral("geometry"), saveGeometry());
    saveSetting(QStringLiteral("windowState"), saveState());
    QMainWindow::closeEvent(e);
}

// Write one setting on the settings thread, in call order; an invalid
// value removes the key.
void MainWindow::saveSetting(const QString& key, const QVariant& value) {
    QMetaObject::invokeMethod(settingsCtx_, [key, value] {
        QSettings st(QStringLiteral("vv"), QStringLiteral("vvg"));
        if (value.isValid()) st.setValue(key, value);
        else st.remove(key);
    }, Qt::QueuedConnection);
}

// The header of `v` shows the type line as View ▸ Column Types says.
void MainWindow::syncHeaderTypes(QTableView* v) {
    if (auto* th = v ? dynamic_cast<TypedHeaderView*>(v->horizontalHeader()) : nullptr)
        th->setShowTypes(showTypes_);
}

bool MainWindow::event(QEvent* e) {
    if (e->type() == QEvent::WindowActivate && !stamps_.isEmpty()) checkChangedFiles();
    return QMainWindow::event(e);
}

void MainWindow::changeEvent(QEvent* e) {
    if (e->type() == QEvent::WindowStateChange && fullScreenAct_)
        fullScreenAct_->setChecked(isFullScreen());
    if (e->type() == QEvent::PaletteChange || e->type() == QEvent::ApplicationPaletteChange ||
        e->type() == QEvent::FontChange || e->type() == QEvent::ApplicationFontChange ||
        e->type() == QEvent::StyleChange) {
        refreshIcons();
        QTimer::singleShot(0, this, [this] { sizeToolbarButtons(); });   // once the size hints follow
    }
    QMainWindow::changeEvent(e);
}

MainWindow::Tab* MainWindow::tabAt(int i) const {
    return i >= 0 && i < (int)tabList_.size() ? tabList_[(size_t)i].get() : nullptr;
}

MainWindow::Tab* MainWindow::tabOf(const QObject* o) const {
    for (const auto& t : tabList_)
        if (o && (t->page == o || t->model == o)) return t.get();
    return nullptr;
}

void MainWindow::buildDetailDock() {
    colTimer_ = new QTimer(this);
    colTimer_->setSingleShot(true);
    colTimer_->setInterval(150);
    connect(colTimer_, &QTimer::timeout, this, [this] { refreshColumnStats(); });
    statsPoll_ = new QTimer(this);
    statsPoll_->setInterval(250);
    connect(statsPoll_, &QTimer::timeout, this, [this] { showColumnStatsProgress(); });
    statsWatcher_ = new QFutureWatcher<StatsResult>(this);
    connect(statsWatcher_, &QFutureWatcher<StatsResult>::finished, this,
            [this] { onColumnStatsDone(); });
    // The Details dock: the cursor row (Row tab) and the cursor column's
    // summary, computed on demand (Column tab).
    detailsDock_ = new QDockWidget(tr("Details"), this);
    detailsDock_->setObjectName(QStringLiteral("detailsDock"));
    detailsDock_->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
    detailTabs_ = new QTabWidget(detailsDock_);
    detailTabs_->setDocumentMode(true);
    detail_ = new QTableWidget(0, 2, detailTabs_);
    detail_->setHorizontalHeaderLabels({tr("Column"), tr("Value")});
    detail_->horizontalHeader()->setStretchLastSection(true);
    detail_->verticalHeader()->setVisible(false);
    detail_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    colPanel_ = new ColumnPanel(detailTabs_);
    buildFilePanel();
    detailTabs_->addTab(detail_, tr("Row"));
    detailTabs_->addTab(colPanel_, tr("Column"));
    detailTabs_->addTab(filePanel_, tr("File"));
    detailsDock_->setWidget(detailTabs_);
    addDockWidget(Qt::RightDockWidgetArea, detailsDock_);
    detailRowPx_ = detail_->verticalHeader()->defaultSectionSize();
    styleDetails();
    // Column statistics run while the Column tab is on screen; the File
    // tab reads the file's details when it is shown.
    auto columnTabShown = [this] {
        if (detailsDock_->isVisible() && detailTabs_->currentWidget() == colPanel_) colTimer_->start();
        else cancelColumnStats();
        refreshFileTab();
    };
    connect(detailsDock_, &QDockWidget::visibilityChanged, this, columnTabShown);
    connect(detailTabs_, &QTabWidget::currentChanged, this, columnTabShown);
    QAction* details = detailsDock_->toggleViewAction();
    details->setText(tr("&Details"));
    details->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    details->setToolTip(tr("Show or hide the Details panel: the cursor row, the "
                           "cursor column's statistics and how the file is stored (Ctrl+B)"));
    detailsAct_ = details;
    setActionIcon(details, "view-right-new", Glyph::Details);
    connect(colPanel_, &ColumnPanel::cancelRequested, this, [this] {
        cancelColumnStats();
        colPanel_->showNote(tr("Column"), tr("Canceled."));
    });
    connect(colPanel_, &ColumnPanel::computeRequested, this, [this] { computeColumnStatsRequested(); });
    connect(colPanel_, &ColumnPanel::filterToValueRequested, this,
            [this](int i) { filterToValue(i); });
    connect(colPanel_, &ColumnPanel::copyCommandRequested, this, [this] { copyColumnCommand(); });
    connect(colPanel_, &ColumnPanel::showColumnRequested, this, [this] { showCursorColumn(); });
}

void MainWindow::setMemoryLimits(qint64 load, qint64 rows, qint64 bytes) {
    loadBudget_ = load;
    passRows_ = statsAutoRows_ = rows;
    passBytes_ = bytes;
    saveSetting(QStringLiteral("limits/loadBytes"), load);
    saveSetting(QStringLiteral("limits/passRows"), rows);
    saveSetting(QStringLiteral("limits/passBytes"), bytes);
    for (const auto& t : tabList_)
        if (auto* m = t->model) m->setLoadBudget(std::max<qint64>(load, m->loadedBytes()));
    syncFileControls();
}

// ── Settings (Edit ▸ Settings…, Ctrl+,) ─────────────────────────────────
// What the dialog shows: the window's state, each value under the key it
// is saved with (UiSettings).
UiSettings MainWindow::currentSettings() const {
    UiSettings s;
    s.font = fontChoice_;
    s.zoom = zoom_;
    s.rowSpacing = rowSpacing_;
    s.alternatingRows = alternatingRows_;
    s.columnTypes = showTypes_;
    s.menuBar = showMenuBarAct_->isChecked();
    s.smoothScroll = smoothScroll_;
    s.digitGrouping = digitGrouping_;
    s.maxColumnChars = maxColumnChars_;
    s.restoreSession = restoreSession_;
    s.reloadChanged = reloadChanged_;
    s.loadBytes = loadBudget_;
    s.passRows = passRows_;
    s.passBytes = passBytes_;
    return s;
}

UiSettings MainWindow::defaultSettings() {
    UiSettings s;
    s.loadBytes = ArrowTableModel::kDefaultLoadBudget;
    s.passRows = ArrowTableModel::kDefaultPassRows;
    s.passBytes = ArrowTableModel::kDefaultPassBytes;
    return s;
}

char MainWindow::separatorFor(const QString& grouping) {
    return grouping == QLatin1String("comma") ? ',' : grouping == QLatin1String("none") ? '\0' : '_';
}

// Apply and save what differs from the window's state. The toggles that
// are commands too (View ▸ Column Types, …) go through their actions.
void MainWindow::applySettings(const UiSettings& s) {
    const UiSettings was = currentSettings();
    const bool restyle = s.font != was.font || s.rowSpacing != was.rowSpacing;
    if (s.font != was.font) {
        fontChoice_ = s.font;
        saveSetting(QStringLiteral("ui/font"), s.font);
    }
    if (s.rowSpacing != was.rowSpacing) {
        rowSpacing_ = s.rowSpacing;
        saveSetting(QStringLiteral("ui/rowSpacing"), s.rowSpacing);
    }
    if (s.zoom != was.zoom) setZoom(s.zoom);       // restyles every view
    else if (restyle) applyDataFont();
    if (s.alternatingRows != was.alternatingRows) {
        alternatingRows_ = s.alternatingRows;
        saveSetting(QStringLiteral("ui/alternatingRows"), s.alternatingRows);
        for (const auto& t : tabList_) {
            if (t->view) {
                t->view->setAlternatingRowColors(alternatingRows_);
                t->view->frozenView()->setAlternatingRowColors(alternatingRows_);
            } else if (t->json) {
                t->json->view->setAlternatingRowColors(alternatingRows_);
            }
        }
    }
    if (s.columnTypes != was.columnTypes) typesAct_->setChecked(s.columnTypes);
    if (s.menuBar != was.menuBar && showMenuBarAct_->isEnabled()) showMenuBarAct_->setChecked(s.menuBar);
    if (s.smoothScroll != was.smoothScroll) smoothAct_->setChecked(s.smoothScroll);
    if (s.restoreSession != was.restoreSession) restoreSessionAct_->setChecked(s.restoreSession);
    if (s.digitGrouping != was.digitGrouping) {
        digitGrouping_ = s.digitGrouping;
        saveSetting(QStringLiteral("cells/digitGrouping"), s.digitGrouping);
        set_digit_separator(separatorFor(digitGrouping_));
        for (const auto& t : tabList_) if (t->model) t->model->refreshText();
        detailRow_ = -1;                           // the Row page shows the cells' text
        if (auto* v = activeView()) updateDetail(v->selectionModel()->currentIndex());
    }
    if (s.maxColumnChars != was.maxColumnChars) {
        maxColumnChars_ = s.maxColumnChars;
        saveSetting(QStringLiteral("cells/maxColumnChars"), s.maxColumnChars);
    }
    if (s.reloadChanged != was.reloadChanged) {
        reloadChanged_ = s.reloadChanged;
        saveSetting(QStringLiteral("files/reloadChanged"), s.reloadChanged);
        reloadTried_.clear();
    }
    if (s.loadBytes != was.loadBytes || s.passRows != was.passRows || s.passBytes != was.passBytes)
        setMemoryLimits(s.loadBytes, s.passRows, s.passBytes);
}

// The dialog, modal; each change is applied as it is made. True: a
// memory limit changed while it was open.
bool MainWindow::openSettings(bool atMemory) {
    const UiSettings before = currentSettings();
    SettingsDialog dlg(before, defaultSettings(), menuBar()->isNativeMenuBar(), this);
    connect(&dlg, &SettingsDialog::changed, this, [this](const UiSettings& s) { applySettings(s); });
    if (atMemory) dlg.focusMemory();
    dlg.exec();
    const UiSettings now = currentSettings();
    return now.loadBytes != before.loadBytes || now.passRows != before.passRows ||
           now.passBytes != before.passBytes;
}

// One toolbar row, as in gg: the Filter and Find boxes, then on the right
// the Details panel toggle, Export… and the ≡ menu (also on a right-click
// anywhere on the toolbar). Format options live in the Region bar below.
void MainWindow::buildToolbar() {
    mainBar_ = addToolBar(tr("Main"));
    mainBar_->setObjectName(QStringLiteral("mainToolbar"));
    mainBar_->setMovable(false);
    mainBar_->setIconSize(QSize(22, 22));
    mainBar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mainBar_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mainBar_, &QToolBar::customContextMenuRequested, this,
            [this](const QPoint& p) { appMenu_->popup(mainBar_->mapToGlobal(p)); });

    // Open (its ▾ lists the recent files), Open Directory, Copy, Copy Row.
    auto* openButton = new QToolButton(mainBar_);
    openButton->setDefaultAction(openAct_);
    openButton->setPopupMode(QToolButton::MenuButtonPopup);
    openButton->setMenu(recentMenu_);
    openButton->setAutoRaise(true);
    mainBar_->addWidget(openButton);
    mainBar_->addAction(openDirAct_);
    mainBar_->addSeparator();
    mainBar_->addAction(copyAct_);
    mainBar_->addAction(copyRowAct_);
    mainBar_->addSeparator();

    // The boxes in one widget, so the toolbar never squeezes them into
    // the buttons; capped so a wide window leaves the buttons at the right.
    searchGroup_ = new QWidget(mainBar_);
    auto* lay = new QHBoxLayout(searchGroup_);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);
    filterEdit_ = new QLineEdit(searchGroup_);
    filterEdit_->setPlaceholderText(tr("Filter   e.g.  score > 5 and chrom == \"chr1\""));
    filterEdit_->setClearButtonEnabled(true);
    filterEdit_->setMinimumWidth(160);
    filterEdit_->setToolTip(tr("Keep the rows matching an expression (Enter applies; Ctrl+Shift+F)"));
    auto* filterIcon = filterEdit_->addAction(QIcon(), QLineEdit::LeadingPosition);
    setActionIcon(filterIcon, "view-filter", Glyph::Filter);
    connect(filterEdit_, &QLineEdit::returnPressed, this, [this]{ applyFilter(); });
    // Recent and saved filters of the tab's format family: the clock
    // menu, and completions while typing.
    auto* hist = filterEdit_->addAction(QIcon(), QLineEdit::TrailingPosition);
    setActionIcon(hist, "document-open-recent", Glyph::History);
    hist->setToolTip(tr("Recent and saved filters for this kind of file"));
    connect(hist, &QAction::triggered, this, [this] { filterHistoryMenu(); });
    filterHistModel_ = new QStringListModel(this);
    auto* completer = new QCompleter(filterHistModel_, filterEdit_);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);
    filterEdit_->setCompleter(completer);
    findEdit_ = new QLineEdit(searchGroup_);
    findEdit_->setPlaceholderText(tr("Find (regex) — Enter: next match"));
    findEdit_->setClearButtonEnabled(true);
    findEdit_->setMinimumWidth(120);
    findEdit_->setToolTip(tr("Highlight the cells matching a regular expression (Enter: next "
                             "match, F3; Ctrl+F)"));
    auto* findIcon = findEdit_->addAction(QIcon(), QLineEdit::LeadingPosition);
    setActionIcon(findIcon, "edit-find", Glyph::Find);
    connect(findEdit_, &QLineEdit::returnPressed, this,   // Shift+Enter: the previous match
            [this]{ doFind(!(QGuiApplication::keyboardModifiers() & Qt::ShiftModifier)); });
    connect(findEdit_, &QLineEdit::textChanged, this, [this](const QString& t){
        if (JsonTab* jt = activeJsonTab()) {
            jt->model->setSearch(t);
            jt->view->viewport()->update();
            return;
        }
        if (auto* m = activeModel()) {
            if (t.isEmpty()) m->clearSearch();
            else m->setSearch(QRegularExpression(
                     t, QRegularExpression::CaseInsensitiveOption));
        }
    });
    lay->addWidget(filterEdit_, 3);
    lay->addWidget(findEdit_, 2);
    searchGroup_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    searchGroup_->setMaximumWidth(900);
    mainBar_->addWidget(searchGroup_);

    auto* spacer = new QWidget(mainBar_);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    mainBar_->addWidget(spacer);

    detailsButton_ = new QToolButton(mainBar_);
    detailsButton_->setDefaultAction(detailsAct_);
    detailsButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    detailsButton_->setAutoRaise(true);
    mainBar_->addWidget(detailsButton_);

    exportButton_ = new QToolButton(mainBar_);
    exportButton_->setDefaultAction(exportAction_);
    exportButton_->setPopupMode(QToolButton::MenuButtonPopup);
    exportButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    exportButton_->setAutoRaise(true);
    exportButton_->setMenu(exportMenu_);
    mainBar_->addWidget(exportButton_);
    mainBar_->addSeparator();

    appButton_ = new QToolButton(mainBar_);
    appButton_->setDefaultAction(showAppMenuAct_);
    appButton_->setPopupMode(QToolButton::InstantPopup);
    appButton_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    appButton_->setAutoRaise(true);
    appButton_->setMenu(appMenu_);
    mainBar_->addWidget(appButton_);
    if (menuBar()->isNativeMenuBar()) appButton_->hide();
    sizeToolbarButtons();
}

// One height for every toolbar button (the tallest one's), so labelled
// and icon-only buttons line up; re-run when fonts or the style change.
void MainWindow::sizeToolbarButtons() {
    if (!mainBar_) return;
    QList<QToolButton*> buttons;
    for (QToolButton* b : mainBar_->findChildren<QToolButton*>())
        if (b->objectName() != QLatin1String("qt_toolbar_ext_button") && !searchGroup_->isAncestorOf(b))
            buttons << b;
    int h = 0;
    for (QToolButton* b : buttons) { b->setMinimumSize(0, 0); h = std::max(h, b->sizeHint().height()); }
    for (QToolButton* b : buttons) b->setMinimumHeight(h);
}

// The toolbar by window width: below 1150 px the Details and Export
// buttons drop their labels (50 px of hysteresis, so a resize does not
// flicker); the boxes shrink to their minimum widths before anything else.
void MainWindow::compactToolbar(bool force) {
    const int w = width();
    int level = compactLevel_;
    if (level == 0 && w < 1150) level = 1;
    if (level == 1 && w >= 1200) level = 0;
    if (level == compactLevel_ && !force) return;
    compactLevel_ = level;
    const auto style = level >= 1 ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
    for (QToolButton* b : {detailsButton_, exportButton_}) if (b) b->setToolButtonStyle(style);
}

void MainWindow::refreshStatus() {
    if (JsonTab* jt = activeJsonTab()) {
        const QModelIndex cur = jt->view->currentIndex();
        statusBar()->showMessage(jt->model->summary() +
                                 (cur.isValid() ? QStringLiteral("  |  ") + jt->model->path(cur) : QString()));
        return;
    }
    if (const auto* p = activePlot()) { statusBar()->showMessage(p->summary()); return; }
    if (auto* m = activeModel())
        statusBar()->showMessage(m->footer());
}

void MainWindow::buildProgressUI() {
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 0);          // indeterminate "busy" spinner
    progress_->setMaximumWidth(160);
    progress_->setVisible(false);
    cancelBtn_ = new QPushButton(tr("Cancel"), this);
    cancelBtn_->setVisible(false);
    connect(cancelBtn_, &QPushButton::clicked, this, [this]{
        if (exportProgress_) exportProgress_->cancel = true;
        else if (JsonTab* jt = activeJsonTab(); jt && jt->searching()) jt->findCancel = true;
        else if (auto* m = computingModel()) m->cancelRecompute();
    });
    // The selection summary is a permanent widget so that timed status
    // messages and refreshStatus() leave it alone; selectable, to copy.
    selSum_ = new QLabel(this);
    selSum_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    selSum_->setVisible(false);
    selTimer_ = new QTimer(this);
    selTimer_->setSingleShot(true);
    selTimer_->setInterval(100);
    connect(selTimer_, &QTimer::timeout, this, [this]{ updateSelectionSummary(); });
    statusBar()->addPermanentWidget(selSum_);
    // A message shown for a few seconds leaves the bar empty: back to the tab's line.
    connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString& text) {
        if (text.isEmpty()) QMetaObject::invokeMethod(this, [this] {
            if (statusBar()->currentMessage().isEmpty()) refreshStatus();
        }, Qt::QueuedConnection);
    });
    statusBar()->addPermanentWidget(progress_);
    statusBar()->addPermanentWidget(cancelBtn_);
}

// Closing the window mid-export stops the worker (the partial file is
// removed) before the window's state goes away.
MainWindow::~MainWindow() {
    if (exportWatcher_) {
        if (exportProgress_) exportProgress_->cancel = true;
        exportWatcher_->waitForFinished();
    }
    cancelColumnStats();
    for (auto& f : statsFutures_) f.waitForFinished();
    // The writes queued so far run first, then the thread stops.
    QMetaObject::invokeMethod(settingsCtx_, [] { QThread::currentThread()->quit(); },
                              Qt::QueuedConnection);
    settingsThread_->wait();
}

// Every command for Help ▸ Keyboard Shortcuts, with the menu it is in
// ("File", "View ▸ Columns", …); commands in no menu are "Window".
ShortcutsDialog::Commands MainWindow::commandsForHelp() const {
    ShortcutsDialog::Commands out;
    QSet<QAction*> seen;
    std::function<void(QMenu*, const QString&)> walk = [&](QMenu* m, const QString& where) {
        if (m == recentMenu_ || m == columnsMenu_) return;   // lists of files / columns
        for (QAction* a : m->actions()) {
            if (a->isSeparator()) continue;
            if (QMenu* sub = a->menu()) {
                walk(sub, where + QStringLiteral(" \u25B8 ") + sub->title().remove(QLatin1Char('&')));
                continue;
            }
            if (seen.contains(a)) continue;
            seen.insert(a);
            out << qMakePair(where, a);
        }
    };
    for (QAction* top : menuBar()->actions())
        if (QMenu* m = top->menu()) walk(m, m->title().remove(QLatin1Char('&')));
    if (exportMenu_) walk(exportMenu_, tr("Export"));
    for (QAction* a : actions())
        if (!seen.contains(a) && !a->text().isEmpty()) out << qMakePair(tr("Window"), a);
    return out;
}

// Help ▸ Find Action: the palette under the toolbar's centre.
ActionPalette* MainWindow::openPalette(const QString& query) {
    auto* p = new ActionPalette(commandsForHelp(), this);
    if (!query.isEmpty()) p->setQuery(query);
    const QWidget* anchor = mainBar_ ? static_cast<QWidget*>(mainBar_) : this;
    p->popupAt(anchor->mapToGlobal(QPoint(anchor->width() / 2, anchor->height())));
    return p;
}
