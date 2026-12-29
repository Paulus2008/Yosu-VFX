// The HDR viewer: the numbers of SignalMapping, the same in the shader, a 10 bit
// swapchain where the surface has one, SDR otherwise, and changing between them.

#include "HdrSuites.h"

#include "../Support/TestCheck.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Color/Signal/SignalMapping.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Display/ScreenLight.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/RenderCore/Display/VulkanVideoWindow.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <cmath>
#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }
using Color = std::array<float, 3>;

constexpr VideoSignal Pq2020{SignalTransfer::Pq, SignalPrimaries::Rec2020};
constexpr VideoSignal PqP3{SignalTransfer::Pq, SignalPrimaries::P3D65};
constexpr VideoSignal Hlg2020{SignalTransfer::Hlg, SignalPrimaries::Rec2020};
constexpr VideoSignal Sdr{};

float pq(float nits) { return VideoSignal::encode(SignalTransfer::Pq, nits / 100.0F); }

void numbers() {
    check(!SignalMapping::between(Sdr, 100.0F, Sdr).converts && !SignalMapping::between({SignalTransfer::Srgb, SignalPrimaries::P3D65}, 100.0F, Sdr).converts, text("SDR stays as it is."));
    check(!SignalMapping::between(Pq2020, 4000.0F, Pq2020).converts, text("PQ goes out as it is."));
    const SignalMapping rolled = SignalMapping::between(Pq2020, 1000.0F, Sdr);
    float last = -1.0F; // flat at the top: rounding, a third of a 10 bit step
    for (int step = 0; step <= 1000; ++step) {
        const float value = rolled.apply({pq(static_cast<float>(step)), pq(static_cast<float>(step)), pq(static_cast<float>(step))})[0];
        check(value >= last - 3.0e-4F && value <= 1.0001F, text("Rising to white at %1 nits").arg(step));
        last = value;
    }
    const float dark = VideoSignal::decode(SignalTransfer::Gamma24, rolled.apply({pq(5.0F), pq(5.0F), pq(5.0F)})[0]) * 100.0F;
    check(last > 0.99F && std::abs(dark - 5.0F) < 0.05F, text("White %1; 5 nits stay %2").arg(static_cast<double>(last)).arg(static_cast<double>(dark)));
    // No colour leaves the screen's range, neutral stays neutral.
    for (const Color& code : {Color{pq(900), 0, 0}, Color{0, pq(700), 0}, Color{0, 0, pq(300)}, Color{pq(1000), pq(1000), 0}, Color{pq(10000), pq(20), pq(1)}}) {
        const Color out = rolled.apply(code);
        check(std::all_of(out.begin(), out.end(), [](float v) { return std::isfinite(v) && v >= 0.0F && v <= 1.0001F; }), text("In range"));
    }
    const SignalMapping hlg = SignalMapping::between(Hlg2020, 1000.0F, Pq2020);
    const Color white = hlg.apply({1.0F, 1.0F, 1.0F});
    check(std::abs(white[0] - pq(1000.0F)) < 0.002F && std::abs(hlg.apply({0.5F, 0.5F, 0.5F})[0] - pq(50.7F)) < 0.002F, text("HLG as PQ: %1").arg(static_cast<double>(white[0])));
    check(std::abs(rolled.interfaceColor({0.5F, 0.5F, 0.5F})[0] - 0.5F) < 1e-6F && std::abs(hlg.interfaceColor({1.0F, 1.0F, 1.0F})[0] - pq(203.0F)) < 0.001F, text("Interface white"));
    // The peak is in the name of the view.
    const ColorManagement& color = ColorManagement::instance();
    int named = 0;
    for (const QString& display : color.displays()) {
        for (const QString& view : color.views(display)) {
            ColorTransformRequest request;
            request.display = display;
            request.view = view;
            const float peak = color.outputPeakNits(request);
            const bool hdr = color.outputSignal(request).isHdr();
            named += hdr && view.contains(QStringLiteral("4000 nits")) && peak == 4000.0F ? 1 : 0;
            check(hdr ? peak >= 100.0F : peak == 100.0F, text("%1, %2: %3").arg(display, view).arg(static_cast<double>(peak)));
        }
    }
    check(!color.isOcioAvailable() || named > 0, text("No 4000 nits view was seen."));
}

// Grey steps and colours as a packed RGBA picture.
std::shared_ptr<const VideoFrameDescriptor> picture(const std::vector<Color>& codes) {
    QImage image(static_cast<int>(codes.size()) * 16, 16, QImage::Format_RGBA8888);
    for (int x = 0; x < image.width(); ++x) {
        const Color& c = codes[static_cast<std::size_t>(x / 16)];
        for (int y = 0; y < image.height(); ++y) {
            image.setPixelColor(x, y, QColor::fromRgbF(c[0], c[1], c[2]));
        }
    }
    return VideoFrameDescriptor::fromImage(image);
}

struct Screen {
    std::shared_ptr<VulkanFrameUploader> uploader;
    VulkanVideoWindow window{uploader};
    QString failure;
    int requester = 0;

    explicit Screen(std::shared_ptr<VulkanFrameUploader> shared) : uploader(std::move(shared)) {
        window.setFailureHandler([this](const QString& message) { failure = message; });
        requester = uploader->registerRequester([this](const QString& message) { failure = message; });
        window.setFramePosition({200, 200});
        window.resize(320, 40);
        window.show();
    }
    ~Screen() { uploader->unregisterRequester(requester); }

    void wait(const std::function<bool()>& done, const char* what) {
        QElapsedTimer clock;
        clock.start();
        while (!done()) {
            QGuiApplication::processEvents(QEventLoop::AllEvents, 5);
            require(clock.elapsed() < 10000 && failure.isEmpty(), text(what) + QStringLiteral(": ") + failure);
        }
    }
    void pipeline(const VideoSignal& output, float peak) {
        const auto before = uploader->colorPipeline();
        ColorPipelineLuts luts;
        luts.output = output;
        luts.outputPeakNits = peak;
        VulkanVideoSettings::setColorPipeline(luts);
        wait([&] { return uploader->colorPipeline() && uploader->colorPipeline() != before; }, "colour pipeline");
    }
    void show(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        uploader->request(requester, frame, [this](std::shared_ptr<const GpuVideoFrame> ready) { window.showFrame(std::move(ready)); });
        const quint64 seen = window.presentedFrames();
        wait([&] { return window.currentFrame() && window.presentedFrames() > seen; }, "a picture");
        repaint();
    }
    void repaint() {
        const quint64 seen = window.presentedFrames();
        window.scheduleRepaint();
        wait([&] { return window.presentedFrames() > seen; }, "a repaint");
    }
    // The largest difference to what the CPU makes of the same codes.
    float apart(const QImage& shown, const std::vector<Color>& codes, const SignalMapping& mapping) const {
        const QSize fitted = QSize(static_cast<int>(codes.size()) * 16, 16).scaled(shown.size(), Qt::KeepAspectRatio);
        float most = 0.0F;
        for (std::size_t index = 0; index < codes.size(); ++index) {
            const int x = (shown.width() - fitted.width()) / 2 + static_cast<int>((static_cast<double>(index) + 0.5) * fitted.width() / static_cast<double>(codes.size()));
            const QRgba64 pixel = shown.convertToFormat(QImage::Format_RGBA64).pixelColor(x, shown.height() / 2).rgba64();
            Color coded;
            for (std::size_t c = 0; c < 3; ++c) {
                coded[c] = std::round(codes[index][c] * 255.0F) / 255.0F; // as the picture holds it
            }
            const Color expected = mapping.apply(coded);
            const Color got{pixel.red() / 65535.0F, pixel.green() / 65535.0F, pixel.blue() / 65535.0F};
            for (std::size_t c = 0; c < 3; ++c) {
                most = std::max(most, std::abs(got[c] - std::clamp(expected[c], 0.0F, 1.0F)));
            }
        }
        return most;
    }
};

void viewer() {
    QString error;
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    if (!uploader) {
        std::printf("HDR viewer skipped: %s\n", qPrintable(error));
        return;
    }
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba16F);
    const std::vector<Color> codes{{0, 0, 0}, {0.1F, 0.1F, 0.1F}, {0.3F, 0.3F, 0.3F}, {0.508F, 0.508F, 0.508F}, {0.58F, 0.58F, 0.58F}, {0.75F, 0.75F, 0.75F}, {1, 1, 1}, {0.7F, 0.1F, 0.1F}, {0.1F, 0.7F, 0.2F}, {0.2F, 0.1F, 0.6F}, {0.7F, 0.6F, 0.1F}};
    const auto frame = picture(codes);
    Screen screen(uploader);
    VulkanVideoSettings::setHdrScreen(HdrScreen::Never);
    for (const auto& [signal, peak] : {std::pair(Pq2020, 1000.0F), std::pair(PqP3, 4000.0F), std::pair(Hlg2020, 1000.0F), std::pair(Sdr, 100.0F)}) {
        screen.pipeline(signal, peak);
        screen.show(frame);
        const QImage shown = screen.window.grab();
        const float apart = screen.apart(shown, codes, SignalMapping::between(signal, peak, Sdr));
        check(!screen.window.showsHdr() && shown.depth() == 32 && shown.format() != QImage::Format_BGR30 && apart < 0.0065F,
              text("Rolled off to SDR (curve %1): %2 apart").arg(static_cast<int>(signal.transfer)).arg(static_cast<double>(apart)));
    }
    const ScreenLight light = ScreenLight::of(screen.window);
    std::printf("the screen: %s, HDR %s, %.0f nits\n", light.known ? "known" : "unknown", light.hdr ? "on" : "off", static_cast<double>(light.peakNits));

    // By itself only on a screen that is switched to it.
    VulkanVideoSettings::setHdrScreen(HdrScreen::Automatic);
    screen.pipeline(Pq2020, 1000.0F);
    screen.show(frame);
    check(!light.known || light.hdr || !screen.window.showsHdr(), text("No HDR on an SDR screen"));

    VulkanVideoSettings::setHdrScreen(HdrScreen::Always);
    screen.repaint();
    if (!screen.window.showsHdr()) {
        std::printf("no HDR surface here: 10 bit not checked\n");
    } else {
        for (const auto& [signal, peak] : {std::pair(Pq2020, 1000.0F), std::pair(PqP3, 4000.0F), std::pair(Hlg2020, 1000.0F)}) {
            screen.pipeline(signal, peak);
            screen.show(frame);
            const QImage shown = screen.window.grab();
            const float apart = screen.apart(shown, codes, SignalMapping::between(signal, peak, Pq2020));
            check(screen.window.showsHdr() && (shown.format() == QImage::Format_BGR30 || shown.format() == QImage::Format_RGB30) && apart < 0.003F,
                  text("10 bit HDR (curve %1): %2 apart").arg(static_cast<int>(signal.transfer)).arg(static_cast<double>(apart)));
            const QImage still = screen.window.grabPicture(176);
            check(still.format() != QImage::Format_BGR30 && screen.apart(still, codes, SignalMapping::between(signal, peak, Sdr)) < 0.0065F, text("A still is SDR."));
        }
        // The interface: white over the picture has 203 nits.
        QImage overlay(screen.window.size() * screen.window.devicePixelRatio(), QImage::Format_ARGB32_Premultiplied);
        overlay.fill(Qt::white);
        screen.window.setOverlay(overlay);
        const QImage covered = screen.window.grab();
        check(std::abs(covered.pixelColor(covered.rect().center()).redF() - pq(203.0F)) < 0.003F, text("Interface white on HDR"));
        screen.window.setOverlay({});
        // There and back, resized meanwhile.
        QElapsedTimer clock;
        clock.start();
        for (int round = 0; round < 20; ++round) {
            screen.pipeline(round % 2 ? Pq2020 : Sdr, round % 2 ? 1000.0F : 100.0F);
            screen.window.resize(300 + round * 7, 40 + round * 3);
            screen.repaint();
            check(screen.window.showsHdr() == (round % 2 == 1), text("The swapchain follows the colours (round %1).").arg(round));
        }
        std::printf("20 changes between SDR and HDR: %lld ms\n", static_cast<long long>(clock.elapsed()));
    }
    VulkanVideoSettings::setHdrScreen(HdrScreen::Automatic);
    VulkanVideoSettings::setColorPipeline({});
}

} // namespace

void hdrtests::testHdrViewer() {
    numbers();
    viewer();
}
