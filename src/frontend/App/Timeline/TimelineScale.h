#pragma once

#include <algorithm>
#include <cmath>

// Where a frame lies on screen, from the whole of a film in one window down to
// single samples. The zoom runs evenly for the eye (a step is a factor), and
// frames are placed with double precision, so the frame a zoom turns around
// stays exactly where it is.
struct TimelineScale {
    static constexpr double Maximum = 160.0; // px per frame: about 12 samples a pixel
    static constexpr double Initial = 3.0;
    static constexpr double Step = 1.25;    // of a button or a notch of the wheel
    static constexpr double FitMargin = 0.90;

    double pixelsPerFrame = Initial;
    double scroll = 0.0; // px of the timeline left of the view

    // The zoom that shows all of `frames` in `width` px.
    static double fit(int width, int frames) noexcept {
        return std::min(Maximum, FitMargin * std::max(width, 1) / std::max(frames, 1));
    }
    // The smallest zoom: everything fits; a short timeline still gets room.
    static double minimum(int width, int frames) noexcept { return std::min(1.0, fit(width, frames)); }

    // px from the left edge of the view.
    double at(double frame) const noexcept { return frame * pixelsPerFrame - scroll; }
    double frameAt(double x) const noexcept { return (x + scroll) / pixelsPerFrame; }

    // To `zoom`, with what lies at `x` staying there. The left end of the
    // timeline stops the view before that.
    void zoomTo(double zoom, double x) noexcept {
        const double frame = frameAt(x);
        pixelsPerFrame = zoom;
        scroll = std::max(0.0, frame * zoom - x);
    }

    // Slider position 0..1 of a zoom and back: logarithmic.
    static double position(double zoom, double minimum) noexcept {
        return std::clamp(std::log(zoom / minimum) / std::log(Maximum / minimum), 0.0, 1.0);
    }
    static double zoomAt(double position, double minimum) noexcept {
        return minimum * std::pow(Maximum / minimum, std::clamp(position, 0.0, 1.0));
    }
};
