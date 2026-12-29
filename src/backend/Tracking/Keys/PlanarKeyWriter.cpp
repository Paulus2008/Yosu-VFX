#include "PlanarKeyWriter.h"

#include "backend/Effects/Warp/WarpParameters.h"

namespace PlanarKeyWriter {

void write(EffectInstance* tracker, const PlanarRunResult& result) {
    if (result.frames.empty()) {
        return;
    }
    tracker->completeValues();
    const auto channel = [&](int index, auto&& valueOf) {
        KeyframeTrack track;
        for (const PlanarFrame& frame : result.frames) {
            track.set(frame.frame, static_cast<float>(valueOf(frame)));
        }
        tracker->animation.setTrack(index, std::move(track));
    };
    for (int i = 0; i < 8; ++i) {
        channel(PlanarValues::Corners + i, [i](const PlanarFrame& frame) { return frame.corners[static_cast<std::size_t>(i)]; });
    }
    for (int i = 0; i < 9; ++i) {
        channel(PlanarValues::Matrix + i, [i](const PlanarFrame& frame) { return frame.motion.m[static_cast<std::size_t>(i)]; });
    }
    channel(PlanarValues::Confidence, [](const PlanarFrame& frame) { return frame.confidence; });
    tracker->values[PlanarValues::Reference] = static_cast<float>(result.reference);
}

void clear(EffectInstance* tracker) {
    tracker->completeValues();
    const auto reference = static_cast<std::int64_t>(tracker->values[PlanarValues::Reference]);
    const Corners corners = PlanarResult::corners(tracker->valuesAt(reference));
    for (int i = 0; i < 8; ++i) {
        tracker->animation.clear(PlanarValues::Corners + i);
        tracker->values[static_cast<std::size_t>(PlanarValues::Corners + i)] = corners[static_cast<std::size_t>(i)];
    }
    for (int i = 0; i < 9; ++i) {
        tracker->animation.clear(PlanarValues::Matrix + i);
        tracker->values[static_cast<std::size_t>(PlanarValues::Matrix + i)] = i % 4 == 0 ? 1.0F : 0.0F;
    }
    tracker->animation.clear(PlanarValues::Confidence);
    tracker->values[PlanarValues::Confidence] = 1.0F;
}

bool hasKeys(const EffectInstance& tracker) {
    return tracker.animation.isAnimated(PlanarValues::Matrix);
}

EffectInstance cornerPin(const EffectInstance& tracker) {
    EffectInstance pin = EffectStack::instanceOf(QStringLiteral("transform.cornerpin"));
    for (int i = 0; i < 8; ++i) {
        const int from = PlanarValues::Corners + i;
        pin.values[static_cast<std::size_t>(CornerPinValues::To + i)] = tracker.values[static_cast<std::size_t>(from)];
        if (const KeyframeTrack* keys = tracker.animation.track(from)) {
            pin.animation.setTrack(CornerPinValues::To + i, *keys);
        }
    }
    return pin;
}

} // namespace PlanarKeyWriter
