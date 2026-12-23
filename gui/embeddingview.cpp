#include "embeddingview.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QElapsedTimer>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStackedWidget>
#include <QStringListModel>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace {

constexpr uint32_t kNoPoint = UINT32_MAX;

bool darkPalette(const QWidget* w) { return w->palette().color(QPalette::Base).lightness() < 128; }

// A colour per level: eight hues, then 24 more, each the colour farthest
// (OKLab, also as seen with deuteranopia and protanopia) from those before
// it, the background and the grey of a level not highlighted; beyond 32,
// hues by the golden angle in three lightnesses. The names on the plot and
// the legend's highlight tell levels of like colours apart.
QRgb levelColor(size_t i, bool dark) {
    static const QRgb onLight[] = {
        0xff257de0, 0xfff47230, 0xff00b894, 0xfff2a600, 0xffee7fac, 0xff008a17, 0xff6a4ce2,
        0xffec4647, 0xff78000c, 0xff183090, 0xff00c0fc, 0xff607884, 0xff900c60, 0xff6c5400,
        0xff9c00b4, 0xffb4cca8, 0xff9084fc, 0xff2400d8, 0xffa86cb4, 0xff60e460, 0xff784890,
        0xff18483c, 0xffd8a8d8, 0xff909c6c, 0xffb43c60, 0xff789ccc, 0xff306c6c, 0xffc024fc,
        0xffcc5400, 0xff9cc06c, 0xff90483c, 0xff480ca8};
    static const QRgb onDark[] = {
        0xff338ced, 0xffe76624, 0xff00a888, 0xffd28e05, 0xffe24d8b, 0xff0aac23, 0xff9887ef,
        0xffeb6263, 0xff00fcc0, 0xfff0d800, 0xff840cd8, 0xffc00000, 0xff84546c, 0xff84ccfc,
        0xfff0a8a8, 0xff7878b4, 0xffa8009c, 0xffa8c030, 0xff4848fc, 0xff18c0d8, 0xffb46000,
        0xffccb478, 0xfff078b4, 0xff9cf078, 0xff3cf0fc, 0xfffc0ccc, 0xff3060b4, 0xffcc2454,
        0xff78a8fc, 0xff546c48, 0xffb44884, 0xff78906c};
    if (i < std::size(onLight)) return dark ? onDark[i] : onLight[i];
    static const int lightness[] = {120, 90, 160};
    return QColor::fromHsl((int)std::fmod((double)i * 137.508, 360.0), 170, lightness[i % 3]).rgb();
}

// Viridis, as the terminal's heatmap uses.
QRgb viridis(double t) {
    static const int a[][3] = {{68, 1, 84},    {72, 40, 120},  {62, 73, 137},  {49, 104, 142}, {38, 130, 142},
                               {31, 158, 137}, {53, 183, 121}, {110, 206, 88}, {181, 222, 43}, {253, 231, 37}};
    const double f = std::clamp(t, 0.0, 1.0) * 9;
    const int i = std::min((int)f, 8);
    const auto mix = [&](int k) { return (int)std::lround(a[i][k] + (a[i + 1][k] - a[i][k]) * (f - i)); };
    return qRgb(mix(0), mix(1), mix(2));
}

QString number(double v) { return QLocale().toString(v, 'g', 4); }

}  // namespace

// ── PointCanvas ──────────────────────────────────────────────────────────────

PointCanvas::PointCanvas(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setMinimumSize(160, 120);
    setFocusPolicy(Qt::ClickFocus);
}

void PointCanvas::setPoints(std::vector<float> x, std::vector<float> y) {
    x_ = std::move(x);
    y_ = std::move(y);
    marked_ = hovered_ = -1;
    names_.clear();
    rgb_.assign(x_.size(), 0xff808080);
    std::vector<uint32_t> order(x_.size());
    std::iota(order.begin(), order.end(), 0U);
    setColors(rgb_, std::move(order));
    fit();
}

void PointCanvas::setColors(std::vector<QRgb> perPoint, std::vector<uint32_t> order) {
    rgb_ = std::move(perPoint);
    order_ = std::move(order);
    // A point without both coordinates is not drawn.
    std::erase_if(order_, [&](uint32_t i) { return !std::isfinite(x_[i]) || !std::isfinite(y_[i]); });
    const size_t n = order_.size();
    dx_.resize(n);
    dy_.resize(n);
    drgb_.resize(n);
    for (size_t k = 0; k < n; ++k) {
        dx_[k] = x_[order_[k]];
        dy_[k] = y_[order_[k]];
        drgb_[k] = rgb_[order_[k]];
    }
    stale_ = true;
    update();
}

void PointCanvas::setNames(std::vector<Name> names) { names_ = std::move(names); update(); }
void PointCanvas::setMessage(const QString& text) { if (message_ != text) { message_ = text; update(); } }
void PointCanvas::setMarked(qint64 point) { marked_ = point; update(); }

void PointCanvas::fit() {
    double lo[2] = {INFINITY, INFINITY}, hi[2] = {-INFINITY, -INFINITY};
    for (size_t k = 0; k < dx_.size(); ++k) {
        lo[0] = std::min(lo[0], (double)dx_[k]); hi[0] = std::max(hi[0], (double)dx_[k]);
        lo[1] = std::min(lo[1], (double)dy_[k]); hi[1] = std::max(hi[1], (double)dy_[k]);
    }
    fitted_ = stale_ = true;
    if (!dx_.empty()) {
        cx_ = (lo[0] + hi[0]) / 2;
        cy_ = (lo[1] + hi[1]) / 2;
        const double w = hi[0] - lo[0], h = hi[1] - lo[1], margin = 24;
        const double sx = w > 0 ? std::max(10.0, width() - 2 * margin) / w : INFINITY;
        const double sy = h > 0 ? std::max(10.0, height() - 2 * margin) / h : INFINITY;
        scale_ = std::min(sx, sy);
        if (!std::isfinite(scale_)) scale_ = 1;
        fitScale_ = scale_;
    }
    update();
}

QPointF PointCanvas::toWidget(double x, double y) const {
    return {width() / 2.0 + (x - cx_) * scale_, height() / 2.0 - (y - cy_) * scale_};
}

void PointCanvas::zoomAt(QPointF p, double factor) {
    const double next = std::clamp(scale_ * factor, fitScale_ / 8, fitScale_ * 4096);
    // The data under the pointer stays there.
    const double x = cx_ + (p.x() - width() / 2.0) / scale_, y = cy_ - (p.y() - height() / 2.0) / scale_;
    scale_ = next;
    cx_ = x - (p.x() - width() / 2.0) / scale_;
    cy_ = y + (p.y() - height() / 2.0) / scale_;
    fitted_ = false;
    stale_ = true;
    update();
}

// Smaller for more points, and larger, more slowly than the zoom, for fewer
// on screen.
double PointCanvas::pointPixels() const {
    if (dx_.empty()) return 1;
    const double dpr = devicePixelRatioF();
    const double area = (double)width() * height();
    const double base = std::clamp(std::sqrt(0.25 * area / (double)dx_.size()), 1.0, 8.0);
    return std::clamp(base * std::pow(std::max(1.0, scale_ / fitScale_), 0.4), 1.0, 10.0) * dpr;
}

void PointCanvas::render() {
    const double dpr = devicePixelRatioF();
    const int w = std::max(1, (int)std::lround(width() * dpr)), h = std::max(1, (int)std::lround(height() * dpr));
    if (image_.width() != w || image_.height() != h) image_ = QImage(w, h, QImage::Format_RGB32);
    image_.setDevicePixelRatio(dpr);
    const QRgb back = palette().color(QPalette::Base).rgb();
    image_.fill(back);
    ids_.assign((size_t)w * (size_t)h, kNoPoint);
    stale_ = false;
    if (dx_.empty()) return;

    // The pixels of a point, relative to its first one. Larger points have a
    // rim of the background colour, which keeps overlapping ones apart.
    const double d = pointPixels();
    const int side = std::max(1, (int)std::lround(d));
    struct Dot { int x, y; int rim, fill; };          // how much of the pixel each covers, of 256
    const bool smooth = side >= 5;
    std::vector<Dot> dots;
    const double mid = (side - 1) / 2.0, r = side / 2.0;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const double e = std::hypot(x - mid, y - mid);
            const auto cover = [&](double radius) { return (int)std::lround(256 * std::clamp(radius - e + 0.5, 0.0, 1.0)); };
            if (!smooth) {
                if (side <= 2 || e <= r - 0.1) dots.push_back({x, y, 0, 256});
            } else if (const Dot dot{x, y, cover(r), cover(side >= 7 ? r - 1 : r)}; dot.rim > 0) {
                dots.push_back(dot);
            }
        }
    const auto mix = [](QRgb under, QRgb over, int part) {
        const int rest = 256 - part;
        return qRgb((qRed(under) * rest + qRed(over) * part) >> 8, (qGreen(under) * rest + qGreen(over) * part) >> 8,
                    (qBlue(under) * rest + qBlue(over) * part) >> 8);
    };
    auto* px = reinterpret_cast<QRgb*>(image_.bits());
    const qsizetype stride = image_.bytesPerLine() / 4;
    const float s = (float)(scale_ * dpr);
    const float ox = (float)(w / 2.0 - cx_ * scale_ * dpr - mid), oy = (float)(h / 2.0 + cy_ * scale_ * dpr - mid);
    const float loX = (float)-side, hiX = (float)w, loY = (float)-side, hiY = (float)h;
    for (size_t k = 0; k < dx_.size(); ++k) {
        const float fx = ox + dx_[k] * s, fy = oy - dy_[k] * s;
        if (!(fx > loX && fx < hiX && fy > loY && fy < hiY)) continue;
        const int x0 = (int)std::floor(fx + 0.5F), y0 = (int)std::floor(fy + 0.5F);
        const QRgb c = drgb_[k];
        const uint32_t id = order_[k];
        for (const Dot& p : dots) {
            const int x = x0 + p.x, y = y0 + p.y;
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            QRgb& at = px[y * stride + x];
            at = smooth ? mix(mix(at, back, p.rim), c, p.fill) : c;
            if (p.fill > 0) ids_[(size_t)y * (size_t)w + (size_t)x] = id;
        }
    }
}

qint64 PointCanvas::renderNsForTest() {
    QElapsedTimer t;
    t.start();
    render();
    return t.nsecsElapsed();
}

qint64 PointCanvas::pointAt(QPointF p) const {
    if (ids_.empty() || image_.isNull()) return -1;
    const double dpr = image_.devicePixelRatio();
    const int w = image_.width(), h = image_.height();
    const int cx = (int)(p.x() * dpr), cy = (int)(p.y() * dpr), reach = (int)std::lround(5 * dpr);
    qint64 best = -1;
    int bestD = reach * reach + 1;
    for (int y = std::max(0, cy - reach); y <= std::min(h - 1, cy + reach); ++y)
        for (int x = std::max(0, cx - reach); x <= std::min(w - 1, cx + reach); ++x) {
            const uint32_t id = ids_[(size_t)y * (size_t)w + (size_t)x];
            const int d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            if (id != kNoPoint && d < bestD) { best = id; bestD = d; }
        }
    return best;
}

void PointCanvas::paintEvent(QPaintEvent*) {
    if (stale_ || image_.isNull()) render();
    QPainter p(this);
    p.drawImage(0, 0, image_);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor text = palette().color(QPalette::Text), back = palette().color(QPalette::Base);
    // The names, the ones of most points first; one that would cover another
    // is left out.
    std::vector<QRectF> taken;
    const QFontMetricsF fm(font());
    for (const Name& n : names_) {
        const QString t = fm.elidedText(n.text, Qt::ElideRight, 160);
        const QPointF c = toWidget(n.at.x(), n.at.y());
        const QRectF r(c.x() - fm.horizontalAdvance(t) / 2 - 3, c.y() - fm.height() / 2 - 1,
                       fm.horizontalAdvance(t) + 6, fm.height() + 2);
        if (!rect().contains(c.toPoint()) ||
            std::any_of(taken.begin(), taken.end(), [&](const QRectF& o) { return o.intersects(r); }))
            continue;
        taken.push_back(r);
        // An outline in the background's colour, not a box: it hides fewer
        // cells.
        QPainterPath path;
        path.addText(r.left() + 3, r.top() + 1 + fm.ascent(), font(), t);
        QColor halo = back;
        halo.setAlpha(225);
        p.strokePath(path, QPen(halo, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, text);
    }
    for (const qint64 i : {hovered_, marked_}) {
        if (i < 0 || (size_t)i >= x_.size() || !std::isfinite(x_[(size_t)i]) || !std::isfinite(y_[(size_t)i])) continue;
        const QPointF c = toWidget(x_[(size_t)i], y_[(size_t)i]);
        const double r = pointPixels() / devicePixelRatioF() / 2 + 3;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(back, 4));
        p.drawEllipse(c, r, r);
        p.setPen(QPen(text, 2));
        p.drawEllipse(c, r, r);
    }
    if (!message_.isEmpty()) {
        const QRectF box = QRectF(rect()).adjusted(20, 20, -20, -20);
        const QRectF r = p.boundingRect(box, Qt::AlignCenter | Qt::TextWordWrap, message_).adjusted(-10, -6, 10, 6);
        p.setPen(Qt::NoPen);
        p.setBrush(back);
        p.drawRoundedRect(r, 4, 4);
        p.setPen(text);
        p.drawText(box, Qt::AlignCenter | Qt::TextWordWrap, message_);
    }
}

void PointCanvas::resizeEvent(QResizeEvent*) {
    stale_ = true;
    if (fitted_) fit();
}

void PointCanvas::changeEvent(QEvent* e) {
    if (e->type() == QEvent::PaletteChange) { stale_ = true; update(); }
    QWidget::changeEvent(e);
}

void PointCanvas::wheelEvent(QWheelEvent* e) {
    const double d = e->angleDelta().y() ? e->angleDelta().y() : e->pixelDelta().y() * 4.0;
    if (d != 0) zoomAt(e->position(), std::pow(1.0015, d));
    e->accept();
}

void PointCanvas::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    pressed_ = true;
    dragging_ = false;
    press_ = last_ = e->position();
}

void PointCanvas::mouseMoveEvent(QMouseEvent* e) {
    const QPointF p = e->position();
    if (pressed_ && (dragging_ || (p - press_).manhattanLength() > 4)) {
        if (!dragging_) { dragging_ = true; setCursor(Qt::ClosedHandCursor); QToolTip::hideText(); hovered_ = -1; }
        cx_ -= (p.x() - last_.x()) / scale_;
        cy_ += (p.y() - last_.y()) / scale_;
        last_ = p;
        fitted_ = false;
        stale_ = true;
        update();
        return;
    }
    const qint64 at = pointAt(p);
    if (at == hovered_) return;
    hovered_ = at;
    update();
    if (at >= 0 && describe) QToolTip::showText(e->globalPosition().toPoint(), describe(at), this);
    else QToolTip::hideText();
}

void PointCanvas::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !pressed_) return QWidget::mouseReleaseEvent(e);
    pressed_ = false;
    if (dragging_) { dragging_ = false; unsetCursor(); return; }
    if (const qint64 at = pointAt(e->position()); at >= 0) emit clicked(at);
}

void PointCanvas::mouseDoubleClickEvent(QMouseEvent* e) {
    if (const qint64 at = pointAt(e->position()); at >= 0) emit activated(at);
}

void PointCanvas::leaveEvent(QEvent*) {
    if (hovered_ >= 0) { hovered_ = -1; update(); }
}

// ── ColorScale ───────────────────────────────────────────────────────────────

ColorScale::ColorScale(QWidget* parent) : QWidget(parent) {}

void ColorScale::set(const QString& name, double lo, double hi, bool clamped, qint64 missing) {
    name_ = name; lo_ = lo; hi_ = hi; clamped_ = clamped; missing_ = missing;
    update();
}

QSize ColorScale::sizeHint() const { return {fontMetrics().averageCharWidth() * 22, 200}; }

void ColorScale::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const QFontMetrics fm = fontMetrics();
    p.drawText(QRect(0, 0, width(), fm.height()), Qt::AlignLeft, fm.elidedText(name_, Qt::ElideRight, width()));
    const int top = fm.height() * 2, h = std::clamp(height() - top - fm.height() * 3, 40, 220), w = 14;
    for (int y = 0; y < h; ++y) p.fillRect(0, top + y, w, 1, QColor(viridis(1.0 - (double)y / (h - 1))));
    const auto tick = [&](double t, const QString& s) {
        const int y = top + (int)((1 - t) * (h - 1));
        p.drawText(w + 6, y + fm.ascent() / 2, s);
    };
    tick(1, (clamped_ ? QStringLiteral("\u2265 ") : QString()) + number(hi_));
    if (hi_ > lo_) { tick(0.5, number((lo_ + hi_) / 2)); tick(0, number(lo_)); }
    if (missing_ > 0)
        p.drawText(0, top + h + fm.height() * 2 - fm.descent(), tr("%1 without a value").arg(QLocale().toString(missing_)));
}

// ── EmbeddingView ────────────────────────────────────────────────────────────

EmbeddingView::EmbeddingView(Config cfg, QString tab, const QJsonObject& state, QWidget* parent)
    : QWidget(parent), cfg_(std::move(cfg)), tab_(std::move(tab)) {
    wantX_ = state.value(QStringLiteral("x")).toString();
    wantY_ = state.value(QStringLiteral("y")).toString();
    wantColumn_ = state.value(QStringLiteral("column")).toString();
    wantGene_ = state.value(QStringLiteral("gene")).toString();

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(6, 4, 6, 4);
    bar->setSpacing(6);
    const auto combo = [&](const QString& tip) {
        auto* c = new QComboBox(this);
        c->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        c->setMaximumWidth(220);
        c->setToolTip(tip);
        c->setEnabled(false);
        return c;
    };
    bar->addWidget(new QLabel(tr("Axes"), this));
    for (int i = 0; i < 2; ++i) {
        bar->addWidget(axis_[i] = combo(i ? tr("The vertical axis") : tr("The horizontal axis")));
        connect(axis_[i], &QComboBox::activated, this, [this] {
            wantX_ = axis_[0]->currentText();
            wantY_ = axis_[1]->currentText();
            ask({false, true, false});
        });
    }
    bar->addSpacing(12);
    bar->addWidget(new QLabel(tr("Colour"), this));
    bar->addWidget(column_ = combo(tr("Colour the cells by a column of obs")));
    column_->setPlaceholderText(tr("(by gene)"));
    connect(column_, &QComboBox::activated, this,
            [this](int i) { colorByColumn(i > 0 ? column_->itemText(i) : QString()); });
    bar->addWidget(geneLabel_ = new QLabel(tr("or gene"), this));
    gene_ = new QLineEdit(this);
    gene_->setPlaceholderText(tr("Name, then Enter"));
    gene_->setToolTip(tr("Colour the cells by a gene's values in the matrix; a sparse matrix is read through once"));
    gene_->setClearButtonEnabled(true);
    gene_->setMaximumWidth(200);
    gene_->setEnabled(false);
    bar->addWidget(gene_, 1);
    connect(gene_, &QLineEdit::returnPressed, this, [this] {
        const QString g = gene_->text().trimmed();
        if (g.isEmpty()) return;
        if (!colorByGene(g)) {
            error_ = tr("No gene '%1' in %2").arg(g, QString::fromStdString(fields_.matrix_tab));
            canvas_->setMessage(error_);
            emit statusChanged();
        }
    });
    namesBox_ = new QCheckBox(tr("Names"), this);
    namesBox_->setToolTip(tr("Write the names of the groups on the plot"));
    namesBox_->setChecked(state.value(QStringLiteral("names")).toBool(true));
    bar->addWidget(namesBox_);
    auto* fit = new QToolButton(this);
    fit->setText(tr("Fit"));
    fit->setToolTip(tr("Show every cell (the wheel zooms, dragging moves the plot)"));
    bar->addWidget(fit);
    busy_ = new QLabel(this);
    bar->addWidget(busy_);
    cancel_ = new QPushButton(tr("Cancel"), this);
    cancel_->setVisible(false);
    connect(cancel_, &QPushButton::clicked, this, &EmbeddingView::cancel);
    bar->addWidget(cancel_);
    bar->addStretch(1);
    lay->addLayout(bar);

    auto* row = new QHBoxLayout;
    row->setSpacing(0);
    canvas_ = new PointCanvas(this);
    row->addWidget(canvas_, 1);
    side_ = new QStackedWidget(this);
    side_->addWidget(new QWidget(side_));
    legend_ = new QListWidget(side_);
    legend_->setFrameShape(QFrame::NoFrame);
    legend_->setSelectionMode(QAbstractItemView::SingleSelection);
    legend_->setToolTip(tr("Click a group to show it alone in colour; click it again for all"));
    legend_->setIconSize({12, 12});
    legend_->setTextElideMode(Qt::ElideMiddle);        // the count at the end stays
    legend_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    side_->addWidget(legend_);
    auto* holder = new QWidget(side_);
    auto* hl = new QVBoxLayout(holder);
    hl->addWidget(scaleBar_ = new ColorScale(holder));
    side_->addWidget(holder);
    side_->setFixedWidth(fontMetrics().averageCharWidth() * 28);
    side_->setVisible(false);
    row->addWidget(side_);
    lay->addLayout(row, 1);

    connect(fit, &QToolButton::clicked, canvas_, &PointCanvas::fit);
    connect(namesBox_, &QCheckBox::toggled, this, [this] { recolor(); });
    connect(legend_, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
        const int level = it->data(Qt::UserRole).toInt();
        highlight_ = level == highlight_ ? -1 : level;
        if (highlight_ < 0) legend_->clearSelection();
        recolor();
    });
    canvas_->describe = [this](qint64 c) { return cellText(c); };
    connect(canvas_, &PointCanvas::clicked, this, [this](qint64 c) { setMarked(c); emit cellClicked(c); });
    connect(canvas_, &PointCanvas::activated, this, &EmbeddingView::cellActivated);

    watcher_ = new QFutureWatcher<Result>(this);
    connect(watcher_, &QFutureWatcher<Result>::finished, this, &EmbeddingView::onRead);
    poll_ = new QTimer(this);
    poll_->setInterval(150);
    connect(poll_, &QTimer::timeout, this, [this] {
        if (!progress_) return;
        const qint64 n = progress_->rows, all = (qint64)canvas_->xs().size();
        busy_->setText(n > 0 && all > 0 ? tr("Reading\u2026 %1%").arg(n * 100 / all) : tr("Reading\u2026"));
        cancel_->setVisible(true);
    });
    ask({true, true, true});
}

EmbeddingView::~EmbeddingView() {
    if (progress_) progress_->cancel = true;
    watcher_->waitForFinished();
}

bool EmbeddingView::dark() const { return darkPalette(this); }

QJsonObject EmbeddingView::state() const {
    QJsonObject o{{QStringLiteral("tab"), tab_}};
    if (!wantX_.isEmpty()) o[QStringLiteral("x")] = wantX_;
    if (!wantY_.isEmpty()) o[QStringLiteral("y")] = wantY_;
    if (!wantColumn_.isEmpty()) o[QStringLiteral("column")] = wantColumn_;
    if (!wantGene_.isEmpty()) o[QStringLiteral("gene")] = wantGene_;
    if (!namesBox_->isChecked()) o[QStringLiteral("names")] = false;
    return o;
}

QString EmbeddingView::summary() const {
    if (!error_.isEmpty()) return error_;
    QString s = tr("%1  |  %2 cells").arg(tab_, QLocale().toString((qint64)canvas_->xs().size()));
    if (!colorName_.isEmpty()) s += tr("  |  coloured by %1").arg(colorName_);
    return s;
}

void EmbeddingView::cancel() {
    queued_ = {};
    if (progress_) progress_->cancel = true;
}

void EmbeddingView::setMarked(qint64 cell) { canvas_->setMarked(cell); }

QString EmbeddingView::geneText(int g) const {
    const QString id = QString::fromStdString(fields_.genes[(size_t)g]);
    if (fields_.symbols.empty()) return id;
    const QString sym = QString::fromStdString(fields_.symbols[(size_t)g]);
    return sym.isEmpty() || sym == id ? id : sym + QStringLiteral(" (") + id + QLatin1Char(')');
}

// An identifier, a symbol or the completer's "SYMBOL (ID)"; as written
// first, then without regard to case.
int EmbeddingView::geneIndex(const QString& name) const {
    for (const Qt::CaseSensitivity cs : {Qt::CaseSensitive, Qt::CaseInsensitive})
        for (int g = 0; g < (int)fields_.genes.size(); ++g) {
            const auto is = [&](const std::string& s) { return QString::fromStdString(s).compare(name, cs) == 0; };
            if (is(fields_.genes[(size_t)g]) ||
                (!fields_.symbols.empty() && (is(fields_.symbols[(size_t)g]) || geneText(g).compare(name, cs) == 0)))
                return g;
        }
    return -1;
}

bool EmbeddingView::colorByColumn(const QString& column) {
    if (!column.isEmpty() &&
        std::find(fields_.obs.begin(), fields_.obs.end(), column.toStdString()) == fields_.obs.end())
        return false;
    wantColumn_ = column;
    wantGene_.clear();
    ask({false, false, true});
    return true;
}

bool EmbeddingView::colorByGene(const QString& gene) {
    const int g = geneIndex(gene);
    if (g < 0) return false;
    wantGene_ = QString::fromStdString(fields_.genes[(size_t)g]);
    wantColumn_.clear();
    ask({false, false, true});
    return true;
}

// Read what `r` names, with the choices as they are now. A read that runs is
// canceled, and what it was reading is read again if it was not replaced.
void EmbeddingView::ask(Request r) {
    queued_.fields |= r.fields;
    queued_.axes |= r.axes;
    queued_.color |= r.color;
    if (!reading_) { start(); return; }
    queued_.fields |= running_.fields;
    queued_.axes |= running_.axes;
    queued_.color |= running_.color;
    progress_->cancel = true;
}

void EmbeddingView::start() {
    running_ = std::exchange(queued_, {});
    reading_ = true;
    error_.clear();
    progress_ = std::make_shared<ExportProgress>();
    poll_->start();
    canvas_->setMessage(canvas_->xs().empty() ? tr("Reading\u2026") : QString());
    watcher_->setFuture(QtConcurrent::run([cfg = cfg_, tab = tab_.toStdString(), what = running_, fields = fields_,
                                           wantX = wantX_.toStdString(), wantY = wantY_.toStdString(),
                                           column = wantColumn_.toStdString(), gene = wantGene_.toStdString(),
                                           prog = progress_] {
        Result r;
        EmbeddingFields f = fields;
        if (what.fields) {
            f = {};
            if (r.error = read_embedding_fields(cfg, tab, &f); !r.error.empty()) return r;
            r.fields = f;
            r.hasFields = true;
        }
        if (what.axes) {
            int a[2] = {f.axes[0].first, f.axes[1].first};
            for (const auto& [c, n] : f.axes) {
                if (n == wantX) a[0] = c;
                if (n == wantY) a[1] = c;
            }
            for (int i = 0; i < 2; ++i)
                if (r.error = read_plot_column(cfg, tab, a[i], true, i ? &r.y : &r.x, nullptr); !r.error.empty()) return r;
            r.hasAxes = true;
        }
        if (what.color) {
            int c = -1;
            std::string from;
            if (!gene.empty()) {
                const auto it = std::find(f.genes.begin(), f.genes.end(), gene);
                if (it == f.genes.end()) return r;       // the file no longer has it
                c = (int)(it - f.genes.begin()) + 1;
                from = f.matrix_tab;
            } else if (!column.empty()) {
                const auto it = std::find(f.obs.begin(), f.obs.end(), column);
                if (it == f.obs.end()) return r;
                c = (int)(it - f.obs.begin());
                from = f.obs_tab;
            }
            if (c >= 0)
                if (r.error = read_plot_column(cfg, from, c, false, &r.color, prog.get()); !r.error.empty()) return r;
            r.hasColor = true;
        }
        return r;
    }));
}

void EmbeddingView::onRead() {
    reading_ = false;
    poll_->stop();
    busy_->clear();
    cancel_->setVisible(false);
    if (queued_.fields || queued_.axes || queued_.color) { start(); return; }
    Result r = watcher_->result();
    if (r.hasFields) { fields_ = std::move(r.fields); onFields(); }
    if (r.hasAxes) {
        if (r.x.size() != r.y.size()) r.error = "the file changed while it was read; reload it";
        else canvas_->setPoints(std::move(r.x.value), std::move(r.y.value));
    }
    if (r.hasColor && r.error.empty()) {
        if (r.color.size() != 0 && r.color.size() != canvas_->xs().size()) {
            r.error = r.color.name + " has " + std::to_string(r.color.size()) + " rows, the embedding " +
                      std::to_string(canvas_->xs().size());
        } else {
            color_ = std::move(r.color);
            colorName_.clear();
            if (!wantGene_.isEmpty()) {
                if (const int g = geneIndex(wantGene_); g >= 0) colorName_ = geneText(g);
            } else {
                colorName_ = wantColumn_;
            }
            if (color_.size() == 0) colorName_.clear();
            highlight_ = -1;
        }
    }
    if (r.error == "canceled") r.error.clear();
    error_ = QString::fromStdString(r.error);
    // The boxes name the colour shown, also after a read that failed or was
    // canceled.
    if (!r.hasColor && running_.color) {
        const int g = colorName_.isEmpty() ? -1 : geneIndex(colorName_);
        const int c = column_->findText(colorName_);
        wantGene_ = c <= 0 && g >= 0 ? QString::fromStdString(fields_.genes[(size_t)g]) : QString();
        wantColumn_ = c > 0 ? colorName_ : QString();
    }
    column_->setCurrentIndex(!wantGene_.isEmpty() ? -1 : wantColumn_.isEmpty() ? 0 : column_->findText(wantColumn_));
    gene_->setText(wantGene_.isEmpty() ? QString() : colorName_);
    gene_->setCursorPosition(0);
    showLegend();
    recolor();
    canvas_->setMessage(error_);
    emit statusChanged();
}

void EmbeddingView::onFields() {
    for (int i = 0; i < 2; ++i) {
        axis_[i]->clear();
        for (const auto& [c, n] : fields_.axes) axis_[i]->addItem(QString::fromStdString(n));
        const int at = axis_[i]->findText(i ? wantY_ : wantX_);
        axis_[i]->setCurrentIndex(at >= 0 ? at : i);
        axis_[i]->setEnabled(true);
        (i ? wantY_ : wantX_) = axis_[i]->currentText();
    }
    column_->clear();
    column_->addItem(tr("(one colour)"));
    for (const auto& n : fields_.obs) column_->addItem(QString::fromStdString(n));
    column_->setEnabled(!fields_.obs.empty());
    const bool genes = !fields_.genes.empty();
    gene_->setVisible(genes);
    geneLabel_->setVisible(genes);
    gene_->setEnabled(genes);
    if (genes) {
        QStringList names;
        names.reserve((qsizetype)fields_.genes.size());
        for (int g = 0; g < (int)fields_.genes.size(); ++g) names << geneText(g);
        auto* done = new QCompleter(new QStringListModel(names, gene_), gene_);
        done->setCaseSensitivity(Qt::CaseInsensitive);
        done->setFilterMode(Qt::MatchContains);
        done->setMaxVisibleItems(12);
        gene_->setCompleter(done);
    }
}

// The colours, the drawing order and the names from color_ and highlight_.
void EmbeddingView::recolor() {
    const size_t n = canvas_->xs().size();
    std::vector<QRgb> rgb(n);
    std::vector<uint32_t> order(n);
    std::iota(order.begin(), order.end(), 0U);
    std::vector<PointCanvas::Name> names;
    const bool night = dark();
    const QRgb grey = night ? 0xff4a4a4a : 0xffd9d9d9;
    if (color_.size() != n || n == 0) {
        std::fill(rgb.begin(), rgb.end(), levelColor(0, night));
    } else if (color_.categorical) {
        const size_t levels = color_.levels.size();
        std::vector<QRgb> of(levels);
        for (size_t l = 0; l < levels; ++l)
            of[l] = highlight_ < 0 || (size_t)highlight_ == l ? levelColor(l, night) : grey;
        for (size_t i = 0; i < n; ++i) rgb[i] = color_.code[i] == PlotColumn::kMissing ? grey : of[color_.code[i]];
        // A file in the order of its samples would put the last one on top:
        // a fixed shuffle. Grey points stay below.
        size_t step = (size_t)((double)n * 0.6180339887) | 1U;
        while (std::gcd(step, n) != 1) step += 2;
        for (size_t i = 0, at = 0; i < n; ++i, at = (at + step) % n) order[i] = (uint32_t)at;
        std::stable_partition(order.begin(), order.end(), [&](uint32_t i) { return rgb[i] == grey; });
        if (namesBox_->isChecked() && levels <= 60) {
            std::vector<std::vector<uint32_t>> in(levels);
            for (size_t i = 0; i < n; ++i)
                if (color_.code[i] != PlotColumn::kMissing && std::isfinite(canvas_->xs()[i]) &&
                    std::isfinite(canvas_->ys()[i]))
                    in[color_.code[i]].push_back((uint32_t)i);
            const auto median = [](std::vector<uint32_t>& v, const std::vector<float>& of_) {
                const auto mid = v.begin() + (long)(v.size() / 2);
                std::nth_element(v.begin(), mid, v.end(), [&](uint32_t a, uint32_t b) { return of_[a] < of_[b]; });
                return (double)of_[*mid];
            };
            for (size_t l = 0; l < levels; ++l) {
                if (in[l].empty() || (highlight_ >= 0 && (size_t)highlight_ != l)) continue;
                const double x = median(in[l], canvas_->xs()), y = median(in[l], canvas_->ys());
                names.push_back({QString::fromStdString(color_.levels[l]), {x, y}, (qint64)in[l].size()});
            }
            std::stable_sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return a.count > b.count; });
        }
    } else {
        // Low values first, so that the few cells with a gene are seen. The
        // scale ends at the 99.5th percentile: one outlier leaves the rest
        // their colours.
        std::vector<float> v;
        v.reserve(n);
        for (const float f : color_.value) if (std::isfinite(f)) v.push_back(f);
        double lo = 0, hi = 0, top = 0;
        if (!v.empty()) {
            const auto [a, b] = std::minmax_element(v.begin(), v.end());
            lo = *a;
            top = *b;
            const auto at = v.begin() + (long)((double)(v.size() - 1) * 0.995);
            std::nth_element(v.begin(), at, v.end());
            hi = *at > lo ? *at : top;
        }
        for (size_t i = 0; i < n; ++i) {
            const float f = color_.value[i];
            rgb[i] = !std::isfinite(f) ? grey : viridis(hi > lo ? (f - lo) / (hi - lo) : 0);
        }
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            const float x = color_.value[a], y = color_.value[b];
            if (!std::isfinite(x) || !std::isfinite(y)) return !std::isfinite(x) && std::isfinite(y);
            return x < y;
        });
        scaleBar_->set(colorName_, lo, hi, hi < top, (qint64)(n - v.size()));
    }
    canvas_->setColors(std::move(rgb), std::move(order));
    canvas_->setNames(std::move(names));
}

void EmbeddingView::showLegend() {
    legend_->clear();
    const bool any = color_.size() != 0;
    side_->setVisible(any);
    side_->setCurrentIndex(!any ? 0 : color_.categorical ? 1 : 2);
    if (!any || !color_.categorical) return;
    const auto swatch = [this](QRgb c) {
        QPixmap p(12, 12);
        p.fill(Qt::transparent);
        QPainter g(&p);
        g.setRenderHint(QPainter::Antialiasing);
        g.setPen(palette().color(QPalette::Mid));
        g.setBrush(QColor(c));
        g.drawEllipse(1, 1, 10, 10);
        return QIcon(p);
    };
    qint64 named = 0;
    for (size_t l = 0; l < color_.levels.size(); ++l) {
        named += color_.counts[l];
        const QString name = QString::fromStdString(color_.levels[l]);
        auto* it = new QListWidgetItem(swatch(levelColor(l, dark())),
                                       name + QStringLiteral("  ") + QLocale().toString((qint64)color_.counts[l]), legend_);
        it->setData(Qt::UserRole, (int)l);
        it->setToolTip(name);
    }
    if (const qint64 left = (qint64)color_.size() - named; left > 0) {
        auto* it = new QListWidgetItem(tr("no value  %1").arg(QLocale().toString(left)), legend_);
        it->setFlags(Qt::NoItemFlags);
    }
}

QString EmbeddingView::cellText(qint64 cell) const {
    QStringList lines;
    if (fields_.cells) {
        int64_t at = cell;
        for (const auto& a : fields_.cells->chunks()) {
            if (at < a->length()) { lines << QString::fromStdString(cell_to_string(*a, at)); break; }
            at -= a->length();
        }
    } else {
        lines << tr("row %1").arg(QLocale().toString(cell));
    }
    if (color_.size() == canvas_->xs().size() && color_.size() > 0) {
        const size_t i = (size_t)cell;
        const QString v = color_.categorical
            ? (color_.code[i] == PlotColumn::kMissing ? tr("no value") : QString::fromStdString(color_.levels[color_.code[i]]))
            : (std::isfinite(color_.value[i]) ? number(color_.value[i]) : tr("no value"));
        lines << colorName_ + QStringLiteral(": ") + v;
    }
    return lines.join(QLatin1Char('\n'));
}

// ── Self-test ────────────────────────────────────────────────────────────────

void EmbeddingView::highlightForTest(int level) {
    if (auto* it = legend_->item(level)) emit legend_->itemClicked(it);
}

QString EmbeddingView::describeForTest() const {
    QString s = QStringLiteral("cells=%1 axes=%2,%3 columns=%4 genes=%5")
                    .arg(canvas_->xs().size()).arg(axis_[0]->currentText(), axis_[1]->currentText())
                    .arg(fields_.obs.size()).arg(fields_.genes.size());
    s += QStringLiteral(" colour=%1").arg(colorName_.isEmpty() ? QStringLiteral("-") : colorName_);
    if (color_.size() && color_.categorical) {
        QStringList l;
        for (size_t i = 0; i < color_.levels.size(); ++i)
            l << QStringLiteral("%1:%2").arg(QString::fromStdString(color_.levels[i])).arg(color_.counts[i]);
        s += QStringLiteral(" levels=") + l.join(QLatin1Char(','));
    } else if (color_.size()) {
        QStringList l;
        for (size_t i = 0; i < std::min<size_t>(color_.size(), 8); ++i) l << QString::number(color_.value[i]);
        s += QStringLiteral(" values=") + l.join(QLatin1Char(','));
    }
    if (!error_.isEmpty()) s += QStringLiteral(" error=") + error_;
    return s;
}
