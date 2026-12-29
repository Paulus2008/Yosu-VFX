#pragma once

#include "backend/Color/Signal/VideoScopes.h"

#include <QImage>
#include <QWidget>

// Draws one scope of a VideoScopes measurement: luma waveform, RGB parade, histogram,
// vectorscope (75 % bar targets, skin tone line) or CIE 1931 chromaticity (spectral
// locus, gamut triangles). The graticule has the units of the measured scale: per
// cent, nits or multiples of white. Background and graticule come from the palette;
// only the traces have own colours.
class ScopeView final : public QWidget {
public:
    enum class Kind { Waveform, Parade, Histogram, Vectorscope, Chromaticity };

    explicit ScopeView(QWidget* parent = nullptr);

    void setKind(Kind kind);
    void setScopes(VideoScopes scopes);
    const VideoScopes& scopes() const { return scopes_; }
    void clear() { setScopes({}); }

    QSize sizeHint() const override { return {360, 200}; }
    QSize minimumSizeHint() const override { return {160, 90}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void rebuildTrace();
    void paintLevels(QPainter& painter, const QRect& plot, int labelWidth) const;
    void paintHistogram(QPainter& painter, const QRect& plot) const;
    void paintVectorscope(QPainter& painter, const QRectF& plot) const;
    void paintChromaticity(QPainter& painter, const QRectF& plot) const;

    Kind kind_ = Kind::Waveform;
    VideoScopes scopes_;
    QImage trace_; // of all but the histogram, stretched into the plot
};
