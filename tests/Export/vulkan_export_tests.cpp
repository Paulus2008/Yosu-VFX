// GPU export renderer (VulkanExportRenderer) against the CPU export path:
// identity, the OCIO pipeline at 16 bit as OCIO GPU shader and as LUT fallback
// (exact OCIO on the CPU as reference),
// a target colour space with values above 1, 12-bit 4:4:4 YUV with alpha,
// letterboxing, area-filtered downscaling and the working-space effect hook.
//
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Grading/ColorCorrection.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Grading/GradeCompare.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

struct Difference {
    float maximum = 0.0F;
    float mean = 0.0F;
};

// Straight RGBA float comparison (colour weighted by nothing: every channel).
Difference compare(const QImage& a, const QImage& b, bool includeAlpha = true) {
    const QImage first = a.convertToFormat(QImage::Format_RGBA32FPx4);
    const QImage second = b.convertToFormat(QImage::Format_RGBA32FPx4);
    require(first.size() == second.size(), "Compared images differ in size.");
    Difference difference;
    double sum = 0.0;
    std::size_t count = 0;
    for (int y = 0; y < first.height(); ++y) {
        const auto* p = reinterpret_cast<const float*>(first.constScanLine(y));
        const auto* q = reinterpret_cast<const float*>(second.constScanLine(y));
        for (int x = 0; x < first.width() * 4; ++x) {
            if (!includeAlpha && x % 4 == 3) {
                continue;
            }
            const float delta = std::abs(p[x] - q[x]);
            difference.maximum = std::max(difference.maximum, delta);
            sum += delta;
            ++count;
        }
    }
    difference.mean = static_cast<float>(sum / static_cast<double>(std::max<std::size_t>(1, count)));
    return difference;
}

QImage render(VulkanExportRenderer& renderer, const ExportRenderSettings& settings,
              const ExportFrameSource& source,
              const EffectChain& effects = {}) {
    QString error;
    require(renderer.configure(settings, &error), qPrintable(error));
    QImage output;
    if (!renderer.render(source, effects, &output, &error)) {
        std::fprintf(stderr, "render: %s\n", qPrintable(error));
        std::exit(1);
    }
    return output;
}

QVector<float> pixel(const QImage& image, int x, int y) {
    const QImage converted = image.convertToFormat(QImage::Format_RGBA32FPx4);
    const auto* p = reinterpret_cast<const float*>(converted.constScanLine(y)) + x * 4;
    return {p[0], p[1], p[2], p[3]};
}

// Every 8-bit RGB combination on a 16-step grid plus a grey ramp: covers the
// whole input cube, so the LUT is checked between its lattice points too.
QImage colourCube() {
    QImage image(64, 72, QImage::Format_RGBA8888);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (y >= 64) {
                const int grey = (x * 255) / 63;
                image.setPixelColor(x, y, QColor(grey, grey, grey));
                continue;
            }
            const int index = y * 64 + x; // 0 .. 4095 = 16^3
            image.setPixelColor(x, y, QColor((index % 16) * 17, ((index / 16) % 16) * 17,
                                             (index / 256) * 17));
        }
    }
    return image;
}

// 12-bit 4:4:4 Y'CbCr with alpha, narrow range, packed planes.
std::shared_ptr<const VideoFrameDescriptor> yuva444Frame() {
    constexpr int Width = 64;
    constexpr int Height = 32;
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = QSize(Width, Height);
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv16;
    frame->sampleBits = 12;
    frame->chromaStep = 2;
    frame->chromaShiftX = 0;
    frame->chromaShiftY = 0;
    frame->colorSpace = 1;
    frame->fullRange = false;
    frame->yStride = Width * 2;
    frame->uStride = Width * 2;
    frame->vStride = Width * 2;
    frame->aStride = Width * 2;
    frame->uOffset = frame->yStride * Height;
    frame->vOffset = frame->uOffset + frame->uStride * Height;
    frame->aOffset = frame->vOffset + frame->vStride * Height;
    frame->planeData = QByteArray(frame->aOffset + frame->aStride * Height, Qt::Uninitialized);
    auto* data = reinterpret_cast<std::uint8_t*>(frame->planeData.data());
    const auto put = [&](int offset, int value) {
        const auto word = static_cast<std::uint16_t>(value);
        std::memcpy(data + offset, &word, 2);
    };
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            put(y * frame->yStride + x * 2, 256 + x * 50);              // 256..3406 (narrow)
            put(frame->uOffset + y * frame->uStride + x * 2, 2048 + (x % 2 ? 600 : -600));
            put(frame->vOffset + y * frame->vStride + x * 2, 2048 + y * 20 - 300);
            put(frame->aOffset + y * frame->aStride + x * 2, x < 32 ? 1023 : 4095);
        }
    }
    frame->externalPlanes = {data, data + frame->uOffset, data + frame->vOffset};
    frame->alphaPlane = data + frame->aOffset;
    return frame;
}

// 10-bit 4:2:0 as HEVC Main 10 / AV1 decoders deliver it:
// P010 (hardware: interleaved Cb/Cr, samples in the high 10 bits) or
// YUV420P10 (software: planar, low 10 bits). BT.2020 matrix, narrow range.
// Luma ramps per column, chroma changes per 2x2 block.
constexpr int Frame420Width = 64;
constexpr int Frame420Height = 32;
int luma420(int x, int y) { return 64 + x * 13 + y; }
int cb420(int cx, int cy) { return 512 + (cx % 2 ? 300 : -250) + cy * 3; }
int cr420(int cx, int cy) { return 512 - 200 + cx * 6 + cy * 2; }

// P010 (hardware decoders: interleaved chroma, samples in the high bits) or
// YUV420P10 (software decoders: three planes, samples in the low bits).
std::shared_ptr<const VideoFrameDescriptor> frame420(bool p010) {
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = QSize(Frame420Width, Frame420Height);
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv16;
    frame->sampleBits = 10;
    frame->sampleShift = p010 ? 6 : 0;
    frame->chromaStep = p010 ? 4 : 2;
    frame->colorSpace = 2;
    frame->fullRange = false;
    frame->yStride = Frame420Width * 2;
    frame->uStride = p010 ? Frame420Width * 2 : Frame420Width;
    frame->vStride = frame->uStride;
    frame->uOffset = frame->yStride * Frame420Height;
    frame->vOffset = p010 ? frame->uOffset + 2 : frame->uOffset + frame->uStride * Frame420Height / 2;
    frame->planeData = QByteArray(frame->yStride * Frame420Height * 3 / 2, '\0');
    auto* data = frame->planeData.data();
    const auto put = [&](int offset, int value) {
        const auto word = static_cast<std::uint16_t>(value << frame->sampleShift);
        std::memcpy(data + offset, &word, 2);
    };
    for (int y = 0; y < Frame420Height; ++y) {
        for (int x = 0; x < Frame420Width; ++x) {
            put(y * frame->yStride + x * 2, luma420(x, y));
        }
    }
    for (int cy = 0; cy < Frame420Height / 2; ++cy) {
        for (int cx = 0; cx < Frame420Width / 2; ++cx) {
            const int column = cx * frame->chromaStep;
            put(frame->uOffset + cy * frame->uStride + column, cb420(cx, cy));
            put(frame->vOffset + cy * frame->vStride + column, cr420(cx, cy));
        }
    }
    return frame;
}

// The exact BT.2020 narrow-range conversion of pixel (x, y).
QVector<float> expected420(int x, int y) {
    const float luma = (static_cast<float>(luma420(x, y)) - 64.0F) / 876.0F;
    const float u = (static_cast<float>(cb420(x / 2, y / 2)) - 512.0F) / 896.0F;
    const float v = (static_cast<float>(cr420(x / 2, y / 2)) - 512.0F) / 896.0F;
    return {luma + 1.4746F * v, luma - 0.164553F * u - 0.571353F * v, luma + 1.8814F * u, 1.0F};
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("vulkan_export_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    VulkanExportRenderer renderer;

    // 1. Identity at 16 bit: the GPU path changes nothing.
    const QImage cube = colourCube();
    ExportRenderSettings settings;
    settings.outputSize = cube.size();
    settings.outputBits = 16;
    const QImage identity = render(renderer, settings, {nullptr, cube});
    require(identity.format() == QImage::Format_RGBA64, "16-bit export is not RGBA64.");
    const Difference identityDifference = compare(identity, cube);
    std::printf("identity 16 bit       : max %.6f\n", identityDifference.maximum);
    require(identityDifference.maximum < 2.0F / 65535.0F,
            "The identity GPU export changed pixel values.");
    std::printf("GPU export device     : %s\n", qPrintable(renderer.deviceName()));

    // 2. OCIO pipeline at 16 bit against exact OpenColorIO on the CPU.
    const ColorManagement& color = ColorManagement::instance();
    if (color.isOcioAvailable()) {
        ColorTransformRequest request;
        request.inputColorSpace = QStringLiteral("sRGB - Texture");
        request.workingColorSpace = QStringLiteral("ACEScg");
        request.display = color.defaultDisplay();
        request.view = QStringLiteral("ACES 2.0 - SDR 100 nits (Rec.709)");
        request.floatPrecision = true;
        const QImage cpu = color.toOutput(color.toWorking(cube, request), request, true);

        // 2a. OpenColorIO's own GPU shader: exact up to float rounding.
        auto program = std::make_shared<ColorGpuProgram>();
        require(color.gpuProgram(request, program.get(), &error) && !program->isIdentity(),
                qPrintable(error));
        settings.program = program;
        QElapsedTimer timer;
        timer.start();
        const QImage gpu = render(renderer, settings, {nullptr, cube});
        const qint64 compileMs = timer.elapsed();
        require(renderer.colorPath() == QStringLiteral("OpenColorIO shader"),
                "The export did not use the OpenColorIO shader.");
        timer.restart();
        render(renderer, settings, {nullptr, cube});
        const qint64 frameMs = timer.elapsed();
        const Difference shader = compare(gpu, cpu, false);
        std::printf("ACES view, OCIO shader: max %.6f (%.3f 10-bit codes), mean %.7f "
                    "(first frame incl. compile %lld ms, next %lld ms)\n",
                    shader.maximum, shader.maximum * 1023.0F, shader.mean,
                    static_cast<long long>(compileMs), static_cast<long long>(frameMs));
        require(shader.maximum * 1023.0F < 0.5F,
                "The OpenColorIO GPU shader differs from OpenColorIO on the CPU by half a "
                "10-bit code or more.");

        // Speed at UHD (printed, not asserted): GPU frame incl. upload and
        // readback against exact OCIO on the CPU.
        {
            const QImage uhd = cube.scaled(3840, 2160);
            ExportRenderSettings uhdSettings = settings;
            uhdSettings.outputSize = uhd.size();
            render(renderer, uhdSettings, {nullptr, uhd});
            QElapsedTimer uhdTimer;
            uhdTimer.start();
            for (int repeat = 0; repeat < 5; ++repeat) {
                render(renderer, uhdSettings, {nullptr, uhd});
            }
            const double gpuUhd = uhdTimer.elapsed() / 5.0;
            uhdTimer.restart();
            const QImage cpuUhd = color.toOutput(color.toWorking(uhd, request), request, true);
            const double cpuUhdMs = static_cast<double>(uhdTimer.elapsed());
            std::printf("UHD 16 bit ACES view  : GPU %.1f ms/frame (incl. upload + readback), "
                        "CPU OCIO %.1f ms/frame\n",
                        gpuUhd, cpuUhdMs);
            require(!cpuUhd.isNull(), "The CPU reference failed.");
            uhdSettings.outputSize = cube.size();
            render(renderer, settings, {nullptr, cube});
        }

        // 2b. Fallback when the shader cannot be compiled: baked 129^3 LUTs.
        // Measured, with a looser bound: the LUT cannot follow the ACES 2.0
        // gamut compression exactly near the gamut boundary.
        ExportRenderSettings lutSettings = settings;
        lutSettings.program.reset();
        lutSettings.color = color.bakePipeline(request, ColorLut3D::ExportSize, &error);
        require(error.isEmpty() && !lutSettings.color.isIdentity(), qPrintable(error));
        const Difference lut = compare(render(renderer, lutSettings, {nullptr, cube}), cpu, false);
        {
            const QImage uhd = cube.scaled(3840, 2160);
            ExportRenderSettings uhdLut = lutSettings;
            uhdLut.outputSize = uhd.size();
            render(renderer, uhdLut, {nullptr, uhd});
            QElapsedTimer lutTimer;
            lutTimer.start();
            for (int repeat = 0; repeat < 5; ++repeat) {
                render(renderer, uhdLut, {nullptr, uhd});
            }
            std::printf("UHD 16 bit, 3D LUT    : GPU %.1f ms/frame\n", lutTimer.elapsed() / 5.0);
        }
        std::printf("ACES view, 3D LUT     : max %.5f (%.2f 10-bit codes), mean %.6f (%.3f codes)\n",
                    lut.maximum, lut.maximum * 1023.0F, lut.mean, lut.mean * 1023.0F);
        require(lut.mean * 1023.0F < 0.5F && lut.maximum * 1023.0F < 24.0F,
                "The LUT fallback differs from OpenColorIO more than measured before.");

        // 3. Target colour space with scene-linear highlights above 1.
        ColorTransformRequest target;
        target.inputColorSpace = QStringLiteral("ACEScg");
        target.workingColorSpace = QStringLiteral("ACEScg");
        target.outputColorSpace = QStringLiteral("ACES2065-1");
        target.floatPrecision = true;
        QImage highlights(8, 1, QImage::Format_RGBA32FPx4);
        const float values[] = {0.001F, 0.18F, 0.5F, 1.0F, 2.0F, 4.0F, 16.0F, 100.0F};
        for (int x = 0; x < 8; ++x) {
            auto* p = reinterpret_cast<float*>(highlights.scanLine(0)) + x * 4;
            p[0] = values[x];
            p[1] = values[x] * 0.5F;
            p[2] = values[x] * 0.25F;
            p[3] = 1.0F;
        }
        ExportRenderSettings floatSettings;
        floatSettings.outputSize = highlights.size();
        floatSettings.outputBits = 32;
        auto targetProgram = std::make_shared<ColorGpuProgram>();
        require(color.gpuProgram(target, targetProgram.get(), &error), qPrintable(error));
        floatSettings.program = targetProgram;
        const QImage gpuFloat = render(renderer, floatSettings, {nullptr, highlights});
        const QImage cpuFloat = color.toOutput(color.toWorking(highlights, target), target,
                                               true, nullptr, true);
        float worstRelative = 0.0F;
        for (int x = 0; x < 8; ++x) {
            const QVector<float> g = pixel(gpuFloat, x, 0);
            const QVector<float> c = pixel(cpuFloat, x, 0);
            for (int channel = 0; channel < 3; ++channel) {
                const float reference = std::max(std::abs(c[channel]), 1e-3F);
                worstRelative =
                    std::max(worstRelative, std::abs(g[channel] - c[channel]) / reference);
            }
        }
        std::printf("ACES2065-1 float      : value 100 -> GPU %.3f / CPU %.3f, worst rel. %.4f\n",
                    pixel(gpuFloat, 7, 0)[0], pixel(cpuFloat, 7, 0)[0], worstRelative);
        require(pixel(gpuFloat, 7, 0)[0] > 50.0F,
                "Highlights above 1 were clipped in the float export.");
        require(worstRelative < 0.01F,
                "The target colour space differs from OpenColorIO by more than 1 %.");
        settings.program.reset();
    }

    // 4. 12-bit 4:4:4 YUV with alpha converted on the GPU (no 4:2:2 step).
    const auto yuv = yuva444Frame();
    ExportRenderSettings alphaSettings;
    alphaSettings.outputSize = yuv->size;
    alphaSettings.outputBits = 16;
    alphaSettings.alpha = true;
    const QImage gpuYuv = render(renderer, alphaSettings, {yuv, {}});
    // The CPU reference is unclamped float; the 16-bit export clamps to [0, 1].
    const QImage cpuYuv =
        CpuVideoFrameRenderer::renderVideoFrame(*yuv, true).convertToFormat(QImage::Format_RGBA64);
    const Difference yuvDifference = compare(gpuYuv, cpuYuv);
    std::printf("YUVA 4:4:4 12 bit     : max %.6f, alpha %.4f / %.4f\n", yuvDifference.maximum,
                pixel(gpuYuv, 4, 4)[3], pixel(gpuYuv, 40, 4)[3]);
    require(yuvDifference.maximum < 2.0F / 4095.0F,
            "The GPU 12-bit 4:4:4 conversion differs from the CPU.");
    require(std::abs(pixel(gpuYuv, 4, 4)[3] - 1023.0F / 4095.0F) < 1e-3F,
            "The 12-bit alpha plane was lost.");
    require(std::abs(pixel(gpuYuv, 1, 4)[2] - pixel(gpuYuv, 0, 4)[2]) > 0.05F,
            "Neighbouring columns share chroma: 4:4:4 was subsampled.");

    // 4b. 10-bit 4:2:0 (P010 and YUV420P10): GPU = CPU = the exact BT.2020
    // formula, 10 bits kept.
    for (const bool p010 : {true, false}) {
        const char* name = p010 ? "P010" : "YUV420P10";
        const auto frame420Descriptor = frame420(p010);
        ExportRenderSettings floatSettings;
        floatSettings.outputSize = frame420Descriptor->size;
        floatSettings.outputBits = 32;
        const QImage gpu420 = render(renderer, floatSettings, {frame420Descriptor, {}});
        const QImage cpu420 = CpuVideoFrameRenderer::renderVideoFrame(*frame420Descriptor, true);
        float formulaError = 0.0F;
        for (int y = 0; y < Frame420Height; ++y) {
            for (int x = 0; x < Frame420Width; ++x) {
                const QVector<float> want = expected420(x, y);
                const QVector<float> gpuPixel = pixel(gpu420, x, y);
                const QVector<float> cpuPixel = pixel(cpu420, x, y);
                for (int channel = 0; channel < 3; ++channel) {
                    formulaError = std::max({formulaError,
                                             std::abs(gpuPixel[channel] - want[channel]),
                                             std::abs(cpuPixel[channel] - want[channel])});
                }
            }
        }
        const Difference difference420 = compare(gpu420, cpu420);
        std::printf("%-9s 10-bit 4:2:0 : GPU-CPU max %.7f, vs formula %.7f\n", name,
                    difference420.maximum, formulaError);
        require(difference420.maximum < 1e-5F && formulaError < 1e-5F,
                "The 10-bit 4:2:0 conversion differs between GPU, CPU and BT.2020.");
        // 10 bits survive: adjacent luma codes (13 apart per column here)
        // and chroma shared by exactly one 2x2 block.
        require(std::abs(pixel(gpu420, 0, 0)[2] - pixel(gpu420, 1, 0)[2] - (0.0F - 13.0F / 876.0F)) < 1e-4F,
                "Luma steps of a 10-bit source were lost.");
        require(std::abs(pixel(gpu420, 2, 0)[2] - pixel(gpu420, 1, 0)[2]) > 0.1F,
                "4:2:0 chroma is not sited per 2x2 block.");
    }

    // 4c. Viewer resolution: the conversion averages blocks of 2x2 / 4x4
    // pixels. GPU = CPU, for planar, interleaved and packed sources.
    for (const int scale : {2, 4}) {
        const std::shared_ptr<const VideoFrameDescriptor> sources[] = {
            frame420(true), frame420(false), yuva444Frame(),
            VideoFrameDescriptor::fromImage(colourCube().copy(0, 0, 64, 64))};
        for (const auto& source : sources) {
            auto scaled = std::make_shared<VideoFrameDescriptor>(*source);
            scaled->previewScale = scale;
            require(scaled->outputSize() == QSize((source->size.width() + scale - 1) / scale,
                                                  (source->size.height() + scale - 1) / scale) &&
                        scaled->pictureSize() == source->size,
                    "The viewer resolution changed the wrong size.");
            ExportRenderSettings floatSettings;
            floatSettings.outputSize = scaled->outputSize();
            floatSettings.outputBits = 32;
            floatSettings.alpha = true;
            const Difference difference = compare(render(renderer, floatSettings, {scaled, {}}),
                                                  CpuVideoFrameRenderer::renderVideoFrame(*scaled, true));
            std::printf("viewer resolution 1/%d: GPU-CPU max %.6f\n", scale, difference.maximum);
            require(difference.maximum < 5e-3F, "The scaled GPU conversion differs from the CPU.");
        }
    }

    // 5. Letterbox: transparent with alpha, black without.
    QImage wide(64, 32, QImage::Format_RGBA8888);
    wide.fill(QColor(200, 100, 50));
    alphaSettings.outputSize = QSize(64, 64);
    const QImage boxed = render(renderer, alphaSettings, {nullptr, wide});
    require(pixel(boxed, 32, 2)[3] == 0.0F && pixel(boxed, 32, 32)[3] == 1.0F,
            "Letterbox bars are not transparent with alpha.");
    ExportRenderSettings opaque = alphaSettings;
    opaque.alpha = false;
    opaque.outputBits = 8;
    const QImage opaqueBoxed = render(renderer, opaque, {nullptr, wide});
    require(opaqueBoxed.format() == QImage::Format_RGBA8888 &&
                opaqueBoxed.pixelColor(32, 2) == QColor(0, 0, 0) &&
                opaqueBoxed.pixelColor(32, 32) == QColor(200, 100, 50),
            "The opaque 8-bit letterbox is wrong.");

    // 6. Area filter: 2:1 alternating black/white columns average to 0.5.
    QImage stripes(64, 16, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < 16; ++y) {
        auto* p = reinterpret_cast<float*>(stripes.scanLine(y));
        for (int x = 0; x < 64; ++x) {
            const float v = x % 2 ? 1.0F : 0.0F;
            p[x * 4] = p[x * 4 + 1] = p[x * 4 + 2] = v;
            p[x * 4 + 3] = 1.0F;
        }
    }
    ExportRenderSettings half;
    half.outputSize = QSize(32, 8);
    half.outputBits = 32;
    const QImage halved = render(renderer, half, {nullptr, stripes});
    std::printf("2:1 area filter       : %.4f\n", pixel(halved, 10, 4)[0]);
    require(std::abs(pixel(halved, 10, 4)[0] - 0.5F) < 1e-4F,
            "Downscaling does not average the source footprint.");

    // 7. GPU compute effects: every effect of the catalog (defaults and a
    // stronger setting) as compute passes in the export, against the CPU
    // reference of the same kernels (EffectChain::applyReference).
    ExportRenderSettings effectSettings;
    effectSettings.outputSize = cube.size();
    effectSettings.outputBits = 32;
    effectSettings.alpha = true; // masks write alpha
    const QImage cubeFloat = cube.convertToFormat(QImage::Format_RGBA32FPx4);
    const EffectContext midFrame{12, 48};
    const auto checkChain = [&](const QString& label, const EffectChain& chain) {
        // Relative above 1: strong grades reach large unclamped values and
        // the GPU's pow/exp2 are accurate to about 1e-5 relative.
        const QImage gpu = render(renderer, effectSettings, {nullptr, cube}, chain)
                               .convertToFormat(QImage::Format_RGBA32FPx4);
        const QImage cpu = chain.applyReference(cubeFloat).convertToFormat(QImage::Format_RGBA32FPx4);
        float worst = 0.0F;
        for (int y = 0; y < gpu.height(); ++y) {
            const auto* p = reinterpret_cast<const float*>(gpu.constScanLine(y));
            const auto* q = reinterpret_cast<const float*>(cpu.constScanLine(y));
            for (int x = 0; x < gpu.width() * 4; ++x) {
                worst = std::max(worst, std::abs(p[x] - q[x]) / std::max(1.0F, std::abs(q[x])));
            }
        }
        std::printf("Effect %-26s: %d passes, max %.7f vs CPU reference\n", qPrintable(label),
                    chain.size(), worst);
        // 1e-3: chained powers (contrast x CDL power) amplify the GPU log2/exp2 error.
        require(worst < 1e-3F, "GPU effect and CPU reference differ.");
    };
    const auto checkEffect = [&](const QString& label, const EffectStack& stack) {
        checkChain(label, stack.chain(midFrame));
    };
    for (const auto& effect : EffectCatalog::instance().all()) {
        EffectStack stack;
        require(stack.append(effect->id()), "Catalog effect could not be added.");
        checkEffect(effect->id(), stack);
        // Upper end of every Number parameter (radius, amount, opacity ...).
        std::vector<float> strong = stack.instances().front().values;
        std::size_t index = 0;
        for (const EffectParameter& parameter : effect->parameters()) {
            if (parameter.kind == EffectParameter::Kind::Number) {
                strong[index] = parameter.minimum + (parameter.maximum - parameter.minimum) * 0.75F;
            }
            index += static_cast<std::size_t>(parameter.floatCount());
        }
        require(stack.setValues(0, strong), "Effect values were rejected.");
        checkEffect(effect->id() + QStringLiteral(" (strong)"), stack);
    }

    // 7a. Transform kernel (tracker motion): every edge mode and both
    // filters with rotation, scale, shear and perspective; a tracker driving
    // a Stabilize transform and a match-moved Merge foreground.
    {
        const auto add = [](EffectStack& stack, const QString& id, std::vector<float> values) {
            EffectInstance instance;
            instance.effectId = id;
            instance.values = EffectCatalog::instance().find(id)->normalizedValues(values);
            const int index = stack.addUnconnected(std::move(instance));
            return stack.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        for (int edge = 0; edge < 4; ++edge) {
            for (int filter = 0; filter < 2; ++filter) {
                EffectStack stack;
                // Mode, Edge, Filter, Amount, CropZoom, tx, ty, rotation, sx, sy, shear.
                const int node = add(stack, QStringLiteral("transform.transform"),
                                     {0.0F, static_cast<float>(edge), static_cast<float>(filter),
                                      1.0F, 1.3F, 0.13F, -0.07F, 17.0F, 0.8F, 0.7F, 0.15F});
                stack.connect(EffectStack::MediaIn, node);
                stack.connect(node, EffectStack::MediaOut);
                checkEffect(QStringLiteral("transform e%1 f%2").arg(edge).arg(filter), stack);
            }
        }
        EffectStack tracked;
        const int tracker = add(tracked, QStringLiteral("transform.tracker"), {});
        std::vector<float> values =
            tracked.instances()[static_cast<std::size_t>(tracked.indexOfNode(tracker))].values;
        // Result: tx, ty, rotation, sx, sy, shear, perspective x / y.
        const float motion[8] = {0.05F, 0.02F, -6.0F, 1.1F, 1.05F, 0.03F, 0.2F, -0.1F};
        for (int i = 0; i < 8; ++i) {
            values[static_cast<std::size_t>(19 + i)] = motion[i];
        }
        tracked.setValues(tracked.indexOfNode(tracker), values);
        const int stabilize = add(tracked, QStringLiteral("transform.transform"), {1.0F, 2.0F});
        const int green = add(tracked, QStringLiteral("overlay.color"), {0.0F, 1.0F, 0.0F, 0.6F, 0.0F});
        const int merge = add(tracked, QStringLiteral("composite.merge"), {0.0F, 1.0F});
        require(tracked.connect(EffectStack::MediaIn, stabilize) &&
                    tracked.connect(tracker, stabilize, EffectPorts::Motion) &&
                    tracked.connect(stabilize, merge, EffectPorts::Main) &&
                    tracked.connect(EffectStack::MediaIn, green) &&
                    tracked.connect(green, merge, EffectPorts::Second) &&
                    tracked.connect(tracker, merge, EffectPorts::Motion) &&
                    tracked.connect(merge, EffectStack::MediaOut) && tracked.isConnected(),
                "The tracker graph could not be wired.");
        checkEffect(QStringLiteral("tracker graph"), tracked);
    }

    // 7a''. Minifying Transform: the footprint filter (up to 8 x 8 taps
    //       along the Jacobian) matches the CPU reference, and a 1-pixel
    //       checkerboard shrunk 4:1 averages to grey instead of aliasing.
    {
        for (int filter = 0; filter < 2; ++filter) {
            EffectChain shrink;
            shrink.append({EffectKernel::Source, {}});
            require(shrink.appendSampling({4.0, 0.6, 0.0, -0.5, 3.5, 0.0, 0.0, 0.0, 1.0}, 1, filter),
                    "The minifying pass could not be appended.");
            checkChain(QStringLiteral("transform 4:1 f%1").arg(filter), shrink);
            // Simplified render type: one bilinear tap (filter 2), GPU = CPU.
            const EffectChain simple = shrink.simplified();
            require(simple.passes().back().parameters[10] == 2.0F, "simplified() sets primitive sampling.");
            checkChain(QStringLiteral("transform 4:1 simplified f%1").arg(filter), simple);
        }
        QImage checker(64, 64, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < checker.height(); ++y) {
            auto* row = reinterpret_cast<float*>(checker.scanLine(y));
            for (int x = 0; x < checker.width(); ++x) {
                const float v = ((x + y) & 1) ? 1.0F : 0.0F;
                row[x * 4] = row[x * 4 + 1] = row[x * 4 + 2] = v;
                row[x * 4 + 3] = 1.0F;
            }
        }
        EffectChain shrink;
        shrink.append({EffectKernel::Source, {}});
        require(shrink.appendSampling({4.0, 0.0, 0.0, 0.0, 4.0, 0.0, 0.0, 0.0, 1.0}, 1, 0),
                "The minifying pass could not be appended.");
        const QImage small = shrink.applyReference(checker).convertToFormat(QImage::Format_RGBA32FPx4);
        float spread = 0.0F;
        // About the centre (the mapping keeps it): output 26 .. 37 covers
        // input 9.5 .. 53.5, inside the picture.
        for (int y = 26; y < 38; ++y) {
            const auto* row = reinterpret_cast<const float*>(small.constScanLine(y));
            for (int x = 26; x < 38; ++x) {
                spread = std::max(spread, std::abs(row[x * 4] - 0.5F));
            }
        }
        std::printf("4:1 checkerboard      : worst %.4f from grey\n", spread);
        require(spread < 0.05F, "A minifying transform aliases (no footprint filter).");
        // Primitive sampling is one tap: shifted by half a texel the tap hits
        // a texel centre, the checkerboard is not averaged (0 or 1).
        EffectChain shifted;
        shifted.append({EffectKernel::Source, {}});
        require(shifted.appendSampling({4.0, 0.0, 0.5 / 64.0, 0.0, 4.0, 0.5 / 64.0, 0.0, 0.0, 1.0}, 1, 0),
                "The minifying pass could not be appended.");
        const QImage primitive = shifted.simplified().applyReference(checker).convertToFormat(QImage::Format_RGBA32FPx4);
        const float tap = reinterpret_cast<const float*>(primitive.constScanLine(30))[30 * 4];
        std::printf("4:1 primitive tap     : %.4f\n", tap);
        require(std::abs(tap - 0.5F) > 0.2F, "Primitive sampling must not average the footprint.");
    }

    // 7a'. A projective sampling pass with its own Z clip.
    {
        EffectChain card;
        card.append({EffectKernel::Source, {}});
        require(card.appendSampling({1.1, 0.05, 0.02, -0.04, 0.95, 0.01, 0.3, -0.2, 1.0}, 0, 1),
                "The projective pass could not be appended.");
        checkChain(QStringLiteral("projective sampling"), card);
    }

    // 7a''. LensDistort (Render 3D with a solved lens): barrel with
    // tangential terms, bilinear and bicubic, GPU against the CPU reference.
    for (const int filter : {0, 1}) {
        EffectChain lens;
        lens.append({EffectKernel::Source, {}});
        require(lens.appendLensDistortion({-0.12F, 0.02F, 0.001F, -0.0005F}, 0.6F, 0.3375F, 1.08F, filter),
                "The LensDistort pass could not be appended.");
        checkChain(QStringLiteral("lens distortion (filter %1)").arg(filter), lens);
    }

    // 7b. Node graphs with several inputs (stack programs: Source, Push,
    // held pictures): every merge mode with a feathered spline mask, a
    // glow-lit foreground and a masked effect, against the CPU reference.
    {
        const auto add = [](EffectStack& stack, const QString& id, std::vector<float> values) {
            EffectInstance instance;
            instance.effectId = id;
            instance.values = EffectCatalog::instance().find(id)->normalizedValues(values);
            const int index = stack.addUnconnected(std::move(instance));
            return stack.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        EffectStack graph;
        const int glow = add(graph, QStringLiteral("stylize.glow"), {0.4F, 0.5F, 6.0F, 2.0F});
        const int blur = add(graph, QStringLiteral("blur.gaussian"), {5.0F});
        const int ellipse = add(graph, QStringLiteral("mask.ellipse"),
                                {0.4F, 0.6F, 0.6F, 0.4F, 30.0F, 8.0F, 0.0F, 0.8F});
        const int merge = add(graph, QStringLiteral("composite.merge"), {0.0F, 0.9F});
        const int spline = add(graph, QStringLiteral("mask.spline"), {6.0F, 12.0F});
        const int invert = add(graph, QStringLiteral("mask.invert"), {});
        require(graph.connect(EffectStack::MediaIn, glow) &&
                    graph.connect(EffectStack::MediaIn, blur) &&
                    graph.connect(ellipse, blur, EffectPorts::Mask) &&
                    graph.connect(blur, merge, EffectPorts::Main) &&
                    graph.connect(glow, merge, EffectPorts::Second) &&
                    graph.connect(spline, invert) &&
                    graph.connect(invert, merge, EffectPorts::Mask) &&
                    graph.connect(merge, EffectStack::MediaOut) && graph.isConnected(),
                "The test graph could not be wired.");
        for (int mode = 0; mode < MergeModeCount; ++mode) {
            graph.setValues(graph.indexOfNode(merge), {static_cast<float>(mode), 0.9F});
            checkEffect(QStringLiteral("graph, merge mode %1").arg(mode), graph);
        }
        EffectStack shapes;
        shapes.append(QStringLiteral("mask.rectangle"));
        std::vector<float> rotated = shapes.instances().front().values;
        rotated[4] = 25.0F; // rotation
        rotated[6] = 1.0F;  // inverted
        shapes.setValues(0, rotated);
        checkEffect(QStringLiteral("mask.rectangle (rotated, inverted)"), shapes);
    }

    // 8. A whole stack: grade -> blur -> grain -> overlay -> fade (ping-pong
    // over both targets), unclamped above 1.0.
    ColorCorrection grade;
    grade.exposureStops = 0.5F;
    grade.slope = {1.1F, 0.95F, 1.0F};
    grade.offset = {0.01F, 0.0F, -0.02F};
    grade.power = {1.0F, 1.1F, 0.9F};
    grade.contrast = 1.3F;
    grade.saturation = 0.7F;
    EffectStack stack;
    stack.append(grade.toInstance());
    stack.append(QStringLiteral("blur.gaussian"));
    stack.append(QStringLiteral("stylize.filmGrain"));
    stack.append(QStringLiteral("overlay.color"));
    stack.append(QStringLiteral("transition.fadeIn"));
    checkEffect(QStringLiteral("stack"), stack);
    // The viewer's before/after split of a clip grade (Push, MaskShape,
    // MaskMix around the grade, border line) and the soft clip.
    {
        ColorGrade splitGrade;
        splitGrade.stages.front().correction = grade;
        splitGrade.stages.front().correction.softClip = 0.4F;
        GradeCompare split;
        split.mode = GradeCompare::Mode::Split;
        split.split = 0.37F;
        checkChain(QStringLiteral("grade split (viewer)"), split.stage(splitGrade.chain()));
    }
    EffectStack gradeOnly;
    gradeOnly.append(grade.toInstance());
    const QImage gpuGraded =
        render(renderer, effectSettings, {nullptr, cube}, gradeOnly.chain(midFrame));
    float brightest = 0.0F;
    for (int x = 0; x < cube.width(); ++x) {
        brightest = std::max(brightest, pixel(gpuGraded, x, 70)[1]);
    }
    std::printf("Colour correction GPU : brightest %.3f (unclamped)\n", brightest);
    require(brightest > 1.0F, "The GPU effects clipped values above 1.0.");
    // An empty chain leaves the frame untouched.
    require(compare(render(renderer, effectSettings, {nullptr, cube}), cube).maximum < 1e-6F,
            "An empty effect chain changed the frame.");

    // 9. Composition: clip effects per layer, fit into the canvas (other
    // aspect ratios, letterboxed and transparent outside), cross-dissolve
    // mix, timeline effects; GPU against FrameComposition::composeReference.
    QImage partner(40, 24, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < partner.height(); ++y) {
        auto* p = reinterpret_cast<float*>(partner.scanLine(y));
        for (int x = 0; x < partner.width(); ++x) {
            p[x * 4] = 1.5F * static_cast<float>(x) / 39.0F;
            p[x * 4 + 1] = static_cast<float>(y) / 23.0F;
            p[x * 4 + 2] = 0.25F;
            p[x * 4 + 3] = 0.25F + 0.75F * static_cast<float>(x % 8) / 7.0F;
        }
    }
    EffectStack primaryStack;
    ColorCorrection brighter;
    brighter.exposureStops = 0.75F;
    primaryStack.append(brighter.toInstance());
    primaryStack.append(QStringLiteral("stylize.vignette"));
    EffectStack partnerStack;
    partnerStack.append(EffectInstance{QStringLiteral("blur.gaussian"), {6.0F}, true});
    // Glow on a layer with alpha (alpha mask): holds the original across
    // the composition's intermediates.
    partnerStack.append(EffectInstance{QStringLiteral("stylize.glow"),
                                       {0.5F, 0.5F, 8.0F, 1.5F, 1.0F, 0.8F, 0.6F, 1.0F, 0.7F, 0.0F},
                                       true});
    EffectStack timelineStack;
    timelineStack.append(QStringLiteral("stylize.filmGrain"));
    ExportRenderSettings canvasSettings;
    canvasSettings.outputSize = QSize(80, 60);
    canvasSettings.outputBits = 32;
    canvasSettings.alpha = true;
    // The partner has a Color page grade on top of its effects.
    ColorGrade partnerGrade;
    partnerGrade.stages.front().correction.saturation = 0.4F;
    partnerGrade.stages.front().correction.offset = {0.02F, 0.0F, -0.01F};
    for (const float weight : {0.0F, 0.3F, 1.0F}) {
        ExportComposition frame;
        frame.primary = {nullptr, cube};
        frame.secondary = {nullptr, partner};
        frame.composition.primary.effects = primaryStack.chain(midFrame);
        frame.composition.secondary.effects = partnerStack.chain(midFrame);
        frame.composition.secondary.grade = partnerGrade.chain();
        frame.composition.timeline = timelineStack.chain(midFrame);
        frame.composition.hasSecondary = true;
        frame.composition.secondaryWeight = weight;
        frame.composition.canvas = canvasSettings.outputSize;
        QString error;
        require(renderer.configure(canvasSettings, &error), qPrintable(error));
        QImage gpu;
        require(renderer.render(frame, &gpu, &error), qPrintable(error));
        const QImage cpu = frame.composition.composeReference(cubeFloat, partner);
        const Difference difference = compare(gpu, cpu);
        std::printf("Composition weight %.1f : max %.7f vs CPU reference\n", weight,
                    difference.maximum);
        require(difference.maximum < 1e-4F, "GPU composition and CPU reference differ.");
    }
    // Every transition kind, both sides incoming: GPU = CPU reference.
    for (const TransitionKind kind : transitionKinds) {
        if (kind == TransitionKind::MorphCut) {
            continue; // needs two pictures of one shot: edit_templates_transitions_tests
        }
        for (const bool incoming : {false, true}) {
            ExportComposition frame;
            frame.primary = {nullptr, cube};
            frame.secondary = {nullptr, partner};
            frame.composition.primary.effects = primaryStack.chain(midFrame);
            frame.composition.secondary.effects = partnerStack.chain(midFrame);
            frame.composition.hasSecondary = true;
            frame.composition.secondaryWeight = 0.3F;
            frame.composition.transition = kind;
            frame.composition.secondaryIncoming = incoming;
            frame.composition.canvas = canvasSettings.outputSize;
            QString error;
            QImage gpu;
            require(renderer.render(frame, &gpu, &error), qPrintable(error));
            const QImage cpu = frame.composition.composeReference(cubeFloat, partner);
            const Difference difference = compare(gpu, cpu);
            std::printf("Transition %d (incoming %d): max %.7f vs CPU reference\n",
                        static_cast<int>(kind), incoming ? 1 : 0, difference.maximum);
            require(difference.maximum < 1e-4F, "GPU transition and CPU reference differ.");
        }
    }
    // Their shapes: angle, soft edge, HDR border, motion blur. Hard edges
    // off the axes may round to the neighbouring pixel: a few pixels only.
    for (const TransitionKind kind : transitionKinds) {
        if (kind == TransitionKind::MorphCut) {
            continue; // needs two pictures of one shot: edit_templates_transitions_tests
        }
        for (const float turn : {0.0F, 37.0F, 90.0F, 225.0F}) {
            ExportComposition frame;
            frame.primary = {nullptr, cube};
            frame.secondary = {nullptr, partner};
            frame.composition.hasSecondary = true;
            frame.composition.secondaryWeight = 0.4F;
            frame.composition.transition = kind;
            frame.composition.transition.shape = {turn, 12.0F, 5.0F, {6.0F, 0.2F, 1.0F}, 0.5F, 0.7F};
            frame.composition.transitionStep = 0.1F;
            frame.composition.canvas = canvasSettings.outputSize;
            QString error;
            QImage gpu;
            require(renderer.render(frame, &gpu, &error), qPrintable(error));
            const QImage cpu = frame.composition.composeReference(cubeFloat, partner);
            int different = 0;
            for (int y = 0; y < cpu.height(); ++y) {
                const auto* a = reinterpret_cast<const float*>(gpu.constScanLine(y));
                const auto* b = reinterpret_cast<const float*>(cpu.constScanLine(y));
                for (int x = 0; x < cpu.width(); ++x) {
                    bool same = true;
                    for (int c = 0; c < 4; ++c) {
                        same = same && std::abs(a[x * 4 + c] - b[x * 4 + c]) < 1e-3F;
                    }
                    different += same ? 0 : 1;
                }
            }
            std::printf("Transition shape %d at %3.0f degrees: %d of %d pixels differ\n", static_cast<int>(kind),
                        turn, different, cpu.width() * cpu.height());
            require(different <= cpu.width() * cpu.height() / 200, "GPU transition shape and CPU reference differ.");
        }
    }
    // Media nodes: a bin picture (the float partner) merged over the clip,
    // every fit mode, plus a missing slot; GPU = CPU reference.
    for (int fit = 0; fit < MediaFitCount; ++fit) {
        EffectStack mediaStack;
        EffectInstance media{QStringLiteral("composite.media"),
                             {static_cast<float>(fit), 0.0F}, true};
        media.media = QStringLiteral("partner.exr");
        const int mediaIndex = mediaStack.addUnconnected(media);
        mediaStack.append(QStringLiteral("composite.merge"));
        const int merge = mediaStack.size() - 1;
        require(mediaStack.connect(mediaStack.instances()[static_cast<std::size_t>(mediaIndex)].nodeId,
                                   mediaStack.instances()[static_cast<std::size_t>(merge)].nodeId,
                                   EffectPorts::Second),
                "The media node connects to the merge.");
        ExportComposition frame;
        frame.primary = {nullptr, cube};
        frame.composition.primary.effects = mediaStack.chain(midFrame);
        frame.composition.timeline = timelineStack.chain(midFrame); // canvas as exported
        frame.composition.canvas = canvasSettings.outputSize;
        require(frame.composition.primaryMedia().size() == 1, "One media request.");
        frame.primaryMedia = {{nullptr, partner}};
        QString error;
        QImage gpu;
        require(renderer.render(frame, &gpu, &error), qPrintable(error));
        const QImage cpu = frame.composition.composeReference(cubeFloat, {}, {partner});
        const Difference difference = compare(gpu, cpu);
        std::printf("Media node fit %d: max %.7f vs CPU reference\n", fit, difference.maximum);
        require(difference.maximum < 1e-4F, "GPU media node and CPU reference differ.");
        if (fit == 0) {
            frame.primaryMedia.clear(); // picture not decoded: transparent foreground
            require(renderer.render(frame, &gpu, &error), qPrintable(error));
            const QImage bare = frame.composition.composeReference(cubeFloat);
            require(compare(gpu, bare).maximum < 1e-4F, "A missing media picture is transparent.");
        }
    }
    // Math falloff: every function (and a custom expression) shapes the
    // feather of a mask inside the GPU kernel exactly like the CPU reference;
    // the mask cuts a Background behind the clip.
    for (int function = 0; function < MathFunctionCount; ++function) {
        EffectStack falloffStack;
        EffectInstance ellipse = EffectStack::instanceOf(QStringLiteral("mask.ellipse"));
        ellipse.values[5] = 24.0F; // feather px
        const int maskIndex = falloffStack.addUnconnected(ellipse);
        EffectInstance math = EffectStack::instanceOf(QStringLiteral("mask.math"));
        math.values[0] = static_cast<float>(function);
        math.text = QStringLiteral("1 - (1 - x)^3 + a * 0.1 sin(pi x)");
        const int mathIndex = falloffStack.addUnconnected(math);
        const auto idOf = [&](int index) {
            return falloffStack.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        require(falloffStack.connect(idOf(mathIndex), idOf(maskIndex), EffectPorts::Second),
                "The curve connects to the falloff.");
        falloffStack.addUnconnected(EffectStack::instanceOf(QStringLiteral("composite.background")));
        const int merge = falloffStack.composite(idOf(2), true);
        require(merge >= 0 && falloffStack.connect(idOf(maskIndex), idOf(merge), EffectPorts::Mask),
                "Background behind the clip, limited by the mask.");
        ExportComposition frame;
        frame.primary = {nullptr, cube};
        frame.composition.primary.effects = falloffStack.chain(midFrame);
        frame.composition.timeline = timelineStack.chain(midFrame);
        frame.composition.canvas = canvasSettings.outputSize;
        QString error;
        QImage gpu;
        require(renderer.render(frame, &gpu, &error), qPrintable(error));
        const QImage cpu = frame.composition.composeReference(cubeFloat);
        const Difference difference = compare(gpu, cpu);
        std::printf("Falloff function %d: max %.7f vs CPU reference\n", function, difference.maximum);
        require(difference.maximum < 1e-4F, "GPU falloff curve and CPU reference differ.");
    }
    // Letterbox of the primary (64x72 in 80x60): transparent at the sides.
    {
        ExportComposition frame;
        frame.primary = {nullptr, cube};
        frame.composition.timeline = timelineStack.chain(midFrame);
        QString error;
        QImage gpu;
        require(renderer.render(frame, &gpu, &error), qPrintable(error));
        require(pixel(gpu, 1, 30)[3] == 0.0F && pixel(gpu, 40, 30)[3] > 0.99F,
                "The canvas fit must letterbox with transparency.");
    }

    std::printf("vulkan_export_tests passed\n");
    return 0;
}
