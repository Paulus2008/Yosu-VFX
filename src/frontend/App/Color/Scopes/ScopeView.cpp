#include "ScopeView.h"

#include "App/Theme/UiMetrics.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace {

constexpr int Levels = VideoScopes::Levels;
constexpr int Plane = VideoScopes::Plane;

constexpr QRgb LumaTrace = qRgb(200, 235, 200);
constexpr QRgb ChannelTraces[3] = {qRgb(255, 90, 80), qRgb(90, 220, 110), qRgb(90, 150, 255)};

struct Mark {
    float place; // 0..1 of the scale
    QString text;
};

// The lines of a scale, from the bottom.
std::vector<Mark> marksOf(const ScopeSetup& setup) {
    std::vector<Mark> marks;
    if (setup.scale == ScopeScale::Code) {
        for (int percent = 0; percent <= 100; percent += 25) {
            marks.push_back({setup.place(static_cast<float>(percent) / 100.0F), QString::number(percent)});
        }
        return marks;
    }
    const std::vector<float> nits = setup.scale == ScopeScale::Pq    ? std::vector<float>{0, 1, 10, 100, 1000, 4000, 10000}
                                    : setup.scale == ScopeScale::Hlg ? std::vector<float>{0, 10, 50, 203, 500, 1000}
                                                                     : std::vector<float>{0, 1, 18, 100, 1000, 10000, 100000, 1000000};
    for (const float value : nits) {
        // ACEScct: scene light, 1 = white.
        marks.push_back({setup.placeOfLight(value / VideoSignal::WhiteNits),
                         setup.scale == ScopeScale::AcesCct ? QString::number(value / 100.0F) : QString::number(value)});
    }
    return marks;
}

// Brightness of one cell: grows with its share of `full` (square root, so thin
// traces stay visible).
QRgb cell(std::uint32_t count, double full, QRgb color) {
    if (count == 0) {
        return 0;
    }
    const int alpha = std::clamp(static_cast<int>(std::sqrt(count / full) * 255.0), 24, 255);
    return qPremultiply(qRgba(qRed(color), qGreen(color), qBlue(color), alpha));
}

void paintColumns(QImage* image, const VideoScopes& scopes, int channel, int left, QRgb color) {
    const double full = std::max(static_cast<double>(scopes.pixels()) / scopes.columns * 0.04, 1.0);
    for (int level = 0; level < Levels; ++level) {
        auto* row = reinterpret_cast<QRgb*>(image->scanLine(Levels - 1 - level)) + left;
        for (int column = 0; column < scopes.columns; ++column) {
            row[column] = cell(scopes.column(channel, column)[level], full, color);
        }
    }
}

QImage planeTrace(const std::uint32_t* counts, std::uint32_t pixels) {
    QImage image(Plane, Plane, QImage::Format_ARGB32_Premultiplied);
    const double full = std::max(pixels * 0.0005, 1.0);
    for (int y = 0; y < Plane; ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < Plane; ++x) {
            row[x] = cell(counts[y * Plane + x], full, LumaTrace);
        }
    }
    return image;
}

QString percent(float share) { return QStringLiteral("%1 %").arg(static_cast<double>(share) * 100.0, 0, 'f', 1); }

// CIE 1931 2 degree observer, 400..700 nm.
constexpr float Locus[][2] = {
    {0.1733F, 0.0048F}, {0.1714F, 0.0051F}, {0.1644F, 0.0109F}, {0.1566F, 0.0177F}, {0.1440F, 0.0297F}, {0.1241F, 0.0578F},
    {0.0913F, 0.1327F}, {0.0687F, 0.2007F}, {0.0454F, 0.2950F}, {0.0235F, 0.4127F}, {0.0082F, 0.5384F}, {0.0039F, 0.6548F},
    {0.0139F, 0.7502F}, {0.0389F, 0.8120F}, {0.0743F, 0.8338F}, {0.1142F, 0.8262F}, {0.1547F, 0.8059F}, {0.1929F, 0.7816F},
    {0.2296F, 0.7543F}, {0.2658F, 0.7243F}, {0.3016F, 0.6923F}, {0.3373F, 0.6589F}, {0.3731F, 0.6245F}, {0.4087F, 0.5896F},
    {0.4441F, 0.5547F}, {0.4788F, 0.5202F}, {0.5125F, 0.4866F}, {0.5448F, 0.4544F}, {0.5752F, 0.4242F}, {0.6029F, 0.3965F},
    {0.6270F, 0.3725F}, {0.6482F, 0.3514F}, {0.6658F, 0.3340F}, {0.6915F, 0.3083F}, {0.7079F, 0.2920F}, {0.7190F, 0.2809F},
    {0.7260F, 0.2740F}, {0.7347F, 0.2653F}};

} // namespace

ScopeView::ScopeView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("scopeView"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void ScopeView::setKind(Kind kind) {
    if (kind == kind_) {
        return;
    }
    kind_ = kind;
    rebuildTrace();
    update();
}

void ScopeView::setScopes(VideoScopes scopes) {
    if (scopes.isEmpty() && scopes_.isEmpty()) {
        return;
    }
    scopes_ = std::move(scopes);
    rebuildTrace();
    update();
}

void ScopeView::rebuildTrace() {
    trace_ = QImage();
    if (scopes_.isEmpty() || kind_ == Kind::Histogram) {
        return;
    }
    if (kind_ == Kind::Vectorscope || kind_ == Kind::Chromaticity) {
        trace_ = planeTrace(kind_ == Kind::Vectorscope ? scopes_.vectorscope() : scopes_.chromaticity(), scopes_.pixels());
        return;
    }
    const int columns = scopes_.columns;
    const bool parade = kind_ == Kind::Parade;
    // Parade: R | G | B side by side, a small gap between them.
    const int gap = std::max(2, columns / 40);
    trace_ = QImage(parade ? columns * 3 + gap * 2 : columns, Levels, QImage::Format_ARGB32_Premultiplied);
    trace_.fill(Qt::transparent);
    if (!parade) {
        paintColumns(&trace_, scopes_, VideoScopes::Luma, 0, LumaTrace);
    }
    for (int channel = 0; parade && channel < 3; ++channel) {
        paintColumns(&trace_, scopes_, channel, channel * (columns + gap), ChannelTraces[channel]);
    }
}

void ScopeView::paintLevels(QPainter& painter, const QRect& plot, int labelWidth) const {
    const int line = fontMetrics().height();
    int free = plot.bottom() + line; // labels that would touch the one below are left out
    for (const Mark& mark : marksOf(scopes_.setup)) {
        const int y = plot.bottom() - static_cast<int>(std::lround(plot.height() * mark.place));
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawLine(plot.left(), y, plot.right(), y);
        if (y + line / 2 <= free) {
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(QRect(0, y - line / 2, labelWidth - 4, line), Qt::AlignRight | Qt::AlignVCenter, mark.text);
            free = y - line / 2;
        }
    }
}

void ScopeView::paintHistogram(QPainter& painter, const QRect& plot) const {
    // Levels run from left to right. Normalised to the highest bin inside the range,
    // so a large clipped spike at either end does not flatten the rest.
    std::uint32_t peak = 1;
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const auto& bins = scopes_.histogram[channel];
        peak = std::max(peak, *std::max_element(bins.begin() + 1, bins.end() - 1));
    }
    const int line = fontMetrics().height();
    int taken = -line;
    for (const Mark& mark : marksOf(scopes_.setup)) {
        const int x = plot.left() + static_cast<int>(std::lround(plot.width() * mark.place));
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawLine(x, plot.top(), x, plot.bottom());
        const int half = fontMetrics().horizontalAdvance(mark.text) / 2 + 2;
        if (x - half > taken) {
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(QRect(x - half, plot.top(), 2 * half, line), Qt::AlignCenter, mark.text);
            taken = x + half;
        }
    }
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Plus);
    for (std::size_t channel = 0; channel < 3; ++channel) {
        QPainterPath path(QPointF(plot.left(), plot.bottom()));
        for (int level = 0; level < Levels; ++level) {
            const double share = std::min(1.0, static_cast<double>(scopes_.histogram[channel][static_cast<std::size_t>(level)]) / peak);
            path.lineTo(plot.left() + plot.width() * (level + 0.5) / Levels, plot.bottom() - plot.height() * share);
        }
        path.lineTo(plot.right(), plot.bottom());
        path.closeSubpath();
        QColor fill(ChannelTraces[channel]);
        fill.setAlpha(110);
        painter.fillPath(path, fill);
    }
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
}

void ScopeView::paintVectorscope(QPainter& painter, const QRectF& plot) const {
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor grid = palette().color(QPalette::Mid);
    painter.setPen(grid);
    painter.drawEllipse(plot);
    painter.drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));
    painter.drawLine(QPointF(plot.center().x(), plot.top()), QPointF(plot.center().x(), plot.bottom()));
    // The line skin of any tone lies near: +I, 123 degrees.
    constexpr double Skin = 123.0 * 3.14159265358979 / 180.0;
    painter.setPen(QColor(230, 170, 130));
    painter.drawLine(plot.center(), plot.center() + QPointF(std::cos(Skin), -std::sin(Skin)) * plot.width() / 2.0);

    painter.drawImage(plot, trace_);

    // The colours of the 75 % bars, in the matrix of the signal.
    static constexpr struct {
        const char* name;
        float rgb[3];
    } Bars[] = {{"R", {0.75F, 0, 0}},     {"Mg", {0.75F, 0, 0.75F}}, {"B", {0, 0, 0.75F}},
                {"Cy", {0, 0.75F, 0.75F}}, {"G", {0, 0.75F, 0}},      {"Yl", {0.75F, 0.75F, 0}}};
    const VideoSignal::Weights weights = scopes_.setup.signal.weights();
    const double box = std::max(4.0, plot.width() * 0.03);
    const double line = fontMetrics().height();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    for (const auto& bar : Bars) {
        const QPointF at = plot.center() + QPointF(static_cast<double>(weights.cb(bar.rgb)), -static_cast<double>(weights.cr(bar.rgb))) * plot.width();
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawRect(QRectF(at.x() - box / 2, at.y() - box / 2, box, box));
        painter.drawText(QRectF(at.x() + box / 2 + 2, at.y() - line / 2, 2 * line, line), Qt::AlignLeft | Qt::AlignVCenter, QLatin1String(bar.name));
    }
}

void ScopeView::paintChromaticity(QPainter& painter, const QRectF& plot) const {
    painter.setRenderHint(QPainter::Antialiasing);
    const auto at = [&plot](double x, double y) {
        return QPointF(plot.left() + plot.width() * x / static_cast<double>(VideoScopes::CieWidth),
                       plot.bottom() - plot.height() * y / static_cast<double>(VideoScopes::CieHeight));
    };
    QPolygonF locus;
    for (const auto& point : Locus) {
        locus << at(static_cast<double>(point[0]), static_cast<double>(point[1]));
    }
    painter.setPen(palette().color(QPalette::Mid));
    painter.drawPolygon(locus);

    painter.drawImage(plot, trace_);

    const struct {
        SignalPrimaries primaries;
        const char* name;
        QColor color;
    } gamuts[] = {{SignalPrimaries::Rec709, "709", QColor(235, 200, 90)},
                  {SignalPrimaries::P3D65, "P3", QColor(120, 200, 230)},
                  {SignalPrimaries::Rec2020, "2020", QColor(210, 140, 230)}};
    const double line = fontMetrics().height();
    double legend = plot.top();
    for (const auto& gamut : gamuts) {
        const VideoSignal::Matrix m = VideoSignal::toXyz(gamut.primaries);
        QPolygonF triangle;
        for (std::size_t c = 0; c < 3; ++c) {
            const double sum = static_cast<double>(m[c] + m[3 + c] + m[6 + c]);
            triangle << at(static_cast<double>(m[c]) / sum, static_cast<double>(m[3 + c]) / sum);
        }
        painter.setPen(gamut.color);
        painter.drawPolygon(triangle);
        painter.drawText(QRectF(plot.right() - 4 * line, legend, 4 * line, line), Qt::AlignRight | Qt::AlignVCenter, QLatin1String(gamut.name));
        legend += line;
    }
    painter.setPen(palette().color(QPalette::WindowText));
    painter.drawEllipse(at(0.3127, 0.3290), 3.0, 3.0);
}

void ScopeView::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setFont(font());
    painter.fillRect(rect(), palette().color(QPalette::Base));
    const bool plane = kind_ == Kind::Vectorscope || kind_ == Kind::Chromaticity;
    const bool levels = kind_ == Kind::Waveform || kind_ == Kind::Parade;
    int labelWidth = 6;
    if (levels) {
        for (const Mark& mark : marksOf(scopes_.setup)) {
            labelWidth = std::max(labelWidth, UiMetrics::textWidth(font(), mark.text) + 8);
        }
    }
    QRect plot = rect().adjusted(labelWidth, 6, -6, -fontMetrics().height() - 6);
    if (plot.width() < 10 || plot.height() < 10) {
        return;
    }
    if (scopes_.isEmpty()) {
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(plot, Qt::AlignCenter, tr("No picture"));
        return;
    }
    if (plane) {
        const int edge = std::min(plot.width(), plot.height());
        const QRectF square(plot.left() + (plot.width() - edge) / 2.0, plot.top() + (plot.height() - edge) / 2.0, edge, edge);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        kind_ == Kind::Vectorscope ? paintVectorscope(painter, square) : paintChromaticity(painter, square);
        return;
    }
    if (kind_ == Kind::Histogram) {
        paintHistogram(painter, plot);
    } else {
        paintLevels(painter, plot, labelWidth);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(plot, trace_);
    }
    // Pixels at or beyond the ends of the signal (luma).
    painter.setPen(palette().color(QPalette::WindowText));
    painter.drawText(rect().adjusted(labelWidth, 0, -6, -2), Qt::AlignRight | Qt::AlignBottom,
                     tr("Clip  ▼ %1   ▲ %2").arg(percent(scopes_.clippedLow(VideoScopes::Luma)), percent(scopes_.clippedHigh(VideoScopes::Luma))));
}
