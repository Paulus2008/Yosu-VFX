#include "ViewportOverlay.h"

#include <algorithm>

std::vector<float> viewportOverlayLines(const ViewportOverlaySettings& settings) {
    std::vector<float> lines;
    const auto line = [&lines](float x0, float y0, float z0, float x1, float y1, float z1, float r, float g,
                               float b) {
        lines.insert(lines.end(), {x0, y0, z0, r, g, b, x1, y1, z1, r, g, b});
    };
    const int half = std::clamp(settings.gridHalfLines, 1, 500);
    const float spacing = settings.gridSpacing > 0.0F ? settings.gridSpacing : 1.0F;
    const float extent = static_cast<float>(half) * spacing;
    if (settings.grid) {
        constexpr float grey = 0.18F; // linear: a mid-dark grey after the view transform
        for (int i = -half; i <= half; ++i) {
            if (i == 0 && settings.axes) {
                continue; // the axes draw these two lines
            }
            const float p = static_cast<float>(i) * spacing;
            line(p, 0.0F, -extent, p, 0.0F, extent, grey, grey, grey);
            line(-extent, 0.0F, p, extent, 0.0F, p, grey, grey, grey);
        }
    }
    if (settings.axes) {
        line(0.0F, 0.0F, 0.0F, extent, 0.0F, 0.0F, 0.8F, 0.05F, 0.05F);
        line(0.0F, 0.0F, 0.0F, 0.0F, extent, 0.0F, 0.05F, 0.8F, 0.05F);
        line(0.0F, 0.0F, 0.0F, 0.0F, 0.0F, extent, 0.05F, 0.15F, 0.9F);
    }
    return lines;
}
