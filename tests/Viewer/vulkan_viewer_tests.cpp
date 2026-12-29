// GPU video path on the shared Vulkan device:
//  1. a YUV frame converted by the upload worker and shown by a viewer
//     window matches the CPU conversion,
//  2. two viewports showing the same frame share one upload/conversion,
//  3. a 10-bit frame decoded into host-pool memory is read in place
//     (zero-copy) and looks exactly like the copied path,
//  4. the two shaped pipeline LUTs (input -> working -> display) match the
//     CPU OpenColorIO transform,
//  5. 12-bit 4:4:4 with alpha keeps full chroma and alpha, and the channel
//     views (RGB, A, R, G, B, checkerboard) match the CPU rules; RGB lies over
//     black, and an edge takes no colour from the transparent pixels,
//  6. super-whites survive the unclamped float pipeline.
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Grading/ColorCorrection.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/ImageRendering/ChannelView.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/RenderCore/Display/VulkanVideoWindow.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::fflush(stderr);
        std::exit(1);
    }
}

bool waitFor(const std::function<bool()>& condition, int timeoutMs = 5000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return condition();
}

// Solid 64x64 YUV420p frame, BT.601 full range (colorSpace 0).
std::shared_ptr<const VideoFrameDescriptor> solidFrame(int red, int green, int blue) {
    const double y = 0.299 * red + 0.587 * green + 0.114 * blue;
    const double u = (blue - y) / 1.772 + 128.0;
    const double v = (red - y) / 1.402 + 128.0;
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = QSize(64, 64);
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv8;
    frame->fullRange = true;
    frame->colorSpace = 0;
    frame->yStride = 64;
    frame->uStride = 32;
    frame->vStride = 32;
    frame->uOffset = 64 * 64;
    frame->vOffset = 64 * 64 + 32 * 32;
    frame->planeData = QByteArray(64 * 64 + 2 * 32 * 32, Qt::Uninitialized);
    std::fill_n(frame->planeData.data(), 64 * 64, static_cast<char>(std::lround(y)));
    std::fill_n(frame->planeData.data() + frame->uOffset, 32 * 32,
                static_cast<char>(std::lround(u)));
    std::fill_n(frame->planeData.data() + frame->vOffset, 32 * 32,
                static_cast<char>(std::lround(v)));
    return frame;
}

void fillWords(std::uint8_t* target, int count, std::uint16_t value) {
    for (int index = 0; index < count; ++index) {
        std::memcpy(target + index * 2, &value, 2);
    }
}

// Solid 64x64 10-bit 4:2:2 frame (BT.709 limited), either packed into
// planeData (copied upload) or placed at odd offsets inside a host-pool
// block like FFmpeg's get_buffer2 does (zero-copy upload).
std::shared_ptr<const VideoFrameDescriptor> tenBitFrame(VulkanHostFramePool* pool) {
    constexpr int Width = 64;
    constexpr int Height = 64;
    constexpr int YStride = Width * 2;
    constexpr int CStride = Width;
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = QSize(Width, Height);
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv16;
    frame->sampleBits = 10;
    frame->chromaStep = 2;
    frame->chromaShiftY = 0;
    frame->colorSpace = 1;
    frame->yStride = YStride;
    frame->uStride = CStride;
    frame->vStride = CStride;
    frame->uOffset = YStride * Height;
    frame->vOffset = frame->uOffset + CStride * Height;
    const std::uint16_t y = 500;
    const std::uint16_t u = 380;
    const std::uint16_t v = 700;
    if (!pool) {
        frame->planeData = QByteArray(frame->vOffset + CStride * Height, Qt::Uninitialized);
        auto* data = reinterpret_cast<std::uint8_t*>(frame->planeData.data());
        fillWords(data, Width * Height, y);
        fillWords(data + frame->uOffset, Width / 2 * Height, u);
        fillWords(data + frame->vOffset, Width / 2 * Height, v);
        return frame;
    }
    constexpr int YAt = 192;
    const int uAt = YAt + YStride * Height + 64;
    const int vAt = uAt + CStride * Height + 128;
    std::shared_ptr<FrameBufferBlock> block =
        pool->allocate(static_cast<std::size_t>(vAt + CStride * Height));
    require(block != nullptr, "The host frame pool returned no block.");
    fillWords(block->data + YAt, Width * Height, y);
    fillWords(block->data + uAt, Width / 2 * Height, u);
    fillWords(block->data + vAt, Width / 2 * Height, v);
    frame->externalPlanes = {block->data + YAt, block->data + uAt, block->data + vAt};
    frame->planeBlock = block;
    return frame;
}

struct PlanarSample {
    int y;
    int u;
    int v;
    int a;
};

// Planar 16-bit frame (packed copy) with chroma shift shiftX and optional
// alpha; sample(x, y) gives the code values (chroma read at x >> shiftX).
std::shared_ptr<const VideoFrameDescriptor> planarFrame(
    int bits, int shiftX, bool alpha, const std::function<PlanarSample(int, int)>& sample,
    bool fullRange = false) {
    constexpr int Width = 64;
    constexpr int Height = 64;
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = QSize(Width, Height);
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv16;
    frame->sampleBits = bits;
    frame->chromaStep = 2;
    frame->chromaShiftX = shiftX;
    frame->chromaShiftY = 0;
    frame->colorSpace = 1;
    frame->fullRange = fullRange;
    const int chromaWidth = Width >> shiftX;
    frame->yStride = Width * 2;
    frame->uStride = chromaWidth * 2;
    frame->vStride = chromaWidth * 2;
    frame->aStride = alpha ? Width * 2 : 0;
    frame->uOffset = frame->yStride * Height;
    frame->vOffset = frame->uOffset + frame->uStride * Height;
    frame->aOffset = frame->vOffset + frame->vStride * Height;
    const int total = frame->aOffset + frame->aStride * Height;
    frame->planeData = QByteArray(total, Qt::Uninitialized);
    auto* data = reinterpret_cast<std::uint8_t*>(frame->planeData.data());
    auto put = [&](int offset, int value) {
        const auto word = static_cast<std::uint16_t>(value);
        std::memcpy(data + offset, &word, 2);
    };
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            const PlanarSample s = sample(x, y);
            put(y * frame->yStride + x * 2, s.y);
            if ((x & ((1 << shiftX) - 1)) == 0) {
                const int cx = x >> shiftX;
                put(frame->uOffset + y * frame->uStride + cx * 2, s.u);
                put(frame->vOffset + y * frame->vStride + cx * 2, s.v);
            }
            if (alpha) {
                put(frame->aOffset + y * frame->aStride + x * 2, s.a);
            }
        }
    }
    // The CPU renderer reads the planes through these pointers.
    frame->externalPlanes = {data, data + frame->uOffset, data + frame->vOffset};
    if (alpha) {
        frame->alphaPlane = data + frame->aOffset;
    }
    return frame;
}

class Viewport {
    std::shared_ptr<VulkanFrameUploader> uploader_; // before window: it is built from it
    int requester_ = 0;

public:
    explicit Viewport(std::shared_ptr<VulkanFrameUploader> uploader)
        : uploader_(std::move(uploader)),
          window(uploader_) {
        requester_ = uploader_->registerRequester(
            [this](const QString& message) { failure = message; });
        window.setFailureHandler([this](const QString& message) { failure = message; });
        window.resize(64, 64);
        window.show();
    }

    ~Viewport() {
        uploader_->unregisterRequester(requester_);
        window.destroy();
    }

    void request(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        uploader_->request(requester_, frame,
                           [this](std::shared_ptr<const GpuVideoFrame> converted) {
                               window.showFrame(std::move(converted));
                           });
    }

    // Waits until `frame` is on screen (presented a few times), then reads
    // the viewport back.
    QColor shown(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        require(waitFor([&] {
                    const auto current = window.currentFrame();
                    return !failure.isEmpty() || (current && current->source() == frame.get());
                }),
                "The converted frame never reached the viewport.");
        // The swapchain path must really present (grab() renders offscreen).
        const quint64 target = window.presentedFrames() + 2;
        require(waitFor([&] {
                    window.scheduleRepaint();
                    return !failure.isEmpty() || window.presentedFrames() >= target;
                }),
                "The viewport did not present to its swapchain.");
        require(failure.isEmpty(), qPrintable(failure));
        last = window.grab();
        require(!last.isNull(), "Could not read back the viewport.");
        return last.pixelColor(last.width() / 2, last.height() / 2);
    }

    // Side of the letterboxed (square) picture in the last grab.
    int pictureSide() const { return std::min(last.width(), last.height()); }
    // Pixel of the last grab at source pixel (x, y) of a 64x64 frame.
    QColor at(int x, int y) const {
        const int side = pictureSide();
        return last.pixelColor((last.width() - side) / 2 + (2 * x + 1) * side / 128,
                               (last.height() - side) / 2 + (2 * y + 1) * side / 128);
    }

    // Re-grabs after a display-only change (channel view, LUT).
    QColor regrab() {
        last = window.grab();
        return last.pixelColor(last.width() / 2, last.height() / 2);
    }

    QImage last;

    QColor show(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
        request(frame);
        return shown(frame);
    }

    VulkanVideoWindow window;
    QString failure;
};

bool close(const QColor& a, const QColor& b, int tolerance) {
    return std::abs(a.red() - b.red()) <= tolerance &&
           std::abs(a.green() - b.green()) <= tolerance &&
           std::abs(a.blue() - b.blue()) <= tolerance;
}

void printColor(const char* label, const QColor& color) {
    std::printf("%s %d %d %d\n", label, color.red(), color.green(), color.blue());
}

// The worker uploads a changed LUT before its next frame or within ~100 ms.
void waitForLut(VulkanFrameUploader& uploader,
                const std::shared_ptr<const GpuColorPipeline>& previous) {
    require(waitFor([&] {
                const auto current = uploader.colorPipeline();
                return current && current != previous;
            }),
            "The upload worker did not pick up the display LUT.");
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QString error;
    std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    if (!uploader) {
        std::printf("vulkan_viewer_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    std::printf("device: %s, %s\n", qPrintable(uploader->context()->deviceName()),
                uploader->context()->hasSeparateUploadQueue() ? "separate upload queue"
                                                              : "one queue");
    require(VulkanFrameUploader::shared(nullptr) == uploader,
            "Viewers must share one uploader and device.");
    VulkanVideoSettings::setColorPipeline({});
    require(waitFor([&] { return uploader->colorPipeline() != nullptr; }),
            "The identity LUT was never uploaded.");

    Viewport first(uploader);
    Viewport second(uploader);

    // 1. Conversion matches the CPU path.
    const auto frame = solidFrame(180, 90, 45);
    const QColor cpuColor = CpuVideoFrameRenderer::renderVideoFrame(*frame).pixelColor(32, 32);
    const QColor gpuPlain = first.show(frame);
    printColor("CPU    :", cpuColor);
    printColor("GPU    :", gpuPlain);
    require(close(gpuPlain, cpuColor, 3),
            "Without a LUT the GPU frame differs from the CPU conversion.");

    // Resized over and over while frames come, hidden, and taken out of its
    // window and put back (another native surface): it goes on presenting.
    for (int step = 0; step < 40; ++step) {
        first.window.resize(64 + step * 13 % 200, 64 + step * 29 % 160);
        first.request(step % 2 == 0 ? frame : solidFrame(180, 90, 45));
        QGuiApplication::processEvents();
    }
    first.window.hide();
    QGuiApplication::processEvents();
    first.window.show();
    for (int round = 0; round < 3; ++round) {
        first.window.destroy();
        first.window.show();
        QGuiApplication::processEvents();
    }
    // Another density of the screen, without another size.
    QEvent density(QEvent::DevicePixelRatioChange);
    QGuiApplication::sendEvent(&first.window, &density);
    first.window.resize(64, 64);
    require(close(first.show(frame), cpuColor, 3), "After resizing and re-creating the window the picture is another one.");

    // 2. Two viewports, one frame: one conversion.
    const auto shared = solidFrame(40, 160, 220);
    const VulkanFrameUploader::Statistics before = uploader->statistics();
    first.request(shared);
    second.request(shared);
    const QColor firstColor = first.shown(shared);
    const QColor secondColor = second.shown(shared);
    const VulkanFrameUploader::Statistics after = uploader->statistics();
    std::printf("two viewports: %llu conversion(s), %llu shared request(s)\n",
                static_cast<unsigned long long>(after.conversions - before.conversions),
                static_cast<unsigned long long>(after.sharedRequests - before.sharedRequests));
    require(after.conversions - before.conversions == 1,
            "Two viewports showing one frame must share a single conversion.");
    require(after.sharedRequests - before.sharedRequests == 1,
            "The second viewport did not reuse the first conversion.");
    require(firstColor == secondColor, "Both viewports must show the same pixels.");
    require(first.window.currentFrame() == second.window.currentFrame(),
            "Both viewports must hold the same GPU image.");

    // 2b. Nobody is forgotten who asks for a frame that is just being finished,
    // also when what it is shown with changes meanwhile.
    {
        const int requester = uploader->registerRequester([](const QString&) {});
        std::atomic<int> answered{0};
        constexpr int Asked = 3000;
        const auto small = solidFrame(10, 20, 30);
        for (int index = 0; index < Asked; ++index) {
            const int due = index + 1;
            if (index % 16 == 0) {
                VulkanVideoSettings::setColorPipeline({}); // a new serial
            }
            uploader->request(requester, small, [&answered](std::shared_ptr<const GpuVideoFrame>) { ++answered; });
            const auto start = std::chrono::steady_clock::now();
            while (answered.load() < due) {
                require(std::chrono::steady_clock::now() - start < std::chrono::seconds(5), "A viewer never got the frame it asked for.");
                std::this_thread::yield();
            }
        }
        uploader->unregisterRequester(requester);
        std::printf("%d requests for one frame, all answered\n", Asked);
    }

    // 3. Zero-copy 10-bit frame equals the copied path.
    const auto copied = tenBitFrame(nullptr);
    const auto inPlace = tenBitFrame(uploader->hostFramePool().get());
    const QColor copiedColor = first.show(copied);
    const VulkanFrameUploader::Statistics beforeZeroCopy = uploader->statistics();
    const QColor zeroCopyColor = first.show(inPlace);
    const VulkanFrameUploader::Statistics afterZeroCopy = uploader->statistics();
    printColor("10-bit copied   :", copiedColor);
    printColor("10-bit zero-copy:", zeroCopyColor);
    require(afterZeroCopy.zeroCopyUploads - beforeZeroCopy.zeroCopyUploads == 1,
            "The host-pool frame was not uploaded in place.");
    require(afterZeroCopy.copiedBytes == beforeZeroCopy.copiedBytes,
            "The zero-copy frame was copied anyway.");
    require(copiedColor == zeroCopyColor, "Zero-copy and copied upload differ.");
    require(!close(copiedColor, QColor(copiedColor.red(), copiedColor.red(), copiedColor.red()), 8),
            "The 10-bit test frame should not be gray.");

    // 4b. Working-space effects run as compute passes in the upload worker
    // (VulkanEffectProcessor): -1 stop halves the picture, Black & White
    // makes it grey, no CPU path involved; clearing restores it.
    {
        ColorCorrection darker;
        darker.exposureStops = -1.0F;
        EffectStack stack;
        stack.append(darker.toInstance());
        VulkanVideoSettings::setWorkingEffects(stack.chain({}));
        const QColor halved = first.show(std::make_shared<VideoFrameDescriptor>(*frame));
        printColor("Exposure -1 stop:", halved);
        require(close(halved, QColor(gpuPlain.red() / 2, gpuPlain.green() / 2,
                                     gpuPlain.blue() / 2), 2),
                "The viewer did not apply the GPU compute effect.");
        stack.append(QStringLiteral("color.blackWhite"));
        VulkanVideoSettings::setWorkingEffects(stack.chain({}));
        const QColor grey = first.show(std::make_shared<VideoFrameDescriptor>(*frame));
        printColor("+ Black & White :", grey);
        require(close(grey, QColor(grey.red(), grey.red(), grey.red()), 1),
                "The second compute pass did not run.");
        VulkanVideoSettings::setWorkingEffects({});
        require(close(first.show(std::make_shared<VideoFrameDescriptor>(*frame)), gpuPlain, 1),
                "Clearing the working-space effects did not restore the picture.");
    }

    // 4c. Stills take the GPU path as packed RGBA (8 bit and float).
    {
        QImage still(32, 32, QImage::Format_RGBA8888);
        still.fill(QColor(200, 100, 50));
        const QColor shown8 = first.show(VideoFrameDescriptor::fromImage(still));
        QImage stillFloat = still.convertToFormat(QImage::Format_RGBA32FPx4);
        const QColor shown32 = first.show(VideoFrameDescriptor::fromImage(stillFloat));
        printColor("Still RGBA8     :", shown8);
        printColor("Still RGBA32F   :", shown32);
        require(VideoFrameDescriptor::fromImage(stillFloat)->sampleBits == 32,
                "A float still lost its precision.");
        require(close(shown8, QColor(200, 100, 50), 2) && close(shown32, shown8, 1),
                "A packed RGBA still was not shown as is.");
    }

#ifdef FX_WITH_OCIO
    // 4. Pipeline LUTs (both stages, shaped) match the CPU OpenColorIO transform.
    ColorTransformRequest toneMapped = ColorManagement::instance().resolved({});
    for (const QString& view : ColorManagement::instance().views(toneMapped.display)) {
        if (view != toneMapped.view) {
            toneMapped.view = view;
            break;
        }
    }
    toneMapped.floatPrecision = true;
    const ColorPipelineLuts lut = ColorManagement::instance().bakePipeline(toneMapped);
    require(lut.toOutput != nullptr, "The tone-mapping view did not bake a LUT.");
    const QImage cpuFrame = CpuVideoFrameRenderer::renderVideoFrame(*frame);
    const QColor expected =
        ColorManagement::instance().apply(cpuFrame, toneMapped).pixelColor(32, 32);

    auto previous = uploader->colorPipeline();
    VulkanVideoSettings::setColorPipeline(lut);
    waitForLut(*uploader, previous);
    const QColor gpuLut = first.show(frame);
    std::printf("LUT %s:\n", qPrintable(toneMapped.view));
    printColor("  CPU OCIO:", expected);
    printColor("  GPU     :", gpuLut);
    require(!close(gpuLut, gpuPlain, 4), "The display LUT did not change the GPU output.");
    require(close(gpuLut, expected, 4),
            "The GPU display LUT differs from the CPU OpenColorIO transform.");

    // 6. Super-white (Y 1019 > 940) survives the float pipeline: with a
    // tone-mapping view it must look brighter than nominal white.
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba16F);
    auto grey = [](int luma) {
        return [luma](int, int) { return PlanarSample{luma, 512, 512, 1023}; };
    };
    const QColor white = first.show(planarFrame(10, 1, false, grey(940)));
    const QColor superWhite = first.show(planarFrame(10, 1, false, grey(1019)));
    printColor("  white      :", white);
    printColor("  super-white:", superWhite);
    require(superWhite.red() >= white.red() + 2,
            "Super-white values were clipped before the display transform.");
    VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba8);

    previous = uploader->colorPipeline();
    VulkanVideoSettings::setColorPipeline({});
    waitForLut(*uploader, previous);
    first.show(frame);
    require(close(first.window.grab().pixelColor(32, 32), gpuPlain, 1),
            "Resetting the LUT did not restore the plain output.");
#endif

    // 5. 12-bit 4:4:4 with alpha: chroma changes at an odd column (a 4:2:2
    // reduction would merge columns 32 and 33), alpha is 25 %.
    const auto fullChroma = planarFrame(12, 0, true, [](int x, int) {
        return x < 33 ? PlanarSample{1600, 1200, 3000, 1024}   // reddish
                      : PlanarSample{1600, 3000, 1200, 1024};  // bluish
    });
    const QImage cpu444 = CpuVideoFrameRenderer::renderVideoFrame(*fullChroma);
    require(cpu444.pixelColor(32, 10) != cpu444.pixelColor(33, 10),
            "CPU 4:4:4 rendering merged neighbouring chroma samples.");
    require(std::abs(cpu444.pixelColor(10, 10).alpha() - 64) <= 1,
            "CPU rendering lost the 12-bit alpha plane.");
    first.show(fullChroma);
    const QColor gpuLeft = first.at(10, 10);
    const QColor gpuRight = first.at(54, 10);
    printColor("4:4:4 CPU left :", cpu444.pixelColor(10, 10));
    printColor("4:4:4 GPU left :", gpuLeft);
    printColor("4:4:4 GPU right:", gpuRight);
    const auto overBlack = [&cpu444](int x) {
        const QColor c = cpu444.pixelColor(x, 10);
        return QColor(c.red() * c.alpha() / 255, c.green() * c.alpha() / 255, c.blue() * c.alpha() / 255);
    };
    require(close(gpuLeft, overBlack(10), 3) && close(gpuRight, overBlack(54), 3),
            "The GPU 12-bit 4:4:4 conversion, over black, differs from the CPU.");
    if (first.pictureSide() == 64) {
        require(close(first.at(32, 10), overBlack(32), 3) && close(first.at(33, 10), overBlack(33), 3),
                "The GPU reduced 4:4:4 chroma.");
    }
    // White beside green that nobody may see: no green at the edge, nothing right of it.
    {
        QImage half(16, 16, QImage::Format_RGBA8888);
        half.fill(QColor(0, 255, 0, 0));
        for (int y = 0; y < half.height(); ++y) {
            for (int x = 0; x < 8; ++x) {
                half.setPixelColor(x, y, Qt::white);
            }
        }
        first.show(VideoFrameDescriptor::fromImage(half));
        const int y = first.last.height() / 2;
        const int side = first.pictureSide();
        const int middle = first.last.width() / 2;
        int soft = 0;
        for (int x = middle - side / 2 + 2; x < middle + side / 2 - 2; ++x) {
            const QColor c = first.last.pixelColor(x, y);
            soft += c.red() > 8 && c.red() < 247 ? 1 : 0;
            require(std::abs(c.red() - c.green()) <= 1 && std::abs(c.red() - c.blue()) <= 1, "Transparent pixels colour the edge.");
        }
        require(first.last.pixelColor(middle + side / 4, y).red() <= 1 && first.last.pixelColor(middle - side / 4, y).red() >= 254 && soft <= side / 8,
                "What is transparent is not black.");
        first.show(fullChroma);
    }
    first.window.setChannelView({ViewerChannel::Alpha, false});
    first.regrab();
    const QColor alphaView = first.at(10, 10);
    first.window.setChannelView({ViewerChannel::Red, false});
    first.regrab();
    const QColor redView = first.at(10, 10);
    first.window.setChannelView({ViewerChannel::Blue, false});
    first.regrab();
    const QColor blueView = first.at(54, 10);
    first.window.setChannelView({ViewerChannel::Rgb, true});
    first.regrab();
    const QColor checkerLeft = first.at(10, 10);
    first.window.setChannelView({});
    printColor("alpha view:", alphaView);
    printColor("red view  :", redView);
    printColor("checker   :", checkerLeft);
    require(close(alphaView, QColor(64, 64, 64), 2), "The alpha view is wrong.");
    const QColor left = cpu444.pixelColor(10, 10);
    const QColor right = cpu444.pixelColor(54, 10);
    require(close(redView, QColor(left.red(), left.red(), left.red()), 3) &&
                close(blueView, QColor(right.blue(), right.blue(), right.blue()), 3),
            "The single-channel views are wrong.");
    // Alpha 25 % over a 0.42 / 0.62 grey checker cell.
    const QColor source = cpu444.pixelColor(10, 10);
    const QImage cpuChecker =
        renderChannelView(cpu444, {ViewerChannel::Rgb, true});
    bool matchesCell = false;
    for (int checker : {107, 158}) {
        const QColor expected((source.red() * 64 + checker * 191) / 255,
                              (source.green() * 64 + checker * 191) / 255,
                              (source.blue() * 64 + checker * 191) / 255);
        matchesCell = matchesCell || close(checkerLeft, expected, 3);
    }
    require(matchesCell, "The checkerboard does not show the alpha over grey cells.");
    require(cpuChecker.pixelColor(0, 0) != cpuChecker.pixelColor(8, 0),
            "The CPU checkerboard has no cells.");
    // 6b. A reduced viewer resolution keeps the size the picture is shown in.
    {
        auto half = std::make_shared<VideoFrameDescriptor>(*frame);
        half->previewScale = 2;
        const QColor shown = first.show(half);
        const auto gpu = first.window.currentFrame();
        require(gpu->size() == QSize(32, 32) && gpu->shownSize() == QSize(64, 64) && close(shown, gpuPlain, 1),
                "Half resolution changed the size or the colour of the picture.");
    }

    // What the viewer resolution saves: a UHD picture with blur and glow,
    // from the request to the finished GPU picture, one at a time.
    {
        QImage uhd(3840, 2160, QImage::Format_RGBA8888);
        uhd.fill(QColor(120, 90, 60));
        const std::shared_ptr<const VideoFrameDescriptor> still = VideoFrameDescriptor::fromImage(uhd);
        const int requester = uploader->registerRequester([](const QString&) {});
        const auto medianMs = [&](int scale) {
            std::vector<double> times;
            for (int run = 0; run < 15; ++run) {
                auto picture = std::make_shared<VideoFrameDescriptor>(*still);
                picture->previewScale = scale;
                std::atomic<bool> done{false};
                QElapsedTimer timer;
                timer.start();
                uploader->request(requester, picture, [&done](std::shared_ptr<const GpuVideoFrame>) { done = true; });
                while (!done && timer.elapsed() < 5000) {
                    std::this_thread::yield();
                }
                require(done, "A UHD picture was not converted.");
                times.push_back(static_cast<double>(timer.nsecsElapsed()) / 1.0e6);
            }
            std::sort(times.begin(), times.end());
            return times[times.size() / 2];
        };
        double plain[3];
        double effects[3];
        constexpr int Scales[3] = {1, 2, 4};
        for (int index = 0; index < 3; ++index) {
            plain[index] = medianMs(Scales[index]);
        }
        EffectStack stack;
        stack.append(QStringLiteral("blur.gaussian"));
        stack.append(QStringLiteral("stylize.glow"));
        VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba16F);
        VulkanVideoSettings::setWorkingEffects(stack.chain({}));
        for (int index = 0; index < 3; ++index) {
            effects[index] = medianMs(Scales[index]);
            std::printf("UHD viewer at 1/%d: %.2f ms plain, %.2f ms with blur and glow\n", Scales[index], plain[index], effects[index]);
        }
        VulkanVideoSettings::setWorkingEffects({});
        VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision::Rgba8);
        uploader->unregisterRequester(requester);
        require(effects[2] < effects[0], "A quarter of the resolution does not make effects cheaper.");
    }

    // Two pictures side by side in one pass (trim viewer); an empty half
    // stays background, a single frame ends the split.
    {
        const auto left = planarFrame(10, 1, false, grey(300));
        const auto right = planarFrame(10, 1, false, grey(800));
        first.show(left);
        const auto leftGpu = first.window.currentFrame();
        const QColor leftAlone = first.regrab();
        first.show(right);
        const auto rightGpu = first.window.currentFrame();
        const QColor rightAlone = first.regrab();
        first.window.showSplitFrame(0, leftGpu);
        first.window.showSplitFrame(1, rightGpu);
        first.regrab();
        const int width = first.last.width();
        const int middle = first.last.height() / 2;
        require(close(first.last.pixelColor(width / 4, middle), leftAlone, 1) &&
                    close(first.last.pixelColor(width * 3 / 4, middle), rightAlone, 1) && !close(leftAlone, rightAlone, 20),
                "The split view does not show both pictures.");
        first.window.showSplitFrame(0, nullptr);
        first.regrab();
        require(!close(first.last.pixelColor(width / 4, middle), leftAlone, 5) &&
                    close(first.last.pixelColor(width * 3 / 4, middle), rightAlone, 1),
                "An empty half still shows a picture.");
        first.window.showFrame(leftGpu);
        require(close(first.regrab(), leftAlone, 1), "A single frame does not end the split.");
    }

    // 7. The host pool gives idle memory back beyond its limit.
    {
        VulkanHostFramePool pool(uploader->context());
        std::vector<std::shared_ptr<FrameBufferBlock>> blocks;
        for (int index = 0; index < 20; ++index) {
            blocks.push_back(pool.allocate(32 * 1024 * 1024));
            require(blocks.back() != nullptr, "The pool refused a block inside its budget.");
        }
        blocks.clear();
        require(pool.idleBytes() == VulkanHostFramePool::MaximumIdleBytes &&
                    pool.allocatedBytes() == pool.idleBytes(),
                "The host pool keeps idle memory beyond its limit.");
        const auto again = pool.allocate(32 * 1024 * 1024);
        require(again && pool.allocatedBytes() == VulkanHostFramePool::MaximumIdleBytes, "Blocks are not reused.");
    }
    const VulkanFrameUploader::Statistics totals = uploader->statistics();
    std::printf("uploads: %llu conversions, %llu zero-copy, %llu copied\n",
                static_cast<unsigned long long>(totals.conversions),
                static_cast<unsigned long long>(totals.zeroCopyUploads),
                static_cast<unsigned long long>(totals.copiedUploads));
    std::printf("vulkan_viewer_tests passed\n");
    return 0;
}
