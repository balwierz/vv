// vvg — the Qt6 graphical frontend for vv: main(), the command line.
//
// The window is MainWindow (mainwindow.h); the headless checks CI runs
// without a display server are in selftest.cpp.
#include "mainwindow.h"
#include "selftest.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    // Identity + icon. On Wayland the compositor picks the taskbar/dock icon by
    // matching the window's app_id to a .desktop file, so it must equal the
    // installed org.vv.Viewer.desktop base name — without this the window shows
    // a generic placeholder. setWindowIcon covers the title bar / X11 / an
    // uninstalled run, preferring the themed icon and falling back to the copy
    // embedded via vvg.qrc.
    app.setApplicationName(QStringLiteral("vv"));
    app.setApplicationDisplayName(QStringLiteral("vv"));
    app.setDesktopFileName(QStringLiteral("org.vv.Viewer"));
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral("vv"),
                                       QIcon(QStringLiteral(":/icons/vv.svg"))));

    // Files, and vv's view flags (applied once the files are open).
    QStringList paths;
    MainWindow::ViewOptions view;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&](QString* out) {
            if (i + 1 >= argc) { std::fprintf(stderr, "vvg: %s needs a value\n", a.c_str()); std::exit(2); }
            *out = QString::fromLocal8Bit(argv[++i]);
        };
        QString tmp;
        if      (a == "--filter")                 value(&view.filter);
        else if (a == "--select")                 value(&view.select);
        else if (a == "--sort")                   { value(&tmp); view.sort << tmp; }
        else if (a == "--tab")                    value(&view.tab);
        else if (a == "-r" || a == "--region")    value(&view.region);
        else if (a == "--tags")                   value(&view.tags);
        else if (a == "--types") {
            value(&view.types);
            std::vector<std::pair<std::string, std::string>> parsed;
            if (auto e = parse_col_types(view.types.toStdString(), &parsed); !e.empty()) {
                std::fprintf(stderr, "vvg: --types: %s\n", e.c_str());
                return 2;
            }
        }
        else if (a == "--samples") {
            value(&view.samples);
            if (view.samples != "struct" && view.samples != "long" && view.samples != "text") {
                std::fprintf(stderr, "vvg: --samples: unknown layout '%s' (use struct|long|text)\n",
                             view.samples.toLocal8Bit().constData());
                return 2;
            }
        }
        else if (a == "--matrix") {
            value(&view.matrix);
            if (view.matrix != "wide" && view.matrix != "long") {
                std::fprintf(stderr, "vvg: --matrix: unknown layout '%s' (use wide|long)\n",
                             view.matrix.toLocal8Bit().constData());
                return 2;
            }
        }
        else if (a == "--coords")                 { value(&tmp); view.ncbi = tmp.compare(QStringLiteral("NCBI"), Qt::CaseInsensitive) == 0; }
        else if (a == "--slop")                   { value(&tmp); view.slop = tmp.toInt(); }
        else if (a == "--expand")                 value(&view.expand);
        else if (a == "--per-transcript")         view.perTranscript = true;
        else if (a == "--slice") {
            value(&tmp);
            bool ok = false;
            view.slice = tmp.toLongLong(&ok);
            if (!ok || view.slice < 0) {
                std::fprintf(stderr, "vvg: --slice: '%s' is not a number of 0 or more\n", tmp.toLocal8Bit().constData());
                return 2;
            }
        }
        else if (a == "--pileup")                 view.pileup = true;
        else if (a == "--gt-stats")               view.gtStats = true;
        else if (a == "--contigs")                view.contigs = true;
        else if (a == "--text")                   view.text = true;
        else if (a == "-h" || a == "--help") {
            std::printf("usage: vvg [options] [file ...]\n"
                        "  --filter EXPR     keep rows matching EXPR (vv's --filter grammar)\n"
                        "  --select TERMS    show these columns, in this order (vv's --select)\n"
                        "  --sort COL[:desc] sort by a column\n"
                        "  --tab NAME        open a component tab (or its 0-based index)\n"
                        "  -r, --region R    region query (UCSC coordinates; --coords NCBI)\n"
                        "  --samples struct|long|text   VCF/BCF sample columns (as in vv)\n"
                        "  --matrix wide|long           HDF5 / AnnData matrix tabs (as in vv)\n"
                        "  --expand LIST                INFO, CSQ, ANN, attributes (as in vv)\n"
                        "  --per-transcript             a row per transcript of --expand CSQ\n"
                        "  --slice N                    slice of a NumPy array of 3+ axes (as in vv)\n"
                        "  --types COL:TYPE,…           CSV / TSV column types (as in vv)\n"
                        "  --slop N, --tags LIST, --pileup, --gt-stats, --contigs, --text\n"
                        "                    as in vv\n");
            return 0;
        }
        else if (!a.empty() && a[0] == '-' && a != "-") {
            std::fprintf(stderr, "vvg: unknown option '%s' (vvg --help)\n", a.c_str());
            return 2;
        }
        else paths << QString::fromStdString(a);
    }

    if (const char* st = std::getenv("VVG_SELFTEST"); st && *st && *st != '0')
        return runModelSelfTest(paths);
    if (const char* wt = std::getenv("VVG_WINTEST"); wt && *wt && *wt != '0')
        return runWindowSelfTest(paths, view);

    MainWindow win;
    win.show();
    if (!paths.isEmpty()) {
        win.setJsonAsTable(!view.filter.isEmpty() || !view.select.isEmpty() ||
                           !view.sort.isEmpty() || !view.tab.isEmpty());
        win.openPaths(paths);
        const QStringList errs = win.applyViewOptions(view);
        for (const QString& e : errs) std::fprintf(stderr, "vvg: %s\n", e.toLocal8Bit().constData());
        if (!errs.isEmpty()) win.statusBar()->showMessage(errs.join(QStringLiteral("; ")));
    } else {
        win.setWindowTitle(QStringLiteral("vv"));
        if (win.restoresSession()) win.restoreSession();
    }
    return app.exec();
}
