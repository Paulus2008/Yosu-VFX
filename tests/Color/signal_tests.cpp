#include "Suites.h"

#include "Support/GpuComposition.h"
#include "Support/LayerPictures.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Color/Signal/VideoScopes.h"
#include "backend/RenderCore/Display/VulkanScopeMeter.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <QElapsedTimer>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>

using fxtest::check;
using fxtest::floatPixel;
using fxtest::require;

namespace {

bool near(float a, float b, float tolerance = 1e-4F) { return std::abs(a - b) <= tolerance; }

QImage picture(const QSize& size) { return QImage(size, QImage::Format_RGBA32FPx4); }

void setPixel(QImage* image, int x, int y, float r, float g, float b) {
    float* p = reinterpret_cast<float*>(image->scanLine(y)) + 4 * x;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = 1.0F;
}

// Saturated colours from far below 0 to far above 1, neutral ramps between them.
QImage extremes(const QSize& size, float highest) {
    QImage image = picture(size);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(size.width() - 1);
            const float v = static_cast<float>(y) / static_cast<float>(size.height() - 1);
            const float light = highest * u * u * u;
            if (y % 4 == 0) {
                setPixel(&image, x, y, light, light, light);
            } else {
                const float hue = v * 6.2831853F;
                setPixel(&image, x, y, light * (0.6F + std::cos(hue)), light * (0.6F + std::cos(hue - 2.0944F)), light * (0.6F + std::cos(hue + 2.0944F)));
            }
        }
    }
    return image;
}

void testCurves() {
    using T = SignalTransfer;
    check(near(VideoSignal::encode(T::Pq, 1.0F), 0.508078F) && near(VideoSignal::encode(T::Pq, 10.0F), 0.751827F) && near(VideoSignal::encode(T::Pq, 100.0F), 1.0F),
          "ST.2084: 100, 1000 and 10,000 nits lie elsewhere.");
    check(near(VideoSignal::encode(T::Hlg, 10.0F), 1.0F, 1e-3F) && near(VideoSignal::encode(T::Hlg, 2.03F), 0.75F, 2e-3F), "HLG: 1000 nits are 100 %, 203 nits 75 %.");
    check(near(VideoSignal::encode(T::AcesCct, 0.18F), 0.413588F) && near(VideoSignal::encode(T::AcesCct, 65504.0F), 1.467996F), "ACEScct: grey and the end are wrong.");
    check(near(VideoSignal::decode(T::Srgb, 0.5F), 0.214041F) && near(VideoSignal::decode(T::Gamma24, 0.5F), 0.189465F), "The SDR curves are wrong.");
    for (const T transfer : {T::Gamma24, T::Gamma26, T::Srgb, T::Pq, T::Hlg, T::Linear, T::AcesCct}) {
        for (int step = 0; step <= 100; ++step) {
            const float code = static_cast<float>(step) / 100.0F;
            check(near(VideoSignal::encode(transfer, VideoSignal::decode(transfer, code)), code, 2e-4F),
                  QStringLiteral("Curve %1 does not come back at %2.").arg(static_cast<int>(transfer)).arg(static_cast<double>(code)));
        }
    }
    check(near(VideoSignal::encode(T::Srgb, -0.214041F), -0.5F) && near(VideoSignal::decode(T::Gamma24, -0.5F), -0.189465F), "Negative values must be kept.");

    check(VideoSignal::of(QStringLiteral("Rec.2100-PQ - Display")) == VideoSignal{T::Pq, SignalPrimaries::Rec2020} &&
              VideoSignal::of(QStringLiteral("Rec.2100-HLG - Display")) == VideoSignal{T::Hlg, SignalPrimaries::Rec2020} &&
              VideoSignal::of(QStringLiteral("ST2084-P3-D65 - Display")) == VideoSignal{T::Pq, SignalPrimaries::P3D65} &&
              VideoSignal::of(QStringLiteral("sRGB - Display")) == VideoSignal{T::Srgb, SignalPrimaries::Rec709} &&
              VideoSignal::of(QStringLiteral("Rec.1886 Rec.709 - Display")) == VideoSignal{T::Gamma24, SignalPrimaries::Rec709} &&
              VideoSignal::of(QStringLiteral("ACEScct")) == VideoSignal{T::AcesCct, SignalPrimaries::AcesAp1} &&
              VideoSignal::of(QStringLiteral("ACEScg")) == VideoSignal{T::Linear, SignalPrimaries::AcesAp1},
          "A colour space is read wrongly from its name.");

    // Neutral stays neutral between any two primaries; a known corner.
    for (const SignalPrimaries from : {SignalPrimaries::Rec709, SignalPrimaries::P3D65, SignalPrimaries::Rec2020, SignalPrimaries::AcesAp1, SignalPrimaries::AcesAp0}) {
        const VideoSignal::Matrix m = VideoSignal::between(from, SignalPrimaries::Rec2020);
        for (std::size_t row = 0; row < 3; ++row) {
            check(near(m[row * 3] + m[row * 3 + 1] + m[row * 3 + 2], 1.0F), "White must stay white.");
        }
    }
    check(near(VideoSignal::between(SignalPrimaries::Rec709, SignalPrimaries::Rec2020)[0], 0.627404F), "Rec.709 to Rec.2020 is not that of BT.2087.");
    std::printf("signal curves: ok\n");
}

void testLimiter() {
    const VideoSignal sdr;
    const VideoSignal pq{SignalTransfer::Pq, SignalPrimaries::Rec2020};
    check(!SignalLimiter::of(SignalLimit::Off, sdr).isActive(), "Off must do nothing.");
    const SignalLimiter ire = SignalLimiter::of(SignalLimit::Rec709Ire100, sdr);
    float legal[3] = {0.5F, 0.4F, 0.3F};
    ire.apply(legal);
    check(legal[0] == 0.5F && legal[1] == 0.4F && legal[2] == 0.3F, "A legal colour must not change.");
    float before = 0.0F;
    for (int step = 0; step < 400; ++step) {
        float grey[3];
        std::fill_n(grey, 3, static_cast<float>(step) * 0.05F);
        ire.apply(grey);
        check(grey[0] >= before - 1e-6F && grey[0] <= 1.0F && grey[0] == grey[1], "The roll-off must rise, stay neutral and end at the ceiling.");
        before = grey[0];
    }
    const QImage wild = extremes({64, 64}, 40.0F);
    for (const auto& [limit, signal, ceiling] : {std::tuple(SignalLimit::Rec709Ire100, sdr, 1.0F), std::tuple(SignalLimit::Rec2020Ire100, pq, 1.0F),
                                                 std::tuple(SignalLimit::Rec2020Nits1000, pq, 0.7519F), std::tuple(SignalLimit::Rec709Nits1000, pq, 0.7519F)}) {
        const SignalLimiter limiter = SignalLimiter::of(limit, signal);
        const VideoSignal::Matrix narrow = VideoSignal::between(SignalPrimaries::Rec2020, SignalPrimaries::Rec709);
        for (int y = 0; y < wild.height(); ++y) {
            for (int x = 0; x < wild.width(); ++x) {
                float v[3];
                std::copy_n(floatPixel(wild, x, y), 3, v);
                limiter.apply(v);
                check(std::min({v[0], v[1], v[2]}) >= 0.0F && std::max({v[0], v[1], v[2]}) <= ceiling, "An illegal value is left.");
                if (limit == SignalLimit::Rec709Nits1000) {
                    // Inside Rec.709 even though the container is Rec.2020.
                    const float light[3] = {signal.toLight(v[0]), signal.toLight(v[1]), signal.toLight(v[2])};
                    for (std::size_t row = 0; row < 3; ++row) {
                        const float channel = narrow[row * 3] * light[0] + narrow[row * 3 + 1] * light[1] + narrow[row * 3 + 2] * light[2];
                        check(channel >= -0.02F * std::max({light[0], light[1], light[2], 0.01F}), "A colour outside Rec.709 is left.");
                    }
                }
            }
        }
    }
    float fire[3] = {8.0F, -3.4F, -1.2F}; // pure red of a wide gamut, encoded: its green outweighs it
    ire.apply(fire);
    check(fire[0] > 0.9F && fire[1] >= 0.0F && fire[2] >= 0.0F, "A pure bright red must not turn black.");
    float broken[3] = {std::nanf(""), 0.5F, INFINITY};
    ire.apply(broken);
    check(std::isfinite(broken[0]) && broken[2] > 0.9F, "Broken pixels must not pass, and infinitely bright is white.");
    for (int i = 0; i < SignalLimits; ++i) {
        const auto limit = static_cast<SignalLimit>(i);
        check(signalLimitFromId(signalLimitId(limit)) == limit && !signalLimitLabel(limit).isEmpty(), "A limit is lost in the project.");
    }
    std::printf("legalizer: ok\n");
}

void testScopeCounts() {
    // Left half black, right half white.
    QImage halves(100, 10, QImage::Format_RGB32);
    halves.fill(Qt::white);
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 50; ++x) {
            halves.setPixel(x, y, qRgb(0, 0, 0));
        }
    }
    const ScopeSetup code;
    const VideoScopes scopes = VideoScopes::measure(halves, code, 50);
    const auto levelOf = [](const ScopeSetup& setup, float value) { return static_cast<int>(setup.place(value) * VideoScopes::Levels); };
    const auto black = static_cast<std::size_t>(levelOf(code, 0.0F));
    const auto white = static_cast<std::size_t>(levelOf(code, 1.0F));
    check(scopes.columns == 50 && scopes.pixels() == 1000, "Scope columns must be binned.");
    check(scopes.histogram[VideoScopes::Luma][black] == 500 && scopes.histogram[VideoScopes::Luma][white] == 500 &&
              near(scopes.clippedLow(VideoScopes::Luma), 0.5F) && near(scopes.clippedHigh(0), 0.5F),
          "Histogram and clipping shares are wrong.");
    check(scopes.column(VideoScopes::Luma, 0)[black] == 20 && scopes.column(VideoScopes::Luma, 49)[white] == 20 && scopes.column(2, 49)[white] == 20,
          "Waveform and parade must count every pixel of a column.");
    check(VideoScopes::measure(QImage()).isEmpty(), "No picture, no scope.");

    // 4000 nits in a scene-linear picture: seen on the PQ scale, over on HLG.
    QImage bright = picture({16, 16});
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            setPixel(&bright, x, y, 40.0F, 40.0F, 40.0F);
        }
    }
    const VideoSignal linear{SignalTransfer::Linear, SignalPrimaries::Rec709};
    const VideoScopes hdr = VideoScopes::measure(bright, {ScopeScale::Pq, linear});
    const auto level = static_cast<std::size_t>(VideoSignal::encode(SignalTransfer::Pq, 40.0F) * VideoScopes::Levels);
    check(hdr.histogram[0][level] == 256 && hdr.clippedHigh(0) == 0.0F, "4000 nits must be read as 4000 nits.");
    check(VideoScopes::measure(bright, {ScopeScale::Hlg, linear}).clippedHigh(0) == 1.0F, "4000 nits are over 1000.");
    check(VideoScopes::measure(bright, {ScopeScale::AcesCct, linear}).clippedHigh(0) == 0.0F, "ACEScct reaches further.");

    // Red of Rec.2020: its corner in the diagram, its place in the vectorscope.
    QImage red = picture({8, 8});
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            setPixel(&red, x, y, 1.0F, 0.0F, 0.0F);
        }
    }
    const VideoScopes colour = VideoScopes::measure(red, {ScopeScale::Code, {SignalTransfer::Gamma24, SignalPrimaries::Rec2020}});
    const int cx = static_cast<int>(0.708F / VideoScopes::CieWidth * VideoScopes::Plane);
    const int cy = VideoScopes::Plane - 1 - static_cast<int>(0.292F / VideoScopes::CieHeight * VideoScopes::Plane);
    std::uint32_t found = 0;
    for (int y = cy - 1; y <= cy + 1; ++y) {
        for (int x = cx - 1; x <= cx + 1; ++x) {
            found += colour.chromaticity()[y * VideoScopes::Plane + x];
        }
    }
    check(found == 64, "Red of Rec.2020 is not at its corner.");
    // Cr of pure red is +0.5: the top row.
    std::uint32_t top = 0;
    for (int x = 0; x < VideoScopes::Plane; ++x) {
        top += colour.vectorscope()[x];
    }
    check(top == 64, "Pure red must be at the top of the vectorscope.");
    std::printf("scope counts: ok\n");
}

void testLimiterOnGpu() {
    ColorManagement& color = ColorManagement::instance();
    QString error;
    if (!color.isOcioAvailable() || !VulkanContext::shared(&error)) {
        std::printf("   legalizer on the GPU not checked: %s\n", qPrintable(error));
        return;
    }
    const QImage wild = extremes({256, 128}, 60.0F);
    int checked = 0;
    for (const QString& display : color.displays()) {
        for (int kind = 1; kind < SignalLimits; ++kind) {
            ColorTransformRequest request;
            request.display = display;
            request.floatPrecision = true;
            request.limit = static_cast<SignalLimit>(kind);
            ExportRenderSettings settings;
            settings.outputSize = wild.size();
            settings.outputBits = 32;
            auto program = std::make_shared<ColorGpuProgram>();
            require(color.gpuProgram(request, program.get(), &error), error);
            settings.program = program;
            VulkanExportRenderer renderer;
            require(renderer.configure(settings, &error), error);
            QImage gpu;
            require(renderer.render(ExportFrameSource{nullptr, wild, true}, {}, &gpu, &error), error);
            const QImage cpu = color.toOutput(wild, request, true, &error, true);
            const fxtest::PictureDifference difference = fxtest::pictureDifference(gpu, cpu);
            check(difference.apart < 0.005 && difference.mean < 1e-3,
                  QStringLiteral("%1, limit %2: GPU and CPU differ (mean %3, largest %4, %5 of the pixels)")
                      .arg(display).arg(kind).arg(difference.mean).arg(difference.largest).arg(difference.apart));
            const float ceiling = program->limiter.ceiling;
            for (int y = 0; y < gpu.height(); ++y) {
                for (int x = 0; x < gpu.width(); ++x) {
                    const float* p = floatPixel(gpu, x, y);
                    check(std::min({p[0], p[1], p[2]}) >= 0.0F && std::max({p[0], p[1], p[2]}) <= ceiling + 1e-5F, "The GPU lets an illegal value pass.");
                }
            }
            ++checked;
        }
    }
    std::printf("legalizer on the GPU: ok (%d combinations of display and limit)\n", checked);
}

VideoScopes measured(VulkanScopeMeter& meter, const std::shared_ptr<const GpuVideoFrame>& frame,
                     const std::shared_ptr<const GpuColorPipeline>& colors, const ScopeRequest& request) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000) {
        if (std::optional<VideoScopes> result = meter.poll(frame, colors, request)) {
            return std::move(*result);
        }
        require(meter.error().isEmpty(), meter.error());
        QThread::usleep(100);
    }
    require(false, "The scopes were never measured.");
    return {};
}

// Share of the counts that lie elsewhere.
double apart(const VideoScopes& a, const VideoScopes& b) {
    require(a.data.size() == b.data.size() && !a.data.empty(), "The measurements have no common size.");
    double difference = 0.0;
    double all = 0.0;
    for (std::size_t i = VideoScopes::Layout::Counts; i < a.data.size(); ++i) {
        difference += std::abs(static_cast<double>(a.data[i]) - static_cast<double>(b.data[i]));
        all += static_cast<double>(a.data[i]) + static_cast<double>(b.data[i]);
    }
    return difference / all;
}

std::shared_ptr<const GpuVideoFrame> uploaded(const QImage& image) {
    auto frame = std::make_shared<VideoFrameDescriptor>(*VideoFrameDescriptor::fromImage(image));
    frame->colorState = VideoFrameDescriptor::ColorState::Working;
    return fxtest::viewerFrame(frame);
}

void testScopesOnGpu() {
    QString error;
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    if (!uploader) {
        std::printf("   scopes on the GPU not checked: %s\n", qPrintable(error));
        return;
    }
    const ColorManagement& color = ColorManagement::instance();
    ColorTransformRequest request;
    request.floatPrecision = true;
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba32F);
    VulkanVideoSettings::setColorPipeline(color.bakePipeline(request, ColorLut3D::DefaultSize, &error));

    VulkanScopeMeter meter(uploader->context());
    const QImage wild = extremes({1280, 720}, 60.0F);
    const std::shared_ptr<const GpuVideoFrame> frame = uploaded(wild);
    const auto colors = uploader->colorPipeline();
    for (const ScopeScale scale : {ScopeScale::Code, ScopeScale::Pq, ScopeScale::Hlg, ScopeScale::AcesCct}) {
        const ScopeRequest working{{scale, color.workingSignal(request)}, true};
        const VideoScopes gpu = measured(meter, frame, colors, working);
        const VideoScopes cpu = VideoScopes::measure(wild, working.setup);
        const double difference = apart(gpu, cpu);
        std::printf("   working space, scale %d: %.4f %% of the counts apart, over %.2f %%\n", static_cast<int>(scale), difference * 100.0,
                    static_cast<double>(gpu.clippedHigh(0)) * 100.0);
        check(difference < 0.005 && gpu.pixels() == cpu.pixels(), "GPU and CPU scopes count differently.");
        check(near(gpu.clippedLow(1), cpu.clippedLow(1), 1e-3F) && near(gpu.clippedHigh(1), cpu.clippedHigh(1), 1e-3F), "GPU and CPU see different overs.");
    }
    // What is transparent counts as it is shown, over black.
    {
        QImage sheer({64, 64}, QImage::Format_RGBA32FPx4);
        QImage black = sheer;
        for (int y = 0; y < sheer.height(); ++y) {
            auto* from = reinterpret_cast<float*>(sheer.scanLine(y));
            auto* to = reinterpret_cast<float*>(black.scanLine(y));
            for (int x = 0; x < sheer.width(); ++x) {
                const float alpha = static_cast<float>(x / 16) / 4.0F;
                std::copy_n(std::array{0.8F, 0.5F, 0.3F, alpha}.data(), 4, from + 4 * x);
                std::copy_n(std::array{0.8F * alpha, 0.5F * alpha, 0.3F * alpha, 1.0F}.data(), 4, to + 4 * x);
            }
        }
        const ScopeRequest working{{ScopeScale::Code, color.workingSignal(request)}, true};
        check(apart(measured(meter, uploaded(sheer), colors, working), VideoScopes::measure(black, working.setup)) < 0.005, "The scopes count what is transparent.");
    }
    const ScopeRequest output{{ScopeScale::Code, color.outputSignal(request)}, false};
    // Colours the baked display transform can hold: none below 0.
    QImage seen = extremes({1280, 720}, 12.0F);
    for (int y = 0; y < seen.height(); ++y) {
        auto* row = reinterpret_cast<float*>(seen.scanLine(y));
        std::transform(row, row + 4 * seen.width(), row, [](float v) { return std::max(v, 0.0F); });
    }
    const std::shared_ptr<const GpuVideoFrame> seenFrame = uploaded(seen);
    const VideoScopes shown = measured(meter, seenFrame, colors, output);
    const VideoScopes reference = VideoScopes::measure(color.toOutput(seen, request, true, &error, true), output.setup);
    double level = 0.0;
    double expected = 0.0;
    for (std::size_t i = 0; i < VideoScopes::Levels; ++i) {
        level += static_cast<double>(i) * shown.histogram[VideoScopes::Luma][i] / shown.pixels();
        expected += static_cast<double>(i) * reference.histogram[VideoScopes::Luma][i] / reference.pixels();
    }
    std::printf("   output: mean luma level %.2f, by OpenColorIO %.2f\n", level, expected);
    check(std::abs(level - expected) < 1.0, "The output scopes are not those of the output transform.");
    check(!meter.poll(seenFrame, colors, output), "The same frame must not be measured again.");

    // A 4K frame: time on the GPU, and what the interface thread pays.
    const std::shared_ptr<const GpuVideoFrame> large = uploaded(extremes({3840, 2160}, 20.0F));
    std::vector<double> gpuTimes;
    double longest = 0.0;
    for (int run = 0; run < 12; ++run) {
        const ScopeRequest each{{run % 2 ? ScopeScale::Pq : ScopeScale::Code, output.setup.signal}, false};
        std::optional<VideoScopes> result;
        while (!result) {
            QElapsedTimer timer;
            timer.start();
            result = meter.poll(large, colors, each);
            longest = std::max(longest, static_cast<double>(timer.nsecsElapsed()) / 1e6);
            QThread::usleep(200);
        }
        gpuTimes.push_back(meter.milliseconds());
    }
    std::sort(gpuTimes.begin(), gpuTimes.end());
    std::printf("   3840 x 2160, all scopes: %.2f ms on the GPU, longest call of the interface thread %.2f ms\n", gpuTimes[6], longest);
    check(longest < 8.0, "Measuring the scopes holds up the interface.");
    VulkanVideoSettings::setColorPipeline({});
    std::printf("scopes on the GPU: ok\n");
}

} // namespace

void colortests::testSignal() {
    testCurves();
    testLimiter();
    testScopeCounts();
    testLimiterOnGpu();
    testScopesOnGpu();
}
