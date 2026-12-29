#include "TrackerResults.h"

#include "backend/ImageIO/ImageSequence.h"
#include "backend/Effects/Stack/TrackSource.h"
#include "backend/Tracking/Analysis/PrefetchFrameSource.h"
#include "backend/Tracking/Keys/TrackKeyWriter.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QCoreApplication>

#include <algorithm>
#include <memory>

namespace TrackerResults {

namespace {

const EffectInstance* trackerNode(const EffectStack& stack, int nodeId) {
    const int index = stack.indexOfNode(nodeId);
    if (index < 0) {
        return nullptr;
    }
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
    return isTracker(node) ? &node : nullptr;
}

std::vector<float> normalizedAt(const EffectInstance& node, std::int64_t frame) {
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    std::vector<float> values = node.valuesAt(frame);
    return definition ? definition->normalizedValues(values) : values;
}

ClipMarker clipMarker(const TrackMarker& marker, int nodeId) {
    ClipMarker result;
    result.sourceFrame = marker.frame;
    result.frames = std::max<std::int64_t>(1, marker.frames);
    result.kind = marker.kind == TrackMarker::Kind::SceneCut ? ClipMarkerKind::SceneCut
                                                             : ClipMarkerKind::Tracking;
    result.label = marker.label.toStdString();
    result.ownerNode = nodeId;
    return result;
}

} // namespace

bool isTracker(const EffectInstance& node) {
    return node.effectId == TrackerId;
}

bool buildJob(const EffectStack& stack, int nodeId, const TimelineClip& clip,
              const FrameRate& timelineRate, const FootageMask::Footage& footage, TrackJob* job) {
    const EffectInstance* node = trackerNode(stack, nodeId);
    if (!node || !job) {
        return false;
    }
    TrackJob result;
    result.firstFrame = clip.sourceStartFrame;
    result.lastFrame = static_cast<std::int64_t>(clip.sourceStartFrame) +
                       std::max(1, clip.durationFrames) - 1;
    result.rate = timelineRate;
    const std::vector<float> values = normalizedAt(*node, result.firstFrame);
    result.settings = TrackerSettings::analysis(values);
    result.referenceFrame = TrackerSettings::keys(values).referenceFrame;
    const EffectInstance copy = *node;
    result.region = [copy](std::int64_t frame) {
        return TrackerSettings::region(normalizedAt(copy, frame));
    };
    if (const std::shared_ptr<FootageMask> mask = FootageMask::of(stack, nodeId, footage)) {
        result.mask = [mask](std::int64_t frame, int width, int height) { return mask->weights(frame, width, height); };
        result.maskKey = [mask](std::int64_t frame) { return mask->key(frame); };
    }
    if (node->track) {
        result.previous = *node->track;
    }
    *job = std::move(result);
    return true;
}

bool footageReader(const EffectStack& stack, int nodeId, const TimelineClip& clip, const FrameRate& timelineRate,
                   FrameRateConversion conversion, const QHash<QString, MediaTimebase>& media,
                   LumaFrameReader::Options* options, QString* reason) {
    const auto refuse = [reason](const QString& why) {
        if (reason) {
            *reason = why;
        }
        return false;
    };
    const TrackSource source = trackSource(stack, nodeId, clip.sourceStartFrame);
    LumaFrameReader::Options result;
    result.timelineRate = timelineRate;
    result.conversion = conversion;
    switch (source.kind) {
    case TrackSource::Kind::None:
        return refuse(QCoreApplication::translate("TrackerResults", "No footage at the tracker's Source: %1.")
                          .arg(source.reason));
    case TrackSource::Kind::Clip:
        if (isCompositionSource(clip.sourcePath)) {
            return refuse(QCoreApplication::translate(
                "TrackerResults", "Media In of a Composition clip is an empty picture: wire the shot (a Media node "
                                  "from the bin) into the tracker's Source input."));
        }
        result.path = QString::fromStdString(clip.sourcePath);
        result.sourceRate = clip.sourceRate;
        result.sourceFrameCount = clip.sourceFrameCount;
        result.retime = clip.retime;
        break;
    case TrackSource::Kind::Media: {
        const auto timebase = media.constFind(source.media);
        if (timebase == media.cend()) {
            return refuse(QCoreApplication::translate("TrackerResults", "%1 is not in the Media Bin (import it first).")
                              .arg(MediaAddress::displayName(source.media)));
        }
        result.path = source.media;
        result.sourceRate = timebase->rate;
        result.sourceFrameCount = timebase->frameCount;
        result.frameOffset = source.frameOffset;
        break;
    }
    }
    if (!ImageSequence::isOnDisk(result.path)) {
        return refuse(QCoreApplication::translate("TrackerResults", "The footage file is missing: %1")
                          .arg(result.path));
    }
    if (options) {
        *options = std::move(result);
    }
    return true;
}

std::unique_ptr<TrackFrameSource> openFootage(const LumaFrameReader::Options& options, QString* error) {
    auto reader = std::make_unique<LumaFrameReader>();
    if (!reader->open(options, error)) {
        return nullptr;
    }
    return std::make_unique<PrefetchFrameSource>(std::move(reader));
}

Applied apply(EffectStack* stack, int nodeId, MotionTrack track, bool cacheOnly) {
    Applied applied;
    const int index = stack ? stack->indexOfNode(nodeId) : -1;
    if (index < 0 || !isTracker(stack->instances()[static_cast<std::size_t>(index)])) {
        return applied;
    }
    const EffectInstance& node = stack->instances()[static_cast<std::size_t>(index)];
    const std::int64_t first = track.firstFrame();
    const TrackKeySettings settings = TrackerSettings::keys(normalizedAt(node, first));
    track.resolve(settings.minimumConfidence);
    for (const TrackSample& sample : track.samples) {
        applied.lowConfidence += sample.has(TrackFlags::LowConfidence) ? 1 : 0;
        applied.sceneCuts += sample.has(TrackFlags::SceneCut) ? 1 : 0;
    }
    EffectInstance updated = node;
    auto shared = std::make_shared<const MotionTrack>(track);
    if (!cacheOnly && !track.isEmpty()) {
        const TrackCurves curves = TrackKeyWriter::curves(track, settings);
        applied.keys = TrackKeyWriter::writeKeys(&updated, curves, settings);
        if (settings.markers) {
            for (const TrackMarker& marker : TrackKeyWriter::markers(track)) {
                applied.markers.push_back(clipMarker(marker, nodeId));
            }
        }
        applied.cropZoom = TrackKeyWriter::requiredCropZoom(curves, track.aspect, true);
    }
    stack->setNodeData(index, updated.values, updated.animation, shared);
    if (!cacheOnly) {
        // Stabilising consumers with a Crop edge: the zoom that hides the edges.
        for (int i = 0; i < stack->size(); ++i) {
            const EffectInstance& consumer = stack->instances()[static_cast<std::size_t>(i)];
            if (consumer.motion != nodeId) {
                continue;
            }
            int modeIndex = -1;
            int edgeIndex = -1;
            int zoomIndex = -1;
            if (consumer.effectId == QLatin1String("transform.transform")) {
                modeIndex = TransformValues::Mode;
                edgeIndex = TransformValues::Edge;
                zoomIndex = TransformValues::CropZoom;
            } else if (consumer.effectId == QLatin1String("composite.merge")) {
                modeIndex = MergeValues::MotionMode;
                edgeIndex = MergeValues::Edge;
                zoomIndex = MergeValues::CropZoom;
            } else {
                continue;
            }
            std::vector<float> values = consumer.values;
            const EffectDefinition* definition = EffectCatalog::instance().find(consumer.effectId);
            if (definition) {
                values = definition->normalizedValues(values);
            }
            if (std::lround(values[static_cast<std::size_t>(modeIndex)]) != 1 ||
                std::lround(values[static_cast<std::size_t>(edgeIndex)]) !=
                    static_cast<long>(TransformEdge::Crop)) {
                continue;
            }
            values[static_cast<std::size_t>(zoomIndex)] = static_cast<float>(applied.cropZoom);
            EffectAnimation animation = consumer.animation;
            animation.clear(zoomIndex);
            stack->setNodeData(i, std::move(values), std::move(animation), consumer.track);
        }
    }
    applied.ok = true;
    return applied;
}

Applied reapply(EffectStack* stack, int nodeId) {
    const EffectInstance* node = stack ? trackerNode(*stack, nodeId) : nullptr;
    if (!node || !node->track) {
        return {};
    }
    return apply(stack, nodeId, *node->track);
}

bool clear(EffectStack* stack, int nodeId) {
    const int index = stack ? stack->indexOfNode(nodeId) : -1;
    if (index < 0 || !isTracker(stack->instances()[static_cast<std::size_t>(index)])) {
        return false;
    }
    EffectInstance node = stack->instances()[static_cast<std::size_t>(index)];
    if (node.values.size() < static_cast<std::size_t>(TrackerValues::Count)) {
        node.values.resize(static_cast<std::size_t>(TrackerValues::Count), 0.0F);
    }
    for (int i = 0; i < MotionParameters::Count; ++i) {
        node.animation.clear(TrackerValues::FirstMotion + i);
        node.values[static_cast<std::size_t>(TrackerValues::FirstMotion + i)] =
            static_cast<float>(MotionParameters::identityValue(i));
    }
    node.animation.clear(TrackerValues::Confidence);
    node.values[static_cast<std::size_t>(TrackerValues::Confidence)] = 1.0F;
    return stack->setNodeData(index, node.values, node.animation, nullptr);
}

std::vector<ClipMarker> replaceMarkers(const std::vector<ClipMarker>& existing, int nodeId,
                                       const std::vector<ClipMarker>& markers) {
    std::vector<ClipMarker> result;
    for (const ClipMarker& marker : existing) {
        if (marker.ownerNode != nodeId) {
            result.push_back(marker);
        }
    }
    result.insert(result.end(), markers.begin(), markers.end());
    std::stable_sort(result.begin(), result.end(), [](const ClipMarker& a, const ClipMarker& b) {
        return a.sourceFrame < b.sourceFrame;
    });
    return result;
}

} // namespace TrackerResults
