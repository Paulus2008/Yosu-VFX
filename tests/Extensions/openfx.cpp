#include "ExtensionSuites.h"

#include "../Support/TestCheck.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Render/ExportPictureRenderer.h"
#include "backend/OpenFx/OfxLibrary.h"
#include "backend/OpenFx/OfxRecipe.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

const QString Clip = QStringLiteral("C:/shots/plate.exr");

void put(const char* library, const QString& to) {
    require(QDir().mkpath(QFileInfo(to).path()), text("A folder"));
    const QString from = QCoreApplication::applicationDirPath() + QLatin1Char('/') + QLatin1String(library);
    require(QFile::copy(from, to), text("The test plugin is there: ") + from);
}

const OfxPluginInfo* pluginOf(const OfxLibrary& library, const std::string& id) {
    for (const OfxLibrary::Binary& binary : library.binaries()) {
        for (const OfxPluginInfo& plugin : binary.plugins) {
            if (plugin.id == id) {
                return &plugin;
            }
        }
    }
    return nullptr;
}

void scan(const QDir& folder) {
#ifdef _WIN32
    put("ofx_test_plugin.ofx", folder.filePath(text("Maker/Test.ofx.bundle/Contents/Win64/Test.ofx")));
#elif defined(__APPLE__)
    put("ofx_test_plugin.ofx", folder.filePath(text("Maker/Test.ofx.bundle/Contents/MacOS/Test.ofx")));
#else
    put("ofx_test_plugin.ofx", folder.filePath(text("Maker/Test.ofx.bundle/Contents/Linux-x86-64/Test.ofx")));
#endif
    put("ofx_crash_plugin.ofx", folder.filePath(text("Crash.ofx")));
    QFile broken(folder.filePath(text("Broken.ofx")));
    require(broken.open(QIODevice::WriteOnly) && broken.write("no library") > 0, text("A file that is no library"));
    broken.close();
    qputenv("OFX_PLUGIN_PATH", folder.path().toLocal8Bit());
    qputenv("CommonProgramFiles", folder.filePath(text("none")).toLocal8Bit()); // not the user's own

    OfxLibrary library;
    int changes = 0;
    library.setChangedHandler([&changes] { ++changes; });
    QElapsedTimer clock;
    clock.start();
    library.scan();
    const qint64 started = clock.elapsed();
    check(QTest::qWaitFor([&] { return !library.isScanning(); }, 30000) && changes == 1, text("The plugins are read once."));
    std::printf("OpenFX: scan() returned after %lld ms, three libraries read after %lld ms\n", static_cast<long long>(started), static_cast<long long>(clock.elapsed()));
    require(library.binaries().size() == 3, text("Three libraries"));
    int errors = 0;
    for (const OfxLibrary::Binary& binary : library.binaries()) {
        errors += binary.plugins.empty() && !binary.error.isEmpty() ? 1 : 0;
        std::printf("  %s: %zu plugins %s\n", qPrintable(QFileInfo(binary.file).fileName()), binary.plugins.size(), qPrintable(binary.error));
    }
    check(errors == 2, text("One that crashes and one that is none are named and do no harm."));

    const OfxPluginInfo* gain = pluginOf(library, "test.gain");
    require(gain != nullptr && gain->refusal.isEmpty(), text("The first plugin"));
    check(gain->label == text("Test Gain") && gain->minor == 3 && gain->context == "OfxImageEffectContextFilter" && gain->clips.size() == 1, text("What it is"));
    require(gain->parameters.size() == 8, text("Eight parameters a user sets, not %1").arg(gain->parameters.size()));
    const auto& p = gain->parameters;
    check(p[0].group == text("Main Values") && p[0].hint == text("How bright") && p[0].value[0] == 2.0 && p[0].minimum[0] == 0.0 && p[0].shownMaximum[0] == 4.0, text("Gain"));
    check(p[1].dimension == 2 && p[1].units[1] == OfxParameterInfo::Unit::Height && p[1].value[0] == 0.25 && p[1].value[1] == 0.75, text("A place as shares of the picture"));
    check(p[2].dimension == 4 && p[2].value[3] == 0.75 && p[3].choices.size() == 3 && p[5].value[0] == 7.0 && p[7].multiline && p[7].text == text("a\\b\nc"), text("The others"));
    check(pluginOf(library, "test.temporal")->temporal && !gain->temporal, text("Which one reads other frames"));

    // A second look reads nothing, a new start knows all without loading any.
    library.scan();
    check(!library.isScanning() && changes == 1, text("Nothing has changed."));
    OfxLibrary::publishKnown();
    const EffectCatalog& catalog = EffectCatalog::instance();
    check(catalog.inCategory(EffectCategory::Plugin).size() == 6, text("Six nodes"));
    const EffectDefinition* node = catalog.find(text("ofx.test.gain.1"));
    require(node != nullptr, text("The node"));
    const std::vector<EffectParameter> parameters = node->parameters();
    check(node->group() == text("Yosu Tests") && parameters.size() == 10 && node->defaultText() == text("first\na\\\\b\\nc") && node->defaultValues().size() == 1 + 2 + 4 + 1 + 1 + 1,
          text("Its parameters: ") + node->defaultText());
    check(QFile::remove(folder.filePath(text("Crash.ofx"))), text("Removed"));
    library.scan();
    check(QTest::qWaitFor([&] { return !library.isScanning(); }, 30000) && changes == 2 && library.binaries().size() == 2, text("One that is gone is gone."));
}

QImage plate(const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x) {
            row[x * 4] = static_cast<float>(x) / static_cast<float>(size.width());
            row[x * 4 + 1] = static_cast<float>(y) / static_cast<float>(size.height());
            row[x * 4 + 2] = 3.5F; // brighter than white
            row[x * 4 + 3] = x < size.width() / 4 ? 0.5F : 1.0F;
        }
    }
    return image;
}

struct Stage {
    QSize size;
    std::shared_ptr<const VideoFrameDescriptor> picture;
    SceneFrameSource source{std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr)};

    explicit Stage(const QSize& of) : size(of) {
        auto frame = std::make_shared<VideoFrameDescriptor>(*VideoFrameDescriptor::fromImage(plate(of)));
        frame->colorState = VideoFrameDescriptor::ColorState::Working;
        picture = frame;
        SceneFrameSource::Settings settings = source.settings();
        settings.renderSize = of;
        source.setSettings(settings);
    }

    EffectContext context(int frame = 0) const {
        EffectContext context;
        context.clip = Clip;
        context.pictureSize = size;
        context.sourceFrame = context.frame = frame;
        context.totalFrames = 100;
        context.rate = FrameRate(25, 1);
        return context;
    }

    // A picture that says which frame it is.
    std::shared_ptr<const VideoFrameDescriptor> numberOf(qint64 frame) const {
        QImage image(size, QImage::Format_RGBA32FPx4);
        image.fill(QColor::fromRgbF(static_cast<float>(frame) / 100.0F, 0.0F, 0.0F));
        auto made = std::make_shared<VideoFrameDescriptor>(*VideoFrameDescriptor::fromImage(image));
        made->colorState = VideoFrameDescriptor::ColorState::Working;
        return made;
    }
    bool numbered = false;

    // What the first plugin of the graph makes.
    std::shared_ptr<const VideoFrameDescriptor> render(const EffectStack& stack, const EffectContext& context) {
        const EffectChain chain = stack.chain(context);
        for (const EffectMediaRequest& request : chain.media()) {
            if (!request.plugin) {
                continue;
            }
            SceneFootage footage;
            for (const ScenePictureSource& row : request.worn()) {
                std::vector<SceneMedia>& media = footage.pictures.emplace_back();
                for (const EffectMediaRequest& each : row.chain->media()) {
                    media.push_back({each.media != Clip ? nullptr : numbered ? numberOf(each.frame) : picture, nullptr});
                }
            }
            return source.frame(request, footage);
        }
        return nullptr;
    }
};

const float* pixel(const VideoFrameDescriptor& frame, int x, int y) { return reinterpret_cast<const float*>(frame.externalPlanes[0] + static_cast<std::ptrdiff_t>(y) * frame.yStride) + x * 4; }
bool near(const float* pixel, std::array<float, 4> wanted, float tolerance = 1e-5F) {
    for (std::size_t channel = 0; channel < 4; ++channel) {
        if (std::abs(pixel[channel] - wanted[channel]) > tolerance) {
            std::printf("  %g %g %g %g instead of %g %g %g %g\n", pixel[0], pixel[1], pixel[2], pixel[3], wanted[0], wanted[1], wanted[2], wanted[3]);
            return false;
        }
    }
    return true;
}

void rendering() {
    Stage stage(QSize(160, 90));
    EffectStack stack;
    stack.append(text("ofx.test.gain.1"));
    std::shared_ptr<const VideoFrameDescriptor> frame = stage.render(stack, stage.context());
    require(frame != nullptr, text("A picture: ") + stage.source.lastError());
    check(frame->size == stage.size && frame->colorState == VideoFrameDescriptor::ColorState::Working, text("In the working space"));
    check(near(pixel(*frame, 80, 45), {1.0F, 1.0F, 7.0F, 1.0F}) && near(pixel(*frame, 0, 0), {0.0F, 0.0F, 7.0F, 0.5F}) && near(pixel(*frame, 159, 89), {2.0F * 159 / 160, 2.0F * 89 / 90, 7.0F, 1.0F}),
          text("Doubled, unclamped, the right way up"));
    // The point lies at 0.75 of the height from below.
    check(near(pixel(*frame, 40, 89 - 67), {0.0F, 0.25F, 0.5F, 0.75F}), text("The place, measured from below"));
    check(stage.render(stack, stage.context()) == frame && stage.source.statistics().cacheHits == 1, text("The same again comes from memory."));

    // Half the pixels: the place stays.
    EffectContext half = stage.context();
    half.pictureSize = stage.size * 2;
    check(near(pixel(*stage.render(stack, half), 40, 89 - 67), {0.0F, 0.25F, 0.5F, 0.75F}), text("At another resolution"));

    require(stack.editValue(0, 7, 1.0F, 0, false) != KeyedEdit::Rejected, text("Mode Time"));
    check(near(pixel(*stage.render(stack, stage.context(12)), 5, 5), {12.0F, 12.0F, 12.0F, 0.5F}), text("The frame it is"));
    stack.editValue(0, 7, 2.0F, 0, false);
    stack.editValue(0, 9, 9.0F, 0, false);
    stack.setText(0, text("changed\nx\\ny"));
    check(near(pixel(*stage.render(stack, stage.context()), 5, 5), {1.0F, 1.0F, 1.0F, 0.5F}), text("Words of one and of several lines"));

    // 8 bits, premultiplied, half of the picture.
    EffectStack bytes;
    bytes.append(text("ofx.test.bytes.1"));
    frame = stage.render(bytes, stage.context());
    require(frame != nullptr, text("8 bits: ") + stage.source.lastError());
    check(near(pixel(*frame, 20, 45), {0.125F, 0.5F, 1.0F, 0.5F}, 0.01F) && near(pixel(*frame, 100, 45), {0.0F, 0.0F, 0.0F, 0.0F}), text("8 bits, straight again, nothing beyond its region"));

    // Two pictures and a matte, the second and the matte from a node before it.
    EffectStack mix;
    mix.append(text("ofx.test.mix.2"));
    frame = stage.render(mix, stage.context());
    check(frame && near(pixel(*frame, 80, 45), {0.5F, 0.5F, 3.5F, 1.0F}), text("Optional inputs stay open: ") + stage.source.lastError());

    EffectStack failure;
    failure.append(text("ofx.test.failure.1"));
    check(!stage.render(failure, stage.context()) && stage.source.lastError().contains(text("No licence for tests")), text("What the plugin says: ") + stage.source.lastError());

    // A node of the program's mask limits any plugin.
    EffectStack masked;
    masked.append(text("ofx.test.gain.1"));
    const std::vector<EffectPort> ports = masked.portsOf(masked.instances()[0].nodeId);
    check(ports.size() == 2 && ports[1].index == EffectPorts::Mask, text("With a mask input"));
}

// A plugin that reads the frames around its own gets those it asked for.
void temporal() {
    Stage stage(QSize(64, 36));
    stage.numbered = true;
    EffectStack stack;
    stack.append(text("ofx.test.temporal.1"));
    const auto shows = [&](int frame, std::array<float, 3> wanted, const char* what) {
        const auto picture = stage.render(stack, stage.context(frame));
        require(picture != nullptr, text(what) + text(": ") + stage.source.lastError());
        check(near(pixel(*picture, 9, 9), {wanted[0], wanted[1], wanted[2], 1.0F}, 1e-3F), text(what));
    };
    shows(50, {0.49F, 0.50F, 0.51F}, "One before, one after");
    shows(0, {0.0F, 0.0F, 0.01F}, "Before the first frame stands the first one");
    stack.editValue(0, 0, 7.0F, 0, false);
    shows(50, {0.43F, 0.50F, 0.57F}, "Farther away");
    const EffectChain chain = stack.chain(stage.context(50));
    check(chain.media().front().plugin->others.size() == 14, text("Every frame of the range"));
}

// The viewer never waits for a plugin.
void waiting() {
    Stage stage(QSize(160, 90));
    std::atomic<int> ready{0};
    stage.source.setPicturesReady([&ready] { ++ready; });
    EffectStack stack;
    stack.append(text("ofx.test.slow.1"));
    QElapsedTimer clock;
    std::shared_ptr<const VideoFrameDescriptor> frame = stage.render(stack, stage.context(3)); // makes the device
    check(!frame, text("Nothing yet"));
    require(QTest::qWaitFor([&] { return ready.load() == 1; }, 10000), text("It is ready."));
    frame = stage.render(stack, stage.context(3));
    check(frame && *pixel(*frame, 9, 9) == 3.0F, text("Now it is there."));
    double longest = 0.0;
    for (int number = 4; number < 24; ++number) {
        clock.start();
        frame = stage.render(stack, stage.context(number));
        longest = std::max(longest, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
        check(frame != nullptr, text("The last picture stands in."));
        QTest::qWait(20);
    }
    std::printf("OpenFX: a plugin of 200 ms holds the viewer up by %.2f ms at most\n", longest);
    check(longest < 5.0, text("No waiting for the plugin"));
    check(QTest::qWaitFor([&] {
        frame = stage.render(stack, stage.context(23));
        return frame && *pixel(*frame, 9, 9) == 23.0F;
    }, 10000), text("The newest frame comes, the ones between are left out."));
    check(ready.load() < 12, text("Not every one was rendered."));
}

void cost() {
    Stage stage(QSize(3840, 2160));
    EffectStack stack;
    stack.append(text("ofx.test.gain.1"));
    stage.render(stack, stage.context(0));
    double best = 1e9;
    for (int frame = 1; frame < 6; ++frame) {
        QElapsedTimer clock;
        clock.start();
        require(stage.render(stack, stage.context(frame)) != nullptr, stage.source.lastError());
        best = std::min(best, static_cast<double>(clock.nsecsElapsed()) * 1e-6);
    }
    std::printf("OpenFX UHD 32 bit float, from the GPU through the plugin into memory of the GPU: %.1f ms\n", best);
    check(best < 120.0, text("The way to the plugin and back is short."));
}

} // namespace

void extensiontests::testOpenFx() {
    QTemporaryDir directory;
    require(directory.isValid(), text("A folder"));
    scan(QDir(directory.path()));
    rendering();
    temporal();
    waiting();
    cost();
}
