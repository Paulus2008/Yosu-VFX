#pragma once

#include "backend/Effects/Roto/RotoStroke.h"

#include <memory>
#include <optional>

class BezierOverlay;
class EffectsPanel;
class PaintOverlay;
class ViewerOverlay;
class ViewerTools;

// Editing a Roto or RotoPaint node in the viewer: its overlay, fed from the
// node on the Effects page and from the viewer tools, and the edits back into
// the node.
class RotoEditor final {
public:
    RotoEditor(EffectsPanel& panel, ViewerTools& tools);

    // The overlay of node `index`, up to date; null if it is none of these. A
    // running drag goes on.
    std::shared_ptr<ViewerOverlay> overlayFor(int index);
    void reset();

private:
    std::shared_ptr<ViewerOverlay> shapes(int index);
    std::shared_ptr<ViewerOverlay> strokes(int index);

    EffectsPanel& panel_;
    ViewerTools& tools_;
    std::shared_ptr<BezierOverlay> bezier_;
    std::shared_ptr<PaintOverlay> paint_;
    std::optional<RotoStroke::Tool> brushTool_;
    int node_ = 0;
};
