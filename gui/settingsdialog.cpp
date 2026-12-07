#include "settingsdialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>
#include <limits>

namespace {
constexpr qint64 kMiB = 1 << 20;
constexpr int kMaxMiB = 1 << 24;
int toMiB(qint64 bytes, int least) { return (int)std::clamp<qint64>(bytes / kMiB, least, kMaxMiB); }
int toRows(qint64 rows) { return (int)std::clamp<qint64>(rows, 1000, std::numeric_limits<int>::max()); }
QString onOff(bool b) { return b ? QStringLiteral("true") : QStringLiteral("false"); }
}   // namespace

QString UiSettings::toText() const {
    return QStringLiteral("ui/font=%1;ui/zoom=%2;ui/rowSpacing=%3;ui/alternatingRows=%4;"
                          "ui/showColumnTypes=%5;ui/showMenuBar=%6;smoothScroll=%7;"
                          "cells/digitGrouping=%8;cells/maxColumnChars=%9;")
               .arg(font).arg(zoom).arg(rowSpacing, onOff(alternatingRows), onOff(columnTypes),
                                        onOff(menuBar), onOff(smoothScroll), digitGrouping)
               .arg(maxColumnChars) +
           QStringLiteral("ui/restoreSession=%1;files/reloadChanged=%2;limits/loadBytes=%3;"
                          "limits/passRows=%4;limits/passBytes=%5")
               .arg(onOff(restoreSession), onOff(reloadChanged))
               .arg(loadBytes).arg(passRows).arg(passBytes);
}

bool UiSettings::set(const QString& key, const QString& value) {
    const bool isBool = value == QLatin1String("true") || value == QLatin1String("false");
    const bool on = value == QLatin1String("true");
    bool num = false;
    const qint64 n = value.toLongLong(&num);
    auto flag = [&](bool* f) { if (isBool) *f = on; return isBool; };
    if (key == QLatin1String("ui/font")) { if (value.isEmpty()) return false; font = value; return true; }
    if (key == QLatin1String("ui/zoom")) {
        if (!num || std::find(std::begin(kZoomSteps), std::end(kZoomSteps), n) == std::end(kZoomSteps)) return false;
        zoom = (int)n;
        return true;
    }
    if (key == QLatin1String("ui/rowSpacing")) {
        if (value != QLatin1String("compact") && value != QLatin1String("normal") &&
            value != QLatin1String("roomy")) return false;
        rowSpacing = value;
        return true;
    }
    if (key == QLatin1String("ui/alternatingRows")) return flag(&alternatingRows);
    if (key == QLatin1String("ui/showColumnTypes")) return flag(&columnTypes);
    if (key == QLatin1String("ui/showMenuBar")) return flag(&menuBar);
    if (key == QLatin1String("smoothScroll")) return flag(&smoothScroll);
    if (key == QLatin1String("cells/digitGrouping")) {
        if (value != QLatin1String("underscore") && value != QLatin1String("comma") &&
            value != QLatin1String("none")) return false;
        digitGrouping = value;
        return true;
    }
    if (key == QLatin1String("cells/maxColumnChars")) {
        if (!num || n < 10 || n > 500) return false;
        maxColumnChars = (int)n;
        return true;
    }
    if (key == QLatin1String("ui/restoreSession")) return flag(&restoreSession);
    if (key == QLatin1String("files/reloadChanged")) return flag(&reloadChanged);
    if (key == QLatin1String("limits/loadBytes")) { if (num && n > 0) loadBytes = n; return num && n > 0; }
    if (key == QLatin1String("limits/passRows")) { if (num && n > 0) passRows = n; return num && n > 0; }
    if (key == QLatin1String("limits/passBytes")) { if (num && n > 0) passBytes = n; return num && n > 0; }
    return false;
}

SettingsDialog::SettingsDialog(const UiSettings& current, const UiSettings& defaults, bool menuBarFixed,
                               QWidget* parent)
    : QDialog(parent), defaults_(defaults) {
    setWindowTitle(tr("Settings"));
    auto* lay = new QVBoxLayout(this);

    // ── Appearance ──────────────────────────────────────────────────────────
    auto* look = new QGroupBox(tr("Appearance"), this);
    auto* lf = new QFormLayout(look);
    fontMode_ = new QComboBox(look);
    fontMode_->setObjectName(QStringLiteral("fontMode"));
    fontMode_->addItem(tr("The desktop's font"), QStringLiteral("system"));
    fontMode_->addItem(tr("The desktop's fixed-width font"), QStringLiteral("fixed"));
    fontMode_->addItem(tr("Another:"), QString());
    fontFamily_ = new QFontComboBox(look);
    fontFamily_->setObjectName(QStringLiteral("fontFamily"));
    auto* fontRow = new QHBoxLayout;
    fontRow->addWidget(fontMode_);
    fontRow->addWidget(fontFamily_, 1);
    lf->addRow(tr("Font of the data:"), fontRow);
    fontMode_->setToolTip(tr("The tables with their headers, the JSON tree and the Details panel; "
                             "menus, toolbar and tabs keep the desktop's font"));
    zoom_ = new QComboBox(look);
    zoom_->setObjectName(QStringLiteral("zoom"));
    for (int z : kZoomSteps) zoom_->addItem(tr("%1%").arg(z), z);
    zoom_->setToolTip(tr("The size of that text; also Ctrl++, Ctrl+-, Ctrl+0 and Ctrl+wheel"));
    lf->addRow(tr("Zoom:"), zoom_);
    rowSpacing_ = new QComboBox(look);
    rowSpacing_->setObjectName(QStringLiteral("rowSpacing"));
    rowSpacing_->addItem(tr("Compact"), QStringLiteral("compact"));
    rowSpacing_->addItem(tr("Normal"), QStringLiteral("normal"));
    rowSpacing_->addItem(tr("Roomy"), QStringLiteral("roomy"));
    rowSpacing_->setToolTip(tr("The height of a table's rows around its text"));
    lf->addRow(tr("Row spacing:"), rowSpacing_);
    alternating_ = new QCheckBox(tr("Shade every other row"), look);
    alternating_->setObjectName(QStringLiteral("alternatingRows"));
    columnTypes_ = new QCheckBox(tr("Each column's type under its name"), look);
    columnTypes_->setObjectName(QStringLiteral("columnTypes"));
    menuBar_ = new QCheckBox(tr("Menu bar (the ≡ button holds the same commands)"), look);
    menuBar_->setObjectName(QStringLiteral("menuBar"));
    menuBar_->setEnabled(!menuBarFixed);
    smooth_ = new QCheckBox(tr("Scroll by pixels (off: by whole rows and columns)"), look);
    smooth_->setObjectName(QStringLiteral("smoothScroll"));
    for (QCheckBox* c : {alternating_, columnTypes_, menuBar_, smooth_}) lf->addRow(c);
    lay->addWidget(look);

    // ── Cells ───────────────────────────────────────────────────────────────
    auto* cells = new QGroupBox(tr("Cells"), this);
    auto* cf = new QFormLayout(cells);
    grouping_ = new QComboBox(cells);
    grouping_->setObjectName(QStringLiteral("digitGrouping"));
    grouping_->addItem(QStringLiteral("1_000_000"), QStringLiteral("underscore"));
    grouping_->addItem(QStringLiteral("1,000,000"), QStringLiteral("comma"));
    grouping_->addItem(QStringLiteral("1000000"), QStringLiteral("none"));
    grouping_->setToolTip(tr("How whole numbers are shown. Copy, export, filters and Find use the "
                             "digits alone, whatever is chosen here"));
    cf->addRow(tr("Whole numbers as:"), grouping_);
    maxChars_ = new QSpinBox(cells);
    maxChars_->setObjectName(QStringLiteral("maxColumnChars"));
    maxChars_->setRange(10, 500);
    maxChars_->setSingleStep(10);
    maxChars_->setSuffix(tr(" characters"));
    maxChars_->setKeyboardTracking(false);
    maxChars_->setToolTip(tr("A column is sized to its content when its tab opens, up to this width; "
                             "it applies to tabs opened from now on and to View ▸ Reset Column Widths"));
    cf->addRow(tr("Widest column when a tab opens:"), maxChars_);
    lay->addWidget(cells);

    // ── Files ───────────────────────────────────────────────────────────────
    auto* files = new QGroupBox(tr("Files"), this);
    auto* ff = new QVBoxLayout(files);
    restore_ = new QCheckBox(tr("Reopen the last window's files when vvg starts without one"), files);
    restore_->setObjectName(QStringLiteral("restoreSession"));
    reload_ = new QCheckBox(tr("Read a file again when it changes on disk"), files);
    reload_->setObjectName(QStringLiteral("reloadChanged"));
    reload_->setToolTip(tr("Off: a bar above the table offers Reload. Each tab keeps its filter, "
                           "sort, columns and cursor either way"));
    ff->addWidget(restore_);
    ff->addWidget(reload_);
    lay->addWidget(files);

    // ── Memory ──────────────────────────────────────────────────────────────
    auto* mem = new QGroupBox(tr("Memory"), this);
    auto* mf = new QFormLayout(mem);
    load_ = new QSpinBox(mem);
    load_->setObjectName(QStringLiteral("loadBytes"));
    load_->setRange(16, kMaxMiB);
    load_->setSingleStep(256);
    load_->setSuffix(tr(" MiB"));
    load_->setToolTip(tr("A file read front to back keeps the rows read as the table scrolls; "
                         "past this much vvg stops and offers Load More"));
    passRows_ = new QSpinBox(mem);
    passRows_->setObjectName(QStringLiteral("passRows"));
    passRows_->setRange(1000, std::numeric_limits<int>::max());
    passRows_->setSingleStep(1'000'000);
    passRows_->setGroupSeparatorShown(true);
    passBytes_ = new QSpinBox(mem);
    passBytes_->setObjectName(QStringLiteral("passBytes"));
    passBytes_->setRange(1, kMaxMiB);
    passBytes_->setSingleStep(256);
    passBytes_->setSuffix(tr(" MiB"));
    for (QSpinBox* s : {load_, passRows_, passBytes_}) s->setKeyboardTracking(false);
    mf->addRow(tr("Rows read as the table scrolls, up to:"), load_);
    auto* note = new QLabel(tr("A sort, filter or find reads every row. Ask first above:"), mem);
    note->setWordWrap(true);
    mf->addRow(note);
    mf->addRow(tr("Rows:"), passRows_);
    mf->addRow(tr("File size, while its rows are not counted:"), passBytes_);
    lay->addWidget(mem);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close, this);
    // Enter in a number box ends the edit; it must not close the dialog too.
    for (QAbstractButton* b : buttons->buttons())
        if (auto* pb = qobject_cast<QPushButton*>(b)) { pb->setAutoDefault(false); pb->setDefault(false); }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QAbstractButton::clicked, this, [this] {
        UiSettings d = defaults_;
        if (!menuBar_->isEnabled()) d.menuBar = loaded_.menuBar;
        setShown(d);
        emit changed(shown());
    });
    lay->addWidget(buttons);

    setShown(current);
    for (QComboBox* c : {fontMode_, zoom_, rowSpacing_, grouping_})
        connect(c, &QComboBox::currentIndexChanged, this, [this] { edited(); });
    connect(fontFamily_, &QFontComboBox::currentFontChanged, this, [this] { edited(); });
    for (QCheckBox* c : {alternating_, columnTypes_, menuBar_, smooth_, restore_, reload_})
        connect(c, &QCheckBox::toggled, this, [this] { edited(); });
    for (QSpinBox* s : {maxChars_, load_, passRows_, passBytes_})
        connect(s, &QSpinBox::valueChanged, this, [this] { edited(); });
}

void SettingsDialog::edited() {
    if (loading_) return;
    fontFamily_->setEnabled(fontMode_->currentIndex() == 2);
    emit changed(shown());
}

void SettingsDialog::setShown(const UiSettings& s) {
    loading_ = true;
    loaded_ = s;
    const int mode = s.font == QLatin1String("system") ? 0 : s.font == QLatin1String("fixed") ? 1 : 2;
    fontMode_->setCurrentIndex(mode);
    if (mode == 2) fontFamily_->setCurrentFont(QFont(s.font));
    fontFamily_->setEnabled(mode == 2);
    zoom_->setCurrentIndex(std::max(0, zoom_->findData(s.zoom)));
    rowSpacing_->setCurrentIndex(std::max(0, rowSpacing_->findData(s.rowSpacing)));
    alternating_->setChecked(s.alternatingRows);
    columnTypes_->setChecked(s.columnTypes);
    menuBar_->setChecked(s.menuBar);
    smooth_->setChecked(s.smoothScroll);
    grouping_->setCurrentIndex(std::max(0, grouping_->findData(s.digitGrouping)));
    maxChars_->setValue(s.maxColumnChars);
    restore_->setChecked(s.restoreSession);
    reload_->setChecked(s.reloadChanged);
    load_->setValue(toMiB(s.loadBytes, 16));
    passRows_->setValue(toRows(s.passRows));
    passBytes_->setValue(toMiB(s.passBytes, 1));
    loading_ = false;
}

UiSettings SettingsDialog::shown() const {
    UiSettings s;
    s.font = fontMode_->currentIndex() == 2 ? fontFamily_->currentFont().family()
                                            : fontMode_->currentData().toString();
    s.zoom = zoom_->currentData().toInt();
    s.rowSpacing = rowSpacing_->currentData().toString();
    s.alternatingRows = alternating_->isChecked();
    s.columnTypes = columnTypes_->isChecked();
    s.menuBar = menuBar_->isChecked();
    s.smoothScroll = smooth_->isChecked();
    s.digitGrouping = grouping_->currentData().toString();
    s.maxColumnChars = maxChars_->value();
    s.restoreSession = restore_->isChecked();
    s.reloadChanged = reload_->isChecked();
    // The boxes count in MiB and stop at 2^31 rows: a limit they were not
    // moved from keeps the value it had.
    s.loadBytes = load_->value() == toMiB(loaded_.loadBytes, 16) ? loaded_.loadBytes : load_->value() * kMiB;
    s.passRows = passRows_->value() == toRows(loaded_.passRows) ? loaded_.passRows : passRows_->value();
    s.passBytes = passBytes_->value() == toMiB(loaded_.passBytes, 1) ? loaded_.passBytes
                                                                      : passBytes_->value() * kMiB;
    return s;
}

void SettingsDialog::focusMemory() {
    load_->setFocus();
    load_->selectAll();
}
