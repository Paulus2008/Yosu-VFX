// Transitions: which clips meet (TimelineModel::layersAt), fades over lower
// tracks and over nothing, and the picture of every shape (angle, soft edge,
// HDR border, motion blur) on the CPU reference. GPU = CPU reference:
// vulkan_export_tests.

#include "App/Project/TimelineComposer.h"
#include "Support/TestCheck.h"
#include "backend/Effects/Composition/FrameComposition.h"

#include <cmath>

using fxtest::check;

namespace {

TimelineClip clipOn(int id, int track, int start, int frames) {
    TimelineClip clip;
    clip.id = id;
    clip.sourcePath = "clip" + std::to_string(id);
    clip.trackId = track;
    clip.startFrame = start;
    clip.durationFrames = frames;
    return clip;
}

QImage solid(const QSize& size, float r, float g, float b) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            row[x * 4] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

const float* at(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

// Outgoing red, incoming green.
QImage mixed(const TransitionStyle& style, float progress, float step = 0.0F, const QSize& size = QSize(64, 32)) {
    FrameComposition composition;
    composition.hasSecondary = true;
    composition.secondaryIncoming = true;
    composition.secondaryWeight = progress;
    composition.transition = style;
    composition.transitionStep = step;
    return FrameComposition::mixReference(solid(size, 1, 0, 0), solid(size, 0, 1, 0), composition.mixParameters());
}

TransitionStyle styled(TransitionKind kind, float turn, float softness = 0, float border = 0, float blur = 0) {
    TransitionStyle style(kind);
    style.shape.turn = turn;
    style.shape.softness = softness;
    style.shape.borderWidth = border;
    style.shape.colour = {4.0F, 0.5F, 0.0F};
    style.shape.motionBlur = blur;
    return style;
}

void testLayers() {
    std::vector<TimelineClip> clips{clipOn(1, 1, 10, 40), clipOn(2, 3, 0, 100), clipOn(3, 2, 30, 50)};
    clips[0].fadeInFrames = clips[0].fadeOutFrames = 9;
    TimelineModel model; // of the last question
    const auto layersOf = [&model](const std::vector<TimelineClip>& now, int frame) {
        model = TimelineModel::of(now);
        return model.layersAt(frame);
    };
    const auto shows = [](const TimelineClip* shown, const TimelineClip& clip) { return shown && shown->id == clip.id; };
    // From and to black, as before: no second picture.
    check(!layersOf(clips, 12).hasTransition(), QStringLiteral("A black fade needs no other clip."));

    clips[0].fadeIn = TransitionKind::CrossDissolve;
    clips[0].fadeOut = TransitionKind::Wipe;
    TimelineFrameLayers layers = layersOf(clips, 14); // the fifth of nine
    check(shows(layers.primary, clips[0]) && shows(layers.secondary, clips[1]) && !layers.secondaryIncoming,
          QStringLiteral("A fade in meets the next track with a clip."));
    check(std::abs(layers.secondaryWeight - 0.5F) < 1e-6F, QStringLiteral("Half way in the middle of the fade."));
    layers = layersOf(clips, 41);
    check(shows(layers.secondary, clips[2]) && layers.secondaryIncoming &&
              layers.transition.kind == TransitionKind::Wipe && std::abs(layers.secondaryWeight - 0.1F) < 1e-6F,
          QStringLiteral("A fade out meets the nearest track below."));
    check(!layersOf(clips, 30).hasTransition(), QStringLiteral("Between the fades one clip shows."));

    // A clip that slides out leaves the way it came in; below stays put.
    clips[0].fadeOut = TransitionKind::Slide;
    layers = layersOf(clips, 41);
    check(!layers.secondaryIncoming && layers.transition.shape.turn == 180.0F,
          QStringLiteral("Slide as a fade out moves the clip, not the picture below."));

    const std::vector<TimelineClip> alone{clips[0]};
    layers = layersOf(alone, 14);
    check(layers.overNothing && !layers.secondary, QStringLiteral("Nothing below: the fade meets an empty picture."));
    const FrameComposition composition =
        TimelineComposer::compose(layers, 14, 100, EffectStack(), QSize(8, 8), {});
    const QImage red = solid(QSize(8, 8), 1, 0, 0);
    const QImage result = composition.composeReference(red, red);
    check(std::abs(at(result, 4, 4)[3] - 0.5F) < 1e-5F, QStringLiteral("Over nothing the clip becomes transparent."));

    // Pixel lengths belong to the timeline format.
    clips[0].fadeIn = styled(TransitionKind::Wipe, 0, 100, 20);
    TimelineComposer::Format format;
    format.timelineSize = QSize(1920, 1080);
    const FrameComposition scaled = TimelineComposer::compose(layersOf(clips, 14), 14, 100,
                                                              EffectStack(), QSize(3840, 2160), format);
    check(scaled.transition.shape.softness == 200.0F && scaled.transition.shape.borderWidth == 40.0F,
          QStringLiteral("Softness and border follow the output size."));
}

void testWipe() {
    // Down: the upper half is in; at 45 degrees the upper left corner.
    QImage image = mixed(styled(TransitionKind::Wipe, 90), 0.5F);
    check(at(image, 5, 15)[1] == 1.0F && at(image, 5, 16)[1] == 0.0F, QStringLiteral("Wipe downwards."));
    image = mixed(styled(TransitionKind::Wipe, 45), 0.5F);
    check(at(image, 0, 0)[1] == 1.0F && at(image, 63, 31)[1] == 0.0F, QStringLiteral("Diagonal wipe."));
    for (const float turn : {0.0F, 30.0F, 90.0F, 200.0F, 315.0F}) {
        for (const float softness : {0.0F, 20.0F}) {
            const TransitionStyle style = styled(TransitionKind::Wipe, turn, softness, 6);
            const QImage begin = mixed(style, 0.0F);
            const QImage end = mixed(style, 1.0F);
            bool complete = true;
            for (int y = 0; y < 32; ++y) {
                for (int x = 0; x < 64; ++x) {
                    complete = complete && at(begin, x, y)[0] > 0.999F && at(end, x, y)[1] > 0.999F &&
                               at(end, x, y)[0] < 0.001F;
                }
            }
            check(complete, QStringLiteral("Wipe at %1 degrees, softness %2: whole pictures at both ends.")
                                .arg(turn).arg(softness));
        }
    }
    image = mixed(styled(TransitionKind::Wipe, 0, 0, 8), 0.5F);
    check(at(image, 32, 10)[0] == 4.0F && at(image, 32, 10)[1] == 0.5F,
          QStringLiteral("The border keeps its HDR value."));
    image = mixed(styled(TransitionKind::Wipe, 0, 32), 0.5F);
    check(std::abs(at(image, 32, 10)[1] - 0.5F) < 0.05F && at(image, 4, 10)[1] == 1.0F,
          QStringLiteral("The soft edge blends around the middle."));
}

void testMoving() {
    // The plain kinds come from the right; turned by 90 degrees from below.
    QImage image = mixed(TransitionKind::Slide, 0.25F);
    check(at(image, 47, 3)[0] == 1.0F && at(image, 48, 3)[1] == 1.0F, QStringLiteral("Slide from the right."));
    image = mixed(styled(TransitionKind::Push, 90), 0.25F);
    check(at(image, 3, 23)[0] == 1.0F && at(image, 3, 24)[1] == 1.0F, QStringLiteral("Push upwards."));
    for (int turn = 0; turn < 360; turn += 45) {
        for (const TransitionKind kind : {TransitionKind::Slide, TransitionKind::Push}) {
            const QImage begin = mixed(styled(kind, static_cast<float>(turn)), 0.0F);
            const QImage end = mixed(styled(kind, static_cast<float>(turn)), 1.0F);
            check(at(begin, 20, 9)[0] == 1.0F && at(end, 20, 9)[1] == 1.0F && at(end, 63, 31)[1] == 1.0F,
                  QStringLiteral("Movement at %1 degrees: whole pictures at both ends.").arg(turn));
        }
    }
    // One frame moves 1/8 of 64 px: half a shutter smears the edge over 4 px.
    image = mixed(styled(TransitionKind::Slide, 0, 0, 0, 0.5F), 0.5F, 0.125F);
    int blended = 0;
    for (int x = 0; x < 64; ++x) {
        const float green = at(image, x, 3)[1];
        blended += green > 0.001F && green < 0.999F ? 1 : 0;
    }
    check(blended >= 3 && blended <= 5, QStringLiteral("Motion blur over %1 px instead of 4.").arg(blended));
}

} // namespace

int main() {
    testLayers();
    testWipe();
    testMoving();
    return fxtest::finish("transition_tests");
}
