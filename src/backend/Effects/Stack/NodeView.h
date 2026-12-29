#pragma once

#include "EffectStack.h"

#include "AlphaState.h"

#include <QString>

#include <memory>
#include <vector>

// The Node Viewer of the Effects page (the second viewport next to the
// render output): a node dragged out of the clip graph is shown there with
// its picture, its tool UI (mask handles, tracker overlays) and its state.
// This is the part without widgets: what to show and the info lines, from
// the graph alone, so it is testable and the UI stays a thin view.
//
// What a node shows:
//   - picture nodes (2D effects, masks, Merge, media nodes, Render 3D): their
//     own output: the graph with Media Out moved onto the node (`graph`),
//     compiled like the clip's (EffectStack::chain), never the grade or the
//     fades of the clip;
//   - Media In: the clip as decoded; Media Out: the graph's output;
//   - 3D nodes (Scene stream): their scene in the 3D view
//     (EffectStack::sceneOfNode);
//   - trackers (Camera Tracker (2D) / (3D), data streams): the footage they
//     analyse (TrackSource: what feeds their Source input, open = Media In)
//     with their overlay; the Math node (a curve) shows
//     nothing but its info.
struct NodeView {
    enum class Content { Picture, Scene, Nothing };
    Content content = Content::Nothing;
    int node = EffectStack::Unconnected;       // the viewed endpoint
    int pictureOf = EffectStack::Unconnected;  // whose picture `graph` puts out
    EffectStack graph;                         // Picture: Media Out on `pictureOf`
    QString note;                              // why it is not the node's own picture, or why nothing
};

NodeView viewNode(const EffectStack& stack, int endpoint);

// The node's state in "label: value" lines, at the frame of `context`:
// name and type, bypass, whether it is rendered, every input (source or
// open), keyframes (and a key here), the picture state of the view, and
// for trackers their analysis (range, solved frames, error, lens, this
// frame's status). Empty for an endpoint the stack does not hold.
struct NodeInfoLine {
    QString label;
    QString value;
    bool operator==(const NodeInfoLine& o) const { return label == o.label && value == o.value; }
    bool operator!=(const NodeInfoLine& o) const { return !(*this == o); }
};
std::vector<NodeInfoLine> nodeInfo(const EffectStack& stack, int endpoint, const EffectContext& context,
                                   const FootageAlpha& alpha = {});

// The name of an endpoint as the graph shows it ("Media In", "Media Out",
// the effect's name).
QString endpointName(const EffectStack& stack, int endpoint);
