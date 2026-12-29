// AI mattes: what a network file says about its inputs, the ncnn engine with
// every kind of input, the bundled network and the AI Core Matte node in a
// graph. The networks are written by the test (Support/MatteModel.h), so
// their answers are known.
#include "Support/GraphBuild.h"
#include "Support/MatteModel.h"
#include "Support/ScreenShot.h"

#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Matting/MatteEngine.h"
#include "backend/Matting/MatteNetwork.h"

#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>

using fxtest::add;
using fxtest::check;
using fxtest::pixelOf;
using fxtest::require;
using fxtest::wire;

namespace {

QString text(const char* message) { return QString::fromUtf8(message); }

QImage picture(int width = 256, int height = 128) {
    QImage image(width, height, QImage::Format_RGB888);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            image.setPixelColor(x, y, x < width / 2 ? QColor(200, 40, 40) : QColor(20, 200, 30));
        }
    }
    return image;
}

double at(const QImage& matte, double u, double v) {
    const auto* row = reinterpret_cast<const quint16*>(matte.constScanLine(static_cast<int>(v * matte.height())));
    return row[static_cast<int>(u * matte.width())] / 65535.0;
}

void testNetworks(const QString& folder) {
    QString error;
    const auto read = [&](const QString& path) {
        const std::optional<MatteNetwork> net = MatteNetwork::read(path, &error);
        require(net.has_value(), error);
        return *net;
    };
    const MatteNetwork plain = read(fxtest::writeMatteModel(folder));
    check(plain.picture == "picture" && plain.alpha == "alpha" && !plain.wantsTrimap() && !plain.isTemporal(),
          text("A network with one picture."));
    const MatteNetwork two = read(fxtest::writeTrimapModel(folder));
    check(two.picture == "image" && two.trimap == "trimap" && two.alpha == "pha" && !two.packedTrimap,
          text("A second tensor for the trimap."));
    const MatteNetwork packed = read(fxtest::writePackedTrimapModel(folder));
    check(packed.packedTrimap && packed.wantsTrimap() && packed.trimap.empty(), text("Four channels: RGB and trimap."));
    const MatteNetwork temporal = read(fxtest::writeTemporalModel(folder));
    check(temporal.isTemporal() && temporal.picture == "in0" && temporal.states[3] == "in4" &&
              temporal.nextStates[0] == "out1" && temporal.nextStates[3] == "out4" && temporal.alpha == "out0",
          text("Recurrent states by number."));
    check(temporal.stateChannels == std::array<int, 4>{1, 2, 1, 1}, text("Their channels come from the layers."));
    // The names of Robust Video Matting; a state joined with as many own channels.
    const QString named = fxtest::writeNetwork(folder, QStringLiteral("named"),
        "9 9\nInput src 0 1 src\nInput r1i 0 1 r1i\nInput r2i 0 1 r2i\nInput r3i 0 1 r3i\nInput r4i 0 1 r4i\n"
        "Concat join 2 1 r1i src both\nConvolution a 1 1 both r1o 0=1 1=3 6=288\n"
        "Convolution b 1 3 r2i r2o fgr pha 0=1 1=1 6=20\n"
        "Convolution c 2 2 r3i r4i r3o r4o 0=1 1=1 6=40\n", {});
    const MatteNetwork rvm = read(named);
    check(rvm.alpha == "pha" && rvm.nextStates[1] == "r2o" && rvm.stateChannels[0] == 16 && rvm.stateChannels[1] == 20,
          text("Named states, alpha and the channels behind a Concat."));
    fxtest::writeFile(folder + QStringLiteral("/six.param"),
                      "7767517\n4 4\nInput a 0 1 a\nInput b 0 1 b\nInput c 0 1 c\nConcat d 3 1 a b c out\n");
    error.clear();
    check(!MatteNetwork::read(folder + QStringLiteral("/six.param"), &error) && error.contains(QStringLiteral("a, b, c")),
          text("Unknown inputs are named."));
    fxtest::writeFile(folder + QStringLiteral("/broken.param"), "7767517\n1 1\nInput a 9999999 1 a\n");
    check(!MatteNetwork::read(folder + QStringLiteral("/broken.param"), &error), text("A damaged file is refused."));
}

void testEngine(const QString& folder, const QString& model) {
    MatteEngine engine;
    const MatteEngine::Inputs none;
    QString error;
    MatteRequest request{{}, model, 256, MatteRequest::Range::Unit};
    const QImage matte = engine.run(request, picture(), none, &error);
    require(!matte.isNull(), error);
    std::printf("matting: %s\n", qPrintable(engine.device()));
    check(matte.size() == QSize(256, 128), text("The matte has the size asked for."));
    check(at(matte, 0.2, 0.5) == 1.0 && at(matte, 0.8, 0.5) == 0.0, text("The network keeps red and drops green."));
    // A value between: 1 + 4 (100 - 130) / 255.
    QImage grey(64, 64, QImage::Format_RGB888);
    grey.fill(QColor(100, 130, 90));
    check(std::abs(at(engine.run(request, grey, none, &error), 0.5, 0.5) - (1.0 - 120.0 / 255.0)) < 2e-3,
          text("Half values are exact."));
    // The network works on multiples of 32, the matte keeps the aspect.
    check(engine.run(request, picture(1000, 400), none, &error).size() == QSize(256, 102), text("Aspect of the picture"));
    request.size = 512;
    check(engine.run(request, picture(1920, 1080), none, &error).size() == QSize(512, 288), text("Network size"));

    const auto fails = [&](const QString& path, const char* why) {
        request.model = path;
        error.clear();
        check(engine.run(request, picture(), none, &error).isNull() && !error.isEmpty(), text(why));
    };
    fails(folder + QStringLiteral("/missing.param"), "A missing file is reported.");
    fxtest::writeFile(folder + QStringLiteral("/lonely.param"), "7767517\n");
    fails(folder + QStringLiteral("/lonely.param"), "Missing weights are reported.");
    fxtest::writeFile(folder + QStringLiteral("/six.bin"), {});
    fails(folder + QStringLiteral("/six.param"), "A network with unknown inputs is refused.");
    request.model = model;
    check(!engine.run(request, picture(), none, &error).isNull(), text("The engine works again after an error."));
}

// Hosts show a notice while a network loads: told once per load, and the end
// always, also of a load that fails.
void testLoading(const QString& folder) {
    std::vector<bool> told;
    MatteEngine engine([&told](bool loading) { told.push_back(loading); });
    QString error;
    const auto run = [&](const QString& file) {
        const MatteRequest request{{}, folder + file, 256, MatteRequest::Range::Unit};
        return !engine.run(request, picture(), {}, &error).isNull();
    };
    require(run(QStringLiteral("/key.param")) && run(QStringLiteral("/key.param")), error);
    check(told == std::vector<bool>{true, false}, text("Only the first run loads."));
    require(run(QStringLiteral("/temporal.param")), error);
    check(told.size() == 4 && told[2] && !told[3], text("Another model loads again."));
    // Weights that are too short: ncnn refuses them while loading.
    QFile::copy(folder + QStringLiteral("/key.param"), folder + QStringLiteral("/short.param"));
    fxtest::writeFile(folder + QStringLiteral("/short.bin"), {});
    check(!run(QStringLiteral("/short.param")), text("Broken weights are refused."));
    check(told.size() == 6 && !told.back(), text("The end is told after a failure too."));
    check(!run(QStringLiteral("/missing.param")) && told.size() == 6, text("A missing file loads nothing."));
}

void testTrimap(const QString& folder) {
    MatteEngine engine;
    QString error;
    MatteEngine::Inputs inputs;
    MatteRequest request{{}, folder + QStringLiteral("/trimap.param"), 256, MatteRequest::Range::Unit};
    check(engine.run(request, picture(), inputs, &error).isNull() && error.contains(QStringLiteral("trimap")),
          text("A missing trimap is told."));
    int asked = 0;
    inputs.trimap = [&](QString*) {
        ++asked;
        QImage trimap(64, 32, QImage::Format_Grayscale8);
        trimap.fill(0);
        for (int y = 0; y < 16; ++y) {
            std::fill_n(trimap.scanLine(y), 64, static_cast<uchar>(255));
        }
        return trimap;
    };
    QImage matte = engine.run(request, picture(), inputs, &error);
    require(!matte.isNull(), error);
    check(std::abs(at(matte, 0.2, 0.2) - 200.0 / 255.0) < 2e-3 && at(matte, 0.2, 0.8) == 0.0,
          text("Picture and trimap reach the network as two tensors."));
    for (const auto range : {MatteRequest::Range::Unit, MatteRequest::Range::Signed}) {
        request.model = folder + QStringLiteral("/packed.param");
        request.range = range;
        matte = engine.run(request, picture(), inputs, &error);
        require(!matte.isNull(), error);
        check(at(matte, 0.2, 0.2) == 1.0 && at(matte, 0.2, 0.8) == 0.0, text("The trimap as the fourth channel."));
    }
    request.model = folder + QStringLiteral("/key.param");
    require(!engine.run(request, picture(), inputs, &error).isNull(), error);
    check(asked == 3, text("A network without a trimap does not ask for one."));
}

void testTemporal(const QString& folder) {
    MatteEngine engine;
    QString error;
    const MatteRequest request{{}, folder + QStringLiteral("/temporal.param"), 256, MatteRequest::Range::Unit};
    const auto run = [&](const char* stream, std::int64_t frame, std::int64_t step = 1) {
        MatteEngine::Inputs inputs;
        inputs.stream = QString::fromLatin1(stream);
        inputs.frame = frame;
        inputs.largestStep = step;
        const QImage matte = engine.run(request, picture(), inputs, &error);
        require(!matte.isNull(), error);
        return std::lround(at(matte, 0.5, 0.5) * 8.0); // frames since the start
    };
    check(run("a", 10) == 1 && run("a", 11) == 2 && run("a", 12) == 3, text("The states go on from frame to frame."));
    check(run("b", 40) == 1 && run("a", 13) == 4 && run("b", 41) == 2, text("Every node keeps its own."));
    check(run("a", 20) == 1, text("A jump starts again."));
    check(run("a", 19) == 1, text("So does a step back."));
    check(run("a", 21, 2) == 2, text("Footage with more frames than the timeline skips some."));
    for (const char* other : {"c", "d", "e", "f"}) {
        (void)run(other, 1);
    }
    check(run("a", 22) == 1, text("The number of kept streams is bounded."));
}

void testBundled() {
    check(MatteEngine::problemOf({}).isEmpty(), MatteEngine::problemOf({}));
    MatteEngine engine;
    QString error;
    // Its range is fixed: the node may say anything.
    const MatteRequest request{{}, {}, 512, MatteRequest::Range::ImageNet};
    const QImage shot = picture(960, 540); // the size the analysis reads footage at
    QElapsedTimer timer;
    timer.start();
    QImage matte = engine.run(request, shot, {}, &error);
    require(!matte.isNull(), error);
    const double first = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
    timer.restart();
    constexpr int Runs = 10;
    for (int i = 0; i < Runs; ++i) {
        matte = engine.run(request, shot, {}, &error);
    }
    std::printf("bundled network on %s: first run %.0f ms, then %.1f ms per frame at 512\n", qPrintable(engine.device()),
                first, static_cast<double>(timer.nsecsElapsed()) * 1e-6 / Runs);
    check(matte.size() == QSize(512, 288), text("The bundled network runs without any setting."));
}

void testNode(const QString& model) {
    const QSize size(64, 48);
    EffectContext context = fxtest::contextOf(size);
    context.sourceFrame = 30;
    EffectStack stack;
    const int node = add(stack, "key.ai", {{"size", 256.0F}, {"range", 0.0F}});
    wire(stack, EffectStack::MediaIn, node);
    wire(stack, node, EffectStack::MediaOut);
    check(stack.isTimeDependent(), text("The matte changes with the frame."));
    const auto chainOf = [&] { return stack.chain(context); };
    check(chainOf().media().size() == 1, text("Without a model file the bundled network is asked."));
    require(stack.setText(stack.indexOfNode(node), model), text("The model is a text value."));
    const EffectChain chain = chainOf();
    require(chain.media().size() == 1 && chain.media()[0].isMatte(), text("The node asks the host for a matte."));
    check(chain.media()[0].frame == 30 && chain.media()[0].matte->footage.isEmpty() &&
              chain.media()[0].matte->size == 256,
          text("It names the clip's frame."));

    QImage input(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float values[4] = {0.8F, 0.1F, 0.2F, 1.0F};
            std::copy(values, values + 4, pixelOf(input, x, y));
        }
    }
    check(pixelOf(chain.applyReference(input), 9, 9)[3] == 1.0F, text("Until the matte is there the picture stays."));
    QImage matte(16, 12, QImage::Format_Grayscale16);
    for (int y = 0; y < 12; ++y) {
        std::fill_n(reinterpret_cast<quint16*>(matte.scanLine(y)), 16, static_cast<quint16>(16384));
    }
    const QImage result = chain.applyReference(input, {matte.convertToFormat(QImage::Format_RGBA32FPx4)});
    check(std::abs(pixelOf(result, 9, 9)[3] - 0.25F) < 1e-3F && pixelOf(result, 9, 9)[0] == 0.8F,
          text("The matte becomes the alpha, the colours stay."));

    // Masks for a trimap network: passes of their own, not part of the chain.
    const std::size_t passes = chain.passes().size();
    const int shape = add(stack, "mask.ellipse");
    wire(stack, shape, node, EffectPorts::Second);
    const EffectChain guided = chainOf();
    require(guided.media().size() == 1 && guided.media()[0].guides, text("The trimap goes to the network."));
    check(guided.media()[0].guides->trimap && !guided.media()[0].guides->core && guided.passes().size() == passes,
          text("It is no pass of the node."));
    check(guided.media()[0].media != chain.media()[0].media, text("Another trimap is another matte."));
    require(stack.disconnect(node, EffectPorts::Second), text("Trimap off"));

    // Footage behind effects: a media node with an offset.
    EffectInstance media = EffectStack::instanceOf(QStringLiteral("composite.media"));
    media.media = QStringLiteral("shot.mov");
    media.values[1] = 5.0F;
    const int shot = stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(media)))].nodeId;
    const int blur = add(stack, "blur.gaussian");
    wire(stack, shot, blur);
    wire(stack, blur, node);
    const EffectChain behind = chainOf();
    const auto request = std::find_if(behind.media().begin(), behind.media().end(),
                                      [](const EffectMediaRequest& r) { return r.isMatte(); });
    require(request != behind.media().end(), text("The matte is still requested."));
    check(request->matte->footage == QLatin1String("shot.mov") && request->frame == 35,
          text("The network reads the media file at its own time."));
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QTemporaryDir folder;
    require(folder.isValid(), text("Temporary folder"));
    const QString model = fxtest::writeMatteModel(folder.path());
    testNetworks(folder.path());
    testEngine(folder.path(), model);
    testLoading(folder.path());
    testTrimap(folder.path());
    testTemporal(folder.path());
    testBundled();
    testNode(model);
    return fxtest::finish("matting_tests");
}
