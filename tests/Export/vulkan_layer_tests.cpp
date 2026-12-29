// Clips lying over each other: where the look of a clip (Transform, Cropping,
// Opacity, Blend Mode) puts its picture, and what shows below. From the
// timeline through TimelineComposer to the picture, the GPU against the CPU
// reference and both against plain arithmetic.

#include "Support/GpuCheck.h"
#include "Support/LayerPictures.h"
#include "Support/ScreenShot.h"
#include "Support/StartingTracks.h"

#include "App/Project/TimelineComposer.h"

#include <QGuiApplication>

#include <utility>

using namespace fxtest;

namespace {

using Values = LookValues;
constexpr QSize Canvas(320, 180);

// "top.png" with `look` over "low.png".
FrameComposition composed(const Values& look, const Values& low = {}) {
    TimelineModel model;
    const int top = model.addClip("top.png", FirstVideoTrack, 0, 30);
    const int below = model.addClip("low.png", FirstVideoTrack + 1, 0, 30);
    require(model.setClipLook(top, lookWith(look)) || look.empty(), "The look of the clip on top");
    require(model.setClipLook(below, lookWith(low)) || low.empty(), "The look of the clip below");
    TimelineComposer::Format format;
    format.timelineSize = Canvas;
    format.primarySize = Canvas;
    return TimelineComposer::compose(model.layersAt(10), 10, 30, {}, Canvas, format);
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    const ScreenShot shot = screenShot(Canvas.width(), Canvas.height());
    const QImage& top = shot.picture;
    const QImage& low = shot.foreground;
    GpuCheck gpu(top);
    using namespace ClipLook;

    // What covers everything asks for nothing below.
    require(composed({}).below.empty() && !composed({}).isLayered(), "An untouched clip hides what lies below.");
    require(composed({{Opacity, 50.0F}}).primaryMedia().size() == 1, "A clip one can see through needs the one below.");

    const std::pair<const char*, Values> looks[]{
        {"position", {{PositionX, 40.0F}, {PositionY, -25.0F}}},
        {"scale, linked", {{ScaleX, 50.0F}}},
        {"scale, free", {{ScaleLink, 0.0F}, {ScaleX, 60.0F}, {ScaleY, 140.0F}}},
        {"rotation about an anchor", {{Rotation, 33.0F}, {AnchorX, 50.0F}, {AnchorY, 20.0F}, {ScaleX, 70.0F}}},
        {"flips", {{FlipX, 1.0F}, {FlipY, 1.0F}}},
        {"crop", {{CropLeft, 20.0F}, {CropRight, 10.0F}, {CropTop, 5.0F}, {CropBottom, 30.0F}}},
        {"crop, soft", {{CropLeft, 20.0F}, {CropBottom, 30.0F}, {CropSoftness, 24.0F}}},
        {"opacity", {{Opacity, 35.0F}}},
        {"everything", {{PositionX, 12.5F}, {ScaleX, 80.0F}, {Rotation, -8.0F}, {CropTop, 15.0F}, {CropSoftness, 10.0F}, {Opacity, 70.0F},
                        {Blend, static_cast<float>(MergeMode::Screen)}}},
    };
    for (const auto& [name, look] : looks) {
        gpu.compare(name, composed(look, {{ScaleX, 90.0F}, {Rotation, 5.0F}}), Canvas, {low});
    }
    for (int mode = 0; mode < MergeModeCount; ++mode) {
        const std::string name = "blend mode " + std::to_string(mode);
        gpu.compare(name.c_str(), composed({{Opacity, 60.0F}, {Blend, static_cast<float>(mode)}}), Canvas, {low});
    }

    // Plain arithmetic: 40 px to the right is 40 px to the right.
    const auto seen = [&](const Values& look) { return composed(look).composeReference(top, {}, {low}); };
    const auto worst = [&](const QImage& image, auto expected) {
        float difference = 0.0F;
        for (int y = 2; y < Canvas.height() - 2; ++y) {
            for (int x = 2; x < Canvas.width() - 2; ++x) {
                if (x >= 38 && x <= 41) {
                    continue; // the edge of the moved or cut picture
                }
                for (int c = 0; c < 3; ++c) {
                    difference = std::max(difference, std::abs(pixelOf(image, x, y)[c] - expected(x, y, c)));
                }
            }
        }
        return difference;
    };
    const auto over = [&](const QImage& picture, int x, int y, int c, float alpha) {
        const float under = pixelOf(low, x, y)[c] * pixelOf(low, x, y)[3];
        const float full = alpha + pixelOf(low, x, y)[3] * (1.0F - alpha);
        return full <= 0.0F ? 0.0F : (pixelOf(picture, x, y)[c] * alpha + under * (1.0F - alpha)) / full;
    };
    check(worst(seen({{PositionX, 40.0F}}), [&](int x, int y, int c) {
              return x < 40 ? over(top, x, y, c, 0.0F) : pixelOf(top, x - 40, y)[c];
          }) < 1e-3F, "Position X moves by pixels of the timeline.");
    check(worst(seen({{CropLeft, 12.5F}}), [&](int x, int y, int c) {
              return over(top, x, y, c, x < 40 ? 0.0F : 1.0F);
          }) < 1e-3F, "A crop shows the clip below.");
    check(worst(seen({{Opacity, 25.0F}}), [&](int x, int y, int c) { return over(top, x, y, c, 0.25F); }) < 1e-3F,
          "Opacity mixes with the clip below.");
    return finish("vulkan_layer_tests");
}
