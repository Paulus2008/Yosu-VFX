#pragma once

#include "backend/Audio/Dsp/ParametricEq.h"
#include "backend/Audio/Meter/SpectrumAnalyzer.h"

#include <QPolygonF>
#include <QWidget>

#include <functional>
#include <vector>

// The six bands of an equalizer as a curve over the running spectrum of what
// is heard. Drag a point: frequency and gain; wheel over it: Q, or the slope of
// a cut; double click: band on or off. Alt while dragging plays only what the
// band works on. A view only: it reports what the mouse wants.
class EqCurveView final : public QWidget {
public:
    using ChangedHandler = std::function<void(const EqSettings&)>;

    explicit EqCurveView(QWidget* parent = nullptr);

    void setSettings(const EqSettings& settings);
    void setBand(int band); // the chosen one
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
    void setBandHandler(std::function<void(int band)> handler) { bandHandler_ = std::move(handler); }
    // band -1: everything is heard again.
    void setAuditionHandler(std::function<void(int band)> handler) { auditionHandler_ = std::move(handler); }

    // New samples of the signal; none let the picture fall. ~30 Hz.
    void addSamples(const float* samples, int frames, int sampleRate);
    void clearSpectrum();

    QPointF pointOf(int band) const; // pixel, for tests too

    QSize sizeHint() const override { return {420, 200}; }
    QSize minimumSizeHint() const override { return {220, 110}; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    double xOf(double hz) const;
    double hzAt(double x) const;
    double yOf(double gainDb) const;
    double gainAt(double y) const;
    int bandAt(const QPointF& pixel) const; // -1: none
    void changeBand(int band, const EqBand& value);
    void audition(int band);
    void updateCurve();

    EqSettings settings_;
    int band_ = 1;
    int sampleRate_ = 48000;
    QPolygonF curve_;                // of settings_, at this size
    SpectrumAnalyzer analyzer_;
    std::vector<float> spectrum_;    // dBFS per pixel column
    bool sounding_ = false;          // the spectrum shows something
    bool dragging_ = false;
    QPointF grab_;                   // point minus mouse at the press
    int auditioned_ = -1;
    ChangedHandler changedHandler_;
    std::function<void(int)> bandHandler_;
    std::function<void(int)> auditionHandler_;
};
