// Files, tabs and the session (see mainwindow.h).

// Arrow's I/O headers before Qt's: Qt's `signals` macro breaks arrow/util/cancel.h.
#include <arrow/io/compressed.h>
#include <arrow/io/file.h>
#include <arrow/io/memory.h>
#include <arrow/util/compression.h>

#include "mainwindow.h"

// Open each path through libvvcore (with the current session region/coords/
// slop/pileup) and add the resulting flattened tabs. Public so the headless
// window self-test (VVG_WINTEST) can drive it.
void MainWindow::openPaths(const QStringList& paths_in, bool quiet) {
    if (paths_in.isEmpty()) return;
    if (!is_remote_url(paths_in.first().toStdString()))
        lastDir_ = QFileInfo(paths_in.first()).absolutePath();
    // Show the first file's first tab once all are open (the first tab
    // added when that file failed to open).
    const int firstNew = tabs_->count();
    int firstFileTab = -1;
    // JSON documents open as a tree (as in vv on a terminal); JSON Lines,
    // and any file when vv's table flags were given, as a table.
    QStringList errors, opened;
    for (const QString& p : paths_in) {
        if (!jsonAsTable_ && jsonDocumentPath(p)) {
            const int id = nextFileId_++;
            const QString e = openJsonTreeTab(p, id);
            if (e.isEmpty()) {
                if (p == paths_in.first()) firstFileTab = tabs_->count() - 1;
                files_.push_back(OpenFile{id, p, newFileOptions_, /*jsonTree=*/true});
                addRecent(p);
                continue;
            }
            if (headless_ || quiet) std::fprintf(stderr, "vvg: %s\n", e.toLocal8Bit().constData());
            else QMessageBox::warning(this, tr("vvg — open"), e);
            continue;
        }
        OpenFile f{nextFileId_++, p, newFileOptions_, false};
        f.opts.index = knownIndex(p).toStdString();
        f.feat = file_features(p.toStdString(), f.opts.index);
        autoReference(f);
        LoadResult r = loadFile(f.path, f.opts);
        // A CRAM whose reads need a reference no remembered FASTA matches:
        // ask for it, then open again.
        if (r.sources.empty() && f.cramRef.needed && f.opts.reference.empty() && !quiet && !headless_) {
            const QString recorded = QString::fromStdString(f.cramRef.recorded);
            const auto answer = QMessageBox::question(this, tr("Reference Needed"),
                tr("The reads of %1 cannot be decoded without the reference FASTA the file was "
                   "written against%2.").arg(QFileInfo(p).fileName(),
                   recorded.isEmpty() ? QString() : tr(" (it records %1, which is not there)").arg(recorded)),
                QMessageBox::Open | QMessageBox::Cancel, QMessageBox::Open);
            if (answer == QMessageBox::Open)
                if (const QString ref = pickReference(p); !ref.isEmpty()) {
                    f.opts.reference = ref.toStdString();
                    r = loadFile(f.path, f.opts);
                }
        }
        errors << r.errors;
        if (r.sources.empty()) continue;
        files_.push_back(f);
        for (size_t i = 0; i < r.sources.size(); ++i) {
            if (firstFileTab < 0 && r.primary[i] && p == paths_in.first())
                firstFileTab = tabs_->count();
            addSourceTab(std::move(r.sources[i]), r.origins[i], r.primary[i], r.expands[i],
                         r.owners[i], f.id);
        }
        addRecent(p);
        opened << p;
    }
    if (firstFileTab < 0 && tabs_->count() > firstNew) firstFileTab = firstNew;
    if (firstFileTab >= 0) tabs_->setCurrentIndex(firstFileTab);
    if (!errors.isEmpty()) {
        const QString joined = errors.join(QLatin1Char('\n'));
        if (quiet || headless_) std::fprintf(stderr, "vvg: %s\n", joined.toStdString().c_str());
        else QMessageBox::warning(this, tr("vvg — open"), joined);
    }
    for (const OpenFile& f : files_) if (!stamps_.contains(f.id)) stampFile(f.id);
    relabelTabs();
    updateTitle();
    refreshStatus();
}

void MainWindow::onCurrentTab(int i) {
    materializeTab(i);   // a tab not shown before: build its model now
    syncHeaderTypes(activeView());
    updateTitle();
    syncFilterCompletions();
    if (filterEdit_) {
        auto* m = activeModel();
        filterEdit_->setText(m ? activeFilterText(m) : QString());
        filterEdit_->setStyleSheet({});
    }
    // Copy and Copy Row act on a table; elsewhere Ctrl+C reaches the view.
    for (QAction* a : {copyAct_, copyRowAct_, exportSelAct_}) if (a) a->setEnabled(activeView() != nullptr);
    for (QAction* a : copyAsActs_) a->setEnabled(activeView() != nullptr);
    if (selTimer_) selTimer_->start();
    if (colTimer_) colTimer_->start();
    syncFileControls();
    refreshStatus();
    refreshColumnsMenu();
    refreshFileTab();
    if (activeJsonTab() || activePlot())
        updateDetail({});
    else if (auto* v = activeView())
        updateDetail(v->selectionModel()->currentIndex());
}

void MainWindow::insertTab(std::unique_ptr<Tab> t, int at, const QString& label) {
    if (at < 0 || at > tabs_->count()) at = tabs_->count();
    QWidget* page = t->page;
    // First here: a first tab becomes current at once, and is then built.
    tabList_.insert(tabList_.begin() + at, std::move(t));
    tabs_->insertTab(at, page, label);
}

// A tab for `src`. Unless `now`, it is a placeholder that keeps the source
// unread: its model and view are built when the tab is first shown
// (materializeTab), so opening a file of many tabs reads only the one
// displayed, and closing a tab never shown reads nothing. `fileId`: the open
// file it belongs to (files_; 0 for none); `at`: the tab index to insert at
// (-1 appends).
MainWindow::Tab* MainWindow::addSourceTab(std::unique_ptr<TabularSource> src, const QString& origin,
                                          bool primary, const QString& expand,
                                          std::shared_ptr<SourceOwner> owner, int fileId,
                                          bool now, int at) {
    const QString label = QString::fromStdString(src->tab_label());   // reads no data
    const QFileInfo ofi(origin);
    auto t = std::make_unique<Tab>();
    t->fileId  = fileId;
    t->path    = origin;
    t->primary = primary;
    t->expand  = expand;
    // A URL can be opened again too (a region query re-opens the files).
    t->reopen  = origin != QLatin1String("-") &&
                 (ofi.isFile() || ofi.isDir() || origin.contains(QLatin1String("://")));
    t->owner   = owner ? std::move(owner) : std::make_shared<SourceOwner>();
    if (now) {
        buildTab(t.get(), std::move(src));
    } else {
        t->page = new QWidget(tabs_);
        t->source = std::move(src);
    }
    Tab* raw = t.get();
    insertTab(std::move(t), at, label);
    return raw;
}

// Build the model and view of placeholder tab `i` in its place.
void MainWindow::materializeTab(int i, bool makeCurrent) {
    Tab* t = tabAt(i);
    if (!t || !t->source) return;
    QWidget* placeholder = t->page;
    {
        QSignalBlocker b(tabs_);
        const QString label = tabs_->label(i);
        tabs_->removeTab(i);
        buildTab(t, std::move(t->source));
        tabs_->insertTab(i, t->page, label);
        if (t->state) {
            const TabViewState st = *std::exchange(t->state, std::nullopt);
            applyViewState(t->model, t->view, st);
        }
        if (makeCurrent) tabs_->setCurrentIndex(i);
    }
    relabelTabs();
    placeholder->deleteLater();
}

// Build every placeholder tab (the self-test's tab dump reports them all).
void MainWindow::materializeAllTabs() {
    const int cur = tabs_->currentIndex();
    for (int i = 0; i < tabs_->count(); ++i) materializeTab(i, false);
    QSignalBlocker b(tabs_);
    tabs_->setCurrentIndex(cur);
}

// Build `t`'s model and view from `src`, its page from now on, and wire sort
// and the detail pane.
void MainWindow::buildTab(Tab* t, std::unique_ptr<TabularSource> src) {
    const int fileId = t->fileId;
    auto* model = new ArrowTableModel(std::move(src), this, t->owner, /*async=*/true);
    auto* view  = new TableView(tabs_);
    t->page = t->view = view;
    t->model = model;
    auto* header = new TypedHeaderView(view);
    header->setSectionsClickable(true);
    header->setHighlightSections(true);
    header->setShowTypes(showTypes_);
    view->setHorizontalHeader(header);
    // The font at the zoom level, the row height and the row cap.
    styleTable(t, /*rescale=*/false);
    for (QWidget* vp : {view->viewport(), view->frozenView()->viewport()})
        vp->installEventFilter(this);       // Ctrl+wheel zooms
    model->setLoadBudget(loadBudget_);
    view->setModel(model);
    view->setAlternatingRowColors(alternatingRows_);
    applyScrollMode(view);
    // A stream's rows arrive as the view scrolls down; the last batch
    // before the load budget brings the Load More row.
    connect(model, &QAbstractItemModel::rowsInserted, this, [this, model] {
        if (model == activeModel()) { syncFileControls(); refreshStatus(); }
    });
    // Size columns to their content once, from the first rows read (the
    // first chunk the view asks for). Nothing resizes them again, so a
    // later manual drag is preserved for the life of the tab.
    auto sized = std::make_shared<QMetaObject::Connection>();
    *sized = connect(model, &ArrowTableModel::chunksLoaded, view, [this, view, model, sized] {
        if (model->isComputing() || model->loadedPrefixRows() <= 0) return;
        QObject::disconnect(*sized);
        autosizeColumns(view, model, maxColumnChars_);
    });
    // The schema and the first rows arrive from the owner thread.
    connect(model, &ArrowTableModel::ready, this, [this, t, model] {
        if (t->waiting) applyWaiting(model);
        if (t->state) applyViewState(model, t->view, *std::exchange(t->state, std::nullopt));
        if (model != activeModel()) return;
        syncFileControls();           // the tab's traits came with its schema
        refreshStatus();
        refreshColumnsMenu();
        if (colTimer_) colTimer_->start();
    });
    connect(model, &ArrowTableModel::fileDetailsReady, this, [this, model] {
        if (model != activeModel()) return;
        updateColumnLocation();
        refreshFileTab();
    });
    connect(model, &ArrowTableModel::chunksLoaded, this, [this, view, model] {
        if (activePlot() && model == detailModel_)      // the row of the cell clicked in a plot
            showDetailRow(model, std::exchange(detailRow_, -1));
        if (model != activeModel()) return;
        detailRow_ = -1;              // its "…" values may have arrived
        updateDetail(view->selectionModel()->currentIndex());
        if (selTimer_) selTimer_->start();
        refreshStatus();
    });
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setSelectionBehavior(QAbstractItemView::SelectItems);
    view->setItemDelegate(new CursorColumnDelegate(view));
    if (model->isReady()) applySequenceDelegates(model, view, fileId);
    else connect(model, &ArrowTableModel::ready, view,
                 [this, model, view, fileId] { applySequenceDelegates(model, view, fileId); });
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view, &QWidget::customContextMenuRequested, this,
            [this, view](const QPoint& p){ showTableContextMenu(view, p); });
    view->horizontalHeader()->setSectionsClickable(true);

    // Click a column header to sort: ascending, descending, then the
    // file's order again; typed via Arrow, off the UI thread. Shift+click
    // adds the column as a further key (or cycles that key). The cursor
    // moves to that column, so the Column tab summarises the column clicked.
    // The frozen columns' header (TableView's overlay) does the same.
    for (QHeaderView* hh : {view->horizontalHeader(), view->frozenView()->horizontalHeader()}) {
        hh->setSectionsClickable(true);
        connect(hh, &QHeaderView::sectionClicked, this, [this, t, view, model](int section) {
            t->keepCol = section;
            headerSortClick(model, view, section,
                            QGuiApplication::keyboardModifiers() & Qt::ShiftModifier);
        });
        hh->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(hh, &QWidget::customContextMenuRequested, this,
                [this, view, model, hh](const QPoint& p) { headerMenu(model, view, hh, p); });
    }
    view->frozenView()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view->frozenView(), &QWidget::customContextMenuRequested, this,
            [this, view](const QPoint& p) { showTableContextMenu(view->frozenView(), p); });

    // A filter, sort or find resets the model twice (blank, then the new
    // order), and a reset drops the view's cursor. Keep its column: the
    // cursor comes back in it, on the top row, once the job is done.
    connect(model, &QAbstractItemModel::modelAboutToBeReset, this, [t, view, model] {
        const QModelIndex cur = view->currentIndex();
        if (cur.isValid() && !t->keepCol) t->keepCol = cur.column();
        if (!model->isComputing()) {
            t->back = cur.isValid() ? std::optional(QPoint(cur.column(), cur.row())) : std::nullopt;
            t->backTop = view->rowAt(0);
        }
    });
    connect(model, &QAbstractItemModel::modelReset, this, [this, t, view, model] {
        if (!model->isComputing() && t->cursor) { placePendingCursor(t); return; }
        if (model->isComputing() || !t->keepCol) return;
        // A find and a canceled job leave the rows: the cursor goes back.
        if (const auto back = std::exchange(t->back, std::nullopt);
            back && model->rowsKept() && back->x() < model->columnCount() && back->y() < model->rowCount()) {
            t->keepCol.reset();
            view->selectionModel()->setCurrentIndex(model->index(back->y(), back->x()),
                                                    QItemSelectionModel::ClearAndSelect);
            if (t->backTop >= 0)
                view->scrollTo(model->index(t->backTop, back->x()), QAbstractItemView::PositionAtTop);
            return;
        }
        const int col = *std::exchange(t->keepCol, std::nullopt);
        if (col < model->columnCount() && model->rowCount() > 0)
            view->selectionModel()->setCurrentIndex(
                model->index(std::max(0, view->rowAt(0)), col),
                QItemSelectionModel::ClearAndSelect);
    });

    connect(view->selectionModel(), &QItemSelectionModel::currentChanged,
            this, [this, view](const QModelIndex& cur, const QModelIndex& prev) {
                updateDetail(cur);
                if (cur.column() != prev.column()) {
                    view->viewport()->update();   // the column tint
                    view->frozenView()->viewport()->update();
                    updateColumnLocation();
                    scheduleColumnWindow(view, qobject_cast<ArrowTableModel*>(view->model()));
                    if (colTimer_) colTimer_->start();
                }
            });
    // The Column tab says when its column is scrolled out of view.
    connect(view->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, [this] { updateColumnLocation(); });
    connect(view->horizontalHeader(), &QHeaderView::sectionResized,
            this, [this] { updateColumnLocation(); });
    // A windowed tab reads the columns near the view: follow it.
    for (auto sig : {&QHeaderView::sectionResized, &QHeaderView::sectionMoved})
        connect(view->horizontalHeader(), sig, this, [this, view, model] { scheduleColumnWindow(view, model); });
    connect(view->horizontalHeader(), &QHeaderView::geometriesChanged,
            this, [this, view, model] { scheduleColumnWindow(view, model); });
    connect(view->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, [this, view, model] { scheduleColumnWindow(view, model); });
    connect(view->horizontalScrollBar(), &QScrollBar::rangeChanged,
            this, [this, view, model] { scheduleColumnWindow(view, model); });
    connect(model, &ArrowTableModel::ready, this, [this, view, model] { scheduleColumnWindow(view, model); });
    connect(view->selectionModel(), &QItemSelectionModel::selectionChanged,
            selTimer_, [this]{ selTimer_->start(); });
    connect(model, &QAbstractItemModel::modelReset,
            selTimer_, [this]{ selTimer_->start(); });

    // Background filter/sort progress for this model.
    connect(model, &ArrowTableModel::recomputeStarted, this,
            [this, model]{ onRecomputeStarted(model); });
    connect(model, &ArrowTableModel::recomputeFinished, this,
            [this, model](qint64){ onRecomputeFinished(model); });
    connect(model, &ArrowTableModel::recomputeCanceled, this,
            [this, model]{ onRecomputeStopped(model); });
    // A canceled pass over a stream keeps what it read: read the file
    // again to let it go (the tabs keep their view).
    connect(model, &ArrowTableModel::heldAfterCancel, this, [this, fileId](qint64 bytes) {
        // Not inside the model's own signal: the reload deletes it.
        whenNoPopup([this, fileId, bytes] {
            if (!reloadFile(fileId)) return;
            statusBar()->showMessage(tr("Canceled; the %1 of rows it had read were let go")
                .arg(QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat)), 6000);
        });
    });
    connect(model, &ArrowTableModel::findReady, this,
            [this, model](qint64 n){ onFindReady(model, n); });
}

// Close tab `i`. Its file is closed with its last tab, unless `keepFile`
// (reopenFile replaces the file's tabs).
void MainWindow::closeTab(int i, bool keepFile) {
    if (i < 0 || i >= tabs_->count()) return;
    if (!keepFile) rememberClosedTab(i);
    // Out of the list first: removing the current tab makes another current,
    // and showing that one for the first time builds it at its index.
    const std::unique_ptr<Tab> t = std::move(tabList_[(size_t)i]);
    tabList_.erase(tabList_.begin() + i);
    if (t->fileId && !keepFile && tabsOfFile(t->fileId) == 0) {
        if (const OpenFile* gone = fileById(t->fileId); gone && watcher_) watcher_->removePath(gone->path);
        stamps_.remove(t->fileId);
        changedFiles_.remove(t->fileId);
        files_.erase(std::remove_if(files_.begin(), files_.end(),
                                    [&t](const OpenFile& f) { return f.id == t->fileId; }),
                     files_.end());
    }
    // A tab never shown: its source is destroyed on its file's owner
    // thread, where its sibling tabs (sharing its handles) are read.
    if (t->source) {
        std::shared_ptr<TabularSource> dead = std::move(t->source);
        t->owner->post([dead]() mutable { dead.reset(); });
    }
    tabs_->removeTab(i);
    ArrowTableModel* m = t->model;
    if (m && m == statsModel_) cancelColumnStats();
    t->json.reset();              // its search reads the document: stopped first
    if (m && m == pendingFindModel_) pendingFindModel_ = nullptr;
    delete t->page;   // a TableView detaches from its model
    delete m;         // the model is parented to MainWindow; free it now (its worker is joined)
    syncBusy();
    if (!keepFile) {
        relabelTabs();
        updateTitle();
    }
    refreshStatus();
}

// ── Genome Goggles (gg), the genome browser ──────────────────────────────
// gg's program: on PATH, else beside vvg; "" when neither.
QString MainWindow::ggProgram() {
    static const QString found = [] {
        QString p = QStandardPaths::findExecutable(QStringLiteral("gg"));
        if (p.isEmpty())
            p = QStandardPaths::findExecutable(QStringLiteral("gg"), {QCoreApplication::applicationDirPath()});
        return p;
    }();
    return found;
}

MainWindow::GgRole MainWindow::ggRole(const std::string& fmt) {
    static const char* const kTracks[] = {
        "BED", "ENCODE peak / signal", "GFF / GFF3 / GTF", "VCF", "BCF", "BAM / CRAM alignments",
        "SAM alignments (text)", "UCSC bigBed / bigWig", "UCSC wiggle", "LociSSD", "Apache Parquet",
        "Genomics TSV layouts"};
    for (const char* t : kTracks) if (fmt == t) return GgRole::Track;
    if (fmt == "FASTA" || fmt == "UCSC 2bit") return GgRole::Genome;
    return GgRole::None;
}

// The BED-style locus (0-based, half-open) of view row `row` of `m`,
// at least 100 bp wide around it; "" when the tab has no position
// columns or the row none.
QString MainWindow::rowLocus(ArrowTableModel* m, int row, const std::string& fmt) {
    const LocusColumns lc = locus_columns(*m->schema(), fmt);
    if (!lc.ok()) return {};
    auto display = [m](int src) {
        for (int c = 0; c < m->displayColumnCount(); ++c) if (m->sourceColumn(c) == src) return c;
        return -1;
    };
    ArrowTableModel::SyncReads sync(m);
    auto value = [&](int src, bool* ok) {
        const int c = display(src);
        if (c < 0) { *ok = false; return ValueCount{}; }
        ValueCount v = m->filterValue(row, c, ok);
        if (v.null) *ok = false;
        return v;
    };
    bool ok1 = false, ok2 = false;
    const QString chrom = QString::fromStdString(value(lc.chrom, &ok1).value);
    const qint64 start = QString::fromStdString(value(lc.start, &ok2).value).toLongLong(&ok2);
    if (!ok1 || !ok2 || chrom.isEmpty()) return {};
    qint64 end = -1;
    bool ok3 = false;
    if (lc.end >= 0) {
        end = QString::fromStdString(value(lc.end, &ok3).value).toLongLong(&ok3);
        if (!ok3) end = -1;
    } else if (lc.length_from >= 0) {
        const std::string t = value(lc.length_from, &ok3).value;
        if (ok3 && t != "*" && !t.empty()) end = start + (qint64)t.size() - (lc.one_based ? 1 : 0);
    }
    // To BED-style: a 1-based inclusive end is the half-open end.
    qint64 b = lc.one_based ? start - 1 : start;
    qint64 e = end >= 0 ? end : b + 1;
    if (e <= b) e = b + 1;
    if (e - b < 100) {   // some context: a short feature centred in 100 bp
        b = std::max<qint64>(0, b - (100 - (e - b)) / 2);
        e = b + 100;
    }
    return QStringLiteral("%1:%2-%3").arg(chrom).arg(b).arg(e);
}

// gg's arguments for file `f`, at `locus` (BED-style) when given, else
// at the file's Region when it has one.
QStringList MainWindow::ggArguments(const OpenFile& f, const QString& locus) {
    QStringList a;
    if (!locus.isEmpty()) a << QStringLiteral("--coords") << QStringLiteral("bed") << QStringLiteral("-l") << locus;
    else if (Config c = f.opts.config(); !c.region.empty() && apply_region_modifiers(c).empty() &&
                                          !c.windows.empty()) {
        const Region& w = c.windows.front();
        QString at = QString::fromStdString(w.chrom);
        if (w.start != INT64_MIN || w.end != INT64_MAX)
            at += QStringLiteral(":%1-%2").arg(w.start == INT64_MIN ? 0 : w.start)
                      .arg(w.end == INT64_MAX ? QString() : QString::number(w.end));
        a << QStringLiteral("--coords") << QStringLiteral("bed") << QStringLiteral("-l") << at;
    }
    if (ggRole(f.feat.format) == GgRole::Genome) a << QStringLiteral("-g");
    a << f.path;
    return a;
}

// "Open in Genome Goggles" for file `f` (at `locus`), when gg is there
// and reads the file; nullptr otherwise.
QAction* MainWindow::addGgAction(QMenu& menu, const OpenFile* f, const QString& locus) {
    if (!f || f->jsonTree || ggRole(f->feat.format) == GgRole::None || ggProgram().isEmpty()) return nullptr;
    QAction* a = menu.addAction(locus.isEmpty() ? tr("Open in &Genome Goggles")
                                                : tr("Open in &Genome Goggles at %1").arg(locus));
    a->setToolTip(tr("Start gg, the genome browser, with this file") +
                  (locus.isEmpty() ? QString() : tr(" at this row's position")));
    const QStringList args = ggArguments(*f, locus);
    connect(a, &QAction::triggered, this, [this, args] {
        if (!QProcess::startDetached(ggProgram(), args))
            statusBar()->showMessage(tr("Could not start %1").arg(ggProgram()), 5000);
    });
    return a;
}

// Sequence and quality columns of alignment, FASTA / FASTQ and variant
// files get coloured bases / quality backgrounds (SequenceDelegate).
void MainWindow::applySequenceDelegates(ArrowTableModel* m, QTableView* v, int fileId) {
    const OpenFile* f = fileById(fileId);
    if (!f) return;
    // A multiple alignment: its aligned sequences coloured by the tab's
    // alphabet, the annotation rows (no length) plain, a ruler of
    // positions in the header.
    if (const std::string& alphabet = m->tabTraits().alphabet; !alphabet.empty()) {
        int lengthCol = -1, seqCol = -1;
        for (int c = 0; c < m->columnCount(); ++c) {
            const QString name = m->columnName(c);
            if (name == QLatin1String("length")) lengthCol = c;
            if (name == QLatin1String("sequence") || name == QLatin1String("text")) seqCol = c;
        }
        if (seqCol < 0) return;
        auto* sd = new SequenceDelegate(alphabet == "protein" ? SequenceDelegate::Kind::Residues
                                                              : SequenceDelegate::Kind::Bases, v);
        sd->setAlignment(lengthCol);
        v->setItemDelegateForColumn(seqCol, sd);
        m->setFullTextColumn(seqCol);
        if (auto* th = dynamic_cast<TypedHeaderView*>(v->horizontalHeader()))
            th->setRuler(seqCol, SequenceDelegate::charAdvance(v), SequenceDelegate::inset(v));
        return;
    }
    const std::string& fmt = f->feat.format;
    const bool reads = fmt == "BAM / CRAM alignments" || fmt == "SAM alignments (text)" ||
                       fmt == "FASTA" || fmt == "FASTQ";
    const bool variants = fmt == "VCF" || fmt == "BCF";
    if (!reads && !variants) return;
    for (int c = 0; c < m->columnCount(); ++c) {
        const QString name = m->columnName(c), type = m->columnType(c);
        if (type != QLatin1String("string") && type != QLatin1String("large_string")) continue;
        const bool seq = reads ? (name == QLatin1String("SEQ") || name == QLatin1String("seq") ||
                                  name == QLatin1String("sequence"))
                               : (name == QLatin1String("REF") || name == QLatin1String("ALT"));
        const bool qual = reads && fmt != "FASTA" &&
                          (name == QLatin1String("QUAL") || name == QLatin1String("qual"));
        if (seq || qual) {
            v->setItemDelegateForColumn(c, new SequenceDelegate(seq ? SequenceDelegate::Kind::Bases
                                                                    : SequenceDelegate::Kind::Quality, v));
            m->setFullTextColumn(c);
        }
    }
}

// Close every tab of file `id`.
void MainWindow::closeFile(int id) {
    for (int i = tabs_->count() - 1; i >= 0; --i)
        if (fileOfTab(i) == id) closeTab(i);
}

int MainWindow::tabsOfFile(int id) const {
    int n = 0;
    for (int i = 0; i < tabs_->count(); ++i) n += fileOfTab(i) == id;
    return n;
}

int MainWindow::filesWithTabs() const {
    QSet<int> ids;
    for (int i = 0; i < tabs_->count(); ++i)
        if (int id = fileOfTab(i)) ids.insert(id);
    return ids.size();
}

// File `id`'s colour: one of eight hues, lighter on a dark palette.
QColor MainWindow::fileColor(int id) const {
    static const int kHues[] = {210, 30, 130, 280, 0, 175, 55, 330};
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    return QColor::fromHsl(kHues[(id - 1 + 8) % 8], 160, dark ? 160 : 105);
}

// The tab texts: a tab's own label, and with two files or more open the
// first tab of a file of several tabs also names the file
// ("adata.h5ad ▸ summary"). Each tab's tooltip is its file's path.
void MainWindow::relabelTabs() {
    const bool several = filesWithTabs() >= 2;
    int prev = -1;
    for (int i = 0; i < tabs_->count(); ++i) {
        const int id = fileOfTab(i);
        const QString label = tabs_->label(i);
        const OpenFile* f = id ? fileById(id) : nullptr;
        QString text = label;
        if (f && several && id != prev && tabsOfFile(id) > 1)
            text = QFileInfo(f->path).fileName() + QStringLiteral(" \u25B8 ") + label;
        if (tabs_->tabText(i) != text) tabs_->setTabText(i, text);
        if (f) tabs_->setTabToolTip(i, label == QFileInfo(f->path).fileName()
                                           ? f->path : f->path + QLatin1Char('\n') + label);
        prev = id;
    }
    tabs_->tabBar()->update();
    syncFileControls();
}

// Right-click on the tab bar: close the tab, its file or the other files;
// copy the file's path.
void MainWindow::tabMenu(const QPoint& pos) {
    const int i = tabs_->tabBar()->tabAt(pos);
    if (i < 0) return;
    QWidget* w = tabs_->widget(i);
    const int id = fileOfTab(i);
    const OpenFile* f = id ? fileById(id) : nullptr;
    QMenu menu(this);
    connect(menu.addAction(tr("Close Tab")), &QAction::triggered, this,
            [this, w] { closeTab(tabs_->indexOf(w)); });
    if (f) {
        const int n = tabsOfFile(id);
        QAction* cf = menu.addAction(n > 1 ? tr("Close File (%1 tabs)").arg(n) : tr("Close File"));
        connect(cf, &QAction::triggered, this, [this, id] { closeFile(id); });
        QAction* co = menu.addAction(tr("Close Other Files"));
        co->setEnabled(filesWithTabs() > 1);
        connect(co, &QAction::triggered, this, [this, id] {
            QList<int> others;
            for (const auto& o : files_) if (o.id != id) others << o.id;
            for (int o : others) closeFile(o);
        });
        menu.addSeparator();
        const QString path = f->path;
        connect(menu.addAction(tr("Copy Path")), &QAction::triggered, this,
                [path] { QGuiApplication::clipboard()->setText(path); });
        addGgAction(menu, f, {});
    }
    menu.addSeparator();
    menu.addAction(reopenClosedAct_);
    menu.exec(tabs_->tabBar()->mapToGlobal(pos));
}

// The Open dialog's types, from libvvcore's format table: every
// supported pattern, then one entry per family (the underlying format:
// Parquet / Arrow / ORC, HDF5, …) in alphabetical order, then all files.
QStringList MainWindow::openNameFilters() {
    QStringList families;
    QHash<QString, QStringList> globs;
    for (const FormatInfo& f : format_table()) {
        const QString fam = QString::fromUtf8(f.family);
        if (!globs.contains(fam)) families << fam;
        for (const std::string& g : format_globs(f)) globs[fam] << QString::fromStdString(g);
    }
    std::sort(families.begin(), families.end(), [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    QStringList all, out;
    for (const QString& fam : families) all << globs[fam];
    out << tr("All supported files (%1)").arg(all.join(QLatin1Char(' ')));
    for (const QString& fam : families)
        out << QStringLiteral("%1 (%2)").arg(fam, globs[fam].join(QLatin1Char(' ')));
    out << tr("All files (*)");
    return out;
}

void MainWindow::openFilesDialog() {
    const QStringList filters = openNameFilters();
    QString chosen = filters.contains(openFilter_) ? openFilter_ : filters.first();
    QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Open data file(s)"), lastDir_, filters.join(QStringLiteral(";;")), &chosen,
        QFileDialog::HideNameFilterDetails);
    if (!files.isEmpty() && chosen != openFilter_) {
        openFilter_ = chosen;
        saveSetting(QStringLiteral("ui/openFilter"), chosen);
    }
    openPaths(files);
}

// A directory opens as one dataset (libvvcore concatenates its part files
// and turns Hive key=value/ path components into columns).
// File ▸ Open URL: a URL this build reads (https, s3, …), prefilled from
// the clipboard when it holds one.
void MainWindow::openUrlDialog() {
    QString guess = QGuiApplication::clipboard()->text().trimmed();
    if (guess.contains(QLatin1Char('\n')) || !is_remote_url(guess.toStdString())) guess.clear();
    bool ok = false;
    const QString url = QInputDialog::getText(
        this, tr("Open URL"),
        tr("URL of a file (this build reads %1):").arg(QString::fromStdString(remote_schemes())),
        QLineEdit::Normal, guess, &ok).trimmed();
    if (!ok || url.isEmpty()) return;
    if (!remote_supported(url.toStdString())) {
        QMessageBox::warning(this, tr("Open URL"),
                             tr("This build cannot open %1 URLs; it reads %2.")
                                 .arg(QUrl(url).scheme().isEmpty() ? url : QUrl(url).scheme() + QStringLiteral("://"),
                                      QString::fromStdString(remote_schemes())));
        return;
    }
    openPaths({url});
}

void MainWindow::openDirectoryDialog() {
    QString dir = QFileDialog::getExistingDirectory(
        this, tr("Open directory as dataset"), lastDir_);
    if (!dir.isEmpty()) openPaths(QStringList{dir});
}

void MainWindow::addRecent(const QString& path) {
    const QString abs = path.contains(QLatin1String("://")) ? path
                                                            : QFileInfo(path).absoluteFilePath();
    recent_.removeAll(abs);
    recent_.prepend(abs);
    while (recent_.size() > 10) recent_.removeLast();
    saveSetting(QStringLiteral("recentFiles"), recent_);
    rebuildRecentMenu();
}

void MainWindow::rebuildRecentMenu() {
    if (!recentMenu_) return;
    recentMenu_->clear();
    const QStringList recent = recent_;
    if (recent.isEmpty()) {
        recentMenu_->addAction(tr("(none)"))->setEnabled(false);
        return;
    }
    for (const QString& p : recent)
        connect(recentMenu_->addAction(p), &QAction::triggered, this,
                [this, p]{ openPaths({p}); });
    recentMenu_->addSeparator();
    connect(recentMenu_->addAction(tr("Clear Recent")), &QAction::triggered, this, [this]{
        recent_.clear();
        saveSetting(QStringLiteral("recentFiles"), {});
        rebuildRecentMenu();
    });
}

// Open `path` with its format options, canonicalising the region first.
// Errors are collected, not thrown.
LoadResult MainWindow::loadFile(const QString& path, const FileOptions& opts) {
    Config base = opts.config();
    std::string err = apply_region_modifiers(base);
    if (!err.empty()) {
        LoadResult r; r.errors << QString::fromStdString(err); return r;
    }
    return loadSources(base, {path}, opts.expand);
}

FileOptions MainWindow::withQuery(FileOptions o, const QString& region, bool ncbi, int slop,
                                  bool pileup, const QString& tags, bool gtStats, bool contigs,
                                  const QString& samples, const QString& matrix) {
    o.region  = region.trimmed().toStdString();
    o.ncbi    = ncbi;
    o.slop    = slop;
    o.pileup  = pileup;
    o.tags    = tags.trimmed().toStdString();
    o.gtStats = gtStats;
    o.contigs = contigs;
    if (!samples.isEmpty()) o.samples = samples.toStdString();
    if (!matrix.isEmpty())  o.matrix  = matrix.toStdString();
    return o;
}

// A column in a view state: its name, or "N-N", its position in the source,
// for one that repeats an earlier column's name.
static QString stateName(const ArrowTableModel* m, int c) {
    const QString name = m->columnName(c);
    const int sc = m->sourceColumn(c);
    if (m->schema()->GetAllFieldIndices(name.toStdString()).size() < 2 ||
        sort_field_index(*m->schema(), name.toStdString()) == sc)
        return name;
    return QStringLiteral("%1-%1").arg(sc + 1);
}

// The view state of tab `i`. One that is not shown or not read yet has the
// state it waits to be given, with what was typed in its Filter box since.
TabViewState MainWindow::captureViewState(int i) const {
    const Tab* t = tabAt(i);
    TabViewState s;
    s.label = tabs_->label(i);
    if (t && t->plot) { s.plot = t->plot->state(); return s; }
    if (t && t->state) s = *t->state;
    if (t && t->waiting && !t->waiting->filter.isEmpty()) s.filter = t->waiting->filter;
    if (t && t->state) return s;
    ArrowTableModel* m = t ? t->model : nullptr;
    QTableView* v = t ? t->view : nullptr;
    if (!m || !v || !m->isReady()) return s;
    s.slice = m->tabTraits().slice;
    s.filter = m->filterText();
    for (const auto& k : m->sortKeys())
        s.sort.append({stateName(m, k.col), k.order == Qt::DescendingOrder});
    auto* h = v->horizontalHeader();
    bool reordered = false;
    QStringList order;
    for (int vis = 0; vis < m->columnCount(); ++vis) {
        const int c = h->logicalIndex(vis);
        if (c != vis) reordered = true;
        order << stateName(m, c);
        if (v->isColumnHidden(c)) s.hidden << stateName(m, c);
    }
    if (reordered) s.order = order;
    s.frozen = frozenColumns(v);
    const QModelIndex cur = v->currentIndex();
    if (cur.isValid()) {
        s.curColumn = stateName(m, cur.column());
        s.curRow = cur.row();
    } else if (t->cursor) {               // its rows are being filtered or sorted
        s.curColumn = stateName(m, t->cursor->second);
        s.curRow = t->cursor->first;
    } else if (t->keepCol) {
        s.curColumn = stateName(m, *t->keepCol);
        s.curRow = 0;
    }
    return s;
}

// Give tab (m, v) a view state: columns hidden and ordered at once, the
// filter and sort as one recompute, the cursor once its rows are there.
// A model still reading its schema gets it when ready (buildTab).
void MainWindow::applyViewState(ArrowTableModel* m, QTableView* v, TabViewState st) {
    if (!m || !v || st.isDefault()) return;
    Tab* t = tabOf(m);
    if (!t) return;
    if (!m->isReady()) { t->state = std::move(st); return; }
    if (st.slice != m->tabTraits().slice) changeSlice(m, 0, /*absolute=*/true, st.slice);   // before the filter
    QHash<QString, int> byName;
    for (int c = 0; c < m->columnCount(); ++c) byName.insert(stateName(m, c), c);
    for (int c = m->columnCount() - 1; c >= 0; --c) byName.insert(m->columnName(c), c);   // the first wins
    auto colOf = [&byName](const QString& name) { return byName.value(name, -1); };
    auto* h = v->horizontalHeader();
    for (int i = 0; i < st.order.size(); ++i)
        if (int c = colOf(st.order[i]); c >= 0 && i < m->columnCount()) h->moveSection(h->visualIndex(c), i);
    for (const QString& name : st.hidden)
        if (int c = colOf(name); c >= 0) v->setColumnHidden(c, true);
    if (st.frozen > 0) setFrozenColumns(v, st.frozen);
    bool recompute = false;
    // A filter or sort reads every row: on a large file it is not
    // re-applied unasked (at start, on Reload or Reopen Closed Tab).
    if ((!st.filter.isEmpty() || !st.sort.isEmpty()) &&
        m->fullPassCost(t->path, passRows_, passBytes_).over) {
        statusBar()->showMessage(
            tr("%1: the filter and sort were not applied again; on this file they read every row")
                .arg(QString::fromStdString(m->tabLabel())), 8000);
        if (m == activeModel() && filterEdit_->text() == st.filter) filterEdit_->clear();
        st.filter.clear();
        st.sort.clear();
    }
    // A filter typed while the tab was loading is newer than the state's.
    if (!st.filter.isEmpty() && !m->hasFilter()) {
        FilterExpr fx;
        std::string err;
        if (parse_filter_expr(st.filter.toStdString(), *m->schema(), &fx, &err)) {
            m->setFilterAsync(fx, st.filter);
            recompute = true;
            if (m == activeModel() && filterEdit_->text().isEmpty()) filterEdit_->setText(st.filter);
        }
    }
    std::vector<ArrowTableModel::SortKey> keys;
    for (const auto& [name, desc] : st.sort)
        if (int c = colOf(name); c >= 0) keys.push_back({c, desc ? Qt::DescendingOrder : Qt::AscendingOrder});
    if (!keys.empty()) { setSortKeys(m, v, std::move(keys), /*ask=*/false); recompute = true; }
    if (const int c = colOf(st.curColumn); c >= 0) {
        t->cursor = {st.curRow, c};
        if (!recompute) placePendingCursor(t);
    }
    if (m == activeModel()) refreshColumnsMenu();
}

// The cursor a view state asked for, once the tab's rows are there.
void MainWindow::placePendingCursor(Tab* t) {
    ArrowTableModel* m = t->model;
    TableView* v = t->view;
    if (!t->cursor || m->isComputing() || m->rowCount() == 0) return;
    const auto [row, col] = *std::exchange(t->cursor, std::nullopt);
    t->keepCol.reset();
    const QModelIndex idx = m->index((int)std::clamp<qint64>(row, 0, m->rowCount() - 1), col);
    v->selectionModel()->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect);
    v->scrollTo(idx, QAbstractItemView::PositionAtCenter);
}

// View ▸ Reload (F5): re-read the active tab's file with its options;
// each tab keeps its filter, sort, columns and cursor.
bool MainWindow::reloadFile(int id) {
    const OpenFile* f = fileById(id);
    if (!f) return false;
    if (f->jsonTree) return reloadJsonTree(id);
    QHash<QString, TabViewState> states;
    for (int i = 0; i < tabs_->count(); ++i)
        if (fileOfTab(i) == id) states.insert(tabs_->label(i), captureViewState(i));
    const FileOptions opts = f->opts;
    const bool ok = reopenFile(id, opts, states);
    if (ok) {
        stampFile(id);
        changedFiles_.remove(id);
        syncFileControls();
        statusBar()->showMessage(tr("Reloaded %1").arg(QFileInfo(fileById(id)->path).fileName()), 3000);
    }
    return ok;
}

MainWindow::FileStamp MainWindow::statFile(const QString& path) {
    const QFileInfo fi(path);
    FileStamp s;
    if (fi.exists()) { s.size = fi.isDir() ? 0 : fi.size(); s.mtime = fi.lastModified(); }
    return s;
}

void MainWindow::stampFile(int id) {
    const OpenFile* f = fileById(id);
    if (!f || is_remote_url(f->path.toStdString())) return;
    stamps_[id] = statFile(f->path);
    if (!watcher_) {
        watcher_ = new QFileSystemWatcher(this);
        watchTimer_ = new QTimer(this);
        watchTimer_->setSingleShot(true);
        watchTimer_->setInterval(500);   // a writer appends in bursts
        connect(watchTimer_, &QTimer::timeout, this, [this] { checkChangedFiles(); });
        auto kick = [this] { watchTimer_->start(); };
        connect(watcher_, &QFileSystemWatcher::fileChanged, this, kick);
        connect(watcher_, &QFileSystemWatcher::directoryChanged, this, kick);
    }
    if (!watcher_->files().contains(f->path) && !watcher_->directories().contains(f->path))
        watcher_->addPath(f->path);
}

// Compare every watched file with its stamp; a changed one gets the bar,
// or (files/reloadChanged) is read again.
void MainWindow::checkChangedFiles() {
    bool any = false;
    QList<int> reload;
    for (const OpenFile& f : files_) {
        auto it = stamps_.find(f.id);
        if (it == stamps_.end()) continue;
        const FileStamp now = statFile(f.path);
        // A file replaced by rename (editors, atomic writers) drops off the watcher.
        if (now.size >= 0 && watcher_ && !watcher_->files().contains(f.path) &&
            !watcher_->directories().contains(f.path))
            watcher_->addPath(f.path);
        if (now.size == it->size && now.mtime == it->mtime) continue;
        // Read again once per state of the file: a read that failed (a
        // file half written) is tried when the file changes once more.
        const auto tried = reloadTried_.constFind(f.id);
        if (reloadChanged_ && now.size >= 0 &&
            (tried == reloadTried_.cend() || tried->size != now.size || tried->mtime != now.mtime)) {
            reload << f.id;
            continue;
        }
        if (!changedFiles_.contains(f.id)) { changedFiles_.insert(f.id); any = true; }
    }
    if (any) syncFileControls();
    if (!reload.isEmpty()) whenNoPopup([this, reload] { reloadChangedFiles(reload); });
}

// Run `fn`, which replaces tabs, from the event loop once no menu or
// dialog is open: they hold the tab they were opened on.
void MainWindow::whenNoPopup(std::function<void()> fn, int ms) {
    QTimer::singleShot(ms, this, [this, fn = std::move(fn)]() mutable {
        if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) whenNoPopup(std::move(fn), 200);
        else fn();
    });
}

// Reload each of `ids` that still differs from its stamp. One that cannot
// be read gets the bar.
void MainWindow::reloadChangedFiles(const QList<int>& ids) {
    bool bar = false;
    for (int id : ids) {
        const OpenFile* f = fileById(id);
        const auto it = stamps_.constFind(id);
        if (!f || it == stamps_.cend()) continue;
        const FileStamp now = statFile(f->path);
        if (now.size == it->size && now.mtime == it->mtime) continue;   // reloaded meanwhile
        reloadTried_[id] = now;
        if (reloadFile(id)) reloadTried_.remove(id);
        else if (!changedFiles_.contains(id)) { changedFiles_.insert(id); bar = true; }
    }
    if (bar) syncFileControls();
}

// Ignore: no bar until the file changes again.
void MainWindow::ignoreChange(int id) {
    if (const OpenFile* f = fileById(id)) stamps_[id] = statFile(f->path);
    changedFiles_.remove(id);
    syncFileControls();
}

// ── Session: the open files, their options and each tab's view ─────────
// Saved when the window closes; restored when vvg starts with no files
// (View ▸ Restore Session at Start).
QJsonObject MainWindow::sessionJson() const {
    QJsonArray files;
    QHash<int, int> index;   // file id -> position in `files`
    QHash<int, QJsonArray> tabsOf;
    for (int i = 0; i < tabs_->count(); ++i) {
        const int id = fileOfTab(i);
        const OpenFile* f = id ? fileById(id) : nullptr;
        if (!f) continue;
        if (!index.contains(id)) {
            index.insert(id, files.size());
            files.append(QJsonObject{{QStringLiteral("path"), f->path},
                                     {QStringLiteral("json"), f->jsonTree},
                                     {QStringLiteral("options"), f->opts.toJson()}});
        }
        const TabViewState st = captureViewState(i);
        if (!st.isDefault()) tabsOf[id].append(st.toJson());
    }
    for (auto it = tabsOf.cbegin(); it != tabsOf.cend(); ++it) {
        QJsonObject f = files[index.value(it.key())].toObject();
        f[QStringLiteral("tabs")] = it.value();
        files[index.value(it.key())] = f;
    }
    QJsonObject out{{QStringLiteral("files"), files}};
    if (const OpenFile* f = activeFile()) {
        out[QStringLiteral("currentFile")] = index.value(f->id, 0);
        out[QStringLiteral("currentTab")] = tabs_->label(tabs_->currentIndex());
    }
    return out;
}

void MainWindow::saveSession() {
    saveSetting(QStringLiteral("session"),
                QString::fromUtf8(QJsonDocument(sessionJson()).toJson(QJsonDocument::Compact)));
}

// Reopen the saved session; files no longer there are named in the
// status bar. Returns the number of files opened.
int MainWindow::restoreSession() {
    const QJsonObject o = QJsonDocument::fromJson(
        QSettings(QStringLiteral("vv"), QStringLiteral("vvg")).value(QStringLiteral("session")).toString().toUtf8()).object();
    const QJsonArray files = o.value(QStringLiteral("files")).toArray();
    QStringList missing;
    QList<int> ids;   // per saved file, its id now (0: not reopened)
    int opened = 0;
    for (const QJsonValue& fv : files) {
        const QJsonObject f = fv.toObject();
        const QString path = f.value(QStringLiteral("path")).toString();
        if (!is_remote_url(path.toStdString()) && !QFileInfo::exists(path)) {
            missing << path;
            ids << 0;
            continue;
        }
        QHash<QString, TabViewState> states;
        for (const QJsonValue& tv : f.value(QStringLiteral("tabs")).toArray()) {
            const TabViewState st = TabViewState::fromJson(tv.toObject());
            states.insert(st.label, st);
        }
        const int before = nextFileId_;
        const FileOptions keep = newFileOptions_;
        newFileOptions_ = FileOptions::fromJson(f.value(QStringLiteral("options")).toObject());
        openPaths({path}, /*quiet=*/true);
        newFileOptions_ = keep;
        const int id = nextFileId_ > before && fileById(nextFileId_ - 1) ? nextFileId_ - 1 : 0;
        ids << id;
        if (!id) continue;
        ++opened;
        giveStates(id, states);
    }
    // The tab shown last.
    const int cf = o.value(QStringLiteral("currentFile")).toInt(-1);
    const QString ct = o.value(QStringLiteral("currentTab")).toString();
    if (cf >= 0 && cf < ids.size() && ids[cf])
        for (int i = 0; i < tabs_->count(); ++i)
            if (fileOfTab(i) == ids[cf] && tabs_->label(i) == ct) {
                tabs_->setCurrentIndex(i);
                break;
            }
    if (!missing.isEmpty())
        statusBar()->showMessage(tr("Not found, not reopened: %1").arg(missing.join(QStringLiteral(", "))), 15000);
    return opened;
}

// Give file `id`'s tabs the view states of their labels: a built tab at
// once, a tab not shown yet when it is built.
void MainWindow::giveStates(int id, const QHash<QString, TabViewState>& states) {
    for (int i = 0; i < tabs_->count(); ++i) {
        Tab* t = tabAt(i);
        if (t->fileId != id) continue;
        if (auto st = states.find(tabs_->label(i)); st != states.end()) giveState(t, *st);
    }
    QStringList plots;
    for (auto st = states.cbegin(); st != states.cend(); ++st)
        if (!st->plot.isEmpty()) plots << st.key();
    plots.sort();
    for (const QString& p : plots) addPlotTab(id, states[p].plot);
}

// Give tab `t` a view state: now, or once it is shown and read.
void MainWindow::giveState(Tab* t, const TabViewState& st) {
    if (t->source) t->state = st;
    else if (t->model) applyViewState(t->model, t->view, st);
}

void MainWindow::rememberClosedTab(int i) {
    const int id = fileOfTab(i);
    const OpenFile* f = id ? fileById(id) : nullptr;
    if (!f) return;
    int offset = 0;
    for (int j = 0; j < i; ++j) offset += fileOfTab(j) == id;
    closedTabs_.append(ClosedTab{f->path, f->opts, f->jsonTree, captureViewState(i), offset});
    while (closedTabs_.size() > 20) closedTabs_.removeFirst();
    if (reopenClosedAct_) reopenClosedAct_->setEnabled(true);
}

// Open the last closed tab again: its file's tab of that label only, next
// to the file's other tabs when the file is still open, with its view.
bool MainWindow::reopenClosedTab() {
    if (closedTabs_.isEmpty()) return false;
    const ClosedTab c = closedTabs_.takeLast();
    if (reopenClosedAct_) reopenClosedAct_->setEnabled(!closedTabs_.isEmpty());
    if (c.jsonTree) { openPaths({c.path}); return true; }
    if (!c.state.plot.isEmpty()) {
        const auto open = [&] {
            for (const OpenFile& f : files_) if (f.path == c.path && f.opts == c.opts) return f.id;
            return 0;
        };
        if (!open()) {
            const FileOptions keep = newFileOptions_;
            newFileOptions_ = c.opts;
            openPaths({c.path});
            newFileOptions_ = keep;
        }
        const int id = open(), at = id ? addPlotTab(id, c.state.plot) : -1;
        if (at >= 0) tabs_->setCurrentIndex(at);
        return at >= 0;
    }
    LoadResult r = loadFile(c.path, c.opts);
    int k = -1;
    for (size_t i = 0; i < r.sources.size() && k < 0; ++i)
        if (QString::fromStdString(r.sources[i]->tab_label()) == c.state.label) k = (int)i;
    if (k < 0) {   // the file no longer has that tab: open it whole
        const FileOptions keep = newFileOptions_;
        newFileOptions_ = c.opts;
        openPaths({c.path});
        newFileOptions_ = keep;
        return !r.sources.empty();
    }
    // The other tabs' sources go on their owner thread, as a closed
    // placeholder's do.
    for (size_t i = 0; i < r.sources.size(); ++i) {
        if ((int)i == k) continue;
        std::shared_ptr<TabularSource> dead = std::move(r.sources[i]);
        r.owners[i]->post([dead]() mutable { dead.reset(); });
    }
    int id = 0;
    for (const OpenFile& f : files_)
        if (f.path == c.path && f.opts == c.opts && !f.jsonTree) { id = f.id; break; }
    int at = tabs_->count();
    if (id) {
        // Back at its place among the file's tabs (after the last when
        // fewer are open now).
        int seen = 0;
        for (int i = 0; i < tabs_->count(); ++i) {
            if (fileOfTab(i) != id) continue;
            if (seen++ == c.offset) { at = i; break; }
            at = i + 1;
        }
    } else {
        OpenFile f{nextFileId_++, c.path, c.opts, false};
        f.opts.index = knownIndex(c.path).toStdString();
        f.feat = file_features(c.path.toStdString(), f.opts.index);
        autoReference(f);
        files_.push_back(f);
        id = f.id;
        stampFile(id);
    }
    addSourceTab(std::move(r.sources[(size_t)k]), r.origins[(size_t)k], r.primary[(size_t)k],
                 r.expands[(size_t)k], r.owners[(size_t)k], id, /*now=*/false, at);
    giveState(tabAt(at), c.state);     // the only tab is shown, and built, at once
    tabs_->setCurrentIndex(at);
    relabelTabs();
    updateTitle();
    return true;
}

// `states`: view states to give the new tabs, by label (Reload).
bool MainWindow::reopenFile(int id, const FileOptions& opts,
                            const QHash<QString, TabViewState>& states) {
    OpenFile* f = fileById(id);
    if (!f || f->jsonTree) return false;
    (void)take_region_note(f->path.toStdString());
    LoadResult r = loadFile(f->path, opts);
    const QString note = QString::fromStdString(take_region_note(f->path.toStdString()));
    if (r.sources.empty()) {
        const QString why = r.errors.isEmpty() ? tr("no data for this query")
                                               : r.errors.join(QStringLiteral("; "));
        if (headless_) std::fprintf(stderr, "vvg region: %s\n", why.toStdString().c_str());
        statusBar()->showMessage(tr("Not applied: %1").arg(why), 15000);
        syncFileControls();           // back to the options the tabs show
        if (contextBar_) contextBar_->showError(why, opts);
        return false;
    }
    f->opts = opts;
    f->regionNote = note;
    QWidget* cur = tabs_->currentWidget();
    const bool curInFile = fileOfTab(tabs_->currentIndex()) == id;
    const QString curLabel = curInFile ? tabs_->label(tabs_->currentIndex()) : QString();
    // The current tab's place among its file's tabs: the tab shown again
    // when no new tab has its label ("X (preview)" becomes "X (long)").
    int curOffset = 0;
    // Text typed in the Filter box and not applied yet stays there.
    const ArrowTableModel* am = curInFile ? activeModel() : nullptr;
    const QString draft = am && filterEdit_->text() != activeFilterText(am) ? filterEdit_->text() : QString();
    for (int i = 0; curInFile && i < tabs_->currentIndex(); ++i)
        curOffset += fileOfTab(i) == id;
    int at = -1, target = -1;
    QList<QJsonObject> plots;      // open again beside the new tabs
    for (int i = 0; i < tabs_->count(); ++i)
        if (const Tab* t = tabAt(i); t->fileId == id && t->plot) plots << t->plot->state();
    {
        QSignalBlocker quiet(tabs_);   // don't build each next tab as the current one closes
        for (int i = tabs_->count() - 1; i >= 0; --i)
            if (fileOfTab(i) == id) { closeTab(i, /*keepFile=*/true); at = i; }
        if (at < 0) at = tabs_->count();
        for (size_t i = 0; i < r.sources.size(); ++i) {
            const int idx = at + (int)i;
            addSourceTab(std::move(r.sources[i]), r.origins[i], r.primary[i], r.expands[i],
                         r.owners[i], id, /*now=*/false, idx);
            if (auto st = states.find(tabs_->label(idx)); st != states.end())
                tabAt(idx)->state = *st;
        }
        for (const QJsonObject& p : plots) addPlotTab(id, p);
        for (int i = 0; curInFile && target < 0 && i < tabs_->count(); ++i)
            if (fileOfTab(i) == id && tabs_->label(i) == curLabel) target = i;
        if (curInFile && target < 0) target = at + std::min(curOffset, (int)r.sources.size() - 1);
        if (!curInFile) target = tabs_->indexOf(cur);
        tabs_->setCurrentIndex(target);
    }
    relabelTabs();
    if (curInFile) {
        onCurrentTab(target);
        if (!draft.isEmpty()) filterEdit_->setText(draft);
    } else {                              // the tab on screen is as it was
        updateTitle();
        syncFileControls();
    }
    return true;
}

MainWindow::OpenFile* MainWindow::fileById(int id) {
    for (auto& f : files_) if (f.id == id) return &f;
    return nullptr;
}

const MainWindow::OpenFile* MainWindow::fileById(int id) const {
    for (const auto& f : files_) if (f.id == id) return &f;
    return nullptr;
}

// Where vvg keeps an index it built for a file in a directory it cannot
// write: its cache, under a name from the file's absolute path.
QString MainWindow::cachedIndexPath(const QString& path) {
    const QString abs = QFileInfo(path).absoluteFilePath();
    const QString key = QString::fromLatin1(
        QCryptographicHash::hash(abs.toUtf8(), QCryptographicHash::Sha1).toHex().left(16));
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/index/") +
           key + QLatin1Char('-') + QFileInfo(path).fileName() +
           QString::fromStdString(index_suffix(path.toStdString()));
}

// The index vvg built for `path` in its cache, if there is one no older
// than the file; "" otherwise (an index beside the file needs no name).
QString MainWindow::knownIndex(const QString& path) {
    if (path.contains(QLatin1String("://")) || index_suffix(path.toStdString()).empty()) return {};
    const QFileInfo idx(cachedIndexPath(path));
    return idx.isFile() && idx.lastModified() >= QFileInfo(path).lastModified() ? idx.filePath()
                                                                                 : QString();
}

// Build the index a region query on file `id` needs, on a worker thread:
// beside the file, or in vvg's cache when its directory is read-only.
// The file's tabs stay as they are; the Region box works when it is done.
void MainWindow::buildIndex(int id) {
    const OpenFile* f = fileById(id);
    if (!f || indexBuilds_.contains(id)) return;
    const QString path = f->path;
    const QString name = QFileInfo(path).fileName();
    const bool beside = QFileInfo(QFileInfo(path).absolutePath()).isWritable();
    const QString out = beside ? path + QString::fromStdString(index_suffix(path.toStdString()))
                               : cachedIndexPath(path);
    if (!beside) QDir().mkpath(QFileInfo(out).absolutePath());
    auto* watcher = new QFutureWatcher<QString>(this);
    indexBuilds_[id] = watcher;
    auto* clock = new QTimer(watcher);
    auto started = std::make_shared<QElapsedTimer>();
    started->start();
    auto elapsed = [started] {
        const qint64 s = started->elapsed() / 1000;
        return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
    };
    connect(clock, &QTimer::timeout, this, [this, name, elapsed] {
        statusBar()->showMessage(tr("Building the index of %1 (it reads the whole file)… %2")
                                     .arg(name, elapsed()));
    });
    clock->start(1000);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, id, watcher, out, beside, name, elapsed] {
        const QString err = watcher->result();
        indexBuilds_.remove(id);
        watcher->deleteLater();
        if (OpenFile* g = fileById(id); g && err.isEmpty()) {
            if (!beside) g->opts.index = out.toStdString();
            g->feat = file_features(g->path.toStdString(), g->opts.index);
            statusBar()->showMessage(tr("Index of %1 built in %2: %3").arg(name, elapsed(), out), 10000);
        } else if (!err.isEmpty()) {
            statusBar()->showMessage(tr("No index: %1").arg(err), 15000);
        }
        syncFileControls();
    });
    const std::string p = path.toStdString(), o = out.toStdString();
    const int threads = std::clamp(QThread::idealThreadCount() / 2, 2, 8);   // vv's default
    watcher->setFuture(QtConcurrent::run([p, o, threads] {
        return QString::fromStdString(build_index(p, o, threads));
    }));
    statusBar()->showMessage(tr("Building the index of %1 (it reads the whole file)…").arg(name));
    syncFileControls();
}

// ── A CRAM's reference ──────────────────────────────────────────────
// The FASTAs a CRAM is matched to: those chosen before (references/
// known), then the "reference =" lines of vv's config file.
std::vector<std::string> MainWindow::referenceCandidates() const {
    std::vector<std::string> c;
    for (const QString& r : knownRefs_) c.push_back(r.toStdString());
    for (const std::string& r : config_references())
        if (std::find(c.begin(), c.end(), r) == c.end()) c.push_back(r);
    return c;
}

// On open: a CRAM's recorded reference, and, when that is missing, a
// remembered FASTA whose contig names and lengths match.
void MainWindow::autoReference(OpenFile& f) {
    f.cramRef = cram_reference_status(f.path.toStdString());
    if (!f.cramRef.needed || !f.opts.reference.empty()) return;
    const std::string ref = choose_reference(f.path.toStdString(), referenceCandidates());
    if (ref.empty()) return;
    f.opts.reference = ref;
    statusBar()->showMessage(tr("Reference %1: its contigs match %2")
                                 .arg(QFileInfo(QString::fromStdString(ref)).fileName(), QFileInfo(f.path).fileName()),
                             8000);
}

// Wait for `future` with a busy dialog saying `what` (fai_build3 cannot be
// stopped part-way, so there is no Cancel).
QString MainWindow::waitBusy(QFuture<QString> future, const QString& what) {
    QFutureWatcher<QString> w;
    QEventLoop loop;
    connect(&w, &QFutureWatcher<QString>::finished, &loop, &QEventLoop::quit);
    w.setFuture(future);
    std::unique_ptr<QProgressDialog> busy;
    if (!headless_) {
        busy = std::make_unique<QProgressDialog>(what, QString(), 0, 0, this);
        busy->setWindowModality(Qt::WindowModal);
        busy->setMinimumDuration(300);
    }
    if (!w.isFinished()) loop.exec();
    return future.result();
}

// A FASTA htslib can use as a reference: it needs a .fai beside it. One
// is built beside the FASTA, or, when its directory is read-only, beside
// a link to it in vvg's cache (htslib looks for "<path>.fai"; it does not
// take an index kept elsewhere for a CRAM's reference). "" and `err`
// when that fails.
QString MainWindow::usableReference(const QString& fasta, QString* err) {
    if (QFileInfo::exists(fasta + QStringLiteral(".fai"))) return fasta;
    const QString name = QFileInfo(fasta).fileName();
    QString target = fasta;
    if (!QFileInfo(QFileInfo(fasta).absolutePath()).isWritable()) {
        const QString abs = QFileInfo(fasta).absoluteFilePath();
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
                            QStringLiteral("/ref/") +
                            QString::fromLatin1(QCryptographicHash::hash(abs.toUtf8(), QCryptographicHash::Sha1)
                                                    .toHex().left(16));
        target = dir + QLatin1Char('/') + name;
        if (QFileInfo::exists(target + QStringLiteral(".fai"))) return target;
        QDir().mkpath(dir);
        std::error_code ec;
        std::filesystem::remove(target.toStdString(), ec);
        std::filesystem::create_symlink(abs.toStdString(), target.toStdString(), ec);
        if (ec) {
            *err = tr("%1 has no .fai index and its folder is read-only (%2); index it with samtools faidx")
                       .arg(name, QString::fromStdString(ec.message()));
            return {};
        }
    }
    const std::string t = target.toStdString(), src = fasta.toStdString();
    const bool gz = name.endsWith(QStringLiteral(".gz"), Qt::CaseInsensitive);
    const QString e = waitBusy(QtConcurrent::run([src, t, gz] {
        return QString::fromStdString(build_fasta_index(t, t + ".fai", gz ? t + ".gzi" : std::string()));
    }), tr("Indexing %1 (it reads the whole file)\u2026").arg(name));
    if (!e.isEmpty()) { *err = e; return {}; }
    return target;
}

// Ask for the reference FASTA of `alignment` (or take `preset`), make it
// usable, check its contigs against the file's (a mismatch is asked
// about, `askMismatch` false: used anyway) and remember it. "" when
// nothing was chosen or it cannot be used.
QString MainWindow::pickReference(const QString& alignment, const QString& preset, bool askMismatch) {
    QString fasta = preset;
    if (fasta.isEmpty()) {
        QStringList globs;
        for (const FormatInfo& fi : format_table())
            if (QString::fromUtf8(fi.name) == QLatin1String("FASTA"))
                for (const std::string& g : format_globs(fi)) globs << QString::fromStdString(g);
        fasta = QFileDialog::getOpenFileName(this, tr("Reference FASTA for %1").arg(QFileInfo(alignment).fileName()),
                                             lastDir_, tr("FASTA (%1);;All files (*)").arg(globs.join(QLatin1Char(' '))));
        if (fasta.isEmpty()) return {};
    }
    QString err;
    const QString ref = usableReference(fasta, &err);
    if (ref.isEmpty()) {
        if (headless_) std::fprintf(stderr, "vvg: %s\n", err.toLocal8Bit().constData());
        else QMessageBox::warning(this, tr("Reference"), err);
        return {};
    }
    std::string why;
    if (!reference_matches(alignment.toStdString(), ref.toStdString(), &why) && askMismatch) {
        const auto a = QMessageBox::warning(this, tr("Reference Does Not Match"),
            tr("%1 does not match %2: %3. Decoding with the wrong reference gives wrong bases.")
                .arg(QFileInfo(fasta).fileName(), QFileInfo(alignment).fileName(), QString::fromStdString(why)),
            QMessageBox::Ignore | QMessageBox::Cancel, QMessageBox::Cancel);
        if (a != QMessageBox::Ignore) return {};
    }
    knownRefs_.removeAll(ref);
    knownRefs_.prepend(ref);
    while (knownRefs_.size() > 20) knownRefs_.removeLast();
    saveSetting(QStringLiteral("references/known"), knownRefs_);
    return ref;
}

// Choose… in the strip: the file opens again with the chosen reference.
void MainWindow::chooseReference(int id, const QString& preset) {
    const OpenFile* f = fileById(id);
    if (!f) return;
    const QString ref = pickReference(f->path, preset, preset.isEmpty());
    if (ref.isEmpty()) return;
    FileOptions o = f->opts;
    o.reference = ref.toStdString();
    reopenFile(id, o);
}

QString MainWindow::partialText(const ArrowTableModel* m) {
    return tr("The first %1 rows (%2 in memory); the file goes on")
        .arg(QLocale().toString((qlonglong)m->rowCount()))
        .arg(QLocale().formattedDataSize(m->loadedBytes(), 1, QLocale::DataSizeTraditionalFormat));
}

void MainWindow::loadMoreRows() {
    auto* m = activeModel();
    if (!m || !m->budgetReached()) return;
    m->loadMore();
    syncFileControls();
    refreshStatus();
}

// Show the active tab's format options under the tab bar: the ones its
// file and tab offer, as the file was opened; none for a tab with no file
// to re-open (a JSON tree, a table made from one).
void MainWindow::syncFileControls() {
    if (!contextBar_) return;
    const OpenFile* f = activeFile();
    if (f && filesWithTabs() >= 2)
        contextBar_->setFile(QFileInfo(f->path).fileName(), f->path, fileColor(f->id));
    else
        contextBar_->setFile({}, {}, {});
    contextBar_->setChanged(f && changedFiles_.contains(f->id)
                                ? QFileInfo(f->path).fileName() : QString());
    auto* am = activeModel();
    contextBar_->setPartial(am && am->budgetReached() ? partialText(am) : QString());
    if (loadMoreAct_) loadMoreAct_->setEnabled(am && am->budgetReached());
    if (plotAct_) plotAct_->setEnabled(am && am->tabTraits().embedding && activeTab()->reopen);
    if (!f || f->jsonTree) { contextBar_->clearState(); return; }
    auto* m = activeModel();
    FileFeatures feat = f->feat;
    if (!f->regionNote.isEmpty()) feat.region_hint = f->regionNote.toStdString();
    contextBar_->setState(feat, m ? m->tabTraits() : TabTraits{}, f->opts);
    {
        // A CRAM's reference, and a pileup's (its ref column).
        const bool cram = f->cramRef.cram, pileupRef = f->feat.pileup && f->opts.pileup;
        const QString ref = QString::fromStdString(f->opts.reference);
        contextBar_->setReference(cram || pileupRef, ref,
                                  cram && ref.isEmpty() && f->cramRef.needed ? tr("needed:") : QString());
    }
    contextBar_->setIndexBuild(indexBuilds_.contains(f->id) ? ContextBar::IndexBuild::Building
                               : f->feat.region == FileFeatures::Region::NeedsIndex &&
                                         !index_suffix(f->path.toStdString()).empty() &&
                                         !f->path.contains(QLatin1String("://"))
                                   ? ContextBar::IndexBuild::Offer
                                   : ContextBar::IndexBuild::Hidden);
}

// Find in a JSON tree tab: the next / previous key or value matching the
// query after the selected row, scanned off the UI thread (Cancel stops
// it); the hit is opened and selected.
void MainWindow::doJsonFind(JsonTab* jt, bool forward) {
    if (jt->searching()) return;
    const QString q = findEdit_->text();
    jt->model->setSearch(q);
    jt->view->viewport()->update();
    if (q.isEmpty()) return;
    const QModelIndex cur = jt->view->currentIndex();
    const vvjson::JNode n = jt->model->node(cur.isValid() ? cur : jt->model->index(0, 0));
    const uint64_t from = vvjson::JsonDoc::search_from(n, false);
    const uint64_t before = n.virt ? 0 : n.start();
    const vvjson::JsonDoc* doc = &jt->model->doc();
    const vvjson::JsonSearch pat = jt->model->search();
    if (!jt->finder) {
        jt->finder = new QFutureWatcher<uint64_t>(jt->view);
        connect(jt->finder, &QFutureWatcher<uint64_t>::finished, this,
                [this, jt] { onJsonFindDone(jt); });
    }
    jt->findCancel = false;
    jt->findPos = 0;
    statusBar()->showMessage(tr("Searching…"));
    jt->finder->setFuture(QtConcurrent::run([jt, doc, pat, forward, from, before]() {
        auto tick = [jt](uint64_t pos) { jt->findPos = pos; return !jt->findCancel.load(); };
        return doc->search(pat, forward, from, before, tick, &jt->findWrapped, &jt->findCancelled);
    }));
    syncBusy();
}

void MainWindow::onJsonFindDone(JsonTab* jt) {
    syncBusy();
    const uint64_t hit = jt->finder->result();
    if (jt->findCancelled) { statusBar()->showMessage(tr("find: cancelled"), 2000); return; }
    if (hit == UINT64_MAX) { statusBar()->showMessage(tr("find: no match"), 2000); return; }
    const QModelIndex at = jt->model->indexForChain(jt->model->doc().path_to(hit));
    if (!at.isValid()) { statusBar()->showMessage(tr("find: no match"), 2000); return; }
    for (QModelIndex p = at.parent(); p.isValid(); p = p.parent()) jt->view->expand(p);
    jt->view->setCurrentIndex(at);
    jt->view->scrollTo(at, QAbstractItemView::PositionAtCenter);
    refreshStatus();
    if (jt->findWrapped)
        statusBar()->showMessage(statusBar()->currentMessage() + tr("  |  find wrapped"));
}

// Show row `cur` in the detail dock. Moving the cursor along the same row
// changes nothing, so it returns early; a new row rewrites the values in
// the existing items, and the name column is rewritten (and resized) only
// when the model or its column count changes.
// The detail dock for a JSON tree tab: the selected node's path, type,
// size and value (a string decoded, at most 64 KiB).
void MainWindow::updateJsonDetail(JsonTab* jt, const QModelIndex& cur) {
    detailModel_ = nullptr; detailRow_ = -1;
    if (!cur.isValid()) { detail_->setRowCount(0); return; }
    const vvjson::JNode n = jt->model->node(cur);
    const QString type = jt->model->index(cur.row(), JsonTreeModel::Type, cur.parent()).data().toString();
    QStringList rows = {tr("Path"), jt->model->path(cur), tr("Type"), type};
    if (n.container())
        rows << tr("Children") << QString::number((qlonglong)n.count);
    if (!n.virt)
        rows << tr("Size") << QStringLiteral("%1 B").arg((qulonglong)(n.end - n.off));
    if (!n.container() && n.kind != vvjson::JKind::Error)
        rows << tr("Value") << jt->model->valueText(cur, 64 << 10);
    detail_->setRowCount(rows.size() / 2);
    for (int r = 0; r < rows.size() / 2; ++r)
        for (int c = 0; c < 2; ++c) {
            if (QTableWidgetItem* it = detail_->item(r, c)) it->setText(rows[2 * r + c]);
            else detail_->setItem(r, c, new QTableWidgetItem(rows[2 * r + c]));
        }
    detail_->resizeColumnToContents(0);
}

// Apply them after the files open, in vv's order: region / session options
// (re-open), --tab, --select (hide the rest, in the given order), --filter,
// --sort. Returns a message per option that could not be applied.
QStringList MainWindow::applyViewOptions(const ViewOptions& o) {
    QStringList errs;
    auto settle = [&](ArrowTableModel* m) {
        for (int g = 0; m && (m->isComputing() || !m->isReady()) && g < 2000000; ++g)
            QCoreApplication::processEvents();
    };
    if (o.session()) {
        // As in vv: every file named on the command line takes the flags.
        std::vector<int> ids;
        for (const auto& f : files_) if (!f.jsonTree) ids.push_back(f.id);
        for (int id : ids)
            if (const OpenFile* f = fileById(id)) {
                FileOptions fo = withQuery(f->opts, o.region, o.ncbi, o.slop, o.pileup, o.tags,
                                           o.gtStats, o.contigs, o.samples, o.matrix);
                if (!o.types.isEmpty()) fo.types = o.types.toStdString();
                fo.text = fo.text || o.text;
                if (!o.expand.isEmpty()) {
                    // INFO / attributes are the Expand button's; the rest are annotations.
                    QStringList keys = o.expand.split(QLatin1Char(','), Qt::SkipEmptyParts);
                    fo.expand = keys.removeAll(QString::fromStdString(packed_column_for(f->path.toStdString()))) > 0;
                    fo.annotation = keys.join(QLatin1Char(',')).toStdString();
                    fo.perTranscript = o.perTranscript;
                }
                reopenFile(id, fo);
            }
    }
    if (!o.tab.isEmpty()) {
        int found = -1;
        for (int i = 0; i < tabs_->count() && found < 0; ++i)
            if (tabs_->label(i) == o.tab) found = i;
        bool num = false;
        const int idx = o.tab.toInt(&num);
        if (found < 0 && num && idx >= 0 && idx < tabs_->count()) found = idx;
        if (found >= 0) tabs_->setCurrentIndex(found);
        else errs << tr("--tab: no tab named '%1'").arg(o.tab);
    }
    auto* m = activeModel();
    auto* v = activeView();
    settle(m);                    // the tab's schema is read on its owner thread
    if (m && o.slice >= 0) {
        if (!m->tabTraits().slices) errs << tr("--slice: this tab has no axis to slice");
        else changeSlice(m, 0, /*absolute=*/true, o.slice);
    }
    if (m && v && !o.select.isEmpty()) {
        std::vector<std::string> unknown;
        const auto sel = m->selectColumns(o.select.toStdString(), &unknown);
        for (const auto& u : unknown)
            errs << tr("--select: no column matches '%1'").arg(QString::fromStdString(u));
        std::vector<int> disp;          // selected display columns, in spec order
        for (int fi : sel) {
            const QString name = QString::fromStdString(m->schema()->field(fi)->name());
            for (int c = 0; c < m->displayColumnCount(); ++c)
                if (m->columnName(c) == name) { disp.push_back(c); break; }
        }
        if (!disp.empty()) {
            for (int c = 0; c < m->displayColumnCount(); ++c)
                v->setColumnHidden(c, std::find(disp.begin(), disp.end(), c) == disp.end());
            auto* h = v->horizontalHeader();
            for (int k = 0; k < (int)disp.size(); ++k)
                h->moveSection(h->visualIndex(disp[(size_t)k]), k);
        }
    }
    if (m && !o.filter.isEmpty()) {
        filterEdit_->setText(o.filter);
        applyFilter(/*ask=*/false);
        settle(m);
        if (!m->hasFilter())
            errs << tr("--filter: %1").arg(statusBar()->currentMessage());
    }
    if (m && !o.sort.isEmpty())
        if (const QString bad = sortActiveByNames(o.sort); !bad.isEmpty())
            errs << tr("--sort: no column '%1'").arg(bad);
    return errs;
}

MainWindow::JsonTab* MainWindow::activeJsonTab() const {
    const Tab* t = activeTab();
    return t ? t->json.get() : nullptr;
}

// .json / .geojson / .ipynb / .har, optionally .gz / .bgz / .zst
// (a document; .ndjson / .jsonl records stay tables).
bool MainWindow::jsonDocumentPath(const QString& path) {
    QString p = path.toLower();
    for (const char* z : {".gz", ".bgz", ".zst", ".zstd"})
        if (p.endsWith(QLatin1String(z))) { p.chop((int)std::strlen(z)); break; }
    return p.endsWith(QLatin1String(".json")) || p.endsWith(QLatin1String(".geojson")) ||
           p.endsWith(QLatin1String(".ipynb")) || p.endsWith(QLatin1String(".har"));
}

// Decompress a .gz / .zst file to a temporary file (the tree maps its input).
QString MainWindow::decompressTo(const QString& path, QTemporaryFile* out) {
    auto raw = arrow::io::ReadableFile::Open(path.toStdString());
    if (!raw.ok()) return QString::fromStdString(raw.status().ToString());
    uint8_t magic[4] = {0, 0, 0, 0};
    auto got = (*raw)->ReadAt(0, 4, magic);
    if (!got.ok()) return QString::fromStdString(got.status().ToString());
    arrow::Compression::type comp = arrow::Compression::UNCOMPRESSED;
    if (magic[0] == 0x1f && magic[1] == 0x8b) comp = arrow::Compression::GZIP;
    else if (magic[0] == 0x28 && magic[1] == 0xb5 && magic[2] == 0x2f && magic[3] == 0xfd)
        comp = arrow::Compression::ZSTD;
    if (comp == arrow::Compression::UNCOMPRESSED) return QStringLiteral("-");   // map it directly
    if (auto st = (*raw)->Seek(0); !st.ok()) return QString::fromStdString(st.ToString());
    auto codec = arrow::util::Codec::Create(comp);
    if (!codec.ok()) return QString::fromStdString(codec.status().ToString());
    auto in = arrow::io::CompressedInputStream::Make(codec->get(), *raw);
    if (!in.ok()) return QString::fromStdString(in.status().ToString());
    if (!out->open()) return QObject::tr("cannot create a temporary file");
    for (;;) {
        auto buf = (*in)->Read(1 << 20);
        if (!buf.ok()) return QString::fromStdString(buf.status().ToString());
        if ((*buf)->size() == 0) break;
        if (out->write(reinterpret_cast<const char*>((*buf)->data()), (*buf)->size()) != (*buf)->size())
            return QObject::tr("writing the decompressed copy failed");
    }
    out->flush();
    return {};
}

int MainWindow::addPlotTab(int fileId, const QJsonObject& state) {
    const OpenFile* f = fileById(fileId);
    const QString tab = state.value(QStringLiteral("tab")).toString();
    int at = -1;
    for (int i = 0; f && i < tabs_->count(); ++i) {
        if (fileOfTab(i) != fileId) continue;
        if (const Tab* t = tabAt(i); t->plot && t->plot->tab() == tab) return i;
        if (tabs_->label(i) == tab) at = i + 1;
    }
    if (at < 0) return -1;
    Config cfg = f->opts.config();
    cfg.path = f->path.toStdString();
    auto t = std::make_unique<Tab>();
    t->fileId = fileId;
    t->path = f->path;
    t->primary = false;
    auto* plot = new EmbeddingView(cfg, tab, state, tabs_);
    t->page = t->plot = plot;
    setZoomedFont(plot->canvas());
    connect(plot, &EmbeddingView::statusChanged, this, [this, plot] { if (activePlot() == plot) refreshStatus(); });
    connect(plot, &EmbeddingView::cellClicked, this, [this, plot](qint64 c) { showCell(plot, c, false); });
    connect(plot, &EmbeddingView::cellActivated, this, [this, plot](qint64 c) { showCell(plot, c, true); });
    insertTab(std::move(t), at, plotLabel(tab));
    relabelTabs();
    return at;
}

void MainWindow::plotEmbedding() {
    const Tab* t = activeTab();
    if (!t || !t->model || !t->reopen || !t->model->tabTraits().embedding) return;
    const int at = addPlotTab(t->fileId, {{QStringLiteral("tab"), QString::fromStdString(t->model->tabLabel())}});
    if (at >= 0) tabs_->setCurrentIndex(at);
}

void MainWindow::showCell(EmbeddingView* plot, qint64 cell, bool go) {
    const Tab* of = tabOf(plot);
    int at = -1;
    for (int i = 0; of && i < tabs_->count(); ++i)
        if (fileOfTab(i) == of->fileId && !plot->obsTab().isEmpty() && tabs_->label(i) == plot->obsTab()) at = i;
    if (at < 0) return;                       // no obs, or its tab was closed
    materializeTab(at, /*makeCurrent=*/false);
    Tab* t = tabAt(at);
    ArrowTableModel* m = t->model;
    const auto place = [this, t, m, cell]() -> bool {
        // Its row in the view: the table may be sorted or filtered.
        const int row = m->viewRowOf(cell);
        if (row < 0) {
            if (activePlot()) updateDetail({});       // not the cell clicked before
            return false;
        }
        t->cursor = qMakePair((qint64)row, std::max(0, t->view->currentIndex().column()));
        placePendingCursor(t);
        if (activePlot()) showDetailRow(m, row);
        return true;
    };
    if (go) tabs_->setCurrentIndex(at);
    const auto show = [this, place, name = plot->obsTab()] {
        if (!place()) statusBar()->showMessage(tr("The filter of %1 hides this cell").arg(name), 5000);
    };
    if (m->isReady() && !m->isComputing()) show();
    else if (!m->isReady()) connect(m, &ArrowTableModel::ready, plot, place, Qt::SingleShotConnection);
    else {
        // A filter, sort or find runs: once it is done, or canceled. The last
        // cell asked for wins.
        disconnect(cellWait_[0]);
        disconnect(cellWait_[1]);
        const auto then = [this, show] { disconnect(cellWait_[0]); disconnect(cellWait_[1]); show(); };
        cellWait_[0] = connect(m, &ArrowTableModel::recomputeFinished, plot, then);
        cellWait_[1] = connect(m, &ArrowTableModel::recomputeCanceled, plot, then);
    }
}

// Open `path` as a JSON tree tab; "" or an error.
QString MainWindow::openJsonTreeTab(const QString& path, int fileId, int at) {
    auto jt = std::make_unique<JsonTab>();
    jt->path = path;
    QString file = path;
    auto tmp = std::make_unique<QTemporaryFile>(QDir::tempPath() + QStringLiteral("/vvg-XXXXXX.json"));
    const QString d = decompressTo(path, tmp.get());
    if (d.isEmpty()) { file = tmp->fileName(); jt->tmp = std::move(tmp); }
    else if (d != QStringLiteral("-")) return path + QStringLiteral(": ") + d;
    auto doc = std::make_unique<vvjson::JsonDoc>();
    const std::string e = doc->open(file.toStdString(), /*lines=*/false);
    if (!e.empty()) return QString::fromStdString(e);
    jt->model = new JsonTreeModel(std::move(doc), this);
    auto* view = new QTreeView(tabs_);
    jt->view = view;
    jt->model->setParent(view);
    view->setModel(jt->model);
    view->setUniformRowHeights(true);
    view->setAlternatingRowColors(alternatingRows_);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    view->header()->setStretchLastSection(false);
    view->header()->setSectionResizeMode(JsonTreeModel::Value, QHeaderView::Stretch);
    view->setColumnWidth(JsonTreeModel::Key, 260 * zoom_ / 100);
    view->setColumnWidth(JsonTreeModel::Type, 90 * zoom_ / 100);
    auto t = std::make_unique<Tab>();
    t->page = view;
    t->fileId = fileId;
    t->path = path;
    t->json = std::move(jt);
    styleTree(t.get(), /*rescale=*/false);
    view->viewport()->installEventFilter(this);   // Ctrl+wheel zooms
    JsonTab* raw = t->json.get();
    const QModelIndex root = raw->model->index(0, 0);
    connect(view, &QTreeView::expanded, this, [raw](const QModelIndex& i) {
        constexpr int kMaxOpenPaths = 500;
        const QString p = raw->model->path(i);
        if (raw->openPaths.size() < kMaxOpenPaths && !raw->openPaths.contains(p)) raw->openPaths << p;
    });
    connect(view, &QTreeView::collapsed, this,
            [raw](const QModelIndex& i) { raw->openPaths.removeAll(raw->model->path(i)); });
    view->expand(root);
    view->setCurrentIndex(root);
    raw->curPath = raw->model->path(root);
    connect(view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this, raw](const QModelIndex& cur, const QModelIndex&) {
                raw->curPath = raw->model->path(cur);
                refreshStatus();
                if (activeJsonTab() == raw && detail_) updateJsonDetail(raw, cur);
            });
    connect(view, &QWidget::customContextMenuRequested, this,
            [this, raw](const QPoint& pos) { showJsonContextMenu(raw, pos); });
    // While the background validator runs, keep the status line current.
    auto* timer = new QTimer(view);
    connect(timer, &QTimer::timeout, this, [this, raw, timer] {
        if (activeJsonTab() == raw) refreshStatus();
        if (raw->model->doc().validation() != 0) timer->stop();
    });
    timer->start(300);
    insertTab(std::move(t), at, QFileInfo(path).fileName());
    const int idx = at < 0 ? tabs_->count() - 1 : at;
    tabs_->setTabToolTip(idx, path);
    tabs_->setCurrentIndex(idx);
    return {};
}

// Read a JSON tree's file again: a new tree in the old one's place, open at
// the same paths. On an error the old one stays.
bool MainWindow::reloadJsonTree(int fileId) {
    int at = -1;
    for (int i = 0; i < tabs_->count(); ++i)
        if (const Tab* t = tabAt(i); t->json && t->fileId == fileId) at = i;
    if (at < 0) return false;
    const JsonTab* old = tabAt(at)->json.get();
    const QString path = old->path, cur = old->curPath;
    const QStringList open = old->openPaths;
    QWidget* shown = tabs_->currentWidget();
    const bool wasShown = shown == tabAt(at)->page;
    if (const QString e = openJsonTreeTab(path, fileId, at + 1); !e.isEmpty()) {
        statusBar()->showMessage(tr("Not reloaded: %1").arg(e), 6000);
        return false;
    }
    JsonTab* now = tabAt(at + 1)->json.get();
    closeTab(at, /*keepFile=*/true);
    for (const QString& p : open)
        if (const QModelIndex i = findJsonPath(now, p); i.isValid()) now->view->expand(i);
    if (const QModelIndex i = findJsonPath(now, cur); i.isValid()) {
        now->view->setCurrentIndex(i);
        now->view->scrollTo(i);
    }
    if (!wasShown)
        for (int i = 0; i < tabs_->count(); ++i)
            if (tabAt(i)->page == shown) tabs_->setCurrentIndex(i);
    stampFile(fileId);
    changedFiles_.remove(fileId);
    relabelTabs();
    syncFileControls();
    statusBar()->showMessage(tr("Reloaded %1").arg(QFileInfo(path).fileName()), 3000);
    return true;
}

QModelIndex MainWindow::findJsonPath(JsonTab* jt, const QString& path) {
    // Walk from the root, expanding (fetching) until the path matches.
    QModelIndex at = jt->model->index(0, 0);
    for (int guard = 0; guard < 100000; ++guard) {
        if (jt->model->path(at) == path) return at;
        jt->view->expand(at);
        while (jt->model->canFetchMore(at)) jt->model->fetchMore(at);
        bool stepped = false;
        for (int r = 0; r < jt->model->rowCount(at); ++r) {
            const QModelIndex c = jt->model->index(r, 0, at);
            const QString cp = jt->model->path(c);
            if (path == cp || path.startsWith(cp + QLatin1Char('.')) || path.startsWith(cp + QLatin1Char('['))) {
                at = c;
                stepped = true;
                break;
            }
        }
        if (!stepped) return {};
    }
    return {};
}

void MainWindow::openRecordsTable(JsonTab* jt, const QModelIndex& at) {
    const QModelIndex rec = jt->model->recordsAt(at);
    std::unique_ptr<TabularSource> src;
    std::string e;
    const QString label = QFileInfo(jt->path).fileName() + QLatin1Char(' ') +
                          (rec.isValid() ? jt->model->path(rec) : QStringLiteral("."));
    if (rec.isValid()) {
        const std::string_view b = jt->model->doc().bytes(jt->model->node(rec));
        // The table reads the tree's mapped file from its own threads, also
        // after the tree tab is closed: the buffer keeps the document.
        struct DocBuffer : arrow::Buffer {
            std::shared_ptr<vvjson::JsonDoc> doc;
            DocBuffer(std::string_view bytes, std::shared_ptr<vvjson::JsonDoc> d)
                : arrow::Buffer(reinterpret_cast<const uint8_t*>(bytes.data()), (int64_t)bytes.size()),
                  doc(std::move(d)) {}
        };
        auto buf = std::make_shared<DocBuffer>(b, jt->model->sharedDoc());
        e = open_json_records(std::make_shared<arrow::io::BufferReader>(buf), label.toStdString(), &src);
    } else {
        Config cfg;
        cfg.json_types = true;
        e = open_source(jt->path.toStdString(), cfg, &src);
    }
    if (!e.empty()) {
        const QString msg = tr("No table view: %1").arg(QString::fromStdString(e));
        if (headless_) std::fprintf(stderr, "vvg: %s\n", msg.toLocal8Bit().constData());
        else QMessageBox::information(this, tr("vvg — JSON"), msg);
        return;
    }
    Tab* t = addSourceTab(std::move(src), jt->path, true, QString(), {}, 0, /*now=*/true);
    if (rec.isValid()) t->reopen = false;
    tabs_->setCurrentIndex(tabs_->count() - 1);
}

void MainWindow::showJsonContextMenu(JsonTab* jt, const QPoint& pos) {
    const QModelIndex at = jt->view->indexAt(pos);
    if (!at.isValid()) return;
    QMenu menu(this);
    QAction* copyValue = menu.addAction(tr("Copy Value"));
    QAction* copyPath = menu.addAction(tr("Copy Path"));
    menu.addSeparator();
    const QModelIndex rec = jt->model->recordsAt(at);
    QAction* table = menu.addAction(rec.isValid() ? tr("Open %1 as Table").arg(jt->model->path(rec))
                                                  : tr("Open Document as Table"));
    QAction* chosen = menu.exec(jt->view->viewport()->mapToGlobal(pos));
    if (chosen == copyValue) QGuiApplication::clipboard()->setText(jt->model->valueText(at));
    else if (chosen == copyPath) QGuiApplication::clipboard()->setText(jt->model->path(at));
    else if (chosen == table) openRecordsTable(jt, at);
}
