// Edit ▸ Settings… (Ctrl+,): vvg's preferences on one page. A change takes
// effect as it is made (changed()); there is nothing to accept or cancel.
#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QFontComboBox;
class QGroupBox;
class QSpinBox;

// The zoom levels of the data views, in percent.
inline constexpr int kZoomSteps[] = {50, 67, 75, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300};

// The preferences the dialog edits, each under its key in vvg's settings
// file. The defaults are what vvg does with no settings file; the three
// memory limits have theirs in ArrowTableModel.
struct UiSettings {
    QString font            = QStringLiteral("system");      // ui/font: system | fixed | a family
    int     zoom            = 100;                           // ui/zoom
    QString rowSpacing      = QStringLiteral("normal");      // ui/rowSpacing: compact | normal | roomy
    bool    alternatingRows = true;                          // ui/alternatingRows
    bool    columnTypes     = true;                          // ui/showColumnTypes
    bool    menuBar         = false;                         // ui/showMenuBar
    bool    smoothScroll    = true;                          // smoothScroll
    QString digitGrouping   = QStringLiteral("underscore");  // cells/digitGrouping: underscore | comma | none
    int     maxColumnChars  = 50;                            // cells/maxColumnChars
    bool    restoreSession  = true;                          // ui/restoreSession
    bool    reloadChanged   = false;                         // files/reloadChanged
    qint64  loadBytes       = 0;                             // limits/loadBytes
    qint64  passRows        = 0;                             // limits/passRows
    qint64  passBytes       = 0;                             // limits/passBytes

    bool operator==(const UiSettings&) const = default;
    // "key=value;…" in the order above, and one value set from such a pair
    // (false: no such key, or not a value it takes).
    QString toText() const;
    bool    set(const QString& key, const QString& value);
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    // `menuBarFixed`: the menu bar is the desktop's (macOS) and cannot hide.
    SettingsDialog(const UiSettings& current, const UiSettings& defaults, bool menuBarFixed,
                   QWidget* parent = nullptr);
    UiSettings shown() const;                  // what the controls say
    void       setShown(const UiSettings& s);  // without changed()
    void       focusMemory();                  // the first memory limit

signals:
    void changed(const UiSettings& s);

private:
    void edited();
    UiSettings     loaded_;      // as last shown: an untouched limit keeps its exact value
    UiSettings     defaults_;
    bool           loading_ = false;
    QComboBox*     fontMode_ = nullptr;
    QFontComboBox* fontFamily_ = nullptr;
    QComboBox*     zoom_ = nullptr;
    QComboBox*     rowSpacing_ = nullptr;
    QCheckBox*     alternating_ = nullptr;
    QCheckBox*     columnTypes_ = nullptr;
    QCheckBox*     menuBar_ = nullptr;
    QCheckBox*     smooth_ = nullptr;
    QComboBox*     grouping_ = nullptr;
    QSpinBox*      maxChars_ = nullptr;
    QCheckBox*     restore_ = nullptr;
    QCheckBox*     reload_ = nullptr;
    QSpinBox*      load_ = nullptr;
    QSpinBox*      passRows_ = nullptr;
    QSpinBox*      passBytes_ = nullptr;
};
