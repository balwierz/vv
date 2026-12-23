// EmbeddingView — the cells of an AnnData obsm tab as points: two of its
// columns are the axes, a column of obs or a gene of the matrix the colour.
//
// The points are drawn into a QImage, with the number of the point drawn on
// top at every pixel beside it, so that hovering and clicking name the cell
// that is seen. Coordinates and colours are read on a worker thread from the
// file opened anew (read_plot_column), one read at a time; a new choice
// cancels the one that runs.
#pragma once

#include "vv/vvcore.hpp"

#include <QFutureWatcher>
#include <QImage>
#include <QJsonObject>
#include <QWidget>
#include <functional>
#include <memory>
#include <vector>

class QComboBox;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTimer;

// The points and the picture of them.
class PointCanvas : public QWidget {
    Q_OBJECT
public:
    explicit PointCanvas(QWidget* parent = nullptr);

    void setPoints(std::vector<float> x, std::vector<float> y);   // the view fits them
    // A colour per point, and the order to draw them in (the last on top).
    void setColors(std::vector<QRgb> perPoint, std::vector<uint32_t> order);
    // Names written on the plot, at the middle of their points.
    struct Name { QString text; QPointF at; qint64 count; };
    void setNames(std::vector<Name> names);
    void setMessage(const QString& text);        // over the plot; "" for none
    void setMarked(qint64 point);                // the clicked cell; -1 for none
    void fit();
    void zoomAt(QPointF widgetPos, double factor);

    qint64  pointAt(QPointF widgetPos) const;    // the one drawn at or nearest to it; -1
    QPointF toWidget(double x, double y) const;
    double  scale() const { return scale_; }     // pixels per unit
    const std::vector<float>& xs() const { return x_; }
    const std::vector<float>& ys() const { return y_; }
    // What the cell's tooltip says.
    std::function<QString(qint64 point)> describe;
    QImage  imageForTest() { render(); return image_; }
    qint64  renderNsForTest();

signals:
    void clicked(qint64 point);
    void activated(qint64 point);                // double-clicked

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    void   render();
    double pointPixels() const;                  // a point's diameter on the image

    std::vector<float>    x_, y_;
    // In drawing order, so that a redraw reads memory front to back.
    std::vector<uint32_t> order_;
    std::vector<float>    dx_, dy_;
    std::vector<QRgb>     drgb_, rgb_;
    std::vector<Name>     names_;
    QString               message_;
    qint64                marked_ = -1, hovered_ = -1;
    // Data (cx_, cy_) is the middle of the widget.
    double  cx_ = 0, cy_ = 0, scale_ = 1, fitScale_ = 1;
    bool    fitted_ = true, stale_ = true;
    QImage  image_;
    std::vector<uint32_t> ids_;
    QPointF press_, last_;
    bool    dragging_ = false, pressed_ = false;
};

// The bar of numbers beside the plot.
class ColorScale : public QWidget {
public:
    explicit ColorScale(QWidget* parent = nullptr);
    void set(const QString& name, double lo, double hi, bool clamped, qint64 missing);
    QSize sizeHint() const override;
protected:
    void paintEvent(QPaintEvent*) override;
private:
    QString name_;
    double  lo_ = 0, hi_ = 1;
    bool    clamped_ = false;
    qint64  missing_ = 0;
};

class EmbeddingView : public QWidget {
    Q_OBJECT
public:
    // `cfg`: the file and its options; `tab`: its obsm tab. `state`: what
    // state() of an earlier view gave, or empty.
    EmbeddingView(Config cfg, QString tab, const QJsonObject& state, QWidget* parent = nullptr);
    ~EmbeddingView() override;

    const QString& tab() const { return tab_; }
    QString obsTab() const { return QString::fromStdString(fields_.obs_tab); }
    QJsonObject state() const;          // tab, axes, colour
    QString     summary() const;        // the status bar's line
    bool        busy() const { return reading_; }
    void        cancel();
    void        setMarked(qint64 cell);

    // Colour by a column of obs ("" for one colour) or by a gene, named by
    // its identifier or symbol. False when there is none of that name.
    bool colorByColumn(const QString& column);
    bool colorByGene(const QString& gene);
    PointCanvas* canvas() const { return canvas_; }
    QString describeForTest() const;
    void highlightForTest(int level);

signals:
    void cellClicked(qint64 cell);
    void cellActivated(qint64 cell);
    void statusChanged();

private:
    struct Result {
        std::string     error;
        EmbeddingFields fields;         // the first read
        PlotColumn      x, y, color;
        bool            hasFields = false, hasAxes = false, hasColor = false;
        QString         colorName;
    };
    struct Request { bool fields = false, axes = false, color = false; };
    void ask(Request r);
    void start();
    void onRead();
    void onFields();
    void recolor();
    void showLegend();
    int     geneIndex(const QString& name) const;
    QString geneText(int g) const;
    QString cellText(qint64 cell) const;
    bool    dark() const;

    Config          cfg_;
    QString         tab_;
    EmbeddingFields fields_;
    PlotColumn      color_;
    QString         colorName_;                    // of color_; "" for one colour
    int             highlight_ = -1;               // a level, the others grey
    QString         wantColumn_, wantGene_, wantX_, wantY_;
    QString         error_;

    bool                            reading_ = false;
    Request                         running_, queued_;
    std::shared_ptr<ExportProgress> progress_;
    QFutureWatcher<Result>*         watcher_;
    QTimer*                         poll_;

    PointCanvas*  canvas_;
    QComboBox*    axis_[2];
    QComboBox*    column_;
    QLabel*       geneLabel_;
    QLineEdit*    gene_;
    QCheckBox*    namesBox_;
    QPushButton*  cancel_;
    QLabel*       busy_;
    QStackedWidget* side_;
    QListWidget*  legend_;
    ColorScale*   scaleBar_;
};
