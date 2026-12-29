// Keying without a GPU (CPU reference; vulkan_keying_tests compares the GPU
// with it): every node against a screen shot whose alpha, foreground and
// screen are known, the matte inputs of the keyers, and the alpha state.
#include "Support/GraphBuild.h"
#include "Support/ScreenShot.h"

#include "backend/Effects/Stack/AlphaState.h"
#include "backend/Effects/Stack/NodeView.h"

#include <QCoreApplication>

#include <functional>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::pixelOf;
using fxtest::require;
using fxtest::wire;

namespace {

constexpr int Width = 160;
constexpr int Height = 100;
constexpr int In = EffectStack::MediaIn;
constexpr int Out = EffectStack::MediaOut;

QString text(const char* message) { return QString::fromUtf8(message); }

// A constant picture as a graph node.
int fill(EffectStack& stack, float r, float g, float b, float a) {
    const int node = add(stack, "composite.background", {{"opacity", a}});
    const int index = stack.indexOfNode(node);
    stack.setValues(index, {r, g, b, a});
    return node;
}

// A picture as a media node of the graph; its picture goes into `media`.
int still(EffectStack& stack, const char* name) {
    EffectInstance instance = EffectStack::instanceOf(QStringLiteral("composite.media"));
    instance.media = QString::fromLatin1(name);
    return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(instance)))].nodeId;
}

QImage run(const EffectStack& stack, const QImage& picture, const std::vector<std::pair<QString, QImage>>& media = {}) {
    const EffectChain chain = chainOf(stack, picture.size());
    std::vector<QImage> pictures;
    for (const EffectMediaRequest& request : chain.media()) {
        for (const auto& [name, image] : media) {
            if (name == request.media) {
                pictures.push_back(image);
            }
        }
    }
    require(pictures.size() == chain.media().size(), text("A media picture of the test is missing."));
    return chain.applyReference(picture, pictures);
}

// Mean and largest difference of `channel` where `where` holds.
struct Difference {
    double mean = 0.0;
    double worst = 0.0;
};
Difference difference(const QImage& a, const QImage& b, int first, int last,
                      const std::function<bool(int, int)>& where = {}) {
    Difference result;
    double count = 0.0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            if (where && !where(x, y)) {
                continue;
            }
            for (int c = first; c <= last; ++c) {
                const double d = std::abs(pixelOf(a, x, y)[c] - pixelOf(b, x, y)[c]);
                result.mean += d;
                result.worst = std::max(result.worst, d);
                count += 1.0;
            }
        }
    }
    require(count > 0.0, text("No pixel of the test picture matches."));
    result.mean /= count;
    return result;
}

const fxtest::ScreenShot& shot() {
    static const fxtest::ScreenShot value = fxtest::screenShot(Width, Height);
    return value;
}

// The picture with the true alpha (what a perfect keyer puts out).
QImage keyed() {
    QImage image = shot().picture;
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            pixelOf(image, x, y)[3] = pixelOf(shot().alpha, x, y)[3];
        }
    }
    return image;
}

void testPlateAndKey() {
    EffectStack plates;
    wire(plates, In, add(plates, "key.plate"));
    wire(plates, plates.instances().back().nodeId, Out);
    const QImage plate = run(plates, shot().picture);
    const Difference screen = difference(plate, shot().screen, 0, 2);
    std::printf("clean plate: mean %.4f, worst %.4f\n", screen.mean, screen.worst);
    // Worst: behind half-transparent hairs, which still look like screen.
    check(screen.mean < 0.005 && screen.worst < 0.2, text("The clean plate matches the hidden screen."));
    check(difference(plate, shot().screen, 3, 3).worst < 1e-3, text("The clean plate is opaque."));

    // With the exact plate the key is exact; black / white clip off.
    const std::vector<std::pair<const char*, float>> open{{"black", 0.0F}, {"white", 1.0F}};
    EffectStack exact;
    const int key = add(exact, "key.ibk", open);
    const int source = still(exact, "plate");
    wire(exact, In, key);
    wire(exact, source, key, EffectPorts::Second);
    wire(exact, key, Out);
    const QImage alpha = run(exact, shot().picture, {{QStringLiteral("plate"), shot().screen}});
    check(difference(alpha, shot().alpha, 3, 3).worst < 1e-4, text("A true clean plate gives the true alpha."));
    check(difference(alpha, shot().picture, 0, 2).worst == 0.0, text("The key leaves the colours alone."));

    // Without a plate it makes its own, far better than a key colour on an
    // unevenly lit screen.
    EffectStack automatic;
    const int own = add(automatic, "key.ibk");
    wire(automatic, In, own);
    wire(automatic, own, Out);
    EffectStack chroma;
    const int classic = add(chroma, "mask.chroma");
    wire(chroma, In, classic);
    wire(chroma, classic, Out);
    const double ibk = difference(run(automatic, shot().picture), shot().alpha, 3, 3).mean;
    const double colour = difference(run(chroma, shot().picture), shot().alpha, 3, 3).mean;
    std::printf("mean alpha error: IBK %.4f, Chroma Keyer %.4f\n", ibk, colour);
    check(ibk < 0.01 && ibk < colour, text("The image-based key copes with uneven lighting."));

    // No screen in the picture: nothing is keyed.
    QImage grey(32, 32, QImage::Format_RGBA32FPx4);
    grey.fill(Qt::gray);
    check(std::abs(pixelOf(run(automatic, grey), 9, 9)[3] - 1.0F) < 1e-6F, text("A picture without a screen stays opaque."));
}

void testUnmix() {
    const auto unmixed = [](float method) {
        EffectStack stack;
        const int node = add(stack, "key.unmix", {{"method", method}});
        const int source = still(stack, "plate");
        wire(stack, In, node);
        wire(stack, source, node, EffectPorts::Second);
        wire(stack, node, Out);
        return run(stack, keyed(), {{QStringLiteral("plate"), shot().screen}});
    };
    const auto edge = [](int x, int y) {
        const float a = pixelOf(shot().alpha, x, y)[3];
        return a > 0.05F && a < 0.95F;
    };
    const QImage closed = unmixed(1.0F);
    check(difference(closed, shot().foreground, 0, 2, edge).worst < 1e-3, text("Closed form: the true foreground."));
    const QImage combined = unmixed(0.0F);
    const Difference both = difference(combined, shot().foreground, 0, 2, edge);
    const Difference before = difference(keyed(), shot().foreground, 0, 2, edge);
    std::printf("edge colour error: keyed %.4f, unmixed %.4f\n", before.mean, both.mean);
    check(both.mean < before.mean * 0.15, text("Unmixing removes the screen from the edge colours."));
    check(difference(combined, keyed(), 3, 3).worst == 0.0, text("Unmixing keeps the matte."));
    // Extrapolated colours never show the screen.
    const QImage extrapolated = unmixed(2.0F);
    check(difference(extrapolated, shot().foreground, 0, 2, edge).mean < 0.12, text("Extrapolated foreground."));
}

void testLightWrap() {
    // An upright edge at x = 48: grey, opaque to the right; a lamp fills the background.
    const auto picture = [](const std::function<std::array<float, 4>(int, int)>& colour) {
        QImage image(96, 64, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 96; ++x) {
                const std::array<float, 4> value = colour(x, y);
                std::copy(value.begin(), value.end(), pixelOf(image, x, y));
            }
        }
        return image;
    };
    const QImage front = picture([](int x, int) { return std::array<float, 4>{0.2F, 0.2F, 0.2F, x >= 48 ? 1.0F : 0.0F}; });
    const QImage lamp = picture([](int, int) { return std::array<float, 4>{4.0F, 1.0F, 0.0F, 1.0F}; });
    const auto wrapped = [&](const std::vector<std::pair<const char*, float>>& values, bool wired = true) {
        EffectStack stack;
        const int node = add(stack, "key.lightwrap", values);
        wire(stack, In, node);
        if (wired) {
            wire(stack, still(stack, "plate"), node, EffectPorts::Second);
        }
        wire(stack, node, Out);
        return run(stack, front, {{QStringLiteral("plate"), lamp}});
    };
    const QImage plus = wrapped({{"width", 9.0F}, {"amount", 0.5F}});
    check(difference(plus, front, 3, 3).worst == 0.0, text("Light Wrap keeps alpha."));
    const float* edge = pixelOf(plus, 48, 30);
    check(edge[0] > 1.5F && edge[0] < 2.21F && std::abs((edge[0] - 0.2F) - 4.0F * (edge[1] - 0.2F)) < 1e-3F && edge[2] == 0.2F, text("The edge takes the colour behind it, beyond 1."));
    check(pixelOf(plus, 51, 30)[0] < edge[0] && std::abs(pixelOf(plus, 70, 30)[0] - 0.2F) < 1e-3F, text("Inside there is none."));
    const QImage screen = wrapped({{"width", 9.0F}, {"amount", 0.1F}, {"mode", 1.0F}});
    check(pixelOf(screen, 48, 30)[0] > 0.3F && pixelOf(screen, 48, 30)[0] < 0.2F + 0.4F * 0.8F + 1e-4F, text("Screen leaves less room to bright colours."));
    check(difference(wrapped({{"threshold", 5.0F}}), front, 0, 3).worst == 0.0, text("Only brighter light wraps."));
    check(difference(wrapped({}, false), front, 0, 3).worst == 0.0, text("Without a background nothing changes."));

    EffectStack soft;
    const int node = add(soft, "key.edgeblur", {{"size", 6.0F}});
    wire(soft, In, node);
    wire(soft, node, Out);
    const QImage blurred = run(soft, front);
    check(pixelOf(blurred, 48, 30)[3] < 0.7F && pixelOf(blurred, 47, 30)[3] > 0.3F, text("Edge Blur softens the edge."));
    check(std::abs(pixelOf(blurred, 47, 30)[0] - 0.2F) < 1e-3F, text("No dark fringe."));
    check(pixelOf(blurred, 80, 30)[3] == 1.0F && pixelOf(blurred, 10, 30)[3] == 0.0F, text("Away from the edge nothing changes."));
}

void testEdgeExtend() {
    EffectStack stack;
    const int node = add(stack, "key.edge");
    wire(stack, In, node);
    wire(stack, node, Out);
    // A red square on a black, transparent surrounding.
    QImage picture(96, 64, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 96; ++x) {
            const bool inside = x >= 30 && x < 60 && y >= 20 && y < 44;
            const float values[4] = {inside ? 3.0F : 0.0F, inside ? 0.5F : 0.0F, 0.0F, inside ? 1.0F : 0.0F};
            std::copy(values, values + 4, pixelOf(picture, x, y));
        }
    }
    const QImage result = run(stack, picture);
    check(difference(result, picture, 3, 3).worst == 0.0, text("Edge Extend keeps alpha."));
    check(std::abs(pixelOf(result, 40, 30)[0] - 3.0F) < 1e-6F, text("Solid colours stay."));
    for (const int distance : {1, 4, 12, 24}) {
        const float* p = pixelOf(result, 30 - distance, 30);
        check(std::abs(p[0] - 3.0F) < 1e-3F && std::abs(p[1] - 0.5F) < 1e-3F,
              QStringLiteral("The colour reaches %1 px outward (%2).").arg(distance).arg(p[0]));
    }
}

void testRefine() {
    // The matte is a hard, 3 px too large ellipse; the picture has the edge.
    const fxtest::ScreenShot& s = shot();
    QImage rough = s.alpha;
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            const float dx = static_cast<float>(x) + 0.5F - 0.5F * Width;
            const float dy = static_cast<float>(y) + 0.5F - 0.55F * Height;
            const float m = std::sqrt(dx * dx + dy * dy) < 0.22F * Height + 3.0F ? 1.0F : 0.0F;
            std::fill_n(pixelOf(rough, x, y), 4, m);
        }
    }
    const auto refine = [&](float trimap, float radius) {
        EffectStack stack;
        const int node = add(stack, "key.refine", {{"trimap", trimap}, {"radius", radius}, {"band", 8.0F}});
        const int matte = still(stack, "matte");
        wire(stack, In, node);
        wire(stack, matte, node, EffectPorts::Second);
        wire(stack, node, Out);
        return run(stack, s.picture, {{QStringLiteral("matte"), rough}});
    };
    const double before = difference(rough, s.alpha, 3, 3).mean;
    for (const float radius : {4.0F, 12.0F}) {
        const QImage result = refine(1.0F, radius);
        const double after = difference(result, s.alpha, 3, 3).mean;
        std::printf("guided matte, radius %.0f: error %.4f -> %.4f\n", static_cast<double>(radius), before, after);
        // Four pixels of window cannot bridge three pixels of offset fully.
        check(after < before * (radius > 4.0F ? 0.7 : 0.95), text("The guided filter moves the matte onto the picture's edge."));
        check(difference(result, s.picture, 0, 2).worst == 0.0, text("The guided filter only touches alpha."));
    }
    const QImage trimap = refine(1.0F, 12.0F);
    check(pixelOf(trimap, Width / 2, Height * 55 / 100)[3] == 1.0F && pixelOf(trimap, 2, 2)[3] == 0.0F,
          text("Outside the unknown band the trimap is definite."));
}

void testDespill() {
    const auto despill = [](const std::array<float, 3>& colour, float algorithm, float luminance, float screen = 0.0F) {
        QImage picture(4, 4, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                std::copy(colour.begin(), colour.end(), pixelOf(picture, x, y));
                pixelOf(picture, x, y)[3] = 0.6F;
            }
        }
        EffectStack stack;
        const int node =
            add(stack, "key.despill", {{"algorithm", algorithm}, {"luminance", luminance}, {"screen", screen}});
        wire(stack, In, node);
        wire(stack, node, Out);
        const QImage result = run(stack, picture);
        const float* p = pixelOf(result, 1, 1);
        return std::array<float, 4>{p[0], p[1], p[2], p[3]};
    };
    const auto luma = [](const auto& c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-5; };
    const std::array<float, 3> spill{0.3F, 0.9F, 0.5F};
    for (int algorithm = 0; algorithm < 6; ++algorithm) {
        for (const float screen : {0.0F, 1.0F, 2.0F}) {
            check(near(luma(despill(spill, static_cast<float>(algorithm), 1.0F, screen)), luma(spill)),
                  QStringLiteral("Algorithm %1 keeps the luminance.").arg(algorithm));
        }
        const std::array<float, 4> clean = despill({0.6F, 0.2F, 0.6F}, static_cast<float>(algorithm), 1.0F);
        check(near(clean[0], 0.6) && near(clean[1], 0.2) && near(clean[2], 0.6) && near(clean[3], 0.6),
              QStringLiteral("Algorithm %1 leaves colours without spill alone.").arg(algorithm));
    }
    check(near(despill(spill, 0.0F, 0.0F)[1], 0.4), text("Average limits to the mean of red and blue."));
    check(near(despill(spill, 1.0F, 0.0F)[1], 0.5), text("Maximum limits to the larger one."));
    check(near(despill(spill, 2.0F, 0.0F)[1], 0.3), text("Limit to Red."));
    check(near(despill(spill, 4.0F, 0.0F)[1], 0.5), text("Limit to Blue."));
    check(near(despill(spill, 3.0F, 0.0F)[1], 0.4), text("The screen's own channel falls back to Average."));
    // Hue shift: pure spill on grey turns grey, a yellowish green yellow.
    const std::array<float, 4> grey = despill({0.4F, 0.8F, 0.4F}, 5.0F, 0.0F);
    check(near(grey[0], 0.6) && near(grey[1], 0.6) && near(grey[2], 0.6), text("Hue shift: neutral."));
    const std::array<float, 4> yellow = despill({0.7F, 0.8F, 0.1F}, 5.0F, 0.0F);
    check(yellow[0] >= yellow[1] - 1e-5F && yellow[1] > 0.75F && yellow[2] < 0.15F,
          text("Hue shift keeps the saturation."));
}

void testAdditive() {
    EffectStack stack;
    const int background = fill(stack, 0.2F, 0.4F, 0.6F, 1.0F);
    const int node = add(stack, "key.additive", {{"threshold", 0.0F}, {"saturation", 1.0F}});
    const int plate = fill(stack, 0.1F, 0.5F, 0.1F, 1.0F);
    wire(stack, background, node);
    wire(stack, In, node, EffectPorts::Second);
    wire(stack, plate, node, EffectPorts::Plate);
    wire(stack, node, Out);
    QImage picture(3, 1, QImage::Format_RGBA32FPx4);
    const float colours[3][4] = {{0.1F, 0.5F, 0.1F, 1.0F}, {0.4F, 0.8F, 0.4F, 1.0F}, {0.05F, 0.25F, 0.05F, 1.0F}};
    for (int x = 0; x < 3; ++x) {
        std::copy(colours[x], colours[x] + 4, pixelOf(picture, x, 0));
    }
    const QImage result = run(stack, picture);
    const auto is = [&](int x, float r, float g, float b) {
        const float* p = pixelOf(result, x, 0);
        return std::abs(p[0] - r) < 1e-5F && std::abs(p[1] - g) < 1e-5F && std::abs(p[2] - b) < 1e-5F;
    };
    check(is(0, 0.2F, 0.4F, 0.6F), text("The bare screen leaves the background alone."));
    check(is(1, 0.5F, 0.7F, 0.9F), text("Highlights are added."));
    check(is(2, 0.1F, 0.2F, 0.3F), text("Shadows multiply."));
}

void testMatteInputs() {
    for (const char* id : {"key.ibk", "mask.luma", "mask.chroma"}) {
        const EffectDefinition* definition = EffectCatalog::instance().find(QString::fromLatin1(id));
        for (const int port : {EffectPorts::Garbage, EffectPorts::Holdout, EffectPorts::Core}) {
            check(definition->hasPort(port), QStringLiteral("%1 has matte input %2").arg(QLatin1String(id)).arg(port));
        }
    }
    // The left half in Garbage, the upper half in Holdout.
    const auto run2 = [](bool garbage, bool holdout, bool core) {
        EffectStack stack;
        const int key = add(stack, "mask.luma", {{"low", 5.0F}}); // keeps nothing by itself
        wire(stack, In, key);
        const int left = add(stack, "mask.rectangle", {{"centerX", 0.25F}, {"width", 0.5F}, {"height", 1.0F}, {"feather", 0.0F}, {"antialias", 0.0F}});
        const int top = add(stack, "mask.rectangle", {{"centerY", 0.25F}, {"width", 1.0F}, {"height", 0.5F}, {"feather", 0.0F}, {"antialias", 0.0F}});
        if (garbage) {
            wire(stack, left, key, EffectPorts::Garbage);
        }
        if (holdout) {
            wire(stack, top, key, EffectPorts::Holdout);
        }
        if (core) {
            wire(stack, top, key, EffectPorts::Core);
        }
        wire(stack, key, Out);
        // Saved and loaded: the matte inputs survive.
        const EffectStack loaded = EffectStack::fromJson(stack.toJson());
        check(loaded == stack, text("Matte inputs are saved."));
        return run(loaded, shot().picture);
    };
    const auto at = [](const QImage& image, float u, float v) {
        const float* p = pixelOf(image, static_cast<int>(u * Width), static_cast<int>(v * Height));
        check(p[0] == p[3], text("A keyer with matte inputs still puts out a mask."));
        return p[3];
    };
    const QImage none = run2(false, false, false);
    check(at(none, 0.75F, 0.25F) == 0.0F, text("The key alone keeps nothing."));
    const QImage both = run2(true, true, false);
    check(at(both, 0.75F, 0.25F) == 1.0F && at(both, 0.75F, 0.75F) == 0.0F, text("Holdout forces opaque."));
    check(at(both, 0.25F, 0.25F) == 0.0F, text("Garbage wins over Holdout."));
    check(at(run2(false, false, true), 0.75F, 0.25F) == 1.0F, text("Core fills the inside."));

    // One Clean Plate node for keyer and unmixer is computed once.
    EffectStack shared;
    const int plate = add(shared, "key.plate");
    const int key = add(shared, "key.ibk");
    const int mix = add(shared, "key.unmix");
    wire(shared, In, plate);
    wire(shared, In, key);
    wire(shared, plate, key, EffectPorts::Second);
    wire(shared, key, mix);
    wire(shared, plate, mix, EffectPorts::Second);
    wire(shared, mix, Out);
    const EffectChain chain = chainOf(shared, {Width, Height});
    check(std::count_if(chain.passes().begin(), chain.passes().end(),
                        [](const EffectPass& pass) { return pass.kernel == EffectKernel::ScreenMatte; }) == 1,
          text("A shared clean plate runs once."));
}

void testAlphaState() {
    EffectStack stack;
    const int premultiply = add(stack, "composite.premultiply");
    const int blur = add(stack, "blur.gaussian");
    const int grade = add(stack, "blur.sharpen");
    wire(stack, In, premultiply);
    wire(stack, premultiply, Out);
    check(alphaModeAt(stack, In) == AlphaMode::Straight && alphaModeAt(stack, premultiply) == AlphaMode::Premultiplied,
          text("The state follows the nodes."));
    std::vector<AlphaWarning> warnings = alphaWarnings(stack);
    check(warnings.size() == 1 && warnings[0].node == Out, text("Premultiplied into Media Out is reported."));
    // Two nodes in a row: only the first one is named.
    wire(stack, premultiply, blur);
    wire(stack, blur, grade);
    wire(stack, grade, Out);
    warnings = alphaWarnings(stack);
    check(warnings.size() == 1 && warnings[0].node == blur, text("Only the first wrong place is named."));
    check(alphaModeAt(stack, Out) == AlphaMode::Premultiplied, text("The state passes through other nodes."));
    // Unpremultiply repairs it, and its result is the original.
    const int straight = add(stack, "composite.unpremultiply");
    wire(stack, premultiply, straight);
    wire(stack, straight, blur);
    check(alphaWarnings(stack).empty(), text("Unpremultiply ends the warning."));
    EffectStack round;
    const int there = add(round, "composite.premultiply");
    const int back = add(round, "composite.unpremultiply");
    wire(round, In, there);
    wire(round, there, back);
    wire(round, back, Out);
    const auto visible = [](int x, int y) { return pixelOf(shot().alpha, x, y)[3] > 0.0F; };
    check(difference(run(round, keyed()), keyed(), 0, 3, visible).worst < 1e-6, text("There and back is lossless."));
    // Twice, a second Unpremultiply, a bypassed node, footage.
    const int again = add(round, "composite.premultiply");
    wire(round, there, again);
    wire(round, again, back);
    check(alphaWarnings(round).size() == 1 && alphaWarnings(round)[0].node == again, text("Premultiplied twice."));
    wire(round, In, back);
    check(alphaWarnings(round).empty(), text("Unpremultiply on footage states its delivery."));
    EffectStack twice;
    const int soft = add(twice, "blur.gaussian");
    const int divide = add(twice, "composite.unpremultiply");
    wire(twice, In, soft);
    wire(twice, soft, divide);
    wire(twice, divide, Out);
    check(alphaWarnings(twice).size() == 1, text("Unpremultiply on a straight result."));
    // What the source says: its file on Auto, else the Alpha Mode set there.
    EffectStack footage;
    const int shotNode = still(footage, "logo.mov");
    wire(footage, shotNode, Out);
    const FootageAlpha files = [](const QString& media) -> std::optional<AlphaMode> {
        return media == QLatin1String("logo.mov") ? std::make_optional(AlphaMode::Premultiplied) : std::nullopt;
    };
    check(alphaWarnings(footage).empty() && alphaWarnings(footage, files).size() == 1,
          text("The file says the footage is premultiplied."));
    EffectStack divided = footage;
    const int fix = add(divided, "composite.unpremultiply");
    wire(divided, shotNode, fix);
    wire(divided, fix, Out);
    check(alphaWarnings(divided, files).empty(), text("Unpremultiply is right there."));
    std::vector<float> values = footage.instances()[0].values;
    require(values.size() == 3, text("Fit, Time Offset, Alpha Mode"));
    values[2] = 2.0F; // Straight
    footage.setValues(0, values);
    divided.setValues(divided.indexOfNode(shotNode), values);
    check(alphaWarnings(footage, files).empty(), text("The Alpha Mode of the node wins over the file."));
    check(alphaWarnings(divided, files).size() == 1, text("Unpremultiply on footage known as straight."));
    EffectStack clip;
    wire(clip, In, Out);
    const QJsonArray before = clip.toJson();
    clip.setMediaInAlpha(AlphaSetting::Premultiplied);
    check(alphaModeAt(clip, In) == AlphaMode::Premultiplied && alphaWarnings(clip).size() == 1,
          text("Media In has the same setting."));
    check(EffectStack::fromJson(clip.toJson()) == clip && EffectStack::fromJson(before) != clip,
          text("It is stored with the graph and is part of its state."));
    // The Node Viewer tells both.
    bool state = false;
    bool warned = false;
    for (const NodeInfoLine& line : nodeInfo(twice, divide, fxtest::contextOf({Width, Height}))) {
        state = state || line.label == QLatin1String("Alpha");
        warned = warned || line.label == QLatin1String("Warning");
    }
    check(state && warned, text("The Node Viewer shows the alpha state and the warning."));
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    testPlateAndKey();
    testUnmix();
    testEdgeExtend();
    testLightWrap();
    testRefine();
    testDespill();
    testAdditive();
    testMatteInputs();
    testAlphaState();
    return fxtest::finish("keying_tests");
}
