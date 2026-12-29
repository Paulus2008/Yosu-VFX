#include "NodeView.h"

#include "AlphaState.h"
#include "TrackSource.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Tracking/Camera/CameraTrackData.h"

#include <QCoreApplication>

#include <algorithm>

namespace {

QString text(const char* source) {
    return QCoreApplication::translate("NodeView", source);
}

const EffectInstance* instanceOf(const EffectStack& stack, int endpoint) {
    const int index = stack.indexOfNode(endpoint);
    return index >= 0 ? &stack.instances()[static_cast<std::size_t>(index)] : nullptr;
}

const EffectDefinition* definitionOf(const EffectStack& stack, int endpoint) {
    const EffectInstance* node = instanceOf(stack, endpoint);
    return node ? EffectCatalog::instance().find(node->effectId) : nullptr;
}

QString streamName(EffectStream stream) {
    switch (stream) {
    case EffectStream::Image:
        return text("picture");
    case EffectStream::Mask:
        return text("mask");
    case EffectStream::Deep:
        return text("deep picture");
    case EffectStream::Curve:
        return text("curve");
    case EffectStream::Transform:
        return text("motion");
    case EffectStream::Scene:
        return text("3D scene");
    case EffectStream::CameraTrack:
        return text("camera track");
    case EffectStream::Particles:
        return text("particles");
    case EffectStream::Volume:
        return text("volume");
    case EffectStream::Rigid:
        return text("rigid bodies");
    case EffectStream::Liquid:
        return text("liquid");
    case EffectStream::Deformable:
        return text("deformables");
    case EffectStream::Field:
        return text("field");
    }
    return {};
}

// The graph with Media Out on `endpoint` (a picture), or nothing.
bool pictureGraph(const EffectStack& stack, int endpoint, EffectStack* graph) {
    *graph = stack;
    return endpoint == EffectStack::MediaOut || graph->connect(endpoint, EffectStack::MediaOut);
}

void cameraTrackLines(const CameraTrackAnalysis& analysis, std::int64_t frame, std::vector<NodeInfoLine>* lines) {
    const CameraTrackData& solve = analysis.solve;
    if (solve.isEmpty()) {
        lines->push_back({text("Analysis"), text("%1 frames tracked, not solved").arg(analysis.features.frames.size())});
        return;
    }
    lines->push_back({text("Analysis"), text("%1 of %2 frames solved, %3 segment(s)")
                                            .arg(solve.solvedFrames())
                                            .arg(solve.frames.size())
                                            .arg(solve.segments.size())});
    lines->push_back({text("Error"), text("%1 px (reprojection), %2 points").arg(solve.error, 0, 'f', 2).arg(solve.points.size())});
    QString lens = text("%1 mm").arg(solve.lens.focalMm, 0, 'f', 2);
    if (solve.lens.k1 != 0.0 || solve.lens.k2 != 0.0 || solve.lens.p1 != 0.0 || solve.lens.p2 != 0.0) {
        lens += text(", k1 %1, k2 %2, p1 %3, p2 %4")
                    .arg(solve.lens.k1, 0, 'f', 4)
                    .arg(solve.lens.k2, 0, 'f', 4)
                    .arg(solve.lens.p1, 0, 'f', 4)
                    .arg(solve.lens.p2, 0, 'f', 4);
    }
    lines->push_back({text("Lens"), lens});
    const CameraTrackFrame* here = solve.at(frame);
    QString status;
    if (!here) {
        status = text("outside the analyzed range");
    } else if (here->solved()) {
        status = text("solved, error %1 px, %2 tracks, confidence %3")
                     .arg(here->error, 0, 'f', 2)
                     .arg(here->tracks)
                     .arg(here->confidence, 0, 'f', 2);
    } else if (here->flags & CameraTrackFlags::SceneCut) {
        status = text("gap: scene cut");
    } else if (here->flags & CameraTrackFlags::Dark) {
        status = text("gap: too dark");
    } else if (here->flags & CameraTrackFlags::Blurred) {
        status = text("gap: blurred");
    } else if (here->flags & CameraTrackFlags::FewFeatures) {
        status = text("gap: too few features");
    } else {
        status = text("gap: not solved");
    }
    lines->push_back({text("This frame"), status});
}

void motionTrackLines(const MotionTrack& track, std::int64_t frame, std::vector<NodeInfoLine>* lines) {
    lines->push_back({text("Analysis"), text("frames %1 to %2 (%3 samples)")
                                            .arg(track.firstFrame())
                                            .arg(track.lastFrame())
                                            .arg(track.samples.size())});
    const TrackSample* sample = track.at(frame);
    lines->push_back({text("This frame"),
                      sample ? text("confidence %1, %2 of %3 vectors agree")
                                   .arg(sample->confidence, 0, 'f', 2)
                                   .arg(sample->inliers)
                                   .arg(sample->vectors)
                             : text("not analyzed")});
}

} // namespace

QString endpointName(const EffectStack& stack, int endpoint) {
    if (endpoint == EffectStack::MediaIn) {
        return text("Media In");
    }
    if (endpoint == EffectStack::MediaOut) {
        return text("Media Out");
    }
    const EffectDefinition* definition = definitionOf(stack, endpoint);
    return definition ? definition->name() : text("(unknown node)");
}

NodeView viewNode(const EffectStack& stack, int endpoint) {
    NodeView view;
    view.node = endpoint;
    if (endpoint == EffectStack::MediaIn || endpoint == EffectStack::MediaOut) {
        view.pictureOf = endpoint;
        if (pictureGraph(stack, endpoint, &view.graph)) {
            view.content = NodeView::Content::Picture;
        }
        if (endpoint == EffectStack::MediaIn) {
            view.note = text("The clip as decoded, before any node.");
        }
        return view;
    }
    const EffectDefinition* definition = definitionOf(stack, endpoint);
    if (!definition) {
        view.note = text("This node is not in the graph.");
        return view;
    }
    switch (stack.streamOf(endpoint)) {
    case EffectStream::Image:
    case EffectStream::Mask:
    case EffectStream::Deep:
        view.pictureOf = endpoint;
        if (pictureGraph(stack, endpoint, &view.graph)) {
            view.content = NodeView::Content::Picture;
        }
        break;
    case EffectStream::Scene:
        view.content = NodeView::Content::Scene;
        view.note = text("A 3D node: its scene in the 3D view (Render 3D makes it a picture).");
        break;
    case EffectStream::Transform:
    case EffectStream::CameraTrack:
        // A tracker puts out data: the footage it analyses (TrackSource),
        // with the tracker's overlay on it.
        if (const TrackSource source = trackSource(stack, endpoint); source.kind != TrackSource::Kind::None) {
            view.pictureOf = source.footage;
            if (pictureGraph(stack, source.footage, &view.graph)) {
                view.content = NodeView::Content::Picture;
            }
            view.note = text("%1 puts out %2, no picture: the footage it analyses, with its overlay.")
                            .arg(definition->name(), streamName(definition->outputStream()));
        } else {
            view.note = text("%1 has no footage to analyze: %2.").arg(definition->name(), source.reason);
        }
        break;
    case EffectStream::Particles:
    case EffectStream::Volume:
    case EffectStream::Rigid:
    case EffectStream::Liquid:
    case EffectStream::Deformable:
    case EffectStream::Field:
        view.note = text("%1 is a step of a simulation: its container shows the result.").arg(definition->name());
        break;
    case EffectStream::Curve:
        view.note = text("%1 puts out a curve, no picture: it shapes the Falloff of a mask.").arg(definition->name());
        break;
    }
    return view;
}

std::vector<NodeInfoLine> nodeInfo(const EffectStack& stack, int endpoint, const EffectContext& context,
                                   const FootageAlpha& alpha) {
    std::vector<NodeInfoLine> lines;
    const bool pool = endpoint == EffectStack::MediaIn || endpoint == EffectStack::MediaOut;
    const EffectInstance* node = instanceOf(stack, endpoint);
    if (!pool && !node) {
        return lines;
    }
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    lines.push_back({text("Node"), pool ? endpointName(stack, endpoint)
                                        : text("%1 (#%2)").arg(endpointName(stack, endpoint)).arg(endpoint)});
    if (definition) {
        lines.push_back({text("Output"), streamName(definition->outputStream())});
        lines.push_back({text("State"), node->enabled ? text("on") : text("bypassed")});
        const int index = stack.indexOfNode(endpoint);
        lines.push_back({text("Rendered"), stack.isRendered(index) ? text("yes, on the path into Media Out")
                                                                   : text("no, not on the path into Media Out")});
    }
    for (const EffectPort& port : stack.portsOf(endpoint)) {
        const int source = stack.sourceOf(endpoint, port.index);
        lines.push_back({text("Input %1").arg(port.label),
                         source == EffectStack::Unconnected
                             ? (port.required ? text("open (required)") : text("open"))
                             : endpointName(stack, source)});
    }
    if (node) {
        const std::vector<std::int64_t> keys = node->animation.keyFrames();
        if (!keys.empty()) {
            const bool here = std::find(keys.begin(), keys.end(), context.sourceFrame) != keys.end();
            lines.push_back({text("Keyframes"), here ? text("%1, one at this frame").arg(keys.size())
                                                     : text("%1").arg(keys.size())});
        }
        if (definition && (definition->outputStream() == EffectStream::Transform ||
                           definition->outputStream() == EffectStream::CameraTrack)) {
            lines.push_back({text("Source"), trackSource(stack, endpoint, context.sourceFrame).describe()});
        }
        if (node->cameraTrack) {
            cameraTrackLines(*node->cameraTrack, context.sourceFrame, &lines);
        } else if (node->track && !node->track->isEmpty()) {
            motionTrackLines(*node->track, context.sourceFrame, &lines);
        } else if (definition && (definition->outputStream() == EffectStream::Transform ||
                                  definition->outputStream() == EffectStream::CameraTrack)) {
            lines.push_back({text("Analysis"), text("not analyzed yet (select the node, then Analyze)")});
        }
    }
    if (!definition || !isDataStream(definition->outputStream())) {
        lines.push_back({text("Alpha"), alphaModeAt(stack, endpoint, alpha) == AlphaMode::Premultiplied
                                            ? text("premultiplied")
                                            : text("straight")});
        for (const AlphaWarning& warning : alphaWarnings(stack, alpha)) {
            if (warning.node == endpoint) {
                lines.push_back({text("Warning"), warning.text});
            }
        }
    }
    lines.push_back({text("Frame"), text("%1 (clip source frame)").arg(context.sourceFrame)});
    const NodeView view = viewNode(stack, endpoint);
    if (view.content == NodeView::Content::Picture) {
        int open = EffectStack::Unconnected;
        const EffectStack::OutputState state = view.graph.outputState(&open);
        lines.push_back({text("Picture"),
                         state == EffectStack::OutputState::Connected
                             ? text("complete")
                             : text("transparent: %1 has an open required input").arg(endpointName(stack, open))});
    }
    return lines;
}
