// Optical flow, OpticalFlow Retime and VectorBlur: pictures that move in a known
// way (shifted, turned, scaled, a square in front of a ground) against that motion,
// the pictures between them and a true motion blur; the nodes in a graph; the
// timing of a Retime; the GPU against the CPU reference, whole and in tiles; the
// time at UHD.
//
// Exits with 0 and a "skipped" note for the GPU part without a Vulkan device.
#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Kernels/OpticalFlow.h"
#include "backend/Effects/Kernels/VectorBlur.h"
#include "backend/Effects/Motion/Retime.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <functional>

using fxtest::add;
using fxtest::check;
using fxtest::require;
using fxtest::wire;

namespace {

struct Point {
    float x = 0.0F;
    float y = 0.0F;
};
using Rgb = std::array<float, 3>;

float hashed(int x, int y, int seed) {
    auto h = static_cast<std::uint32_t>(x * 374761393 + y * 668265263 + seed * 144665);
    h = (h ^ (h >> 13U)) * 1274126177U;
    return static_cast<float>((h ^ (h >> 16U)) & 0xffffU) / 65535.0F;
}

float blended(float a, float b, float t) { return a + (b - a) * t; }

// Smooth noise of several sizes: detail for the fine levels, shapes for the coarse.
float noise(float x, float y, int seed) {
    float sum = 0.0F;
    float weight = 0.5F;
    for (float size = 64.0F; size >= 4.0F; size *= 0.5F) {
        const float fx = std::floor(x / size);
        const float fy = std::floor(y / size);
        const auto smooth = [](float t) { return t * t * (3.0F - 2.0F * t); };
        const float tx = smooth(x / size - fx);
        const float ty = smooth(y / size - fy);
        const int ix = static_cast<int>(fx);
        const int iy = static_cast<int>(fy);
        const float top = blended(hashed(ix, iy, seed), hashed(ix + 1, iy, seed), tx);
        const float low = blended(hashed(ix, iy + 1, seed), hashed(ix + 1, iy + 1, seed), tx);
        sum += weight * blended(top, low, ty);
        weight *= 0.65F;
        ++seed;
    }
    return sum;
}
Rgb texture(Point at, int seed) {
    return {0.9F * noise(at.x, at.y, seed), 0.8F * noise(at.x, at.y, seed + 40), 0.7F * noise(at.x, at.y, seed + 80)};
}

QImage pictureOf(const QSize& size, const std::function<Rgb(Point)>& colour) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            const Rgb value = colour({static_cast<float>(x), static_cast<float>(y)});
            std::copy(value.begin(), value.end(), row + x * 4);
            row[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

const float* pixel(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

// B (media 0) after A (the picture).
void start(EffectChain* chain) {
    chain->append({EffectKernel::Push, {}});
    chain->append({EffectKernel::Push, {}});
    chain->appendMedia({QStringLiteral("b"), 0}, MediaFit::InPlace);
}
EffectChain flowChain(const QSize& size, OpticalFlow::Layer layer, const OpticalFlow::Settings& settings = {}) {
    EffectChain chain;
    start(&chain);
    require(OpticalFlow::append(&chain, size, settings), QStringLiteral("the passes are appended"));
    chain.append({EffectKernel::FlowLayer, {static_cast<float>(layer), 1.5F}});
    return chain;
}
struct Error {
    double mean = 0.0;
    double wrong = 0.0; // share further off than a pixel
};
// Of the vectors (y up) to `motion` (y down) where `counts`.
Error errorOf(const QImage& vectors, const std::function<Point(Point)>& motion, const std::function<bool(Point)>& counts) {
    Error error;
    int count = 0;
    for (int y = 0; y < vectors.height(); ++y) {
        for (int x = 0; x < vectors.width(); ++x) {
            const Point at{static_cast<float>(x), static_cast<float>(y)};
            if (!counts(at)) {
                continue;
            }
            const Point u = motion(at);
            const float off = std::hypot(pixel(vectors, x, y)[0] - u.x, -pixel(vectors, x, y)[1] - u.y);
            error.mean += off;
            error.wrong += off > 1.0F ? 1.0 : 0.0;
            ++count;
        }
    }
    error.mean /= std::max(count, 1);
    error.wrong /= std::max(count, 1);
    return error;
}

constexpr QSize Size(400, 260);

void testMotions() {
    const auto inside = [](Point u, Point at) {
        return at.x + u.x > 2.0F && at.y + u.y > 2.0F && at.x + u.x < 398.0F && at.y + u.y < 258.0F;
    };
    struct Case {
        const char* name;
        std::function<Point(Point)> motion; // of the point of A at `at`
        double mean;
    };
    const auto shift = [](float x, float y) { return [=](Point) { return Point{x, y}; }; };
    const auto turn = [](float angle, float scale) {
        return [=](Point at) {
            const float x = at.x - 200.0F;
            const float y = at.y - 130.0F;
            const float c = std::cos(angle) * scale;
            const float s = std::sin(angle) * scale;
            return Point{c * x - s * y - x, s * x + c * y - y};
        };
    };
    const Case cases[] = {{"at rest", shift(0.0F, 0.0F), 0.01}, {"0.4 px", shift(0.4F, -0.25F), 0.12}, {"a few px", shift(3.3F, -1.7F), 0.12},
                          {"40 px", shift(38.4F, 11.2F), 0.2}, {"turned", turn(0.06F, 1.0F), 0.15}, {"scaled", turn(0.0F, 1.08F), 0.15}};
    const QImage a = pictureOf(Size, [](Point at) { return texture(at, 1); });
    for (const Case& test : cases) {
        // The motions are affine: the picture after them by three steps of a fixed point.
        const QImage b = pictureOf(Size, [&](Point at) {
            Point from = at;
            for (int i = 0; i < 12; ++i) {
                const Point u = test.motion(from);
                from = {at.x - u.x, at.y - u.y};
            }
            return texture(from, 1);
        });
        QElapsedTimer timer;
        timer.start();
        const QImage forward = flowChain(Size, OpticalFlow::Layer::Forward).applyReference(a, {b});
        const Error error = errorOf(forward, test.motion, [&](Point at) { return inside(test.motion(at), at); });
        std::printf("%-9s: %.3f px off on average, %.2f %% over a pixel (%lld ms on the CPU)\n", test.name, error.mean, 100.0 * error.wrong,
                    static_cast<long long>(timer.elapsed()));
        check(error.mean < test.mean && error.wrong < 0.02, QStringLiteral("motion: %1").arg(QLatin1String(test.name)));
    }
}

// A square that moves in front of a ground that moves the other way.
struct Passing {
    Point front{18.0F, -6.0F};
    Point ground{-3.0F, 2.0F};

    static bool within(Point at) { return at.x > 130.0F && at.x < 250.0F && at.y > 80.0F && at.y < 180.0F; }
    bool isFront(Point at, float time) const { return within({at.x - time * front.x, at.y - time * front.y}); }
    Point motion(Point at) const { return isFront(at, 0.0F) ? front : ground; }
    Rgb colour(Point at, float time) const {
        if (isFront(at, time)) {
            return texture({at.x - time * front.x, at.y - time * front.y}, 300);
        }
        const Rgb value = texture({at.x - time * ground.x, at.y - time * ground.y}, 1);
        return {0.6F * value[0], 0.9F * value[1], value[2]};
    }
    QImage at(float time) const {
        return pictureOf(Size, [&](Point p) { return colour(p, time); });
    }
    // Ground that the square covers in the next picture.
    bool isHidden(Point at) const { return !isFront(at, 0.0F) && isFront({at.x + ground.x, at.y + ground.y}, 1.0F); }
};

void testOcclusion() {
    const Passing scene;
    const QImage a = scene.at(0.0F);
    const QImage b = scene.at(1.0F);
    const auto inside = [](Point at) { return at.x > 6.0F && at.y > 6.0F && at.x < 394.0F && at.y < 254.0F; };
    const QImage forward = flowChain(Size, OpticalFlow::Layer::Forward).applyReference(a, {b});
    const Error seen = errorOf(forward, [&](Point at) { return scene.motion(at); }, [&](Point at) { return inside(at) && !scene.isHidden(at); });
    std::printf("passing  : %.3f px off on average, %.2f %% over a pixel\n", seen.mean, 100.0 * seen.wrong);
    check(seen.mean < 0.6 && seen.wrong < 0.06, QStringLiteral("two motions keep apart"));
    const QImage hidden = flowChain(Size, OpticalFlow::Layer::Occlusion).applyReference(a, {b});
    int found = 0;
    int there = 0;
    int mistaken = 0;
    int visible = 0;
    for (int y = 6; y < 254; ++y) {
        for (int x = 6; x < 394; ++x) {
            const bool wanted = scene.isHidden({static_cast<float>(x), static_cast<float>(y)});
            const bool is = pixel(hidden, x, y)[0] > 0.5F;
            there += wanted ? 1 : 0;
            visible += wanted ? 0 : 1;
            found += wanted && is ? 1 : 0;
            mistaken += !wanted && is ? 1 : 0;
        }
    }
    std::printf("hidden   : %.1f %% of it found, %.2f %% of the rest taken for it\n", 100.0 * found / there, 100.0 * mistaken / visible);
    check(found > 0.75 * there && mistaken < 0.045 * visible, QStringLiteral("what the square hides is known"));
}

double apartFrom(const QImage& a, const QImage& b) {
    double sum = 0.0;
    int count = 0;
    for (int y = 6; y < a.height() - 6; ++y) {
        for (int x = 6; x < a.width() - 6; ++x) {
            for (int c = 0; c < 3; ++c) {
                sum += std::abs(static_cast<double>(pixel(a, x, y)[c]) - static_cast<double>(pixel(b, x, y)[c]));
                ++count;
            }
        }
    }
    return sum / count;
}

// The nodes read other frames through the host: requests of the clip.
EffectChain nodeChain(const EffectStack& stack, const QSize& size, qint64 frame, double rate = 24.0) {
    EffectContext context = fxtest::contextOf(size);
    context.frame = frame;
    context.sourceFrame = frame;
    context.clip = QStringLiteral("clip");
    context.rate = FrameRate::fromDouble(rate);
    bool complete = false;
    EffectChain chain = stack.chain(context, &complete);
    require(complete, QStringLiteral("the graph is complete"));
    return chain;
}
std::vector<qint64> framesOf(const EffectChain& chain) {
    std::vector<qint64> frames;
    for (const EffectMediaRequest& request : chain.media()) {
        frames.push_back(request.frame);
    }
    return frames;
}
EffectStack alone(const char* id, const std::vector<std::pair<const char*, float>>& values = {}) {
    EffectStack stack;
    const int node = add(stack, id, values);
    wire(stack, EffectStack::MediaIn, node);
    wire(stack, node, EffectStack::MediaOut);
    return stack;
}

void testHeldFrames() {
    const auto shown = [](const char* id, const std::vector<std::pair<const char*, float>>& values, qint64 frame) {
        const EffectChain chain = nodeChain(alone(id, values), Size, frame);
        return chain.passes().empty() ? std::vector<qint64>{frame} : framesOf(chain);
    };
    const auto is = [&](const char* id, const std::vector<std::pair<const char*, float>>& values, qint64 frame, qint64 wanted) {
        const std::vector<qint64> frames = shown(id, values, frame);
        check(frames == std::vector<qint64>{wanted}, QStringLiteral("%1 at %2 shows %3, not %4").arg(QLatin1String(id)).arg(frame).arg(wanted).arg(frames.empty() ? -1 : frames.front()));
    };
    is("motion.framehold", {{"frame", 12.0F}}, 40, 12);
    is("motion.framehold", {{"frame", 12.0F}}, 3, 12);
    is("motion.framehold", {{"frame", 12.0F}}, 12, 12);
    is("motion.framehold", {{"frame", 10.0F}, {"every", 4.0F}}, 19, 18);
    is("motion.framehold", {{"frame", 10.0F}, {"every", 4.0F}}, 9, 10);
    is("motion.timeoffset", {}, 7, 6);
    is("motion.timeoffset", {{"frames", 5.0F}}, 7, 12);
    is("motion.timeoffset", {{"frames", 0.0F}}, 7, 7);
    check(alone("motion.timeoffset").isTimeDependent(), QStringLiteral("the picture changes with time"));
    // One behind the other: the offsets add up; and what lies before moves in time too.
    EffectStack twice;
    const int first = add(twice, "motion.timeoffset", {{"frames", -2.0F}});
    const int second = add(twice, "motion.framehold", {{"frame", 20.0F}});
    wire(twice, EffectStack::MediaIn, first);
    wire(twice, first, second);
    wire(twice, second, EffectStack::MediaOut);
    check(framesOf(nodeChain(twice, Size, 3)) == std::vector<qint64>{18}, QStringLiteral("a held frame of a shifted picture"));
}

void testBetween() {
    const Passing scene;
    const QImage a = scene.at(0.0F);
    const QImage b = scene.at(1.0F);
    for (const float part : {0.1F, 0.5F, 0.8F}) {
        const EffectStack stack = alone("motion.retime", {{"timing", 1.0F}, {"source", 6.0F + part}});
        const EffectChain chain = nodeChain(stack, Size, 6);
        check(framesOf(chain) == std::vector<qint64>{7}, QStringLiteral("a Retime reads the frame itself and the next"));
        const QImage truth = scene.at(part);
        const QImage made = chain.applyReference(a, {b});
        QImage crossfade = a.copy();
        for (int y = 0; y < Size.height(); ++y) {
            auto* row = reinterpret_cast<float*>(crossfade.scanLine(y));
            for (int i = 0; i < Size.width() * 4; ++i) {
                row[i] += (pixel(b, 0, y)[i] - row[i]) * part;
            }
        }
        const double off = apartFrom(made, truth);
        const double plain = apartFrom(crossfade, truth);
        std::printf("between  : at %.1f %.4f off, a crossfade %.4f\n", static_cast<double>(part), off, plain);
        check(off < 0.3 * plain, QStringLiteral("a picture between two frames follows the motion"));
    }
    // Nothing in common: suppressed, the crossfade shows instead of torn pieces.
    const QImage other = pictureOf(Size, [](Point at) { return texture(at, 900); });
    const EffectStack cut = alone("motion.retime", {{"timing", 1.0F}, {"source", 6.5F}, {"suppression", 1.0F}});
    const QImage made = nodeChain(cut, Size, 6).applyReference(a, {other});
    QImage fade = a.copy();
    for (int y = 0; y < Size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(fade.scanLine(y));
        for (int i = 0; i < Size.width() * 4; ++i) {
            row[i] = 0.5F * (row[i] + pixel(other, 0, y)[i]);
        }
    }
    const EffectStack raw = alone("motion.retime", {{"timing", 1.0F}, {"source", 6.5F}, {"suppression", 0.0F}});
    const double kept = apartFrom(nodeChain(raw, Size, 6).applyReference(a, {other}), fade);
    std::printf("cut      : %.4f from a crossfade, %.4f without suppression\n", apartFrom(made, fade), kept);
    check(apartFrom(made, fade) < 0.6 * kept, QStringLiteral("across a cut the fallback shows"));
}

void testTiming() {
    using Retime::momentAt;
    const auto is = [](const Retime::Moment& m, std::int64_t first, std::int64_t second, float part) {
        return m.first == first && (part == 0.0F || m.second == second) && std::abs(m.part - part) < 1e-4F;
    };
    check(is(momentAt(3.0, 0.0, 24.0), 3, 4, 0.0F) && is(momentAt(3.25, 0.0, 24.0), 3, 4, 0.25F) && is(momentAt(2.9999, 0.0, 24.0), 3, 4, 0.0F) &&
              is(momentAt(-5.0, 0.0, 24.0), 0, 0, 0.0F) && is(momentAt(std::nan(""), 0.0, 24.0), 0, 0, 0.0F),
          QStringLiteral("the moment between two frames"));
    // 24 pictures on a timeline of 60: they show first at 0, 3, 5, 8, 10 ...
    check(is(momentAt(1.0, 24.0, 60.0), 0, 3, 0.4F) && is(momentAt(4.0, 24.0, 60.0), 3, 5, 0.6F) && is(momentAt(5.0, 24.0, 60.0), 5, 8, 0.0F) &&
              is(momentAt(7.0, 60.0, 24.0), 7, 8, 0.0F),
          QStringLiteral("footage of a lower rate"));
    EffectInstance node = EffectStack::instanceOf(MotionValues::RetimeNode);
    node.values[MotionValues::Speed] = 10.0F;
    node.values[MotionValues::Start] = 20.0F;
    check(std::abs(Retime::positionAt(node, 30) - 21.0) < 1e-6 && Retime::positionAt(node, 12) == 12.0, QStringLiteral("a tenth of the speed from a frame on"));
    // A ramp from 100 % at 20 to 0 % at 40: 10 frames in 20, then it stands.
    node.animation.setKey(MotionValues::Speed, 20, 100.0F);
    node.animation.setKey(MotionValues::Speed, 40, 0.0F);
    check(std::abs(Retime::positionAt(node, 40) - 30.0) < 1e-3 && std::abs(Retime::positionAt(node, 500) - 30.0) < 1e-3 &&
              std::abs(Retime::positionAt(node, 30) - 27.5) < 1e-3,
          QStringLiteral("a ramp adds up"));
    double before = 0.0;
    bool forwards = true;
    for (int frame = 0; frame < 60; ++frame) {
        const double at = Retime::positionAt(node, frame);
        forwards = forwards && at >= before;
        before = at;
    }
    check(forwards, QStringLiteral("a ramp never runs back"));
    QElapsedTimer timer;
    timer.start();
    node.animation.setKey(MotionValues::Speed, 100020, 50.0F);
    const double far = Retime::positionAt(node, 100000);
    std::printf("timing   : a ramp of 100000 frames in %.2f ms\n", static_cast<double>(timer.nsecsElapsed()) / 1e6);
    check(far > 0.0 && timer.elapsed() < 50, QStringLiteral("long ramps are quick"));
}

void testNodes() {
    // The picture of a Flow is its input, without a pass; its layers cost what is read.
    check(nodeChain(alone("motion.flow"), Size, 5).passes().empty(), QStringLiteral("the picture passes a Flow untouched"));
    check(nodeChain(alone("motion.retime", {{"speed", 100.0F}}), Size, 5).passes().empty(), QStringLiteral("at full speed a Retime does nothing"));
    const EffectChain half = nodeChain(alone("motion.retime", {{"speed", 50.0F}}), Size, 10);
    check(half.passes().size() == 1 && framesOf(half) == std::vector<qint64>{5}, QStringLiteral("on a frame a Retime is that frame"));
    // Flow -> VectorBlur: the vectors come along the picture's own wire.
    EffectStack stack;
    const int flow = add(stack, "motion.flow");
    const int blur = add(stack, "motion.vectorblur", {{"angle", 360.0F}, {"samples", 32.0F}});
    wire(stack, EffectStack::MediaIn, flow);
    wire(stack, flow, blur);
    wire(stack, blur, EffectStack::MediaOut);
    const Passing scene;
    const EffectChain chain = nodeChain(stack, Size, 6);
    const QImage a = scene.at(0.0F);
    const QImage blurred = chain.applyReference(a, {scene.at(1.0F)});
    // The truth: many moments of the open shutter.
    QImage truth(Size, QImage::Format_RGBA32FPx4);
    truth.fill(Qt::transparent);
    constexpr int Moments = 48;
    for (int i = 0; i < Moments; ++i) {
        const QImage moment = scene.at((static_cast<float>(i) + 0.5F) / Moments - 0.5F);
        for (int y = 0; y < Size.height(); ++y) {
            auto* row = reinterpret_cast<float*>(truth.scanLine(y));
            for (int x = 0; x < Size.width() * 4; ++x) {
                row[x] += pixel(moment, 0, y)[x] / Moments;
            }
        }
    }
    const double off = apartFrom(blurred, truth);
    const double sharp = apartFrom(a, truth);
    std::printf("blur     : %.4f from a true motion blur, the sharp picture %.4f\n", off, sharp);
    check(off < 0.4 * sharp, QStringLiteral("a blur along the vectors is a motion blur"));
    // Vectors nobody makes: the picture stays.
    const EffectChain none = nodeChain(alone("motion.vectorblur"), Size, 6);
    check(apartFrom(none.applyReference(a, {}), a) < 1e-6, QStringLiteral("without vectors nothing is blurred"));
}

// Straight vectors: how far a square is smeared, where its shutter lies, its alpha.
void testBlur() {
    const QSize size(200, 80);
    QImage square(size, QImage::Format_RGBA32FPx4);
    square.fill(Qt::transparent);
    QImage vectors(size, QImage::Format_RGBA32FPx4);
    vectors.fill(Qt::transparent);
    for (int y = 30; y < 50; ++y) {
        for (int x = 80; x < 120; ++x) {
            const float colour[4] = {2.0F, 0.5F, 0.1F, 1.0F};
            std::copy(colour, colour + 4, reinterpret_cast<float*>(square.scanLine(y)) + x * 4);
            reinterpret_cast<float*>(vectors.scanLine(y))[x * 4] = 60.0F;
        }
    }
    const auto blurred = [&](VectorBlur::Settings settings) {
        EffectChain chain;
        chain.append({EffectKernel::Push, {}});
        chain.appendMedia({QStringLiteral("v"), 0}, MediaFit::InPlace);
        require(VectorBlur::append(&chain, settings), QStringLiteral("a blur"));
        return chain.applyReference(square, {vectors});
    };
    VectorBlur::Settings settings;
    settings.samples = 32;
    settings.softness = 0.0F;
    const auto extent = [&](const QImage& image) {
        int low = size.width();
        int high = 0;
        double sum = 0.0;
        bool colours = true;
        for (int x = 0; x < size.width(); ++x) {
            const float* p = pixel(image, x, 40);
            sum += p[3];
            if (p[3] > 0.02F) {
                low = std::min(low, x);
                high = std::max(high, x);
                colours = colours && std::abs(p[0] - 2.0F) < 1e-3F && std::abs(p[1] - 0.5F) < 1e-3F;
            }
        }
        check(colours, QStringLiteral("transparent pixels do not darken the edge"));
        std::printf("smear    : %d to %d, %.1f px of alpha\n", low, high, sum);
        return std::array<double, 3>{static_cast<double>(low), static_cast<double>(high), sum};
    };
    const auto middle = extent(blurred(settings)); // 30 px about the frame
    check(std::abs(middle[0] - 65.0) < 3.0 && std::abs(middle[1] - 134.0) < 3.0 && std::abs(middle[2] - 40.0) < 2.0,
          QStringLiteral("a square is smeared by its way, half each side, and keeps its weight"));
    settings.middle = 0.5F;
    const auto after = extent(blurred(settings));
    check(std::abs(after[0] - 80.0) < 3.0 && std::abs(after[1] - 149.0) < 3.0, QStringLiteral("the shutter opens at the frame"));
    settings.shutter = 0.0F;
    check(apartFrom(blurred(settings), square) == 0.0, QStringLiteral("a closed shutter changes nothing"));
}

void testGpu() {
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("GPU part skipped: %s\n", qPrintable(error));
        return;
    }
    const Passing scene;
    fxtest::GpuCheck gpu(scene.at(0.0F));
    const std::vector<QImage> next{scene.at(1.0F)};
    // One step of every kernel to the last digits.
    EffectChain pair;
    start(&pair);
    pair.append({EffectKernel::FlowPair, {}});
    gpu.compare("pair", pair, next);
    pair.append({EffectKernel::FlowFeatures, {}});
    gpu.compare("features", pair, next);
    OpticalFlow::Settings once;
    once.level = 3;
    once.warps = 1;
    once.steps = 1;
    gpu.compare("one step", flowChain(Size, OpticalFlow::Layer::Forward, once), next);
    // The whole: hundreds of steps make more of a rounding where something passes, so
    // most pixels have to agree, not every one.
    const auto agree = [&](const char* label, const EffectChain& chain, float close) {
        ExportComposition frame;
        frame.primary = {nullptr, gpu.picture()};
        frame.composition.primary.effects = chain;
        frame.primaryMedia.push_back({nullptr, next.front()});
        const QImage there = gpu.render(frame, Size);
        const QImage here = chain.applyReference(gpu.picture(), next);
        int apart = 0;
        for (int y = 0; y < Size.height(); ++y) {
            for (int x = 0; x < Size.width(); ++x) {
                for (int c = 0; c < 4; ++c) {
                    if (!(std::abs(pixel(there, x, y)[c] - pixel(here, x, y)[c]) < close)) {
                        ++apart;
                        break;
                    }
                }
            }
        }
        const double share = static_cast<double>(apart) / (Size.width() * Size.height());
        std::printf("%-12s: %.3f %% of the pixels over %.3f apart\n", label, 100.0 * share, static_cast<double>(close));
        check(share < 0.003, QStringLiteral("%1: GPU and CPU agree").arg(QLatin1String(label)));
    };
    for (const OpticalFlow::Layer layer : {OpticalFlow::Layer::Forward, OpticalFlow::Layer::Backward, OpticalFlow::Layer::Occlusion}) {
        agree(OpticalFlow::LayerNames[static_cast<std::size_t>(layer)], flowChain(Size, layer), 0.02F);
    }
    agree("between", nodeChain(alone("motion.retime", {{"timing", 1.0F}, {"source", 6.4F}}), Size, 6), 0.002F);
    EffectStack stack;
    const int flow = add(stack, "motion.flow");
    const int blur = add(stack, "motion.vectorblur", {{"angle", 270.0F}, {"offset", 60.0F}});
    wire(stack, EffectStack::MediaIn, flow);
    wire(stack, flow, blur);
    wire(stack, blur, EffectStack::MediaOut);
    agree("flow and blur", nodeChain(stack, Size, 6), 0.002F);
    // Tiles read what the whole reads.
    ExportComposition frame;
    frame.primary = {nullptr, gpu.picture()};
    frame.primaryMedia.push_back({nullptr, next.front()});
    for (const char* id : {"motion.retime", "motion.vectorblur"}) {
        const bool retime = QLatin1String(id) == QLatin1String("motion.retime");
        frame.composition.primary.effects = nodeChain(retime ? alone(id, {{"timing", 1.0F}, {"source", 6.4F}}) : stack, Size, 6);
        QImage pictures[2];
        for (int tiled = 0; tiled < 2; ++tiled) {
            ExportRenderSettings settings;
            settings.outputSize = Size;
            settings.outputBits = 32;
            settings.alpha = true;
            settings.effectMemory = tiled ? 1 : 0;
            require(gpu.renderer().configure(settings, &error) && gpu.renderer().render(frame, &pictures[tiled], &error), error);
        }
        check(pictures[0] == pictures[1], QStringLiteral("%1 in tiles is the same to the bit").arg(QLatin1String(id)));
    }
    // Time: two in a row against none, so transfers cancel out.
    const QSize uhd(3840, 2160);
    const QImage first = pictureOf(uhd, [](Point at) { return texture(at, 1); });
    const QImage second = pictureOf(uhd, [](Point at) { return texture({at.x - 21.0F, at.y + 9.0F}, 1); });
    ExportRenderSettings settings;
    settings.outputSize = uhd;
    settings.outputBits = 32;
    settings.alpha = true;
    require(gpu.renderer().configure(settings, &error), error);
    const auto time = [&](const EffectChain& chain, int times) {
        ExportComposition large;
        large.primary = {nullptr, first};
        EffectChain all;
        for (int i = 0; i < times; ++i) {
            all.appendChain(chain);
        }
        if (times == 0 && !chain.media().empty()) {
            all.append({EffectKernel::Push, {}});
            all.appendMedia(EffectMediaRequest{QStringLiteral("clip|x"), 7}, MediaFit::InPlace);
            all.append({EffectKernel::Merge, {0.0F, 0.0F}});
        }
        large.composition.primary.effects = all;
        large.primaryMedia.assign(all.media().size(), {nullptr, second});
        double best = 1e30;
        for (int run = 0; run < 4; ++run) {
            QImage image;
            QElapsedTimer timer;
            timer.start();
            require(gpu.renderer().render(large, &image, &error), error);
            best = std::min(best, static_cast<double>(timer.nsecsElapsed()) / 1e6);
        }
        return best;
    };
    constexpr int Repeats = 4;
    const EffectChain flowOnly = nodeChain(stack, uhd, 6);
    const EffectChain between = nodeChain(alone("motion.retime", {{"timing", 1.0F}, {"source", 6.4F}}), uhd, 6);
    EffectChain blurOnly;
    blurOnly.append({EffectKernel::Push, {}});
    blurOnly.append({EffectKernel::Fill, {80.0F, 20.0F, 0.0F, 1.0F}});
    VectorBlur::Settings wide;
    wide.shutter = 1.0F;
    require(VectorBlur::append(&blurOnly, wide), QStringLiteral("a blur"));
    const auto cost = [&](const EffectChain& chain) { return (time(chain, Repeats) - time(chain, 0)) / Repeats; };
    std::printf("3840 x 2160: flow and blur %.1f ms, between two frames %.1f ms, blur alone (16 samples) %.1f ms\n",
                cost(flowOnly), cost(between), cost(blurOnly));
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testMotions();
    testOcclusion();
    testHeldFrames();
    testBetween();
    testTiming();
    testNodes();
    testBlur();
    testGpu();
    return fxtest::finish("optical_flow_tests");
}
