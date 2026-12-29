// Transitions as pictures: they begin with one clip and end with the other,
// look alike at every size, keep values above 1, are the same on the GPU as in
// the CPU reference; the morph cut finds the picture between two others.

#include "Suites.h"

#include "Support/GpuComposition.h"
#include "backend/Effects/Composition/TransitionProgram.h"

#include <QDir>

#include <functional>

using fxtest::check;
using fxtest::floatPixel;
using fxtest::GpuComposition;
using fxtest::pictureDifference;

namespace {

QString name(TransitionKind kind) {
    const std::string_view id = transitionKindId(kind);
    return QString::fromLatin1(id.data(), static_cast<qsizetype>(id.size()));
}

QImage picture(const QSize& size, const std::function<std::array<float, 4>(double, double)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const std::array<float, 4> value = colour((x + 0.5) / size.height(), (y + 0.5) / size.height());
            std::copy(value.begin(), value.end(), row + x * 4);
        }
    }
    return image;
}

// Smooth patterns in picture heights: the same at every size.
QImage outgoing(const QSize& size) {
    return picture(size, [](double x, double y) -> std::array<float, 4> {
        const double wave = 0.5 + 0.3 * std::sin(9.0 * x + 2.0 * y);
        return {static_cast<float>(wave), static_cast<float>(0.3 * wave), static_cast<float>(0.2 + 0.1 * y), 1.0F};
    });
}
QImage incoming(const QSize& size) {
    return picture(size, [](double x, double y) -> std::array<float, 4> {
        const double spot = std::exp(-30.0 * ((x - 0.9) * (x - 0.9) + (y - 0.4) * (y - 0.4)));
        return {static_cast<float>(0.05 + 7.0 * spot), static_cast<float>(0.4 + 0.2 * std::cos(7.0 * y)), 0.7F, 1.0F};
    });
}

FrameComposition joined(const TransitionStyle& style, float progress, bool secondaryIncoming = true) {
    FrameComposition composition;
    composition.hasSecondary = true;
    composition.secondaryIncoming = secondaryIncoming;
    composition.secondaryWeight = secondaryIncoming ? progress : 1.0F - progress;
    composition.transition = style;
    composition.transitionStep = 1.0F / 24.0F;
    return composition;
}
QImage mixed(const TransitionStyle& style, float progress, const QImage& a, const QImage& b) {
    return FrameComposition::mixReference(a, b, joined(style, progress).mixParameters());
}

void save(const QImage& image, const QString& file) {
    if (const QString directory = qEnvironmentVariable("FX_UI_GRAB"); !directory.isEmpty()) {
        image.convertToFormat(QImage::Format_RGB32).save(QDir(directory).filePath(file));
    }
}

void testEnds() {
    std::printf("== begin, end and size of every transition\n");
    const QSize size(320, 180);
    const QImage a = outgoing(size);
    const QImage b = incoming(size);
    const QImage bigA = outgoing(size * 2);
    const QImage bigB = incoming(size * 2);
    for (const TransitionKind kind : transitionKinds) {
        const double begins = pictureDifference(mixed(kind, 0.0F, a, b), a).largest;
        const double ends = pictureDifference(mixed(kind, 1.0F, a, b), b).largest;
        check(begins < 2e-3 && ends < 2e-3, name(kind) + QStringLiteral(" does not begin with one clip and end with the other: %1, %2").arg(begins).arg(ends));
        // Half as large, the same picture.
        const QImage half = mixed(kind, 0.42F, a, b);
        const QImage whole = mixed(kind, 0.42F, bigA, bigB);
        QImage shrunk(size, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < size.height(); ++y) {
            auto* row = reinterpret_cast<float*>(shrunk.scanLine(y));
            for (int x = 0; x < size.width() * 4; ++x) {
                const int px = x / 4 * 2;
                row[x] = (floatPixel(whole, px, 2 * y)[x % 4] + floatPixel(whole, px + 1, 2 * y)[x % 4] +
                          floatPixel(whole, px, 2 * y + 1)[x % 4] + floatPixel(whole, px + 1, 2 * y + 1)[x % 4]) / 4.0F;
            }
        }
        const double scaled = pictureDifference(half, shrunk).mean;
        std::printf("   %-14s ends %.1e / %.1e, half the size: mean difference %.4f\n", qPrintable(name(kind)), begins, ends, scaled);
        check(scaled < 0.02, name(kind) + QStringLiteral(" looks different at half the size: %1").arg(scaled));
        check(pictureDifference(half, a).mean > 0.005 && pictureDifference(half, b).mean > 0.005, name(kind) + QStringLiteral(" shows nothing of its own"));
        save(whole, QStringLiteral("transition-%1.png").arg(name(kind)));
    }
}

void testMeaning() {
    std::printf("== what they are named for\n");
    const QSize size(320, 180);
    const QImage a = outgoing(size);
    const QImage b = incoming(size);
    const auto is = [](const QImage& image, const QImage& other, int x, int y) {
        for (int c = 0; c < 4; ++c) {
            if (std::abs(floatPixel(image, x, y)[c] - floatPixel(other, x, y)[c]) > 1e-4F) {
                return false;
            }
        }
        return true;
    };
    const QImage iris = mixed(TransitionKind::Iris, 0.4F, a, b);
    check(is(iris, b, 160, 90) && is(iris, a, 3, 3) && is(iris, a, 316, 176), QStringLiteral("the iris opens in the middle"));
    // A quarter past: the upper right belongs to the new picture alone.
    const QImage clock = mixed(TransitionKind::Clock, 0.25F, a, b);
    check(is(clock, b, 200, 30) && is(clock, a, 200, 150) && is(clock, a, 100, 150) && is(clock, a, 100, 30), QStringLiteral("the hand turns clockwise from the top"));
    // The halves part from the slanted cut; what is left of them has only moved.
    TransitionStyle parting(TransitionKind::Split);
    parting.shape.turn = -30.0F; // an upright cut, so a half moves along x
    parting.shape.borderWidth = 0.0F;
    const QImage split = mixed(parting, 0.5F, a, b);
    check(is(split, b, 160, 90) && is(split, b, 90, 20) && std::abs(floatPixel(split, 10, 90)[1] - floatPixel(a, 90, 90)[1]) < 1e-4F &&
              std::abs(floatPixel(split, 309, 90)[1] - floatPixel(a, 229, 90)[1]) < 1e-4F,
          QStringLiteral("the halves move apart from the middle"));
    const QImage slanted = mixed(TransitionKind::Split, 0.3F, a, b);
    check(is(slanted, b, 160, 90) && !is(slanted, b, 40, 20) && !is(slanted, b, 280, 160), QStringLiteral("the cut is slanted"));
    // The camera flies: first the near picture grows, later the far one stands in full
    // view, and as it swings one side is nearer than the other.
    TransitionStyle flight(TransitionKind::CameraPush);
    flight.shape.motionBlur = 0.0F;
    const QImage closer = mixed(flight, 0.2F, a, b);
    const QImage arriving = mixed(flight, 0.9F, a, b);
    check(pictureDifference(closer, a).mean > 0.01 && pictureDifference(arriving, b).mean < pictureDifference(arriving, a).mean, QStringLiteral("the camera flies from one picture to the other"));
    TransitionStyle straight = flight;
    straight.shape.turn = 180.0F;
    check(pictureDifference(mixed(straight, 0.5F, a, b), mixed(flight, 0.5F, a, b)).mean > 0.005, QStringLiteral("the camera swings to the side it is told"));
    TransitionStyle dip(TransitionKind::DipToColor);
    dip.shape.colour = {0.0F, 3.0F, 0.5F};
    const QImage dipped = mixed(dip, 0.5F, a, b);
    const float* middle = floatPixel(dipped, 20, 20);
    const std::array<float, 3> seen{middle[0], middle[1], middle[2]};
    check(std::abs(seen[0]) < 1e-5F && std::abs(seen[1] - 3.0F) < 1e-5F && std::abs(seen[2] - 0.5F) < 1e-5F, QStringLiteral("the dip goes through its colour"));

    // The lens spreads the light of the spot but keeps it: no clipping at 1.
    const auto light = [](const QImage& image) {
        double sum = 0.0;
        float peak = 0.0F;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                sum += static_cast<double>(floatPixel(image, x, y)[0]);
                peak = std::max(peak, floatPixel(image, x, y)[0]);
            }
        }
        return std::pair(sum, peak);
    };
    TransitionStyle lens(TransitionKind::LensBlur);
    lens.shape.amount = 1.0F;
    const auto [sharpSum, sharpPeak] = light(b);
    const auto [softSum, softPeak] = light(mixed(lens, 0.76F, a, b));
    std::printf("   lens: peak %.2f -> %.2f, light %.3f of it\n", sharpPeak, softPeak, softSum / sharpSum);
    check(softPeak < 0.97F * sharpPeak && softPeak > 1.0F && std::abs(softSum / sharpSum - 1.0) < 0.05, QStringLiteral("the lens blur loses light"));
    // Colours apart, and only for a while.
    const QImage torn = mixed(TransitionKind::Glitch, 0.5F, a, a);
    check(pictureDifference(torn, a).mean > 0.01, QStringLiteral("the glitch tears nothing"));
}

// A cut between two moments of one shot: head and shoulders that have moved.
QImage portrait(const QSize& size, double shift) {
    return picture(size, [shift](double x, double y) -> std::array<float, 4> {
        const double wall = 0.18 + 0.03 * std::sin(23.0 * x) * std::sin(19.0 * y);
        const double dx = x - 0.85 - shift;
        const double dy = y - 0.45 - 0.3 * shift;
        const double head = 1.0 / (1.0 + std::exp(120.0 * (std::sqrt(dx * dx * 1.6 + dy * dy) - 0.25)));
        const double skin = 0.55 + 0.12 * std::sin(41.0 * dx) * std::cos(37.0 * dy) + 0.1 * std::sin(17.0 * dx + 11.0 * dy);
        const double value = wall * (1.0 - head) + skin * head;
        return {static_cast<float>(value), static_cast<float>(0.8 * value), static_cast<float>(0.6 * value), 1.0F};
    });
}

void testMorph(GpuComposition& gpu, const QSize& size) {
    std::printf("== morph cut\n");
    const QImage before = portrait(size, 0.0);
    const QImage after = portrait(size, 0.06);
    const QImage truth = portrait(size, 0.03);
    const QImage morph = mixed(TransitionKind::MorphCut, 0.5F, before, after);
    const double error = pictureDifference(morph, truth).mean;
    const double fade = pictureDifference(mixed(TransitionKind::CrossDissolve, 0.5F, before, after), truth).mean;
    std::printf("   half way: mean error %.5f, a dissolve %.5f\n", error, fade);
    check(error < 0.35 * fade, QStringLiteral("the morph cut shows two heads"));
    save(morph, QStringLiteral("morph.png"));
    if (gpu.isAvailable()) {
        for (const bool incomingSecond : {true, false}) {
            const FrameComposition composition = joined(TransitionKind::MorphCut, 0.5F, incomingSecond);
            FrameComposition reference = composition;
            reference.canvas = size;
            const auto difference = pictureDifference(gpu.render(composition, before, after), reference.composeReference(before, after));
            std::printf("   GPU against CPU: largest %.1e, mean %.1e, %.3f %% of the pixels apart\n", difference.largest, difference.mean, 100.0 * difference.apart);
            check(difference.mean < 1e-4 && difference.apart < 0.01, QStringLiteral("the morph cut is another on the GPU"));
        }
    }
}

void testGpu(GpuComposition& gpu, const QSize& size) {
    std::printf("== GPU against the CPU reference\n");
    const QImage a = outgoing(size);
    const QImage b = incoming(size);
    for (const TransitionKind kind : transitionKinds) {
        if (kind == TransitionKind::MorphCut) {
            continue; // above, with pictures that belong together
        }
        double largest = 0.0;
        double apart = 0.0;
        for (const float progress : {0.07F, 0.31F, 0.5F, 0.66F, 0.93F}) {
            FrameComposition composition = joined(kind, progress);
            composition.canvas = size;
            const auto difference = pictureDifference(gpu.render(composition, a, b), composition.composeReference(a, b));
            largest = std::max(largest, difference.largest);
            apart = std::max(apart, difference.apart);
        }
        std::printf("   %-14s largest %.1e, %.3f %% of the pixels apart\n", qPrintable(name(kind)), largest, 100.0 * apart);
        // A rounded position may fall to the neighbour in single places.
        check(apart < 0.002, name(kind) + QStringLiteral(" is another on the GPU"));
    }
}

void testCost() {
    std::printf("== cost at 3840 x 2160 (a frame with upload and download)\n");
    const QSize size(3840, 2160);
    GpuComposition gpu(size);
    const QImage a = outgoing(size);
    const QImage b = incoming(size);
    const double plain = gpu.cost(joined(TransitionKind::CrossDissolve, 0.5F), a, b);
    std::printf("   crossDissolve  %.1f ms\n", plain);
    for (const TransitionKind kind : {TransitionKind::Clock, TransitionKind::Zoom, TransitionKind::WhipPan, TransitionKind::CameraPush, TransitionKind::LensBlur,
                                      TransitionKind::LightLeak, TransitionKind::FilmBurn, TransitionKind::Glitch, TransitionKind::MorphCut}) {
        const double more = gpu.cost(joined(kind, 0.5F), a, b, 5) - plain;
        std::printf("   %-14s %+.1f ms\n", qPrintable(name(kind)), more);
        check(more < 120.0, name(kind) + QStringLiteral(" is too slow: %1 ms").arg(more));
    }
}

} // namespace

void edittests::testTransitions() {
    const QSize size(320, 180);
    testEnds();
    testMeaning();
    GpuComposition gpu(size);
    testMorph(gpu, size);
    if (gpu.isAvailable()) {
        testGpu(gpu, size);
        testCost();
    }
}
