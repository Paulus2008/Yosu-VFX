#include "CameraTrackResults.h"

#include <optional>

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Tracking/Camera/CameraTrackBinding.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"
#include "backend/Tracking/Keys/TrackKeyWriter.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>
#include <memory>

namespace CameraTrackResults {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("CameraTrackResults", text);
}

int trackerIndex(const EffectStack& stack, int nodeId) {
    const int index = stack.indexOfNode(nodeId);
    return index >= 0 && isTracker3D(stack.instances()[static_cast<std::size_t>(index)]) ? index : -1;
}

std::vector<float> normalizedAt(const EffectInstance& node, std::int64_t frame) {
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    std::vector<float> values = node.valuesAt(frame);
    return definition ? definition->normalizedValues(values) : values;
}

CameraAlignSettings alignmentOf(const EffectInstance& node, std::int64_t frame) {
    const std::vector<float> values = normalizedAt(node, frame);
    return isObjectTracker(node) ? CameraTrackerSettings::alignObject(values) : CameraTrackerSettings::align(values);
}

// The lens and solve settings at `frame`: an Object Tracker's lens is that of
// the camera on its Camera input.
CameraSolveSettings solveSettings(const EffectStack& stack, const EffectInstance& node, std::int64_t frame,
                                  float pictureAspect) {
    CameraSolveSettings settings = CameraTrackerSettings::solve(normalizedAt(node, frame));
    if (!isObjectTracker(node) || node.second == EffectStack::Unconnected) {
        return settings;
    }
    EffectContext context;
    context.frame = frame;
    context.sourceFrame = frame;
    context.totalFrames = std::max<std::int64_t>(1, frame + 1);
    context.pictureAspect = pictureAspect;
    const std::shared_ptr<const SceneRecipe> recipe = stack.sceneOfNode(context, node.second);
    const SceneRecipeNode* camera = nullptr;
    for (std::size_t i = 0; recipe && i < recipe->nodes.size(); ++i) {
        const SceneRecipeNode& row = recipe->nodes[i];
        camera = row.op == SceneOp::Camera && row.enabled ? &row : camera;
    }
    if (!camera) {
        return settings;
    }
    const CameraLens lens = CameraTrackBinding::lensOf(camera->values, camera->lens, pictureAspect);
    settings.focalMm = lens.focalMm;
    settings.filmbackWidthMm = lens.filmbackWidthMm;
    settings.filmbackHeightMm = lens.filmbackHeightMm;
    settings.pixelAspect = lens.pixelAspect;
    settings.solveFocal = false;
    settings.distortion = camera->lens == std::array<float, 4>{} ? CameraDistortionMode::Off : CameraDistortionMode::Fixed;
    settings.k1 = lens.k1;
    settings.k2 = lens.k2;
    settings.p1 = lens.p1;
    settings.p2 = lens.p2;
    return settings;
}

ClipMarker marker(std::int64_t frame, std::int64_t frames, ClipMarkerKind kind, const QString& label, int nodeId) {
    ClipMarker result;
    result.sourceFrame = frame;
    result.frames = std::max<std::int64_t>(1, frames);
    result.kind = kind;
    result.label = label.toStdString();
    result.ownerNode = nodeId;
    return result;
}

QString gapLabel(std::uint32_t flags) {
    if (flags & CameraTrackFlags::Dark) {
        return tr("3D track: too dark, no camera");
    }
    if (flags & CameraTrackFlags::Blurred) {
        return tr("3D track: blurred, no camera");
    }
    return tr("3D track: too few features, no camera");
}

} // namespace

bool isTracker3D(const EffectInstance& node) {
    return node.effectId == TrackerId || isObjectTracker(node);
}

bool isObjectTracker(const EffectInstance& node) {
    return node.effectId == ObjectTrackerId;
}

int pointValue(const EffectInstance& node, int cameraValue) {
    if (!isObjectTracker(node)) {
        return cameraValue;
    }
    switch (cameraValue) {
    case CameraTrackerValues::OriginPoint: return ObjectTrackerValues::OriginPoint;
    case CameraTrackerValues::AxisPoint: return ObjectTrackerValues::AxisPoint;
    case CameraTrackerValues::ScalePointA: return ObjectTrackerValues::ScalePointA;
    case CameraTrackerValues::ScalePointB: return ObjectTrackerValues::ScalePointB;
    default: return -1;
    }
}

bool buildJob(const EffectStack& stack, int nodeId, const TimelineClip& clip, const FrameRate& timelineRate,
              float pictureAspect, const FootageMask::Footage& footage, CameraTrackJob* job) {
    const int index = trackerIndex(stack, nodeId);
    if (index < 0 || !job) {
        return false;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    CameraTrackJob result;
    result.features.firstFrame = clip.sourceStartFrame;
    result.features.lastFrame =
        static_cast<std::int64_t>(clip.sourceStartFrame) + std::max(1, clip.durationFrames) - 1;
    const std::vector<float> values = normalizedAt(node, result.features.firstFrame);
    result.features.settings = CameraTrackerSettings::features(values);
    if (const std::shared_ptr<FootageMask> mask = FootageMask::of(stack, nodeId, footage)) {
        result.features.mask = [mask](std::int64_t frame, int width, int height) {
            return mask->weights(frame, width, height);
        };
        result.features.maskKey = [mask](std::int64_t frame) { return mask->key(frame); };
    }
    result.solve = solveSettings(stack, node, result.features.firstFrame, pictureAspect);
    result.align = alignmentOf(node, result.features.firstFrame);
    result.rate = timelineRate;
    if (node.cameraTrack) {
        result.previous = *node.cameraTrack;
        result.features.previous = node.cameraTrack->features;
    }
    *job = std::move(result);
    return true;
}

std::vector<ClipMarker> markers(const CameraTrackData& data, int nodeId) {
    std::vector<ClipMarker> result;
    for (std::size_t i = 0; i < data.frames.size();) {
        const CameraTrackFrame& frame = data.frames[i];
        if (frame.flags & CameraTrackFlags::SceneCut) {
            result.push_back(marker(frame.frame, 1, ClipMarkerKind::SceneCut,
                                    tr("3D track: cut, new segment"), nodeId));
        }
        if (frame.solved()) {
            ++i;
            continue;
        }
        // A run of frames without a camera.
        std::size_t end = i + 1;
        while (end < data.frames.size() && !data.frames[end].solved()) {
            ++end;
        }
        result.push_back(marker(frame.frame, static_cast<std::int64_t>(end - i), ClipMarkerKind::Tracking,
                                gapLabel(frame.flags), nodeId));
        for (std::size_t k = i + 1; k < end; ++k) {
            if (data.frames[k].flags & CameraTrackFlags::SceneCut) {
                result.push_back(marker(data.frames[k].frame, 1, ClipMarkerKind::SceneCut,
                                        tr("3D track: cut, new segment"), nodeId));
            }
        }
        i = end;
    }
    return result;
}

Applied apply(EffectStack* stack, int nodeId, CameraTrackAnalysis analysis) {
    Applied applied;
    const int index = stack ? trackerIndex(*stack, nodeId) : -1;
    if (index < 0) {
        return applied;
    }
    const CameraTrackData& solve = analysis.solve;
    applied.frames = static_cast<int>(analysis.features.frames.size());
    applied.solved = solve.solvedFrames();
    applied.segments = static_cast<int>(solve.segments.size());
    applied.error = solve.error;
    applied.markers = markers(solve, nodeId);
    stack->setCameraTrack(index, std::make_shared<const CameraTrackAnalysis>(std::move(analysis)));
    applied.ok = true;
    return applied;
}

namespace {

// The alignment the node's values ask for, if it differs from the one its
// analysis holds (nullopt: nothing to do).
std::optional<CameraAlignSettings> pendingAlignment(const EffectStack& stack, int index) {
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    if (!node.cameraTrack || node.cameraTrack->raw.isEmpty()) {
        return std::nullopt;
    }
    const CameraTrackAnalysis& current = *node.cameraTrack;
    const std::int64_t first = current.features.frames.empty() ? 0 : current.features.frames.front().frame;
    const CameraAlignSettings settings = alignmentOf(node, first);
    if (cameraAlignKey(current.solveKey, settings) == current.alignKey && !current.solve.isEmpty()) {
        return std::nullopt;
    }
    return settings;
}

} // namespace

bool needsRealign(const EffectStack& stack, int nodeId) {
    const int index = trackerIndex(stack, nodeId);
    return index >= 0 && pendingAlignment(stack, index).has_value();
}

bool realign(EffectStack* stack, int nodeId, QStringList* notes) {
    const int index = stack ? trackerIndex(*stack, nodeId) : -1;
    if (index < 0) {
        return false;
    }
    // Called on every playhead move while the tracker is selected: decide
    // on the key first, the analysis (features of every frame) is copied
    // only when the alignment really changed.
    const std::optional<CameraAlignSettings> settings = pendingAlignment(*stack, index);
    if (!settings) {
        return false;
    }
    CameraTrackAnalysis analysis = *stack->instances()[static_cast<std::size_t>(index)].cameraTrack;
    if (!realignCameraTrack(&analysis, *settings, notes)) {
        return false;
    }
    return stack->setCameraTrack(index, std::make_shared<const CameraTrackAnalysis>(std::move(analysis)));
}

bool needsSolve(const EffectStack& stack, int nodeId, float pictureAspect) {
    const int index = trackerIndex(stack, nodeId);
    if (index < 0) {
        return false;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    if (!node.cameraTrack || node.cameraTrack->features.isEmpty()) {
        return false;
    }
    const FeatureTrackCache& features = node.cameraTrack->features;
    const CameraSolveSettings settings = solveSettings(stack, node, features.frames.front().frame, pictureAspect);
    return cameraSolveKey(features, settings) != node.cameraTrack->solveKey;
}

bool clear(EffectStack* stack, int nodeId) {
    const int index = stack ? trackerIndex(*stack, nodeId) : -1;
    return index >= 0 && stack->setCameraTrack(index, nullptr);
}

bool trackDrivesPose(const EffectStack& stack, int cameraNodeId, std::int64_t sourceFrame) {
    const int index = stack.indexOfNode(cameraNodeId);
    if (index < 0) {
        return false;
    }
    const EffectInstance& camera = stack.instances()[static_cast<std::size_t>(index)];
    if (camera.effectId != CameraId || camera.motion == EffectStack::Unconnected) {
        return false;
    }
    const std::vector<float> values = normalizedAt(camera, sourceFrame);
    const auto mode = static_cast<std::size_t>(SceneValues::CameraFloats);
    if (values.size() <= mode || std::lround(values[mode]) != CameraTrackModeValues::Follow) {
        return false;
    }
    const int tracker = trackerIndex(stack, camera.motion);
    if (tracker < 0) {
        return false;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(tracker)];
    return node.enabled && node.cameraTrack && node.cameraTrack->solve.hasSolution();
}

std::vector<int> trackedCameras(const EffectStack& stack, int nodeId) {
    std::vector<int> cameras;
    for (const EffectInstance& node : stack.instances()) {
        if (node.effectId == CameraId && node.motion == nodeId) {
            cameras.push_back(node.nodeId);
        }
    }
    return cameras;
}

bool isRead(const EffectStack& stack, int nodeId) {
    return std::any_of(stack.instances().begin(), stack.instances().end(), [&](const EffectInstance& node) {
        const std::vector<EffectPort> ports = stack.portsOf(node.nodeId);
        return std::any_of(ports.begin(), ports.end(), [&](const EffectPort& port) {
            return port.stream == EffectStream::CameraTrack && stack.sourceOf(node.nodeId, port.index) == nodeId;
        });
    });
}

namespace {

// The values a bake changes on a camera (and Undo Bake restores).
std::vector<int> bakedChannels() {
    std::vector<int> channels = CameraTrackBinding::bakedValueIndices();
    channels.push_back(SceneValues::CameraFloats); // Track Mode
    for (const int index : {CameraLensValues::Mode, CameraLensValues::K1, CameraLensValues::K2, CameraLensValues::P1,
                            CameraLensValues::P2}) {
        channels.push_back(index);
    }
    return channels;
}

CameraBakeCamera snapshot(const EffectInstance& camera, const std::vector<float>& values) {
    CameraBakeCamera result;
    result.nodeId = camera.nodeId;
    for (const int index : bakedChannels()) {
        CameraBakeChannel channel;
        channel.valueIndex = index;
        channel.value = static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F;
        if (const KeyframeTrack* keys = camera.animation.track(index)) {
            channel.keys = *keys;
        }
        result.channels.push_back(std::move(channel));
    }
    return result;
}

} // namespace

Bake bake(EffectStack* stack, int nodeId, float pictureAspect, float tolerance) {
    Bake result;
    const int index = stack ? trackerIndex(*stack, nodeId) : -1;
    if (index < 0) {
        return result;
    }
    const std::shared_ptr<const CameraTrackAnalysis> analysis =
        stack->instances()[static_cast<std::size_t>(index)].cameraTrack;
    if (!analysis || analysis->solve.solvedFrames() == 0) {
        return result;
    }
    const CameraTrackData& data = analysis->solve;
    const std::vector<int>& channels = CameraTrackBinding::bakedValueIndices();
    const std::array<float, 4> lens = CameraTrackBinding::lensDistortion(data);
    const bool hasLens = lens != std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F};
    CameraBakeStep step;
    for (const int cameraId : trackedCameras(*stack, nodeId)) {
        const int cameraIndex = stack->indexOfNode(cameraId);
        const EffectInstance& camera = stack->instances()[static_cast<std::size_t>(cameraIndex)];
        const EffectDefinition* definition = EffectCatalog::instance().find(camera.effectId);
        if (!definition) {
            continue;
        }
        // The camera's own values at the first solved frame (gate, fit,
        // rotation order); the baked channels come from the track.
        const std::int64_t first = data.frames.front().frame;
        const std::vector<float> own = definition->normalizedValues(camera.valuesAt(first));
        const std::vector<CameraTrackBinding::BakedFrame> frames = CameraTrackBinding::bakedFrames(own, data, pictureAspect);
        if (frames.empty()) {
            continue;
        }
        std::vector<float> values = definition->normalizedValues(camera.values);
        step.cameras.push_back(snapshot(camera, values));
        EffectAnimation animation = camera.animation;
        const std::int64_t rangeFirst = frames.front().frame;
        const std::int64_t rangeLast = frames.back().frame;
        std::vector<std::int64_t> keyFrames;
        keyFrames.reserve(frames.size());
        for (const CameraTrackBinding::BakedFrame& frame : frames) {
            keyFrames.push_back(frame.frame);
        }
        for (std::size_t c = 0; c < channels.size(); ++c) {
            const int valueIndex = channels[c];
            std::vector<double> curve;
            curve.reserve(frames.size());
            for (const CameraTrackBinding::BakedFrame& frame : frames) {
                curve.push_back(frame.values[c]);
            }
            // Keys of this value inside the baked range are replaced.
            if (const KeyframeTrack* existing = animation.track(valueIndex)) {
                const std::vector<Keyframe> keys = existing->keys();
                for (const Keyframe& key : keys) {
                    if (key.frame >= rangeFirst && key.frame <= rangeLast) {
                        animation.removeKey(valueIndex, key.frame);
                    }
                }
            }
            // Degrees and millimetres move more than metres: per-channel tolerance.
            const double channelTolerance = c >= 3 && c < 6 ? 10.0 * tolerance : tolerance;
            const auto [low, high] = std::minmax_element(curve.begin(), curve.end());
            if (*high - *low <= channelTolerance && !animation.isAnimated(valueIndex)) {
                values[static_cast<std::size_t>(valueIndex)] = static_cast<float>(curve.front()); // static
                continue;
            }
            for (const std::size_t k : TrackKeyWriter::reduce(keyFrames, curve, channelTolerance)) {
                animation.setKey(valueIndex, keyFrames[k], static_cast<float>(curve[k]));
                ++result.keys;
            }
        }
        values[static_cast<std::size_t>(SceneValues::CameraFloats)] = static_cast<float>(CameraTrackModeValues::Baked);
        // The solved lens travels with the baked camera (Manual values).
        const auto lensMode = static_cast<int>(std::lround(values[static_cast<std::size_t>(CameraLensValues::Mode)]));
        if (hasLens && lensMode == CameraLensValues::FromTrack) {
            values[static_cast<std::size_t>(CameraLensValues::Mode)] = static_cast<float>(CameraLensValues::Manual);
            const int lensIndices[4] = {CameraLensValues::K1, CameraLensValues::K2, CameraLensValues::P1,
                                        CameraLensValues::P2};
            for (int i = 0; i < 4; ++i) {
                animation.clear(lensIndices[i]);
                values[static_cast<std::size_t>(lensIndices[i])] = lens[static_cast<std::size_t>(i)];
            }
            result.lens = true;
        }
        stack->setNodeData(cameraIndex, std::move(values), std::move(animation), camera.track);
        ++result.cameras;
    }
    result.ok = result.cameras > 0;
    if (result.ok) {
        step.keys = result.keys;
        const EffectInstance& tracker = stack->instances()[static_cast<std::size_t>(index)];
        const CameraBakeHistory history = tracker.bakeHistory ? *tracker.bakeHistory : CameraBakeHistory();
        stack->setBakeHistory(index, std::make_shared<const CameraBakeHistory>(history.pushed(std::move(step))));
    }
    return result;
}

int undoableBakes(const EffectStack& stack, int nodeId) {
    const int index = trackerIndex(stack, nodeId);
    if (index < 0) {
        return 0;
    }
    const EffectInstance& tracker = stack.instances()[static_cast<std::size_t>(index)];
    return tracker.bakeHistory ? static_cast<int>(tracker.bakeHistory->steps.size()) : 0;
}

UndoBake undoBake(EffectStack* stack, int nodeId) {
    UndoBake result;
    const int index = stack ? trackerIndex(*stack, nodeId) : -1;
    if (index < 0) {
        return result;
    }
    const std::shared_ptr<const CameraBakeHistory> history =
        stack->instances()[static_cast<std::size_t>(index)].bakeHistory;
    if (!history || history->isEmpty()) {
        return result;
    }
    const CameraBakeStep step = history->steps.back();
    for (const CameraBakeCamera& saved : step.cameras) {
        const int cameraIndex = stack->indexOfNode(saved.nodeId);
        if (cameraIndex < 0) {
            ++result.missing;
            continue;
        }
        const EffectInstance& camera = stack->instances()[static_cast<std::size_t>(cameraIndex)];
        const EffectDefinition* definition = EffectCatalog::instance().find(camera.effectId);
        std::vector<float> values = definition ? definition->normalizedValues(camera.values) : camera.values;
        EffectAnimation animation = camera.animation;
        for (const CameraBakeChannel& channel : saved.channels) {
            if (channel.valueIndex < 0 || static_cast<std::size_t>(channel.valueIndex) >= values.size()) {
                continue;
            }
            values[static_cast<std::size_t>(channel.valueIndex)] = channel.value;
            animation.setTrack(channel.valueIndex, channel.keys);
        }
        stack->setNodeData(cameraIndex, std::move(values), std::move(animation), camera.track);
        ++result.restored;
    }
    const CameraBakeHistory rest = history->popped();
    stack->setBakeHistory(index, std::make_shared<const CameraBakeHistory>(rest));
    result.remaining = static_cast<int>(rest.steps.size());
    result.ok = true;
    return result;
}

QStringList lensNotes(const CameraTrackData& data) {
    QStringList notes;
    for (std::size_t s = 0; s < data.segments.size(); ++s) {
        const CameraTrackSegment& segment = data.segments[s];
        if (!segment.solved || !segment.nodal) {
            continue;
        }
        const QString focal = QString::number(segment.focalMm, 'f', 2);
        switch (segment.focal) {
        case CameraFocalOrigin::Solved:
            notes << tr("Segment %1 (frames %2-%3): tripod pan without parallax; focal length %4 mm solved from the "
                        "rotation (%5° of pan).")
                         .arg(s + 1)
                         .arg(segment.first)
                         .arg(segment.last)
                         .arg(focal)
                         .arg(segment.rotationDegrees, 0, 'f', 1);
            break;
        case CameraFocalOrigin::StartValue:
            notes << tr("Segment %1 (frames %2-%3): tripod pan without parallax; the focal length could not be solved "
                        "(only %4° of pan, at least %5° needed): %6 mm from the lens settings / camera profile is "
                        "used. Position and scale come from Camera Height.")
                         .arg(s + 1)
                         .arg(segment.first)
                         .arg(segment.last)
                         .arg(segment.rotationDegrees, 0, 'f', 1)
                         .arg(CameraTrackSegment::MinimumNodalFocalPan, 0, 'f', 0)
                         .arg(focal);
            break;
        case CameraFocalOrigin::Fixed:
            notes << tr("Segment %1 (frames %2-%3): tripod pan without parallax, solved as a pure rotation; focal "
                        "length fixed at %4 mm (Focal = Fixed).")
                         .arg(s + 1)
                         .arg(segment.first)
                         .arg(segment.last)
                         .arg(focal);
            break;
        }
    }
    return notes;
}

} // namespace CameraTrackResults
