#include "App/Theme/AppTheme.h"
#include "Support/StartingTracks.h"
#include "App/MainWindow.h"
#include "App/Color/Looks/LookMenu.h"
#include "App/Color/Scopes/ScopesPanel.h"
#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/CurvePlot.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Effects/NodeViewerPanel.h"
#include "backend/Effects/Stack/NodeView.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "App/Effects/KeyframeStrip.h"
#include "App/Viewer/MaskOverlay.h"
#include "App/Effects/TimelineEffectsLibrary.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "App/Project/TimelineComposer.h"
#include "backend/Effects/Composition/FrameComposition.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "App/Timeline/TimelineScale.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Export/VideoExportDialog.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Stream/AudioPeakCache.h"
#include "App/Export/VideoExportOptionsDialog.h"
#include "App/Settings/SettingsDialog.h"
#include "App/Shortcuts/ShortcutManager.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/SceneViewport.h"
#include "App/Viewer/ViewportModeBar.h"
#include "App/Effects/CompositionWindow.h"
#include "App/Effects/TimelineEffectsLibrary.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QSettings>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QAbstractScrollArea>
#include <QWheelEvent>
#include <QScrollBar>
#include <QScrollBar>
#include <QToolTip>
#include <QShortcut>
#include <QStandardPaths>
#include <QSlider>
#include <QStatusBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QTest>
#include <QTimer>
#include <QSplitter>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QWidget>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace {

// findChild() needs Q_OBJECT; the app widgets use handlers instead.
template <typename T>
T* descendant(QWidget& root) {
    for (QObject* child : root.findChildren<QObject*>()) {
        if (auto* match = dynamic_cast<T*>(child)) {
            return match;
        }
    }
    return nullptr;
}

// A widget of the render output, never one inside the Node Viewer (it has
// an ImageViewer and a SceneViewport of its own).
template <typename T>
T* outsideNodeViewer(QWidget& root) {
    for (QWidget* child : root.findChildren<QWidget*>()) {
        bool inside = false;
        for (QWidget* up = child; up && !inside; up = up->parentWidget()) {
            inside = up->objectName() == QLatin1String("nodeViewer");
        }
        if (auto* match = dynamic_cast<T*>(child); match && !inside) {
            return match;
        }
    }
    return nullptr;
}

ImageViewer* mainViewer(QWidget& root) {
    return outsideNodeViewer<ImageViewer>(root);
}

constexpr int TimelineOriginX = 142;
constexpr int PixelsPerFrame = 3;
constexpr int TrackTop = 36;
constexpr int TrackHeight = 48;
constexpr int FirstAudioRow = 7; // A1: the audio tracks run A4 A3 A2 A1

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

QLabel* frameLabel(QWidget* timeline) {
    return timeline->findChild<QLabel*>(QStringLiteral("timelineFrameLabel"));
}

int currentFrame(QLabel* label) {
    const QRegularExpression expression(QStringLiteral("Frame (\\d+)(?: / \\d+)?$"));
    const auto match = expression.match(label->text());
    require(match.hasMatch(), "Timeline frame counter is missing.");
    return match.captured(1).toInt();
}

void dropMedia(QWidget* canvas, const QString& path, int frame, int trackIndex) {
    QMimeData mimeData;
    mimeData.setUrls({QUrl::fromLocalFile(path)});
    const QPoint position(TimelineOriginX + frame * PixelsPerFrame,
                          TrackTop + trackIndex * TrackHeight + TrackHeight / 2);

    QDragEnterEvent enterEvent(QPointF(position), Qt::CopyAction, &mimeData,
                               Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &enterEvent);
    require(enterEvent.isAccepted(), "Timeline rejected a local media drag.");

    QDropEvent dropEvent(QPointF(position), Qt::CopyAction, &mimeData,
                         Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &dropEvent);
    require(dropEvent.isAccepted(), "Timeline rejected media on a channel.");
}

void moveMouse(QWidget* widget, const QPoint& position) {
    QMouseEvent event(QEvent::MouseMove, QPointF(position),
                      QPointF(widget->mapToGlobal(position)),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

void testYuv422p10CpuRendering() {
    AVFrame* frame = av_frame_alloc();
    require(frame != nullptr, "Could not allocate a 10-bit test frame.");
    frame->format = AV_PIX_FMT_YUV422P10LE;
    frame->width = 2;
    frame->height = 1;
    require(av_frame_get_buffer(frame, 32) == 0,
            "Could not allocate 10-bit test frame planes.");

    for (int x = 0; x < frame->width; ++x) {
        reinterpret_cast<std::uint16_t*>(frame->data[0])[x] = 512;
    }
    reinterpret_cast<std::uint16_t*>(frame->data[1])[0] = 512;
    reinterpret_cast<std::uint16_t*>(frame->data[2])[0] = 512;

    VideoFrameDescriptor descriptor;
    descriptor.size = QSize(frame->width, frame->height);
    descriptor.pixelLayout = VideoFrameDescriptor::PixelLayout::Yuv16;
    descriptor.sampleBits = 10;
    descriptor.chromaStep = 2;
    descriptor.chromaShiftY = 0;
    descriptor.fullRange = true;
    descriptor.externalPlanes = {frame->data[0], frame->data[1], frame->data[2]};
    descriptor.yStride = frame->linesize[0];
    descriptor.uStride = frame->linesize[1];
    descriptor.vStride = frame->linesize[2];
    descriptor.avFrame = std::shared_ptr<const AVFrame>(
        frame, [](const AVFrame* ownedFrame) {
            AVFrame* mutableFrame = const_cast<AVFrame*>(ownedFrame);
            av_frame_free(&mutableFrame);
        });

    const QImage rendered = CpuVideoFrameRenderer::renderVideoFrame(descriptor);
    require(!rendered.isNull() && rendered.size() == descriptor.size,
            "The 10-bit CPU fallback did not render the expected frame.");
    const QColor pixel = rendered.pixelColor(0, 0);
    require(std::abs(pixel.red() - 128) <= 1 &&
                std::abs(pixel.green() - 128) <= 1 &&
                std::abs(pixel.blue() - 128) <= 1,
            "The 10-bit YUV422 CPU fallback produced an incorrect neutral pixel.");
}

// Heap memory standing in for the Vulkan host frame pool.
struct CountingAllocator final : FrameBufferAllocator {
    struct Block final : FrameBufferBlock {
        std::vector<std::uint8_t> storage;
    };
    int blocks = 0;
    std::shared_ptr<FrameBufferBlock> allocate(std::size_t size) override {
        auto block = std::make_shared<Block>();
        block->storage.resize(size + 64);
        auto address = reinterpret_cast<std::uintptr_t>(block->storage.data());
        block->data = block->storage.data() + ((64 - address % 64) % 64);
        block->size = size;
        ++blocks;
        return block;
    }
};

VideoFrameDescriptor decodeVideoFrameAt(
    const QString& path, std::shared_ptr<FrameBufferAllocator> allocator = nullptr,
    qint64 positionUs = 0) {
    FFmpegVideoDecoder decoder;
    decoder.setFrameAllocator(std::move(allocator));
    decoder.startProcessing();
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    VideoFrameDescriptor decodedFrame;
    QString decodeError;
    QObject::connect(&decoder, &FFmpegVideoDecoder::frameDecoded, &loop,
                     [&loop, &decodedFrame](const QString&, quint64 generation,
                                            const VideoFrameDescriptor& frame) {
                         if (generation == 1) {
                             decodedFrame = frame;
                             loop.quit();
                         }
                     });
    QObject::connect(&decoder, &FFmpegVideoDecoder::decodeFailed, &loop,
                     [&loop, &decodeError](const QString&, quint64, const QString& message) {
                         decodeError = message;
                         loop.quit();
                     });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(10000);
    decoder.enqueueFrame(path, positionUs, 1);
    loop.exec();
    if (!decodeError.isEmpty()) {
        std::fprintf(stderr, "decode: %s\n", qPrintable(decodeError));
    }
    require(decodeError.isEmpty() && decodedFrame.hasGpuData(),
            "The video decoder returned no frame.");
    return decodedFrame;
}

void testProResEncodeDecode(const QString& outputPath) {
    FFmpegVideoEncoder encoder;
    QString error;
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.resolution = QSize(64, 64);
    format.bitDepth = 16; // Must be ignored: ProRes 422 HQ fixes 10-bit 4:2:2.
    require(encoder.open(outputPath, format, FrameRate(24, 1), true, &error),
            "Could not open the ProRes 422 HQ test encoder.");
    require(encoder.pixelFormatName() == QStringLiteral("yuv422p10le"),
            "ProRes 422 HQ did not keep its codec-fixed 10-bit 4:2:2 format.");

    QImage source(QSize(64, 64), QImage::Format_RGBA8888);
    source.fill(Qt::red);
    require(encoder.encodeVideoFrame(source, 0, &error) &&
                encoder.encodeVideoFrame(source, 1, &error),
            "Could not encode ProRes test frames.");
    const std::vector<float> audioSamples(8000, 0.0F);
    require(encoder.encodeAudioSamples(audioSamples.data(), 4000, &error),
            "Could not encode PCM audio for the ProRes test file.");
    require(encoder.finish(&error), "Could not finalize the ProRes test file.");

    VideoMetadata metadata;
    require(VideoProbe::read(outputPath, &metadata) &&
                metadata.hasAudio() && metadata.durationMs > 0,
            "The probe did not read the encoded MOV metadata.");

    const VideoFrameDescriptor decodedFrame = decodeVideoFrameAt(outputPath);
    require(decodedFrame.hasGpuData() && !decodedFrame.planeBlock &&
                decodedFrame.pixelLayout ==
                    VideoFrameDescriptor::PixelLayout::Yuv16,
            "The FFmpeg decoder did not return a retained 10-bit frame.");

    const QImage rendered = CpuVideoFrameRenderer::renderVideoFrame(decodedFrame);
    require(!rendered.isNull() && rendered.pixelColor(32, 32).red() > 150,
            "The decoded ProRes frame did not render as expected.");

    // get_buffer2: with an allocator the decoder writes the planes straight
    // into its blocks (the app passes GPU-readable memory). Same pixels.
    auto allocator = std::make_shared<CountingAllocator>();
    const VideoFrameDescriptor inPlace = decodeVideoFrameAt(outputPath, allocator);
    require(inPlace.planeBlock && allocator->blocks > 0 &&
                inPlace.externalPlanes[0] >= inPlace.planeBlock->data &&
                inPlace.externalPlanes[2] <
                    inPlace.planeBlock->data + inPlace.planeBlock->size,
            "The decoder did not decode into the frame allocator.");
    require(CpuVideoFrameRenderer::renderVideoFrame(inPlace) == rendered,
            "Decoding into allocator memory changed the frame.");
}

// Source timebase: a 29.97 fps file keeps its exact rate and length through
// probe, timeline mapping and the microsecond decoder request.
void testSourceTimebase(const QString& outputPath) {
    const FrameRate ntsc(30000, 1001);
    FFmpegVideoEncoder encoder;
    QString error;
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.resolution = QSize(32, 32);
    require(encoder.open(outputPath, format, ntsc, false, &error),
            "Could not open the 29.97 fps encoder.");
    for (int frame = 0; frame < 10; ++frame) {
        QImage source(QSize(32, 32), QImage::Format_RGBA8888);
        source.fill(QColor(frame * 25, 0, 0));
        require(encoder.encodeVideoFrame(source, frame, &error),
                "Could not encode a 29.97 fps frame.");
    }
    require(encoder.finish(&error), "Could not finish the 29.97 fps file.");

    VideoMetadata metadata;
    require(VideoProbe::read(outputPath, &metadata), "Probe could not read the 29.97 fps file.");
    require(metadata.frameRate == ntsc, "Probe lost the exact 30000/1001 rate.");
    require(metadata.frameCount == 10, "Probe returned the wrong frame count.");

    // Exact source frame start time -> the decoder delivers that frame.
    for (int frame : {1, 5, 9}) {
        const qint64 us = ntsc.timeOfFrame(frame).toMicroseconds();
        const VideoFrameDescriptor decoded = decodeVideoFrameAt(outputPath, nullptr, us);
        require(std::llabs(decoded.ptsUs - us) <= 1, "Decoder pts is not the requested frame.");
        const int red = CpuVideoFrameRenderer::renderVideoFrame(decoded).pixelColor(16, 16).red();
        require(std::abs(red - frame * 25) <= 6, "Decoder returned another frame's pixels.");
    }

    // 29.97 source on a 24 fps timeline: timeline frame 4 = 1/6 s = source
    // frame 4.995: hold shows 4, nearest 5, blend mixes 4 and 5.
    TimelineWidget timeline;
    timeline.registerVideoMedia(outputPath, metadata.frameRate, metadata.frameCount);
    QJsonObject clip;
    clip.insert(QStringLiteral("source"), outputPath);
    clip.insert(QStringLiteral("trackId"), 1);
    clip.insert(QStringLiteral("startFrame"), 0);
    clip.insert(QStringLiteral("durationFrames"), 8);
    clip.insert(QStringLiteral("sourceStartFrame"), 0);
    clip.insert(QStringLiteral("sourceRate"), QStringLiteral("30000/1001"));
    clip.insert(QStringLiteral("sourceFrameCount"), 10);
    require(timeline.loadClips(QJsonArray{clip}, nullptr, FrameRate(24, 1)),
            "Could not load a clip with its own source rate.");
    require(TimelineJson::clips(timeline.timeline()).at(0).toObject().value(QStringLiteral("sourceRate")).toString() ==
                QStringLiteral("30000/1001"),
            "The clip's source rate was not saved.");
    const TimelineClip loaded = timeline.clips().front();
    require(timeline.sourceFrameRequest(loaded, 4).mapping.frame == 4, "hold mapping");
    timeline.setFrameRateConversion(FrameRateConversion::Nearest);
    require(timeline.sourceFrameRequest(loaded, 4).mapping.frame == 5, "nearest mapping");
    timeline.setFrameRateConversion(FrameRateConversion::Blend);
    const SourceFrameMapping blend = timeline.sourceFrameRequest(loaded, 4).mapping;
    require(blend.frame == 4 && blend.nextFrame == 5 && blend.blend > 0.99, "blend mapping");

    // Changing the timeline rate rescales the clip but keeps its source time.
    timeline.setFrameRate(FrameRate(48, 1));
    const TimelineClip rescaled = timeline.clips().front();
    require(rescaled.durationFrames == 16 && rescaled.sourceRate == ntsc,
            "Timeline rate change did not rescale the clip.");
    timeline.setFrameRateConversion(FrameRateConversion::Hold);
    require(timeline.sourceFrameRequest(rescaled, 8).mapping.frame == 4,
            "Rescaled clip maps to another source frame.");
    // Media length on the new grid: 10 frames at 29.97 = 0.3337 s = 17 frames.
    timeline.registerVideoMedia(outputPath, metadata.frameRate, metadata.frameCount);
    require(timeline.clips().front().durationFrames == 16, "Re-register changed the clip.");

    // Frame blending (export): weighted mix, deep inputs stay above 1.0.
    QImage black(4, 4, QImage::Format_RGBA8888);
    black.fill(Qt::black);
    QImage white(4, 4, QImage::Format_RGBA8888);
    white.fill(Qt::white);
    const QImage quarter = CpuVideoFrameRenderer::blendFrames(black, white, 0.25);
    require(std::abs(quarter.pixelColor(1, 1).red() - 64) <= 1, "8-bit blend weight");
    QImage bright(4, 4, QImage::Format_RGBA32FPx4);
    bright.fill(QColor::fromRgbF(4.0F, 0.0F, 0.0F));
    const QImage hdrBlend = CpuVideoFrameRenderer::blendFrames(bright, bright, 0.5);
    require(hdrBlend.pixelColor(1, 1).redF() > 3.9F, "Float blend clipped values above 1.0.");
}

// ProRes 4444 with alpha: export -> decode keeps the alpha plane, the CPU
// renderer reads it, and the export composition keeps it (transparent bars).
void testProRes4444Alpha(const QString& outputPath) {
    FFmpegVideoEncoder encoder;
    QString error;
    ExportFormat format;
    format.codec = ExportCodec::ProRes4444;
    format.resolution = QSize(64, 64);
    format.alpha = true;
    require(encoder.open(outputPath, format, FrameRate(24, 1), false, &error) &&
                encoder.pixelFormatName() == QStringLiteral("yuva444p10le"),
            "ProRes 4444 with alpha must encode yuva444p10le.");
    QImage source(QSize(64, 64), QImage::Format_RGBA8888);
    source.fill(Qt::transparent);
    for (int y = 0; y < 64; ++y) {
        for (int x = 32; x < 64; ++x) {
            source.setPixelColor(x, y, QColor(220, 40, 30));
        }
    }
    require(encoder.encodeVideoFrame(source, 0, &error) && encoder.finish(&error),
            "Could not write the ProRes 4444 alpha test file.");

    const VideoFrameDescriptor decoded = decodeVideoFrameAt(outputPath);
    require(decoded.alphaPlane != nullptr && decoded.aStride > 0,
            "The ProRes decoder dropped the alpha plane.");
    const QImage rendered = CpuVideoFrameRenderer::renderVideoFrame(decoded);
    require(rendered.pixelColor(8, 32).alpha() <= 2 &&
                rendered.pixelColor(56, 32).alpha() >= 253 &&
                rendered.pixelColor(56, 32).red() > 190,
            "The decoded ProRes 4444 alpha does not match the source.");

    // Fitting 64x64 into 128x64 leaves 32-pixel bars left and right.
    const QImage withAlpha =
        CpuVideoFrameRenderer::renderExportFrame(rendered, QSize(128, 64), false, true);
    require(withAlpha.hasAlphaChannel() && withAlpha.pixelColor(8, 32).alpha() == 0 &&
                withAlpha.pixelColor(40, 32).alpha() <= 2 &&
                withAlpha.pixelColor(88, 32).alpha() >= 253,
            "The alpha export composition must keep bars and source transparent.");
    const QImage opaque =
        CpuVideoFrameRenderer::renderExportFrame(rendered, QSize(128, 64), false, false);
    require(!opaque.hasAlphaChannel() && opaque.pixelColor(8, 32) == QColor(Qt::black),
            "The opaque export composition must keep black bars.");
    const QImage deepAlpha =
        CpuVideoFrameRenderer::renderExportFrame(rendered, QSize(128, 64), true, true);
    require(deepAlpha.format() == QImage::Format_RGBA32FPx4_Premultiplied &&
                deepAlpha.pixelColor(8, 32).alpha() == 0,
            "The deep alpha export composition must be transparent float.");
}

} // namespace

// Decodes the first frame of an exported file and returns its centre pixel
// as RGB in 0..1 (BT.709 narrow range, as the export encoder writes it).
QColor decodedCentre(const QString& path, QString* pixelFormat) {
    AVFormatContext* format = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    require(avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) == 0 &&
                avformat_find_stream_info(format, nullptr) >= 0,
            "Could not open the exported file.");
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    require(index >= 0, "The exported file has no video stream.");
    const AVCodecParameters* parameters = format->streams[index]->codecpar;
    *pixelFormat = QString::fromLatin1(
        av_get_pix_fmt_name(static_cast<AVPixelFormat>(parameters->format)));
    const AVCodec* decoder = avcodec_find_decoder(parameters->codec_id);
    require(decoder != nullptr, "No decoder for the exported stream.");
    AVCodecContext* context = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(context, parameters);
    require(avcodec_open2(context, decoder, nullptr) >= 0, "Could not open the decoder.");
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool decoded = false;
    while (!decoded && av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index && avcodec_send_packet(context, packet) >= 0) {
            decoded = avcodec_receive_frame(context, frame) >= 0;
        }
        av_packet_unref(packet);
    }
    if (!decoded) {
        avcodec_send_packet(context, nullptr);
        decoded = avcodec_receive_frame(context, frame) >= 0;
    }
    require(decoded, "Could not decode the exported frame.");
    QImage rgb(frame->width, frame->height, QImage::Format_RGBX64);
    SwsContext* scaler = sws_getContext(frame->width, frame->height,
                                        static_cast<AVPixelFormat>(frame->format), frame->width,
                                        frame->height, AV_PIX_FMT_RGBA64LE, SWS_POINT, nullptr,
                                        nullptr, nullptr);
    // The export writes BT.709 narrow range (tagged in the stream).
    const int* bt709 = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(scaler, bt709, 0, bt709, 1, 0, 1 << 16, 1 << 16);
    uint8_t* planes[4] = {rgb.bits(), nullptr, nullptr, nullptr};
    int strides[4] = {static_cast<int>(rgb.bytesPerLine()), 0, 0, 0};
    sws_scale(scaler, frame->data, frame->linesize, 0, frame->height, planes, strides);
    sws_freeContext(scaler);
    const QColor centre = rgb.pixelColor(rgb.width() / 2, rgb.height() / 2);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    avformat_close_input(&format);
    return centre;
}

// The whole export path: timeline clip -> export dialog -> GPU renderer with
// OpenColorIO's shader (ACES view) -> 10-bit HEVC (FFV1 without a HEVC
// encoder) -> decoded and compared with OpenColorIO on the CPU.
void testColorManagedExport(const QTemporaryDir& directory) {
    // Qt Multimedia is linked here too: the process must still load vcpkg's
    // FFmpeg (with NVENC/AMF/SVT-AV1), not Qt's DLLs of the same name.
    require(avcodec_find_encoder_by_name("libsvtav1") != nullptr,
            "The loaded FFmpeg is not the vcpkg build (no SVT-AV1): check the DLL deployment.");
    const ColorManagement& color = ColorManagement::instance();
    if (!color.isOcioAvailable()) {
        std::printf("colour-managed export skipped: no OpenColorIO\n");
        return;
    }
    QImage still(320, 180, QImage::Format_RGBA8888);
    still.fill(QColor(200, 120, 60));
    const QString stillPath = QStringLiteral("export-still.png");

    VideoExportRequest request;
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = stillPath.toStdString();
    clip.durationFrames = 4;
    request.timeline = TimelineModel::of({clip});
    request.stillMedia.insert(stillPath, still);
    request.mediaTypes.insert(stillPath, QStringLiteral("image"));
    request.totalFrames = 4;
    request.frameRate = FrameRate(24, 1);
    request.format.codec = ExportCodec::HEVC;
    request.format.bitDepth = 10;
    request.format.container = QStringLiteral("mp4");
    request.format.resolution = QSize(640, 360);
    std::printf("colour-managed export encoder: %s\n",
                qPrintable(FFmpegVideoEncoder::selectEncoder(request.format).encoderName));
    if (!FFmpegVideoEncoder::selectEncoder(request.format).available()) {
        request.format.codec = ExportCodec::FFV1;
        request.format.container = QStringLiteral("mkv");
    }
    request.format = request.format.normalized();
    request.color.inputColorSpace = QStringLiteral("sRGB - Texture");
    request.color.workingColorSpace = QStringLiteral("ACEScg");
    request.color.display = color.defaultDisplay();
    request.color.view = QStringLiteral("ACES 2.0 - SDR 100 nits (Rec.709)");
    request.color.floatPrecision = true;
    const ColorTransformRequest colorRequest = request.color;
    const QString path = directory.filePath(
        QStringLiteral("color-export.") + request.format.container);

    VideoExportDialog dialog(std::move(request), path);
    dialog.show();
    QLabel* status = nullptr;
    const bool done = QTest::qWaitFor(
        [&] {
            for (QLabel* label : dialog.findChildren<QLabel*>()) {
                if (label->text().startsWith(QStringLiteral("Export complete")) ||
                    label->text().contains(QStringLiteral("failed"), Qt::CaseInsensitive)) {
                    status = label;
                    return true;
                }
            }
            return false;
        },
        60000);
    require(done && dialog.succeeded(), "The colour-managed export did not complete.");
    std::printf("colour-managed export: %s\n", qPrintable(status->text()));
    std::fflush(stdout);
    // With a Vulkan device (not on the offscreen platform) the frames run on
    // the GPU through OCIO's shader; otherwise on the CPU with exact OCIO.
    // Both must give OCIO's colours.
    QString vulkanError;
    if (VulkanContext::shared(&vulkanError)) {
        require(status->text().contains(QStringLiteral("GPU")) &&
                    status->text().contains(QStringLiteral("OpenColorIO shader")),
                "The export did not run on the GPU with the OpenColorIO shader.");
    } else {
        require(status->text().contains(QStringLiteral("0 GPU")),
                "Without Vulkan the export must run on the CPU.");
    }
    dialog.close();

    QString pixelFormat;
    const QColor decoded = decodedCentre(path, &pixelFormat);
    const QColor expected =
        color.toOutput(color.toWorking(still, colorRequest), colorRequest, true)
            .pixelColor(160, 90);
    std::printf("  %s: decoded %.4f %.4f %.4f, OCIO %.4f %.4f %.4f\n", qPrintable(pixelFormat),
                decoded.redF(), decoded.greenF(), decoded.blueF(), expected.redF(),
                expected.greenF(), expected.blueF());
    std::fflush(stdout);
    require(pixelFormat.contains(QStringLiteral("10")) || pixelFormat == QStringLiteral("p010le"),
            "The colour-managed export is not 10 bit.");
    require(std::abs(decoded.redF() - expected.redF()) < 0.01 &&
                std::abs(decoded.greenF() - expected.greenF()) < 0.01 &&
                std::abs(decoded.blueF() - expected.blueF()) < 0.01,
            "The exported colour differs from OpenColorIO.");
}

// Edit page: fades by dragging the white dots, room after the last clip,
// drops onto clips, then the view follows the playhead while playing and
// returns to the start at the end.
// playhead while playing and returns to the start at the end.
void testFollowAndTransitions(const QString& imagePath) {
    TimelineWidget timeline;
    timeline.resize(700, 330);
    timeline.show();
    QImage still(16, 16, QImage::Format_RGB32);
    still.fill(Qt::green);
    timeline.registerImageMedia(imagePath, still);
    QJsonArray clips;
    for (int index = 0; index < 2; ++index) {
        QJsonObject clip;
        clip.insert(QStringLiteral("source"), imagePath);
        clip.insert(QStringLiteral("trackId"), 1);
        clip.insert(QStringLiteral("startFrame"), index * 60);
        clip.insert(QStringLiteral("durationFrames"), 60);
        clips.append(clip);
    }
    QString error;
    require(timeline.loadClips(clips, &error), "Could not load the transition clips.");
    QTest::qWait(30);
    auto* scrollArea = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    QWidget* canvas = scrollArea->findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    require(canvas->width() >= scrollArea->viewport()->width() &&
                canvas->height() >= scrollArea->viewport()->height(),
            "The timeline canvas does not fill its area.");

    // Select the second clip (3 px per frame: frame 75 at x = 142 + 225).
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(142 + 225, 36 + 20));
    require(timeline.selectedClipId() == timeline.clips()[1].id,
            "Clicking the second clip did not select it.");
    // The transition bar is gone: fades and transitions come from the
    // Effects library (left panel) by drag and drop; fades also by dragging
    // the white dots on the clip.
    require(!timeline.findChild<QWidget*>(QStringLiteral("timelineTransitionBar")) &&
                !timeline.findChild<QComboBox*>(QStringLiteral("timelineTransitionType")) &&
                !timeline.findChild<QPushButton*>(QStringLiteral("timelineTransitionApply")) &&
                !timeline.findChild<QPushButton*>(QStringLiteral("timelineTransitionRemove")),
            "The old transition bar must be removed from the timeline.");
    // A drag from the Effects library: hovered (checked) and dropped.
    const auto dropEffect = [canvas](const char* id, QPoint at) {
        QMimeData data;
        data.setData(QLatin1String(TimelineEffectMimeType), QByteArray(id));
        QDragEnterEvent enter(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &enter);
        QDragMoveEvent move(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &move);
        const bool allowed = enter.isAccepted() && move.isAccepted();
        QDropEvent drop(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &drop);
        QCoreApplication::processEvents();
        return allowed;
    };
    const int effectFrames = timeline.defaultEffectFrames();
    // Push onto the start of clip 2 (x 322..502): the cut 1|2 at frame 60;
    // the viewer previews the cut at once.
    require(dropEffect("push", QPoint(322 + 20, 36 + 20)) &&
                timeline.clips()[1].transition == TransitionKind::Push &&
                timeline.clips()[1].transitionFrames == effectFrames &&
                timeline.playheadFrame() == 60,
            "A transition dropped at a cut must be applied and previewed at the cut.");
    require(TimelineJson::clips(timeline.timeline()).at(1).toObject().value(QStringLiteral("transition")).toString() ==
                QStringLiteral("push"),
            "The transition kind is not saved with the project.");
    // Click on the transition: selected (Inspector). Drag its right border
    // 12 px further out: twice the distance to the cut, live in a tooltip.
    {
        const int frames = timeline.clips()[1].transitionFrames;
        const int cutX = 142 + 60 * 3;
        const int rightX = 142 + (60 - frames / 2) * 3 + frames * 3;
        const QPoint body(cutX, 36 + 30);
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, body);
        require(timeline.selectedEdgeEffect().transition &&
                    timeline.selectedEdgeEffect().clipId == timeline.clips()[1].id &&
                    timeline.clips()[1].startFrame == 60,
                "Clicking a transition must select it (and not move the clip).");
        const QPoint from(rightX, 36 + 30);
        const QPoint to(rightX + 12, 36 + 30);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, from);
        QMouseEvent move(QEvent::MouseMove, QPointF(to), QPointF(canvas->mapToGlobal(to)), Qt::NoButton,
                         Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &move);
        const int expected = static_cast<int>(std::lround(2.0 * (to.x() - cutX) / 3.0));
        const QString tip = QToolTip::text();
        if (!tip.contains(QStringLiteral("%1 frames").arg(expected))) {
            std::fprintf(stderr, "tooltip: '%s', expected %d frames\n", qPrintable(tip), expected);
        }
        require(timeline.clips()[1].transitionFrames == expected &&
                    tip.contains(QStringLiteral("Push: %1 frames").arg(expected)),
                "Dragging the transition border must change its length with a live tooltip.");
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, to);
        require(timeline.clips()[1].transitionFrames == expected && timeline.clips()[1].startFrame == 60,
                "The dragged transition length was not kept.");
    }
    // Conflict: a fade out at the same cut (end of clip 1) is blocked.
    require(!dropEffect("fadeOut", QPoint(142 + 50 * 3, 36 + 20)) &&
                timeline.clips()[0].fadeOutFrames == 0,
            "A fade out at an edge with a transition must be blocked.");
    require(!timeline.evaluateTimelineEffect({TimelineEffect::Kind::FadeIn},
                                             timeline.clips()[1].id, ClipEdge::Start)
                 .allowed(),
            "A fade in at an edge with a transition must be blocked.");
    // A fade in on clip 1 is fine; then both come off again.
    require(dropEffect("fadeIn", QPoint(142 + 5 * 3, 36 + 20)) &&
                timeline.clips()[0].fadeInFrames == effectFrames,
            "A fade in dropped on a clip must be applied.");
    {
        // The styles of a fade and a transition survive saving and loading.
        TransitionStyle fade(TransitionKind::Wipe, {45.0F, 80.0F, 6.0F, {3.0F, 0.5F, 0.25F}, 0.0F});
        TransitionStyle push(TransitionKind::Push, {90.0F, 0.0F, 0.0F, {1.0F, 1.0F, 1.0F}, 0.5F});
        timeline.setEdgeEffect({timeline.clips()[0].id, ClipEdge::Start, false}, fade, effectFrames);
        timeline.setEdgeEffect({timeline.clips()[1].id, ClipEdge::Start, true}, push, effectFrames);
        const QJsonArray saved = TimelineJson::clips(timeline.timeline());
        QString loadError;
        require(timeline.loadClips(saved, &loadError) && timeline.clips()[0].fadeIn == fade &&
                    timeline.clips()[0].fadeOut == TransitionKind::DipToBlack &&
                    timeline.clips()[1].transition == push && TimelineJson::clips(timeline.timeline()) == saved,
                "Transition shapes are lost in the project file.");
    }
    {
        // A still that was pulled to the left beyond where it began (it has no
        // first frame): its project opens again.
        TimelineWidget other;
        other.registerImageMedia(imagePath, still);
        require(other.loadClips({QJsonObject{{QStringLiteral("id"), 1}, {QStringLiteral("trackId"), 1}, {QStringLiteral("source"), imagePath},
                                             {QStringLiteral("startFrame"), 40}, {QStringLiteral("durationFrames"), 110},
                                             {QStringLiteral("sourceStartFrame"), -60}}}),
                "A project with a longer still does not open again.");
        const QJsonArray saved = TimelineJson::clips(other.timeline());
        require(saved.at(0).toObject().value(QStringLiteral("sourceStartFrame")).toInt() == -60 && other.loadClips(saved) &&
                    TimelineJson::clips(other.timeline()) == saved,
                "The longer still is another one after loading.");
    }
    require(timeline.removeEdgeEffect(timeline.clips()[0].id, ClipEdge::Start) &&
                timeline.removeEdgeEffect(timeline.clips()[1].id, ClipEdge::Start) &&
                timeline.clips()[0].fadeInFrames == 0 && timeline.clips()[1].transitionFrames == 0,
            "Removing a fade or transition from an edge failed.");
    // Dropped next to the clips (no clip there): not allowed.
    require(!dropEffect("wipe", QPoint(142 + 300 * 3, 36 + 20)),
            "An effect dropped beside the clips must be refused.");
    // Drag with the left button held (QTest moves carry no buttons).
    const auto drag = [canvas](QPoint from, QPoint to) {
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, from);
        for (int step = 1; step <= 4; ++step) {
            const QPoint at = from + (to - from) * step / 4;
            QMouseEvent move(QEvent::MouseMove, QPointF(at), QPointF(canvas->mapToGlobal(at)),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &move);
        }
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, to);
        QCoreApplication::processEvents();
    };
    // Clip 2 covers x 322..502; the fade dots sit 8 px inside, 7 px below
    // the clip's top edge (y = 36 + 5 + 7).
    const int dotY = 36 + 5 + 7;
    drag(QPoint(322 + 8, dotY), QPoint(322 + 8 + 12, dotY)); // 12 px = 4 frames
    require(timeline.clips()[1].fadeInFrames == 4 && timeline.clips()[1].fadeOutFrames == 0,
            "Dragging the left white dot must set the fade in.");
    drag(QPoint(502 - 8, dotY), QPoint(502 - 8 - 30, dotY)); // 30 px = 10 frames
    require(timeline.clips()[1].fadeOutFrames == 10 && timeline.clips()[1].fadeInFrames == 4,
            "Dragging the right white dot must set the fade out.");
    drag(QPoint(502 - 8 - 30, dotY), QPoint(150, dotY)); // far past the fade in
    require(timeline.clips()[1].fadeOutFrames == 56 && timeline.clips()[1].fadeInFrames == 4 &&
                timeline.clips()[1].startFrame == 60 && timeline.clips()[1].durationFrames == 60,
            "Both fades must share the clip length, and a fade drag must not move or trim.");
    // The fades reach the composition (last frame of clip 2).
    const TimelineFrameLayers layers = timeline.timeline().layersAt(119);
    require(!TimelineComposer::compose(layers, 119, 120, EffectStack(), QSize(16, 16)).primary.isEmpty(),
            "The fade is not part of the clip's composition.");
    const QJsonArray saved = TimelineJson::clips(timeline.timeline());
    require(saved.at(1).toObject().value(QStringLiteral("fadeInFrames")).toInt() == 4,
            "Fades are not saved with the project.");
    require(timeline.removeEdgeEffect(timeline.clips()[1].id, ClipEdge::End) &&
                timeline.clips()[1].fadeOutFrames == 0 && timeline.clips()[1].fadeInFrames == 4,
            "Removing the fade out failed.");

    // Room after the last clip: the canvas always runs on past it.
    require(scrollArea->horizontalScrollBar()->maximum() + scrollArea->viewport()->width() - (142 + 120 * 3) >= 480,
            "The timeline must leave room after the last clip.");
    // A drop onto an occupied place lines up right after that clip.
    dropMedia(canvas, imagePath, 30, 0);
    require(timeline.clips().size() == 3 && timeline.clips()[2].startFrame == 120,
            "A clip dropped onto other clips must line up after them.");
    timeline.removeSelection();
    require(timeline.clips().size() == 2, "Removing the dropped clip failed.");

    // Playback follows the playhead (page flips), then back to the start.
    timeline.setZoom(48);
    QScrollBar* bar = scrollArea->horizontalScrollBar();
    require(bar->maximum() > 0, "The zoomed timeline does not scroll.");
    timeline.stopAndReset();
    int furthest = 0;
    QTimer sampler;
    QObject::connect(&sampler, &QTimer::timeout, [&] {
        furthest = std::max(furthest, bar->value());
    });
    sampler.start(10);
    timeline.togglePlayback();
    QElapsedTimer waited;
    waited.start();
    while (timeline.isPlaying() && waited.elapsed() < 9000) {
        QTest::qWait(20);
    }
    sampler.stop();
    require(!timeline.isPlaying(), "Playback did not stop at the end of the timeline.");
    require(furthest > 0, "The timeline did not follow the playhead.");
    require(currentFrame(frameLabel(&timeline)) == 0 && bar->value() == 0,
            "At the end the playhead and the view must return to the start.");
    std::printf("timeline follow: furthest scroll %d of %d (viewport %d)\n", furthest, bar->maximum(),
                scrollArea->viewport()->width());
}

// Every fade and transition against the reproducible scenarios of
// tests/Assets/Transitions (test images + expected values): dropped like
// from the Effects library, length set like in the Inspector, then the
// composed picture is compared at each sample (duration, direction, dip
// colour, edges of the cut). CPU reference; the GPU matches it
// (vulkan_export_tests, every kind).
void testTransitionScenarios() {
    const QString directory = QStringLiteral(FX_TEST_ASSETS_DIR "/Transitions");
    QFile file(directory + QStringLiteral("/transition_scenarios.json"));
    require(file.open(QIODevice::ReadOnly), "The transition scenarios are missing.");
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const FrameRate rate(root.value(QStringLiteral("framesPerSecond")).toInt(24), 1);
    const QJsonArray canvasValue = root.value(QStringLiteral("canvas")).toArray();
    const QSize canvas(canvasValue.at(0).toInt(), canvasValue.at(1).toInt());
    QHash<QString, QImage> images;
    QJsonArray clips;
    for (const QJsonValue value : root.value(QStringLiteral("clips")).toArray()) {
        const QJsonObject clip = value.toObject();
        const QString path = directory + QLatin1Char('/') + clip.value(QStringLiteral("file")).toString();
        const QImage image(path);
        require(!image.isNull() && image.size() == canvas, "A transition test image is missing.");
        images.insert(path, image.convertToFormat(QImage::Format_RGBA32FPx4));
        clips.append(QJsonObject{{QStringLiteral("source"), path},
                                 {QStringLiteral("trackId"), 1},
                                 {QStringLiteral("startFrame"), clip.value(QStringLiteral("start")).toInt()},
                                 {QStringLiteral("durationFrames"), clip.value(QStringLiteral("duration")).toInt()}});
    }
    const auto edgeOf = [](const QJsonObject& object) {
        return object.value(QStringLiteral("edge")).toString() == QStringLiteral("end") ? ClipEdge::End
                                                                                        : ClipEdge::Start;
    };
    int scenarios = 0;
    int samples = 0;
    for (const QJsonValue value : root.value(QStringLiteral("scenarios")).toArray()) {
        const QJsonObject scenario = value.toObject();
        const QByteArray name = scenario.value(QStringLiteral("name")).toString().toUtf8();
        TimelineWidget timeline;
        for (auto image = images.cbegin(); image != images.cend(); ++image) {
            timeline.registerImageMedia(image.key(), image.value());
        }
        QString error;
        require(timeline.loadClips(clips, &error, rate), qPrintable(error));
        const auto clipId = [&timeline](const QJsonObject& object) {
            return timeline.clips().at(object.value(QStringLiteral("clip")).toInt()).id;
        };
        const auto effectOf = [&name](const QJsonObject& object) {
            const auto effect = TimelineEffect::fromId(object.value(QStringLiteral("effect")).toString());
            if (!effect) {
                std::fprintf(stderr, "scenario %s: unknown effect\n", name.constData());
            }
            require(effect.has_value(), "A scenario names an unknown effect.");
            return *effect;
        };
        for (const QJsonValue setup : scenario.value(QStringLiteral("setup")).toArray()) {
            const QJsonObject step = setup.toObject();
            require(timeline.applyTimelineEffect(effectOf(step), clipId(step), edgeOf(step)).allowed(),
                    "A scenario setup step was refused.");
        }
        const TimelineEffect effect = effectOf(scenario);
        const TimelineEffectDrop drop =
            timeline.applyTimelineEffect(effect, clipId(scenario), edgeOf(scenario));
        if (scenario.value(QStringLiteral("verdict")).toString() == QStringLiteral("blocked")) {
            if (drop.allowed() || drop.message.isEmpty()) {
                std::fprintf(stderr, "scenario %s: not blocked\n", name.constData());
            }
            require(!drop.allowed() && !drop.message.isEmpty(), "A scenario must be blocked.");
            std::printf("scenario %s: blocked (%s)\n", name.constData(), qPrintable(drop.message));
            ++scenarios;
            continue;
        }
        require(drop.allowed(), "A scenario drop was refused.");
        const bool transition = effect.kind == TimelineEffect::Kind::Transition;
        const TimelineWidget::EdgeEffectSelection selection{
            drop.clipId,
            effect.kind == TimelineEffect::Kind::FadeOut ? ClipEdge::End : ClipEdge::Start, transition};
        timeline.setEdgeEffect(selection, transition ? effect.transition : TransitionKind::DipToBlack,
                               scenario.value(QStringLiteral("frames")).toInt());
        const TimelineClip* target = nullptr;
        for (const TimelineClip& clip : timeline.clips()) {
            target = clip.id == drop.clipId ? &clip : target;
        }
        require(target && (!transition || target->transition == effect.transition),
                "The scenario's transition kind was not applied.");
        if (scenario.contains(QStringLiteral("window"))) {
            const QJsonArray expected = scenario.value(QStringLiteral("window")).toArray();
            const TransitionWindow window = timeline.timeline().transitionWindow(*target);
            if (window.start != expected.at(0).toInt() || window.frames != expected.at(1).toInt()) {
                std::fprintf(stderr, "scenario %s: window %d+%d\n", name.constData(), window.start,
                             window.frames);
            }
            require(window.start == expected.at(0).toInt() && window.frames == expected.at(1).toInt(),
                    "A transition has the wrong position or duration.");
        }
        if (scenario.contains(QStringLiteral("fadeFrames"))) {
            const int frames = effect.kind == TimelineEffect::Kind::FadeIn ? target->fadeInFrames
                                                                           : target->fadeOutFrames;
            require(frames == scenario.value(QStringLiteral("fadeFrames")).toInt(),
                    "A fade has the wrong duration.");
        }
        for (const QJsonValue sampleValue : scenario.value(QStringLiteral("samples")).toArray()) {
            const QJsonObject sample = sampleValue.toObject();
            const int frame = sample.value(QStringLiteral("frame")).toInt();
            const int x = sample.value(QStringLiteral("x")).toInt();
            const QJsonArray rgb = sample.value(QStringLiteral("rgb")).toArray();
            const TimelineFrameLayers layers = timeline.timeline().layersAt(frame);
            require(layers.primary != nullptr, "A scenario sample has no clip.");
            const FrameComposition composition = TimelineComposer::compose(
                layers, frame, timeline.totalFrames(), EffectStack(), canvas);
            const QImage primary = images.value(QString::fromUtf8(layers.primary->sourcePath.c_str()));
            const QImage secondary = layers.secondary
                ? images.value(QString::fromUtf8(layers.secondary->sourcePath.c_str()))
                : QImage();
            const QColor got = composition.composeReference(primary, secondary).pixelColor(x, 10);
            const float values[] = {static_cast<float>(got.redF()), static_cast<float>(got.greenF()),
                                    static_cast<float>(got.blueF())};
            bool match = true;
            for (int channel = 0; channel < 3; ++channel) {
                match = match && std::abs(values[channel] - rgb.at(channel).toDouble()) < 0.01;
            }
            if (!match) {
                std::fprintf(stderr, "scenario %s: frame %d x %d: got %.4f %.4f %.4f, expected %.4f %.4f %.4f\n",
                             name.constData(), frame, x, values[0], values[1], values[2],
                             rgb.at(0).toDouble(), rgb.at(1).toDouble(), rgb.at(2).toDouble());
            }
            require(match, "A transition picture differs from the scenario.");
            ++samples;
        }
        std::printf("scenario %s: ok\n", name.constData());
        ++scenarios;
    }
    require(scenarios >= 14, "Not all transition scenarios ran.");
    std::printf("transition scenarios: %d scenarios, %d samples\n", scenarios, samples);
}

// The audio clip draws its waveform from the source's peaks, one column per
// pixel over exactly the source samples under it: the in-point shifts it,
// silence stays empty, and a 5 ms click widens with the zoom.
void testAudioWaveformFollowsZoom() {
    TimelineWidget timeline;
    timeline.resize(900, 640);
    timeline.show();
    const QString path = QStringLiteral("C:/fx-waveform-test/tone.wav");
    timeline.registerAudioMedia(path, 4000);
    auto peaks = std::make_shared<AudioPeaks>();
    peaks->path = path;
    peaks->sampleRate = 48000;
    peaks->frames = 4LL * 48000;
    peaks->values.assign(static_cast<std::size_t>(peaks->frames / AudioPeaks::FramesPerPeak), 0);
    // Loud from source 1 s to 2 s, a single click (one peak) at 3 s.
    for (std::size_t index = 188; index < 375; ++index) {
        peaks->values[index] = AudioPeaks::encoded(0.9F);
    }
    peaks->values[3 * 48000 / AudioPeaks::FramesPerPeak] = AudioPeaks::encoded(1.0F);
    timeline.setAudioPeaksForTesting(path, peaks);

    QJsonObject clip;
    clip.insert(QStringLiteral("source"), path);
    clip.insert(QStringLiteral("trackId"), fxtest::FirstAudioTrack);
    clip.insert(QStringLiteral("startFrame"), 0);
    clip.insert(QStringLiteral("durationFrames"), 72);
    clip.insert(QStringLiteral("sourceStartFrame"), 24); // 1 s into the source
    QString error;
    require(timeline.loadClips(QJsonArray{clip}, &error),
            "Could not load the audio clip.");
    QTest::qWait(30);
    QWidget* canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    // Waveform colour over the clip (alpha-blended, selected or not).
    const auto isWave = [](QRgb pixel) {
        return std::abs(qRed(pixel) - 157) <= 12 && std::abs(qGreen(pixel) - 129) <= 12 &&
               std::abs(qBlue(pixel) - 192) <= 14;
    };
    const auto columnHasWave = [&](const QImage& image, int x) {
        for (int y = 0; y < image.height(); ++y) {
            if (isWave(image.pixel(x, y))) {
                return true;
            }
        }
        return false;
    };
    const auto clickColumns = [&](int pixelsPerFrame) {
        timeline.setZoom(pixelsPerFrame);
        auto* bar = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"))->horizontalScrollBar();
        bar->setValue(pixelsPerFrame > 10 ? 45 * pixelsPerFrame : 0);
        QTest::qWait(30);
        const QImage image = canvas->grab().toImage();
        // Timeline frame 48 shows source 3 s; look one frame either side.
        int columns = 0;
        const int origin = 142 - bar->value();
        for (int x = origin + 47 * pixelsPerFrame; x < origin + 49 * pixelsPerFrame; ++x) {
            columns += columnHasWave(image, x) ? 1 : 0;
        }
        return std::make_pair(image, columns);
    };

    const auto [image, columnsAt3] = clickColumns(3);
    // 3 px per frame: frame 18 is source 1.75 s (loud), frame 36 is 2.5 s.
    require(columnHasWave(image, 142 + 18 * 3), "The loud part of the clip shows no waveform.");
    require(!columnHasWave(image, 142 + 36 * 3), "The silent part of the clip shows a waveform.");
    const int columnsAt48 = clickColumns(48).second;
    std::printf("timeline waveform: 5 ms click over %d column(s) at 3 px/f, %d at 48 px/f\n",
                columnsAt3, columnsAt48);
    require(columnsAt3 >= 1 && columnsAt3 <= 2, "The click is not drawn at 3 px per frame.");
    require(columnsAt48 >= 4 && columnsAt48 <= 10,
            "The waveform detail does not follow the zoom.");

    // The real path: the canvas asks the shared peak cache on paint, the
    // cache analyses the file on its worker and the clip repaints.
    QTemporaryDir directory;
    const QString wavPath = directory.filePath(QStringLiteral("half.wav"));
    {
        // 2 s of 48 kHz stereo 16-bit: silence, then a full-scale square.
        constexpr int Rate = 48000;
        QByteArray data;
        for (int frame = 0; frame < 2 * Rate; ++frame) {
            const qint16 value = frame < Rate ? 0 : ((frame / 50) % 2 ? 30000 : -30000);
            for (int channel = 0; channel < 2; ++channel) {
                data.append(static_cast<char>(value & 0xFF));
                data.append(static_cast<char>((value >> 8) & 0xFF));
            }
        }
        const auto le = [](quint32 v, int bytes) {
            QByteArray result;
            for (int index = 0; index < bytes; ++index) {
                result.append(static_cast<char>((v >> (8 * index)) & 0xFF));
            }
            return result;
        };
        const auto le32 = [&](quint32 v) { return le(v, 4); };
        const auto le16 = [&](quint16 v) { return le(v, 2); };
        QFile file(wavPath);
        require(file.open(QIODevice::WriteOnly), "Could not write the waveform WAV.");
        file.write(QByteArray("RIFF") + le32(36 + data.size()) + "WAVEfmt " + le32(16) + le16(1) + le16(2) +
                   le32(Rate) + le32(Rate * 4) + le16(4) + le16(16) + "data" +
                   le32(data.size()) + data);
    }
    AudioPeakCache cache;
    TimelineWidget cached;
    cached.resize(900, 640);
    cached.show();
    cached.setPeakCache(&cache);
    cached.registerAudioMedia(wavPath, 2000);
    QJsonObject wavClip;
    wavClip.insert(QStringLiteral("source"), wavPath);
    wavClip.insert(QStringLiteral("trackId"), fxtest::FirstAudioTrack);
    wavClip.insert(QStringLiteral("startFrame"), 0);
    wavClip.insert(QStringLiteral("durationFrames"), 48);
    require(cached.loadClips(QJsonArray{wavClip}, &error), "Could not load the WAV clip.");
    QWidget* cachedCanvas = cached.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    QElapsedTimer waited;
    waited.start();
    bool drawn = false;
    while (!drawn && waited.elapsed() < 5000) {
        QTest::qWait(20);
        drawn = columnHasWave(cachedCanvas->grab().toImage(), 142 + 36 * 3);
    }
    const QImage cachedImage = cachedCanvas->grab().toImage();
    std::printf("timeline waveform from the peak cache after %lld ms\n",
                static_cast<long long>(waited.elapsed()));
    require(drawn && cache.analysisCount() == 1, "The peak cache did not draw the clip waveform.");
    require(!columnHasWave(cachedImage, 142 + 12 * 3), "The silent half of the WAV shows a waveform.");
}

// User shortcuts survive a restart, and a new action's default never takes
// a key the user already gave to another action.
void testShortcutSettings() {
    const QString userFile = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
                             QStringLiteral("/shortcuts.json");
    QFile::remove(userFile);
    QTemporaryDir directory;
    require(directory.isValid(), "No directory for the shortcut test.");
    const QString shipped = directory.filePath(QStringLiteral("shortcuts.json"));
    QFile file(shipped);
    require(file.open(QIODevice::WriteOnly) && file.write("{\"cutClip\": \"F\"}") > 0,
            "Could not write the shipped shortcut file.");
    file.close();
    QWidget host;
    const auto sequenceOf = [](const ShortcutManager& manager, const char* id) {
        for (const ShortcutBinding& binding : manager.bindings()) {
            if (binding.id == QLatin1String(id)) {
                return binding.sequence;
            }
        }
        return QKeySequence(QStringLiteral("Ctrl+Alt+Shift+F12")); // missing
    };
    const auto bindAll = [](ShortcutManager& manager) {
        manager.bind(QStringLiteral("cutClip"), QStringLiteral("Cut"), QKeySequence(Qt::Key_C), [] {});
        manager.bind(QStringLiteral("graphFrameAll"), QStringLiteral("Frame"),
                     QKeySequence(Qt::Key_F), [] {});
        manager.bind(QStringLiteral("graphZoomIn"), QStringLiteral("Zoom In"),
                     QKeySequence(QStringLiteral("Ctrl++")), [] {});
    };
    {
        ShortcutManager manager(&host, shipped);
        bindAll(manager);
        require(sequenceOf(manager, "cutClip") == QKeySequence(Qt::Key_F) &&
                    sequenceOf(manager, "graphFrameAll").isEmpty() &&
                    sequenceOf(manager, "graphZoomIn") == QKeySequence(QStringLiteral("Ctrl++")),
                "A new default must not steal a key the user gave to another action.");
        QString error;
        require(!manager.setSequences({{QStringLiteral("graphZoomIn"), QKeySequence(Qt::Key_F)}},
                                      &error) &&
                    !error.isEmpty() && !QFileInfo::exists(userFile),
                "A duplicate key must be refused and nothing saved.");
        require(manager.setSequences({{QStringLiteral("graphFrameAll"),
                                       QKeySequence(QStringLiteral("Shift+F"))}},
                                     &error) &&
                    QFileInfo::exists(userFile),
                "Setting a free key must save the user file.");
    }
    {
        // Restart: the user file wins over the shipped file and the defaults.
        ShortcutManager manager(&host, shipped);
        bindAll(manager);
        require(sequenceOf(manager, "graphFrameAll") == QKeySequence(QStringLiteral("Shift+F")) &&
                    sequenceOf(manager, "cutClip") == QKeySequence(Qt::Key_F) &&
                    sequenceOf(manager, "graphZoomIn") == QKeySequence(QStringLiteral("Ctrl++")),
                "User shortcuts must survive a restart.");
    }
    QFile::remove(userFile);
}

// The Composition tool dragged onto the timeline: a composition clip on a
// video track (transparent picture of the format, an empty node graph),
// refused on audio tracks, kept by the project and following the format.
// A shot dragged in from the file manager (not in the bin yet): the timeline
// asks its owner to import it, then places it like one from the bin, with
// the length the import found. Refused imports leave the timeline as it was.
void testExternalDropImports() {
    TimelineWidget timeline;
    timeline.resize(700, 330);
    timeline.show();
    QWidget* canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    const QString shot = QDir(QDir::tempPath()).filePath(QStringLiteral("fx_external_shot.mp4"));
    QString status;
    timeline.setStatusHandler([&status](const QString& message) { status = message; });
    // No importer: refused as before (not in the bin).
    dropMedia(canvas, shot, 5, 0);
    require(timeline.clips().empty() && !status.isEmpty(), "Without an importer an unknown file is refused.");
    int asked = 0;
    timeline.setMediaImportHandler([&timeline, &asked](const QString& path) {
        ++asked;
        timeline.registerVideoMedia(path, FrameRate(25, 1), 40);
        return path;
    });
    dropMedia(canvas, shot, 5, 0);
    QCoreApplication::processEvents();
    require(asked == 1 && timeline.clips().size() == 1 &&
                timeline.clips().front().sourcePath == shot.toStdString() &&
                timeline.clips().front().startFrame == 5 && timeline.clips().front().durationFrames > 0 &&
                timeline.clips().front().durationFrames <= 40, // clamped to the 40 source frames
            "A file from the file manager is imported once and placed with its own length.");
    // Known now: a second drop does not import again.
    dropMedia(canvas, shot, 60, 0);
    QCoreApplication::processEvents();
    require(asked == 1 && timeline.clips().size() == 2, "An imported file is placed from the bin afterwards.");
    timeline.setMediaImportHandler([](const QString&) { return QString(); });
    dropMedia(canvas, QDir(QDir::tempPath()).filePath(QStringLiteral("fx_not_media.txt")), 120, 0);
    require(timeline.clips().size() == 2, "A refused import places nothing.");
    std::printf("external drop: imported once, placed with its length, refusals kept ok\n");
}

void testCompositionClips() {
    TimelineWidget timeline;
    timeline.resize(700, 330);
    timeline.show();
    auto* scrollArea = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    QWidget* canvas = scrollArea->findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    QMimeData data;
    data.setData(QLatin1String(TimelineCompositionMimeType),
                 QByteArray(TimelineEffectsLibrary::ToolComposition));
    const QPoint at(TimelineOriginX + 10 * PixelsPerFrame, TrackTop + TrackHeight / 2);
    QDragEnterEvent enter(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &enter);
    QDragMoveEvent move(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &move);
    QDropEvent drop(QPointF(at), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &drop);
    QCoreApplication::processEvents();
    require(enter.isAccepted() && move.isAccepted() && drop.isAccepted() && timeline.clips().size() == 1,
            "The Composition tool must drop onto a video track.");
    const TimelineClip& clip = timeline.clips().front();
    require(TimelineWidget::isComposition(clip.sourcePath) && clip.startFrame == 10 && clip.durationFrames > 0 &&
                (!clip.effects || clip.effects->isEmpty()) &&
                TimelineWidget::sourceName(clip.sourcePath) == QStringLiteral("Composition"),
            "A dropped composition must be an empty composition clip at the drop frame.");
    const auto picture = [&timeline] {
        return timeline.stillMedia().value(QLatin1String(TimelineWidget::CompositionSource));
    };
    require(picture().size() == QSize(1920, 1080) && qAlpha(picture().pixel(960, 540)) == 0,
            "A composition clip shows a transparent picture of the format.");
    timeline.setCompositionSize(QSize(1280, 720));
    require(picture().size() == QSize(1280, 720), "The composition picture must follow the timeline format.");
    require(timeline.addCompositionClip(fxtest::FirstAudioTrack, 0) < 0 && timeline.clips().size() == 1,
            "A composition must not go onto an audio track.");

    // Saved and opened again: the clip and its picture are back.
    TimelineWidget reopened;
    QString error;
    require(reopened.loadClips(TimelineJson::clips(timeline.timeline()), &error) && reopened.clips().size() == 1 &&
                TimelineWidget::isComposition(reopened.clips().front().sourcePath) &&
                !reopened.stillMedia().value(QLatin1String(TimelineWidget::CompositionSource)).isNull(),
            "A composition clip must survive saving and opening the project.");
    std::printf("composition clips: drop, picture, format, audio refused, project ok\n");
}

// The yellow Mask port throughout the node graph: one colour for mask
// inputs, mask outputs and their wires; its tooltip lists every source and
// which formats carry alpha; while a wire is dragged the ports that take
// it are ringed, the others fade (wrong wires keep bouncing off).
void testPortHints() {
    const QColor yellow(232, 196, 92);
    require(EffectNodeGraph::portColour(EffectStream::Mask) == yellow &&
                EffectNodeGraph::portColour(EffectStream::CameraTrack) == QColor(236, 120, 150) &&
                EffectNodeGraph::portColour(EffectStream::Mask) != EffectNodeGraph::portColour(EffectStream::Image),
            "Mask ports must be yellow, camera tracks pink, pictures neither.");
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int ellipse = add("mask.ellipse");
    const int blur = add("blur.gaussian");
    const int camera = add("scene3d.camera");
    const int tracker = add("scene3d.cameraTracker");
    EffectNodeGraph::autoPlace(stack);
    EffectNodeGraph graph;
    graph.resize(1200, 700);
    graph.show();
    graph.setStack(stack, -1);
    graph.frameAll();
    QCoreApplication::processEvents();

    // Tooltips: the yellow port names every mask node and the alpha formats.
    const QString maskTip = graph.portToolTip(graph.portPosition(blur, false, EffectPorts::Mask));
    bool everyMaskNode = !EffectCatalog::instance().producersOf(EffectStream::Mask).empty();
    for (const EffectDefinition* producer : EffectCatalog::instance().producersOf(EffectStream::Mask)) {
        everyMaskNode = everyMaskNode && maskTip.contains(producer->name());
    }
    require(maskTip.contains(QLatin1String("Mask (yellow)")) && everyMaskNode &&
                maskTip.contains(QLatin1String("ProRes 4444")) && maskTip.contains(QLatin1String("EXR")) &&
                maskTip.contains(QLatin1String("Rejected")),
            "The yellow Mask port must name its sources, the alpha formats and what it rejects.");
    require(graph.portToolTip(graph.portPosition(camera, false, EffectPorts::Motion))
                    .contains(QLatin1String("Camera Tracker (3D)")) &&
                graph.portToolTip(graph.portPosition(ellipse, true)).contains(QLatin1String("Mask out (yellow)")) &&
                graph.portToolTip(graph.portPosition(tracker, true)).contains(QLatin1String("Camera 3D (Track)")) &&
                graph.portToolTip(graph.portPosition(tracker, false, EffectPorts::Main)).contains(QLatin1String("Source")) &&
                graph.portToolTip(graph.portPosition(blur, false) + QPointF(0, -300)).isEmpty(),
            "Port tooltips must say what each port takes and where an output may go.");

    // Dragging from the mask output: every port that takes a mask is ringed.
    QWidget* viewport = graph.viewport();
    const QPointF from = graph.portPosition(ellipse, true);
    require(graph.portState(blur, false, EffectPorts::Mask) == EffectNodeGraph::PortState::Normal,
            "Without a drag no port is marked.");
    QTest::mousePress(viewport, Qt::LeftButton, {}, graph.mapFromScene(from));
    QTest::mouseMove(viewport, graph.mapFromScene(from + QPointF(40, 40)));
    require(graph.portState(blur, false, EffectPorts::Mask) == EffectNodeGraph::PortState::Compatible &&
                graph.portState(tracker, false, EffectPorts::Mask) == EffectNodeGraph::PortState::Compatible &&
                graph.portState(blur, false, EffectPorts::Main) == EffectNodeGraph::PortState::Compatible &&
                graph.portState(camera, false, EffectPorts::Motion) == EffectNodeGraph::PortState::Incompatible,
            "A dragged mask must light up the yellow ports (and picture ports), not the camera's Track input.");
    QTest::mouseRelease(viewport, Qt::LeftButton, {}, graph.mapFromScene(graph.portPosition(camera, false, EffectPorts::Motion)));
    QCoreApplication::processEvents();
    require(graph.portState(blur, false, EffectPorts::Mask) == EffectNodeGraph::PortState::Normal,
            "Releasing the wire must clear the marks.");
    // Dragging from the pink Track input: only the tracker's output takes it.
    QTest::mousePress(viewport, Qt::LeftButton, {}, graph.mapFromScene(graph.portPosition(camera, false, EffectPorts::Motion)));
    QTest::mouseMove(viewport, graph.mapFromScene(graph.portPosition(camera, false, EffectPorts::Motion) + QPointF(-40, 0)));
    require(graph.portState(tracker, true) == EffectNodeGraph::PortState::Compatible &&
                graph.portState(ellipse, true) == EffectNodeGraph::PortState::Incompatible &&
                graph.portState(blur, true) == EffectNodeGraph::PortState::Incompatible,
            "The Track input must light up only the Camera Tracker (3D) output.");
    QTest::mouseRelease(viewport, Qt::LeftButton, {}, graph.mapFromScene(QPointF(-5000, -5000)));
    QCoreApplication::processEvents();
    std::printf("port hints: yellow Mask port, tooltips, drag marks ok\n");
}

// The texts of every node of the catalog, in each state (rendered or not,
// bypassed), stay inside the node and clear of each other and of the ports.
void testNodeTextPadding() {
    EffectStack stack;
    int column = 0;
    int row = 0;
    for (const EffectCategory category : effectCategories()) {
        for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
            const int index = stack.addUnconnected(EffectStack::instanceOf(effect->id()));
            stack.setPosition(index, static_cast<float>(column * 290), static_cast<float>(row * 170));
            row += ++column == 6 ? 1 : 0;
            column %= 6;
        }
    }
    EffectNodeGraph::autoPlace(stack);
    EffectNodeGraph graph;
    const auto check = [&graph, &stack](int endpoint, const QString& name) {
        const std::vector<QRectF> texts = graph.textAreas(endpoint);
        const QRectF body = graph.nodeBody(endpoint);
        std::vector<QPointF> ports;
        for (const EffectPort& port : stack.portsOf(endpoint)) {
            ports.push_back(graph.portPosition(endpoint, false, port.index));
        }
        if (endpoint != EffectStack::MediaOut) {
            for (const EffectStack::Output& output : endpoint == EffectStack::MediaIn ? std::vector<EffectStack::Output>{{endpoint}} : stack.outputsOf(endpoint)) {
                ports.push_back(graph.portPosition(output.endpoint, true));
            }
        }
        bool clear = texts.size() >= 2;
        for (std::size_t i = 0; i < texts.size(); ++i) {
            clear = clear && body.contains(texts[i]);
            for (std::size_t j = i + 1; j < texts.size(); ++j) {
                clear = clear && !texts[i].intersects(texts[j]);
            }
            for (const QPointF& port : ports) {
                clear = clear && !texts[i].intersects(QRectF(port - QPointF(6, 6), QSizeF(12, 12)));
            }
        }
        require(clear, qPrintable(QStringLiteral("Overlapping texts in the node %1.").arg(name)));
    };
    for (const bool enabled : {true, false}) {
        for (int index = 0; index < stack.size(); ++index) {
            stack.setEnabled(index, enabled);
        }
        graph.setStack(stack, -1);
        // The main graph, then what lies in each container.
        for (const EffectInstance& container : stack.instances()) {
            if (container.container != 0) {
                continue;
            }
            check(container.nodeId, container.effectId);
            if (stack.nodesIn(container.nodeId).empty()) {
                continue;
            }
            graph.openContainer(container.nodeId);
            for (const int index : stack.nodesIn(container.nodeId)) {
                const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
                check(node.nodeId, node.effectId);
            }
            if (!SubnetGraph::isContainer(container)) { // there the Subnet Input is the start
                check(EffectStack::MediaIn, QStringLiteral("Media In"));
            }
            graph.openContainer(0);
        }
        check(EffectStack::MediaIn, QStringLiteral("Media In"));
        check(EffectStack::MediaOut, QStringLiteral("Media Out"));
    }
    // Rendered nodes show their category instead of "Not connected".
    for (const EffectInstance& node : stack.instances()) {
        EffectStack single;
        single.append(node.effectId);
        EffectNodeGraph::autoPlace(single);
        graph.setStack(single, -1);
        const int endpoint = single.instances().front().nodeId;
        const std::vector<QRectF> texts = graph.textAreas(endpoint);
        for (std::size_t i = 0; i < texts.size(); ++i) {
            require(graph.nodeBody(endpoint).contains(texts[i]), "A node text leaves its node.");
            for (std::size_t j = i + 1; j < texts.size(); ++j) {
                require(!texts[i].intersects(texts[j]), "The category overlaps another node text.");
            }
        }
    }
    std::printf("node texts: padding of every catalog node ok\n");
}

// From the whole film in one window to single samples, evenly, with what the
// zoom turns around staying where it is; tracks from 22 to 180 px.
void testZooming() {
    TimelineWidget timeline;
    timeline.resize(1200, 640);
    timeline.show();
    QTest::qWait(20);
    auto* canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    auto* bar = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"))->horizontalScrollBar();
    auto* slider = timeline.findChild<QSlider*>(QStringLiteral("timelineZoomSlider"));
    require(canvas && slider && timeline.zoom() == TimelineScale::Initial, "The timeline starts with its usual zoom.");

    // Four hours at 24 fps.
    constexpr int Film = 4 * 3600 * 24;
    const QString path = QStringLiteral("C:/fx-zoom-test/film.wav");
    timeline.registerAudioMedia(path, 4 * 3600 * 1000);
    QJsonObject clip;
    clip.insert(QStringLiteral("source"), path);
    clip.insert(QStringLiteral("trackId"), fxtest::FirstAudioTrack);
    clip.insert(QStringLiteral("startFrame"), 0);
    clip.insert(QStringLiteral("durationFrames"), Film);
    QString error;
    require(timeline.loadClips(QJsonArray{clip}, &error), "Could not load the film.");
    QTest::keyClick(&timeline, Qt::Key_Z, Qt::ShiftModifier);
    const int width = canvas->width() - TimelineOriginX;
    require(std::abs(timeline.zoom() * Film - 0.9 * width) < 1.0 && bar->value() == 0 && slider->value() == 0,
            "Shift+Z must show the whole film, the smallest zoom of a long one.");

    // The wheel at the pointer: the frame under it stays, to 160 px and back.
    const auto wheel = [&](const QPoint& at, int delta, Qt::KeyboardModifiers keys) {
        QWheelEvent event(QPointF(at), QPointF(canvas->mapToGlobal(at)), QPoint(), QPoint(0, delta), Qt::NoButton, keys,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &event);
    };
    const QPoint at(TimelineOriginX + width / 2, 100);
    const auto frameUnder = [&](int x) { return (x - TimelineOriginX + bar->value()) / timeline.zoom(); };
    const double anchor = frameUnder(at.x());
    double worst = 0.0;
    int notches = 0;
    for (; timeline.zoom() < TimelineScale::Maximum && notches < 200; ++notches) {
        wheel(at, 120, Qt::ControlModifier);
        worst = std::max(worst, std::abs(anchor - frameUnder(at.x())) * timeline.zoom());
    }
    require(timeline.zoom() == 160.0 && slider->value() == slider->maximum(), "160 px per frame must be reachable.");
    for (int back = 0; back < notches; ++back) {
        wheel(at, -120, Qt::ControlModifier);
        worst = std::max(worst, bar->value() > 0 ? std::abs(anchor - frameUnder(at.x())) * timeline.zoom() : 0.0);
    }
    std::printf("zoom: %d notches from 4 h to 160 px/f and back, the frame under the pointer moved %.3f px\n", notches, worst);
    require(worst <= 0.51, "The frame under the pointer must stay there."); // a bar has whole pixels

    // Keys turn around the playhead.
    timeline.setZoom(2.0);
    timeline.seekToFrame(5000);
    bar->setValue(5000 * 2 - 300);
    const auto playheadX = [&] { return 5000 * timeline.zoom() - bar->value(); };
    for (int step = 0; step < 12; ++step) {
        QTest::keyClick(&timeline, Qt::Key_Plus);
        require(std::abs(playheadX() - 300.0) <= 0.51, "The playhead must stay when keys zoom.");
    }

    // What is drawn when single samples are seen.
    timeline.setZoom(160.0);
    QElapsedTimer drawing;
    drawing.start();
    const QImage deep = canvas->grab().toImage();
    const double deepMs = static_cast<double>(drawing.nsecsElapsed()) / 1e6;
    timeline.zoomToFit();
    drawing.start();
    const QImage whole = canvas->grab().toImage();
    std::printf("drawing the timeline: %.2f ms at 160 px/f, %.2f ms for four hours\n", deepMs,
                static_cast<double>(drawing.nsecsElapsed()) / 1e6);
    require(deep.size() == whole.size() && deep != whole, "Both ends of the zoom must be drawn.");

    // Height of the tracks: rows and hit tests follow.
    for (int step = 0; step < 60; ++step) {
        wheel(QPoint(400, 100), 120, Qt::ControlModifier | Qt::ShiftModifier);
    }
    require(timeline.trackHeight() == 180 && timeline.rowMap().heightOf(0) == 180, "Tracks must grow to 180 px.");
    for (int step = 0; step < 60; ++step) {
        wheel(QPoint(400, 100), -120, Qt::ControlModifier | Qt::ShiftModifier);
    }
    auto* heights = timeline.findChild<QSlider*>(QStringLiteral("timelineTrackHeight"));
    require(timeline.trackHeight() == 22 && heights->value() == 22, "Tracks must shrink to 22 px.");
    const int last = timeline.rowMap().count() - 1;
    for (const int height : {22, 61, 180}) {
        heights->setValue(height);
        auto* vertical = timeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"))->verticalScrollBar();
        vertical->setValue(vertical->maximum());
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(500, 36 + timeline.rowMap().topOf(0) + 4));
        QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier,
                          QPoint(500, 36 + timeline.rowMap().topOf(last) - vertical->value() + height / 2));
        require(timeline.selectedClipId() > 0, "A clip must be hit in rows of every height.");
    }
}

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    // The real look (Fusion, palette, stylesheet), as in the application.
    AppTheme::apply(application);
    // Saved looks (and other per-user files) go to a test location.
    QStandardPaths::setTestModeEnabled(true);
    testYuv422p10CpuRendering();
    QTemporaryDir temporaryDirectory;
    require(temporaryDirectory.isValid(), "Could not create a temporary test directory.");
    testProResEncodeDecode(
        temporaryDirectory.filePath(QStringLiteral("prores-test.mov")));
    testProRes4444Alpha(temporaryDirectory.filePath(QStringLiteral("prores4444-alpha.mov")));
    testSourceTimebase(temporaryDirectory.filePath(QStringLiteral("ntsc-timebase.mov")));
    testColorManagedExport(temporaryDirectory);

    const QString imagePath = temporaryDirectory.filePath(QStringLiteral("timeline-test.png"));
    QImage sourceImage(16, 16, QImage::Format_RGB32);
    sourceImage.fill(Qt::blue);
    require(sourceImage.save(imagePath), "Could not create a test image.");
    testFollowAndTransitions(imagePath);
    testTransitionScenarios();
    testAudioWaveformFollowsZoom();
    testShortcutSettings();
    testCompositionClips();
    testZooming();
    testExternalDropImports();
    testPortHints();
    testNodeTextPadding();

    MainWindow window;
    window.show();
    QTest::qWait(50);
    QLabel* logo = window.findChild<QLabel*>(QStringLiteral("yosuVfxLogo"));
    require(logo && !logo->pixmap().isNull(),
            "The embedded Yosu VFX logo is not visible in the menu bar.");
    require(!window.findChild<QLabel*>(QStringLiteral("fxStudioLogo")),
            "The legacy FX Studio logo is still present in the toolbar.");
    window.openImagePath(imagePath);
    QApplication::processEvents();

    // View -> Channels applies to every viewport.
    QAction* alphaChannel = window.findChild<QAction*>(QStringLiteral("channel_alpha"));
    QAction* rgbChannel = window.findChild<QAction*>(QStringLiteral("channel_rgb"));
    require(alphaChannel && rgbChannel, "The channel view actions are missing.");
    alphaChannel->trigger();
    QList<ImageViewer*> viewers;
    for (QWidget* child : window.findChildren<QWidget*>()) {
        if (auto* viewer = dynamic_cast<ImageViewer*>(child)) {
            viewers.append(viewer);
        }
    }
    require(!viewers.isEmpty() &&
                std::all_of(viewers.cbegin(), viewers.cend(), [](const ImageViewer* viewer) {
                    return viewer->channelView().channel == ViewerChannel::Alpha;
                }),
            "The alpha channel view did not reach every viewport.");
    rgbChannel->trigger();

    // Bottom area with pages (Edit / Color / Effects / Audio); the side keeps
    // only the project and inspector panels.
    QDockWidget* dock = window.findChild<QDockWidget*>(QStringLiteral("timelineDock"));
    require(dock && dock->widget(), "The bottom dock was not created.");
    require(!window.findChild<QDockWidget*>(QStringLiteral("effectsDock")) &&
                !window.findChild<QDockWidget*>(QStringLiteral("musicEditorDock")),
            "Effects and music editor must no longer be side panels.");
    require(window.findChild<QDockWidget*>(QStringLiteral("inspectorDock")),
            "The inspector panel is missing.");
    auto* timelineWidget = descendant<TimelineWidget>(window);
    require(timelineWidget, "The Edit page does not contain the timeline.");
    QWidget* timeline = timelineWidget;
    const auto page = [&window](const char* id) {
        auto* button = window.findChild<QToolButton*>(QStringLiteral("page_%1").arg(QLatin1String(id)));
        require(button && !button->icon().isNull(), "A page button or its icon is missing.");
        return button;
    };
    require(page("edit")->isChecked(), "The Edit page is not the start page.");
    // Effects belong to clips: put one under the playhead (removed again
    // below; the import checks further down expect an empty timeline).
    auto* colorPanelEmpty = window.findChild<QWidget*>(QStringLiteral("colorPanel"));
    require(colorPanelEmpty, "The Color page is missing.");
    {
        // No clip yet: the grading controls are disabled and neutral.
        auto* exposureRow = colorPanelEmpty->findChild<QWidget*>(QStringLiteral("parameter_exposure"));
        auto* exposureField = exposureRow ? exposureRow->findChild<QDoubleSpinBox*>() : nullptr;
        require(exposureField && !exposureRow->isEnabled() && exposureField->value() == 0.0 &&
                    !colorPanelEmpty->findChild<QWidget*>(QStringLiteral("colorGradeReset"))->isEnabled(),
                "Without a clip the grade controls must be disabled and neutral.");
    }
    dropMedia(timelineWidget->findChild<QWidget*>(QStringLiteral("timelineCanvas")), imagePath, 0, 0);
    QCoreApplication::processEvents();
    require(timelineWidget->clips().size() == 1, "The effects test clip was not placed.");

    // Fades and transitions left the inspector (Effects library instead).
    {
        require(!window.findChild<QSpinBox*>(QStringLiteral("inspectorFadeIn")) &&
                    !window.findChild<QSpinBox*>(QStringLiteral("inspectorFadeOut")) &&
                    !window.findChild<QSpinBox*>(QStringLiteral("inspectorDissolve")),
                "Fades and transitions must be gone from the inspector.");
        // Ctrl+D and the Inspector section of a selected transition: type,
        // length (clamped to what fits), Remove.
        auto* scroll = timelineWidget->findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
        const int firstEnd = timelineWidget->clips().front().endFrame();
        dropMedia(scroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), imagePath, firstEnd, 0);
        QCoreApplication::processEvents();
        require(timelineWidget->clips().size() == 2 && timelineWidget->clips()[1].startFrame == firstEnd,
                "The second clip for the transition test was not placed.");
        QShortcut* crossDissolve = nullptr;
        for (QShortcut* shortcut : window.findChildren<QShortcut*>()) {
            if (shortcut->key() == QKeySequence(QStringLiteral("Ctrl+D"))) {
                crossDissolve = shortcut;
            }
        }
        require(crossDissolve != nullptr, "The Ctrl+D shortcut is missing.");
        emit crossDissolve->activated();
        QCoreApplication::processEvents();
        const int incomingId = timelineWidget->clips()[1].id;
        require(timelineWidget->clips()[1].transition == TransitionKind::CrossDissolve &&
                    timelineWidget->clips()[1].transitionFrames == timelineWidget->defaultEffectFrames(),
                "Ctrl+D must add a one-second cross dissolve at the nearest cut.");
        auto* kindBox = window.findChild<QComboBox*>(QStringLiteral("edgeEffectKind"));
        auto* lengthBox = window.findChild<QSpinBox*>(QStringLiteral("edgeEffectFrames"));
        auto* removeButton = window.findChild<QPushButton*>(QStringLiteral("edgeEffectRemove"));
        auto* hint = window.findChild<QLabel*>(QStringLiteral("edgeEffectHint"));
        require(kindBox && lengthBox && removeButton && hint, "The Inspector effect section is missing.");
        timelineWidget->selectEdgeEffect({incomingId, ClipEdge::Start, true});
        QCoreApplication::processEvents();
        require(lengthBox->value() == timelineWidget->defaultEffectFrames() &&
                    !lengthBox->isHidden() && hint->isHidden(),
                "The Inspector must show the selected transition.");
        kindBox->setCurrentIndex(kindBox->findData(static_cast<int>(TransitionKind::Wipe)));
        lengthBox->setValue(10);
        require(timelineWidget->clips()[1].transition == TransitionKind::Wipe &&
                    timelineWidget->clips()[1].transitionFrames == 10,
                "The Inspector must change the type and the length.");
        lengthBox->setValue(lengthBox->maximum());
        require(timelineWidget->clips()[1].transitionFrames == lengthBox->maximum() &&
                    lengthBox->maximum() == timelineWidget->edgeEffectState(
                                                {incomingId, ClipEdge::Start, true})->maximumFrames,
                "The Inspector length must stop at what both clips cover.");
        removeButton->click();
        QCoreApplication::processEvents();
        require(timelineWidget->clips()[1].transitionFrames == 0 && !hint->isHidden() &&
                    !timelineWidget->selectedEdgeEffect().valid(),
                "Remove in the Inspector must take the transition off.");
        // A fade selected on the timeline: from / to black at first; another
        // type blends to the track below and brings its shape.
        timelineWidget->applyTimelineEffect({TimelineEffect::Kind::FadeOut}, incomingId, ClipEdge::End);
        timelineWidget->selectEdgeEffect({incomingId, ClipEdge::End, false});
        QCoreApplication::processEvents();
        auto* angleBox = window.findChild<QDoubleSpinBox*>(QStringLiteral("edgeEffectAngle"));
        auto* softnessBox = window.findChild<QDoubleSpinBox*>(QStringLiteral("edgeEffectSoftness"));
        auto* blurBox = window.findChild<QDoubleSpinBox*>(QStringLiteral("edgeEffectMotionBlur"));
        require(angleBox && softnessBox && blurBox, "The Inspector has no transition shape.");
        require(!kindBox->isHidden() && kindBox->currentText() == QStringLiteral("To Black") &&
                    kindBox->findData(static_cast<int>(TransitionKind::DipToWhite)) < 0 &&
                    angleBox->isHidden() && softnessBox->isHidden() && blurBox->isHidden() &&
                    lengthBox->value() == timelineWidget->defaultEffectFrames(),
                "A selected fade starts as one to black, without a shape.");
        kindBox->setCurrentIndex(kindBox->findData(static_cast<int>(TransitionKind::Wipe)));
        require(!angleBox->isHidden() && !softnessBox->isHidden() && blurBox->isHidden(),
                "A wipe has a direction and a soft edge, but no motion blur.");
        softnessBox->setValue(40.0);
        const TransitionStyle wipeOut = timelineWidget->clips()[1].fadeOut;
        require(wipeOut.kind == TransitionKind::Wipe && wipeOut.shape.softness == 40.0F &&
                    wipeOut.shape.turn == 0.0F,
                "The Inspector must change the type and the shape of a fade.");
        kindBox->setCurrentIndex(kindBox->findData(static_cast<int>(TransitionKind::Push)));
        require(softnessBox->isHidden() && !blurBox->isHidden() &&
                    timelineWidget->clips()[1].fadeOut == TransitionKind::Push,
                "Another type starts plain.");
        lengthBox->setValue(7);
        require(timelineWidget->clips()[1].fadeOutFrames == 7, "The Inspector fade length failed.");
        removeButton->click();
        QTest::mouseClick(scroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), Qt::LeftButton, Qt::NoModifier,
                          QPoint(TimelineOriginX + (firstEnd + 20) * PixelsPerFrame, 36 + 30));
        require(timelineWidget->selectedClipId() == incomingId, "Clicking the second clip failed.");
        timelineWidget->removeSelection();
        QCoreApplication::processEvents();
        require(timelineWidget->clips().size() == 1, "Removing the second test clip failed.");
        // Back to the first clip (selected, at the playhead) for the checks below.
        QTest::mouseClick(scroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), Qt::LeftButton, Qt::NoModifier,
                          QPoint(TimelineOriginX + 10 * PixelsPerFrame, 36 + 30));
        require(timelineWidget->selectedClipId() == timelineWidget->clips().front().id,
                "Selecting the first clip again failed.");
        // Left panel: side menu Media / Effects; no separate Effects window.
        require(!window.findChild<QDockWidget*>(QStringLiteral("timelineEffectsDock")),
                "The old Effects window must be gone (it lives in the left panel).");
        auto* leftDock = window.findChild<QDockWidget*>(QStringLiteral("projectDock"));
        auto* mediaButton = window.findChild<QToolButton*>(QStringLiteral("leftPanel_media"));
        auto* effectsButton = window.findChild<QToolButton*>(QStringLiteral("leftPanel_effects"));
        auto* mediaBin = window.findChild<QListWidget*>(QStringLiteral("projectMediaBin"));
        auto* effectsLibrary = dynamic_cast<TimelineEffectsLibrary*>(
            window.findChild<QWidget*>(QStringLiteral("timelineEffectsLibrary")));
        require(leftDock && mediaButton && effectsButton && mediaBin && effectsLibrary &&
                    !mediaButton->icon().isNull() && !effectsButton->icon().isNull() &&
                    mediaButton->isChecked() && mediaBin->isVisible() && !effectsLibrary->isVisible(),
                "The left panel must open on the media bin with an icon side menu.");
        effectsButton->click();
        QCoreApplication::processEvents();
        require(effectsLibrary->isVisible() && !mediaBin->isVisible() &&
                    leftDock->windowTitle() == QStringLiteral("Effects"),
                "The Effects entry of the left panel did not open the Effects page.");
        using Category = TimelineEffectsLibrary::Category;
        const struct {
            const char* id;
            Category category;
        } subcategories[] = {{"transition", Category::Transition},
                             {"template", Category::Template},
                             {"title", Category::Title}};
        for (const auto& sub : subcategories) {
            auto* button = window.findChild<QToolButton*>(
                QStringLiteral("timelineEffectsCategory_%1").arg(QLatin1String(sub.id)));
            auto* list = window.findChild<QListWidget*>(
                QStringLiteral("timelineEffects_%1").arg(QLatin1String(sub.id)));
            require(button && list && !button->icon().isNull(),
                    "A subcategory of the Effects page is missing in its side menu.");
            button->click();
            require(button->isChecked() && effectsLibrary->category() == sub.category &&
                        list->isVisible() && effectsLibrary->entryCount(sub.category) > 0,
                    "A subcategory did not show its own list.");
        }
        // Transition: fades plus every transition, each draggable with
        // its effect id.
        QListWidget* transitions = effectsLibrary->listOf(Category::Transition);
        require(transitions->count() == 2 + static_cast<int>(transitionKinds.size()) && transitions->item(0)->text() == QStringLiteral("Fade In") &&
                    transitions->item(1)->text() == QStringLiteral("Fade Out") &&
                    transitions->dragDropMode() == QAbstractItemView::DragOnly,
                "The Transition list must hold Fade In, Fade Out and the transitions.");
        for (int row = 0; row < transitions->count(); ++row) {
            require(TimelineEffect::fromId(transitions->item(row)->data(Qt::UserRole).toString()).has_value(),
                    "A transition entry has no effect id to drop.");
        }
        mediaButton->click();
        require(mediaBin->isVisible() && leftDock->windowTitle() == QStringLiteral("Media"),
                "Switching back to the media bin failed.");
    }
    page("color")->click();
    auto* colorPanel = window.findChild<QWidget*>(QStringLiteral("colorPanel"));
    require(colorPanel && colorPanel->isVisible() && !timelineWidget->isVisible() &&
                dock->windowTitle() == QStringLiteral("Color"),
            "The Color page did not replace the timeline.");
    // Colour page: grade edits must not rebuild the controls (a slider
    // being dragged keeps working).
    auto* exposure = colorPanel->findChild<QWidget*>(QStringLiteral("parameter_exposure"));
    auto* exposureBox = exposure ? exposure->findChild<QDoubleSpinBox*>() : nullptr;
    require(exposureBox, "The exposure control is missing.");
    exposureBox->setValue(1.0);
    QCoreApplication::processEvents();
    require(colorPanel->findChild<QWidget*>(QStringLiteral("parameter_exposure")) == exposure &&
                std::abs(exposureBox->value() - 1.0) < 1e-6,
            "A grade edit rebuilt the colour controls.");
    {
        const TimelineClip& graded = timelineWidget->clips().front();
        require(graded.grade && graded.grade->stages.front().correction.exposureStops == 1.0F &&
                    (!graded.effects || graded.effects->isEmpty()),
                "The Color page must set the clip grade, not a graph node.");
    }
    exposureBox->setValue(0.0);
    QCoreApplication::processEvents();
    require(!timelineWidget->clips().front().grade,
            "A neutral grade must be stored as none (no pass).");
    {
        const auto storedGrade = [timelineWidget] {
            const TimelineClip& clip = timelineWidget->clips().front();
            return clip.grade ? *clip.grade : ColorGrade();
        };
        const auto send = [](QWidget* target, QEvent::Type type, QPointF at,
                             Qt::KeyboardModifiers modifiers) {
            const Qt::MouseButtons buttons =
                type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
            QMouseEvent event(type, at, target->mapToGlobal(at), Qt::LeftButton, buttons, modifiers);
            QCoreApplication::sendEvent(target, &event);
        };
        // Drag on a value field: one step per pixel, a tenth with Shift
        // (the drag starts where it passes the threshold).
        auto* contrastRow = colorPanel->findChild<QWidget*>(QStringLiteral("parameter_contrast"));
        auto* contrastBox = contrastRow->findChild<QDoubleSpinBox*>();
        QWidget* field = contrastBox->findChild<QLineEdit*>();
        const double step = contrastBox->singleStep();
        const auto dragField = [&](Qt::KeyboardModifiers modifiers) {
            send(field, QEvent::MouseButtonPress, {10, 5}, modifiers);
            send(field, QEvent::MouseMove, {30, 5}, modifiers);
            send(field, QEvent::MouseMove, {50, 5}, modifiers);
            send(field, QEvent::MouseButtonRelease, {50, 5}, modifiers);
            QCoreApplication::processEvents();
        };
        dragField(Qt::NoModifier);
        require(std::abs(storedGrade().stages.front().correction.contrast - (1.0 + 20.0 * step)) < 1e-3,
                "Dragging the value field must change the value.");
        const float coarse = storedGrade().stages.front().correction.contrast;
        dragField(Qt::ShiftModifier);
        require(std::abs(storedGrade().stages.front().correction.contrast - (coarse + 2.0 * step)) < 1e-3,
                "Shift must make the drag ten times finer.");
        // Double click on the label: this value only back to neutral.
        exposureBox->setValue(0.5);
        QCoreApplication::processEvents();
        auto* contrastLabel = contrastRow->findChild<QLabel*>(QStringLiteral("gradeValueLabel"));
        send(contrastLabel, QEvent::MouseButtonDblClick, {3, 3}, Qt::NoModifier);
        QCoreApplication::processEvents();
        require(storedGrade().stages.front().correction.contrast == 1.0F &&
                    storedGrade().stages.front().correction.exposureStops == 0.5F,
                "A double click must reset only its own value.");
        // Wheel of Gain: balance moves the channels apart around the master.
        auto* gainColumn = colorPanel->findChild<QWidget*>(QStringLiteral("parameter_slope"));
        auto* wheel = gainColumn->findChild<QWidget*>(QStringLiteral("colorWheel"));
        const QPointF centre(wheel->width() / 2.0, wheel->height() / 2.0);
        send(wheel, QEvent::MouseButtonPress, centre, Qt::NoModifier);
        send(wheel, QEvent::MouseMove, centre + QPointF(20, 0), Qt::NoModifier);
        send(wheel, QEvent::MouseButtonRelease, centre + QPointF(20, 0), Qt::NoModifier);
        QCoreApplication::processEvents();
        const std::array<float, 3> slope = storedGrade().stages.front().correction.slope;
        require(slope[0] != slope[1] && std::abs((slope[0] + slope[1] + slope[2]) / 3.0F - 1.0F) < 1e-4F,
                "The wheel must balance the colour and keep the master.");
        send(wheel, QEvent::MouseButtonDblClick, centre, Qt::NoModifier);
        QCoreApplication::processEvents();
        require(storedGrade().stages.front().correction.slope == (std::array<float, 3>{1.0F, 1.0F, 1.0F}),
                "A double click on the wheel must reset the colour.");
        // Grade off keeps the values; the global reset keeps on/off.
        auto* enabled = colorPanel->findChild<QCheckBox*>(QStringLiteral("colorGradeEnabled"));
        enabled->setChecked(false);
        QCoreApplication::processEvents();
        require(!storedGrade().enabled && storedGrade().stages.front().correction.exposureStops == 0.5F &&
                    !storedGrade().isActive(),
                "Grade off must keep the values and skip the grade.");
        colorPanel->findChild<QPushButton*>(QStringLiteral("colorGradeReset"))->click();
        QCoreApplication::processEvents();
        require(storedGrade().stages.front().correction.isIdentity() && !storedGrade().enabled,
                "The global reset must neutralise the values and keep on/off.");
        enabled->setChecked(true);
        QCoreApplication::processEvents();
        require(!timelineWidget->clips().front().grade,
                "Back to on and neutral: no grade stored.");
    }
    {
        // Soft clip: its own rows; the value lands in the clip grade.
        const auto storedGrade = [timelineWidget] {
            const TimelineClip& clip = timelineWidget->clips().front();
            return clip.grade ? *clip.grade : ColorGrade();
        };
        auto* softClipBox = colorPanel->findChild<QWidget*>(QStringLiteral("parameter_softClip"))
                                ->findChild<QDoubleSpinBox*>();
        require(softClipBox &&
                    colorPanel->findChild<QWidget*>(QStringLiteral("parameter_clipLevel")),
                "The soft clip rows are missing.");
        softClipBox->setValue(0.5);
        QCoreApplication::processEvents();
        require(storedGrade().stages.front().correction.softClip == 0.5F, "The soft clip must reach the grade.");
        softClipBox->setValue(0.0);
        QCoreApplication::processEvents();

        // Before / after is a viewer setting: the grade stays as it is.
        auto* compareMode = colorPanel->findChild<QComboBox*>(QStringLiteral("colorCompare"));
        auto* compareSplit = colorPanel->findChild<QWidget*>(QStringLiteral("colorCompareSplit"));
        require(compareMode && compareSplit && !compareSplit->isVisible(),
                "The comparison control is missing or shows the split slider.");
        compareMode->setCurrentIndex(compareMode->findText(QStringLiteral("Split")));
        QCoreApplication::processEvents();
        require(compareSplit->isVisible() && !timelineWidget->clips().front().grade,
                "Split must show its slider and leave the grade alone.");
        compareMode->setCurrentIndex(compareMode->findText(QStringLiteral("Graded")));

        // Copy / paste and saved looks go through the same single report.
        auto* enabled = colorPanel->findChild<QCheckBox*>(QStringLiteral("colorGradeEnabled"));
        auto* looks = descendant<LookMenu>(*colorPanel);
        require(looks && looks->isEnabled(), "The Look menu is missing.");
        exposureBox->setValue(0.5);
        QCoreApplication::processEvents();
        looks->copyGrade();
        colorPanel->findChild<QPushButton*>(QStringLiteral("colorGradeReset"))->click();
        QCoreApplication::processEvents();
        require(LookMenu::clipboardHasGrade() && looks->pasteGrade() &&
                    storedGrade().stages.front().correction.exposureStops == 0.5F,
                "Pasting must restore the copied grade.");
        emit looks->menu()->aboutToShow();
        auto* pasteAction = looks->menu()->findChild<QAction*>(QStringLiteral("colorPasteGrade"));
        require(pasteAction && pasteAction->isEnabled(), "Paste must be offered with a grade copied.");
        require(looks->saveLook(QStringLiteral("UI test look")), "A look could not be saved.");
        enabled->setChecked(false);
        colorPanel->findChild<QPushButton*>(QStringLiteral("colorGradeReset"))->click();
        QCoreApplication::processEvents();
        require(looks->applyLook(QStringLiteral("UI test look")) &&
                    storedGrade().stages.front().correction.exposureStops == 0.5F && storedGrade().enabled,
                "Applying a look must set its values and switch the grade on.");
        looks->removeLook(QStringLiteral("UI test look"));
        require(!looks->applyLook(QStringLiteral("UI test look")), "The look was not removed.");
        colorPanel->findChild<QPushButton*>(QStringLiteral("colorGradeReset"))->click();
        QCoreApplication::processEvents();
        require(!timelineWidget->clips().front().grade, "The grade must be neutral again.");

        // Scopes: a dock of its own, opened from the Color page header.
        auto* scopesDock = window.findChild<QDockWidget*>(QStringLiteral("scopesDock"));
        auto* scopes = descendant<ScopesPanel>(window);
        QToolButton* scopesButton = nullptr;
        for (auto* button : colorPanel->findChildren<QToolButton*>()) {
            if (button->defaultAction() &&
                button->defaultAction()->objectName() == QStringLiteral("scopesAction")) {
                scopesButton = button;
            }
        }
        require(scopesDock && scopes && scopesButton && !scopesDock->isVisible(),
                "The Scopes dock must exist, start hidden and have a header button.");
        scopesButton->click();
        QCoreApplication::processEvents();
        require(scopesDock->isVisible() &&
                    scopes->findChild<QWidget*>(QStringLiteral("scopeLive"))->isVisible() &&
                    !scopes->findChild<QWidget*>(QStringLiteral("scopeReferenceArea"))->isVisible(),
                "Opening the scopes must show the live scope without a reference.");
        const bool hasPicture = !mainViewer(window)->snapshot(64).isNull();
        require(scopes->grabStill() == hasPicture &&
                    scopes->findChild<QWidget*>(QStringLiteral("scopeReferenceArea"))->isVisible() ==
                        hasPicture,
                "A still must become the reference when the viewer shows a picture.");
        scopesButton->click();
        QCoreApplication::processEvents();
        require(!scopesDock->isVisible(), "The header button must close the scopes again.");
    }

    page("effects")->click();
    auto* library = window.findChild<QTreeWidget*>(QStringLiteral("effectLibrary"));
    auto* graph = descendant<EffectNodeGraph>(window);
    auto* addEffect = window.findChild<QPushButton*>(QStringLiteral("effectAdd"));
    require(library && graph && addEffect && library->isVisible() && graph->isVisible(),
            "The Effects page (node graph) is incomplete.");
    require(library->topLevelItemCount() == 13,
            "The library must list thirteen categories, Motion, Text, 3D, Deep and Simulation included (transitions are on the Edit page).");

    QTreeWidgetItem* scene3d = nullptr;
    for (int group = 0; group < library->topLevelItemCount(); ++group) {
        require(library->topLevelItem(group)->text(0) != QStringLiteral("Transition"),
                "Transitions must not be in the effect library.");
        if (library->topLevelItem(group)->text(0) == QStringLiteral("3D")) {
            scene3d = library->topLevelItem(group);
        }
    }
    // 3D lists its nodes in four subcategories, each with its nodes.
    require(scene3d && scene3d->childCount() == 4 && scene3d->child(0)->text(0) == QStringLiteral("Mesh") &&
                scene3d->child(1)->text(0) == QStringLiteral("Light") &&
                scene3d->child(2)->text(0) == QStringLiteral("Camera") &&
                scene3d->child(3)->text(0) == QStringLiteral("General") &&
                scene3d->child(0)->childCount() == 3 && scene3d->child(2)->child(0)->text(0) ==
                                                            QStringLiteral("Camera Manager"),
            "3D must list the subcategories Mesh, Light, Camera and General with their nodes.");
    // The Color page grade is its own stage, not a node of the graph.
    require(graph->nodeCount() == 0, "The Color page must not add a node to the graph.");
    // The Effects page still offers Color Correction as an ordinary node.
    QTreeWidgetItem* correctionItem = nullptr;
    for (int group = 0; group < library->topLevelItemCount() && !correctionItem; ++group) {
        QTreeWidgetItem* category = library->topLevelItem(group);
        for (int child = 0; child < category->childCount(); ++child) {
            if (category->child(child)->text(0) == QStringLiteral("Color Correction")) {
                correctionItem = category->child(child);
                break;
            }
        }
    }
    require(correctionItem, "Color Correction is missing in the effect library.");
    library->setCurrentItem(correctionItem);
    addEffect->click();
    require(graph->nodeCount() == 1, "The Color Correction node was not added.");
    library->setCurrentItem(library->topLevelItem(1)->child(0));
    addEffect->click();
    require(graph->nodeCount() == 2 && graph->selectedIndex() == 1,
            "Adding a node from the library failed.");
    auto* radius = window.findChild<QWidget*>(QStringLiteral("parameter_radius"));
    require(radius, "The parameters of the added node are not shown.");
    auto* radiusBox = radius->findChild<QDoubleSpinBox*>();
    radiusBox->setValue(12.0);
    QCoreApplication::processEvents();
    require(window.findChild<QWidget*>(QStringLiteral("parameter_radius")) == radius,
            "A parameter edit rebuilt the node parameters.");
    // Reorder: the blur node before the grade.
    window.findChild<QPushButton*>(QStringLiteral("effectUp"))->click();
    require(graph->selectedIndex() == 0 && graph->nodePosition(0).x() < graph->nodePosition(1).x(),
            "Moving a node did not reorder the graph.");
    window.findChild<QPushButton*>(QStringLiteral("effectBypass"))->click();
    window.findChild<QPushButton*>(QStringLiteral("effectRemove"))->click();
    require(graph->nodeCount() == 1, "Deleting a node failed.");
    QCoreApplication::processEvents();

    // Per-clip graph: the page edits the clip at the playhead, never the
    // whole timeline.
    auto* clipSelector = window.findChild<QComboBox*>(QStringLiteral("effectScope"));
    require(clipSelector && clipSelector->count() >= 2 &&
                clipSelector->itemData(1).toInt() == timelineWidget->clips().front().id,
            "The clip selector must list the clip under the playhead.");
    auto* effectsPanel = descendant<EffectsPanel>(window);
    const auto clipGraph = [timelineWidget]() -> EffectStack {
        const TimelineClip& clip = timelineWidget->clips().front();
        return clip.effects ? *clip.effects : EffectStack();
    };
    require(clipGraph().size() == 1, "The node edits did not reach the clip.");
    const int grade = effectsPanel->stack().instances()[0].nodeId;

    // Drop a library entry: an unconnected module.
    {
        QMimeData mime;
        mime.setData(QLatin1String(EffectNodeGraph::EffectMimeType), QByteArrayLiteral("blur.gaussian"));
        const QPointF dropAt = graph->mapFromScene(graph->portPosition(grade, true) + QPointF(80, 140));
        QDragEnterEvent enter(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(graph->viewport(), &enter);
        QDropEvent drop(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(graph->viewport(), &drop);
    }
    require(graph->nodeCount() == 2 && effectsPanel->stack().size() == 2 &&
                !effectsPanel->stack().isRendered(1) && clipGraph().chain({}).size() == 0,
            "A dropped module must arrive unconnected (grade at defaults renders nothing).");
    require(library->topLevelItem(1)->childCount() > 0,
            "Dragging must not remove the library entry.");
    const int dropped = effectsPanel->stack().instances()[1].nodeId;

    // Drag wires with the mouse: grade -> module -> Media Out.
    const auto dragWire = [graph](QPointF from, QPointF to) {
        QWidget* viewport = graph->viewport();
        QTest::mousePress(viewport, Qt::LeftButton, {}, graph->mapFromScene(from));
        QTest::mouseMove(viewport, graph->mapFromScene((from + to) / 2));
        QTest::mouseMove(viewport, graph->mapFromScene(to));
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, graph->mapFromScene(to));
        QCoreApplication::processEvents();
    };
    dragWire(graph->portPosition(grade, true), graph->portPosition(dropped, false));
    require(effectsPanel->stack().sourceOf(dropped) == grade && graph->wireCount() == 3,
            "Dragging from an output to an input must connect them.");
    // Input first, output second works as well.
    dragWire(graph->portPosition(EffectStack::MediaOut, false),
             graph->portPosition(dropped, true));
    require(effectsPanel->stack().sourceOf(EffectStack::MediaOut) == dropped &&
                effectsPanel->stack().isRendered(1) && graph->wireCount() == 3 &&
                clipGraph().isRendered(1) && clipGraph().chain({}).size() == 2,
            "Rewiring Media Out must put the module on the rendered path of the clip.");
    // A loop is refused.
    dragWire(graph->portPosition(dropped, true), graph->portPosition(grade, false));
    require(effectsPanel->stack().sourceOf(grade) == EffectStack::MediaIn,
            "A loop must not be connected.");

    // Select the wire into Media Out and delete it.
    QTest::mouseClick(graph->viewport(), Qt::LeftButton, {},
                      graph->mapFromScene(graph->wireMidpoint(EffectStack::MediaOut)));
    require(graph->selectedWire() == EffectStack::MediaOut, "Clicking a wire must select it.");
    QTest::keyClick(graph, Qt::Key_Delete);
    QCoreApplication::processEvents();
    auto* graphStatus = window.findChild<QLabel*>(QStringLiteral("effectGraphStatus"));
    require(timelineWidget->clips().size() == 1 && !clipGraph().isConnected() && graph->wireCount() == 2 && effectsPanel->stack().size() == 2 &&
                graphStatus && !graphStatus->text().isEmpty(),
            "Delete must remove the selected wire (and warn that Media Out shows nothing).");
    // Wire it back so the rest of the run renders the clip as before.
    dragWire(graph->portPosition(grade, true), graph->portPosition(EffectStack::MediaOut, false));
    require(clipGraph().isConnected() && graphStatus->text().isEmpty(),
            "Reconnecting Media Out failed.");
    // Viewport 2D / 3D switch: 3D is offered only while a scene really
    // arrives at Media Out; the Simplified View shows it; when the wire is
    // cut the viewport falls back to 2D (no hidden stand-in).
    {
        auto* bar = window.findChild<ViewportModeBar*>(QStringLiteral("mainViewportModeDimension"));
        require(bar && !bar->sceneAvailable() && bar->view() == ViewportModeBar::View::View2D &&
                    bar->renderType() == ViewportModeBar::RenderType::Final,
                "Without a scene at Media Out the viewport offers 2D only.");
        const EffectStack before = clipGraph();
        EffectStack scene;
        const auto add = [&scene](const char* id) {
            const int index = scene.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
            return scene.instances()[static_cast<std::size_t>(index)].nodeId;
        };
        const int card = add("scene3d.card");
        const int cube = add("scene3d.mesh");
        const int merge3d = add("scene3d.merge");
        const int render = add("scene3d.render");
        require(scene.connect(EffectStack::MediaIn, card) && scene.connect(cube, merge3d, EffectPorts::Main) &&
                    scene.connect(card, merge3d, EffectPorts::Second) && scene.connect(merge3d, render) &&
                    scene.connect(render, EffectStack::MediaOut),
                "3D test graph wiring failed.");
        const int clipId = timelineWidget->clips().front().id;
        require(timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(scene)),
                "Setting the 3D graph failed.");
        QCoreApplication::processEvents();
        require(bar->sceneAvailable(), "A Render 3D with a scene at Media Out must offer 3D.");
        bar->setView(ViewportModeBar::View::View3D);
        QCoreApplication::processEvents();
        auto* sceneView = outsideNodeViewer<SceneViewport>(window);
        require(sceneView && sceneView->isVisible() && sceneView->evaluation() &&
                    sceneView->evaluation()->scene->cards.size() == 1 &&
                    sceneView->evaluation()->scene->meshes.size() == 1,
                "The Simplified View must show the cube and the card of the graph.");
        // The render type reaches the renderer: 3D opens Simplified
        // (primitive shading), Final Render switches the shader and warns.
        require(bar->renderType() == ViewportModeBar::RenderType::Simplified &&
                    sceneView->shading() == Render3DOptions::Shading::Primitive,
                "3D opens with the Simplified render type and primitive shading.");
        bar->setRenderType(ViewportModeBar::RenderType::Final);
        auto* hint = window.findChild<QLabel*>(QStringLiteral("viewportModeHint"));
        require(hint && !hint->text().isEmpty() && sceneView->isVisible() &&
                    sceneView->shading() == Render3DOptions::Shading::Final,
                "Final Render shades the scene like the export, with the performance hint.");
        EffectStack cut = scene;
        cut.disconnect(EffectStack::MediaOut);
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(cut));
        QCoreApplication::processEvents();
        require(!bar->sceneAvailable() && bar->view() == ViewportModeBar::View::View2D,
                "Cutting Media Out must fall back to 2D.");
        // The chosen 3D mode is kept while the scene is missing and comes
        // back by itself with it; the hint says why 3D is paused.
        require(bar->wantedView() == ViewportModeBar::View::View3D && hint->text().startsWith(QStringLiteral("3D paused")),
                "Without the scene the chosen 3D mode must wait, with the reason.");
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(scene));
        QCoreApplication::processEvents();
        require(bar->sceneAvailable() && bar->view() == ViewportModeBar::View::View3D &&
                    bar->renderType() == ViewportModeBar::RenderType::Final,
                "Reconnecting Media Out must return to the chosen 3D view and render type.");
        // A scene moved far away is framed again in the Simplified View.
        bar->setRenderType(ViewportModeBar::RenderType::Simplified);
        QCoreApplication::processEvents();
        {
            EffectStack moved = scene;
            EffectInstance& cubeNode =
                const_cast<EffectInstance&>(moved.instances()[static_cast<std::size_t>(moved.indexOfNode(cube))]);
            cubeNode.values[SceneValues::TranslateX] = 200.0F;
            EffectInstance& cardNode =
                const_cast<EffectInstance&>(moved.instances()[static_cast<std::size_t>(moved.indexOfNode(card))]);
            cardNode.values[SceneValues::TranslateX] = 200.0F;
            timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(moved));
            QCoreApplication::processEvents();
            require(std::abs(sceneView->camera().target.x - 200.0F) < 5.0F,
                    "A scene moved far away must be framed again.");
            // Gizmo: select the cube by its graph node and drag its X arrow
            // with the mouse: the move is shown locally (the graph keeps its
            // value), the release writes it as one edit (the parameter
            // editor's path); Esc during a drag cancels it. The view renders
            // coarse while the mouse moves and sharp once it rests.
            require(sceneView->selectGraphNode(cube) && sceneView->selectedGraphNode() == cube,
                    "The cube must be selectable by its graph node.");
            GizmoFrame gizmo;
            require(sceneView->selectedGizmo(&gizmo), "The selection must show a gizmo.");
            const GizmoView view = sceneView->gizmoView();
            const auto from = screenPoint(view, gizmo.origin + gizmo.translate[0] * (0.6F * gizmo.length));
            const auto to = screenPoint(view, gizmo.origin + gizmo.translate[0] * (1.4F * gizmo.length));
            require(from && to, "The X arrow must be on screen.");
            const QPoint press(qRound((*from)[0]), qRound((*from)[1]));
            const QPoint release(qRound((*to)[0]), qRound((*to)[1]));
            const auto cubeX = [&] {
                const EffectStack& graph = clipGraph();
                return graph.instances()[static_cast<std::size_t>(graph.indexOfNode(cube))].values[SceneValues::TranslateX];
            };
            const float startX = cubeX();
            QTest::mousePress(sceneView, Qt::LeftButton, {}, press);
            QMouseEvent move(QEvent::MouseMove, QPointF(release), sceneView->mapToGlobal(QPointF(release)),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(sceneView, &move);
            const int editsBefore = sceneView->gizmoEditCount();
            GizmoFrame moving;
            require(cubeX() == startX && sceneView->selectedGizmo(&moving) &&
                        moving.origin.x > gizmo.origin.x + 0.4F * gizmo.length,
                    "During the drag the gizmo moves locally and the graph is not edited.");
            QTest::mouseRelease(sceneView, Qt::LeftButton, {}, release);
            QCoreApplication::processEvents();
            require(sceneView->gizmoEditCount() == editsBefore + 1, "A drag commits exactly one edit.");
            require(cubeX() > startX + 0.4F * gizmo.length && sceneView->selectedGraphNode() == cube,
                    QStringLiteral("Dragging the X arrow must move the cube in the graph (%1 -> %2).")
                        .arg(startX).arg(cubeX()).toUtf8().constData());
            // No event loop between the zoom and the paint: the coarse frame
            // is deterministic; the sharp one follows the rest timer.
            QWheelEvent wheel(QPointF(press), sceneView->mapToGlobal(QPointF(press)), {}, QPoint(0, 120),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(sceneView, &wheel);
            sceneView->repaint();
            const QSize coarse = sceneView->renderSize();
            sceneView->settle(); // what the 160 ms rest timer does
            sceneView->repaint();
            // Without a Vulkan device (offscreen CI) nothing renders; the GPU
            // side of the preview is covered by vulkan_scene_tests.
            const bool rendered = sceneView->lastError().isEmpty();
            if (!rendered) {
                std::printf("simplified view: no Vulkan device, resolution check skipped\n");
            }
            require(!rendered || (!coarse.isEmpty() && sceneView->renderSize().width() >= 2 * coarse.width() - 2),
                    QStringLiteral("The view renders coarse while moving and sharp once the mouse rests (%1 x %2, then %3 x %4, view %5: %6).")
                        .arg(coarse.width()).arg(coarse.height()).arg(sceneView->renderSize().width())
                        .arg(sceneView->renderSize().height()).arg(sceneView->width()).arg(sceneView->lastError()).toUtf8().constData());
            {
                const float committedX = cubeX();
                GizmoFrame now;
                require(sceneView->selectedGizmo(&now), "The cube stays selected after the drag.");
                const GizmoView current = sceneView->gizmoView();
                const auto a = screenPoint(current, now.origin + now.translate[0] * (0.6F * now.length));
                const auto b = screenPoint(current, now.origin + now.translate[0] * (1.4F * now.length));
                require(a && b, "The X arrow must be on screen.");
                const QPoint start(qRound((*a)[0]), qRound((*a)[1]));
                const QPoint end(qRound((*b)[0]), qRound((*b)[1]));
                const int edits = sceneView->gizmoEditCount();
                QTest::mousePress(sceneView, Qt::LeftButton, {}, start);
                QMouseEvent drag(QEvent::MouseMove, QPointF(end), sceneView->mapToGlobal(QPointF(end)), Qt::NoButton,
                                 Qt::LeftButton, Qt::NoModifier);
                QCoreApplication::sendEvent(sceneView, &drag);
                QTest::keyClick(sceneView, Qt::Key_Escape);
                QTest::mouseRelease(sceneView, Qt::LeftButton, {}, end);
                GizmoFrame back;
                require(sceneView->gizmoEditCount() == edits && cubeX() == committedX &&
                            sceneView->selectedGizmo(&back) && std::abs(back.origin.x - now.origin.x) < 1e-4F &&
                            sceneView->selectedGraphNode() == cube,
                        "Esc cancels a running drag: no edit, the gizmo goes back, the selection stays.");
            }
            QTest::keyClick(sceneView, Qt::Key_E);
            require(sceneView->gizmoMode() == GizmoMode::Rotate, "E switches the gizmo to rotate.");
            QTest::keyClick(sceneView, Qt::Key_Escape);
            require(sceneView->selectedGraphNode() == -1, "Esc clears the selection.");
            QTest::keyClick(sceneView, Qt::Key_W);
        }
        // Undo in the 3D graph: a drag of a mesh, card, camera or light is one
        // step, also when the next follows at once; so is a node or a wire.
        {
            EffectStack rig = scene;
            const auto addTo = [&rig](const char* id) {
                return rig.instances()[static_cast<std::size_t>(rig.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id))))].nodeId;
            };
            const int camera = addTo("scene3d.camera");
            const int light = addTo("scene3d.light");
            const int withCamera = addTo("scene3d.merge");
            const int withLight = addTo("scene3d.merge");
            const int lift = addTo("scene3d.transform");
            require(rig.connect(merge3d, withCamera, EffectPorts::Main) && rig.connect(camera, withCamera, EffectPorts::Second) &&
                        rig.connect(withCamera, withLight, EffectPorts::Main) && rig.connect(light, withLight, EffectPorts::Second) &&
                        rig.connect(withLight, lift) && rig.connect(lift, render),
                    "3D rig wiring failed.");
            const auto place = [&rig](int node, float x, float y, float z) {
                EffectInstance& instance = const_cast<EffectInstance&>(rig.instances()[static_cast<std::size_t>(rig.indexOfNode(node))]);
                instance.values[SceneValues::TranslateX] = x;
                instance.values[SceneValues::TranslateY] = y;
                instance.values[SceneValues::TranslateZ] = z;
            };
            place(card, 1.5F, 0.0F, 0.0F);
            place(camera, 0.0F, 0.5F, 2.5F);
            place(light, -1.5F, 1.0F, 0.0F);
            timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(rig));
            QCoreApplication::processEvents();
            const auto x = [&](int node) {
                const EffectStack graph = clipGraph();
                const int block = node == withLight ? SceneValues::MergeOffset : 0;
                return graph.instances()[static_cast<std::size_t>(graph.indexOfNode(node))].values[static_cast<std::size_t>(block + SceneValues::TranslateX)];
            };
            const auto drag = [&](int node) {
                GizmoFrame frame;
                require(sceneView->selectGraphNode(node) && sceneView->selectedGizmo(&frame), "Every 3D object has a gizmo.");
                const GizmoView at = sceneView->gizmoView();
                const auto a = screenPoint(at, frame.origin + frame.translate[0] * (0.6F * frame.length));
                const auto b = screenPoint(at, frame.origin + frame.translate[0] * (1.4F * frame.length));
                require(a && b, "The X arrow must be on screen.");
                QTest::mousePress(sceneView, Qt::LeftButton, {}, QPoint(qRound((*a)[0]), qRound((*a)[1])));
                for (int step = 1; step <= 5; ++step) {
                    const QPointF to((*a)[0] + ((*b)[0] - (*a)[0]) * step / 5.0, (*a)[1] + ((*b)[1] - (*a)[1]) * step / 5.0);
                    QMouseEvent move(QEvent::MouseMove, to, sceneView->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(sceneView, &move);
                }
                QTest::mouseRelease(sceneView, Qt::LeftButton, {}, QPoint(qRound((*b)[0]), qRound((*b)[1])));
                QCoreApplication::processEvents();
            };
            for (const int node : {cube, card, camera, light, withLight, lift}) {
                const std::size_t steps = timelineWidget->history().size();
                const float start = x(node);
                drag(node);
                const float once = x(node);
                drag(node);
                const float twice = x(node);
                const std::string name = "3D node " + std::to_string(node) + ": ";
                require(once > start + 0.05F && twice > once + 0.05F, (name + "the drags move it.").c_str());
                require(timelineWidget->history().size() == steps + 2, (name + "two drags, two steps.").c_str());
                timelineWidget->undo();
                require(x(node) == once, (name + "undo takes back the last drag.").c_str());
                timelineWidget->undo();
                require(x(node) == start, (name + "and the one before.").c_str());
                timelineWidget->redo();
                timelineWidget->redo();
                require(x(node) == twice && timelineWidget->history().size() == steps + 2, (name + "redo brings both back.").c_str());
                QCoreApplication::processEvents();
                GizmoFrame shown;
                require(sceneView->selectGraphNode(node) && sceneView->selectedGizmo(&shown) && std::abs(shown.origin.x - twice) < 1e-3F,
                        (name + "the 3D view follows undo and redo.").c_str());
            }
            // A click takes the object, the next one what holds it, then the object again.
            {
                timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(rig));
                QCoreApplication::processEvents();
                sceneView->frameAll();
                const QPointF middle = QRectF(sceneView->rect()).center();
                QWheelEvent nearer(middle, sceneView->mapToGlobal(middle), {}, QPoint(0, 480), Qt::NoButton, Qt::NoModifier,
                                   Qt::NoScrollPhase, false);
                QCoreApplication::sendEvent(sceneView, &nearer);
                const Scene3D& shown = *sceneView->evaluation()->scene;
                const std::vector<Mat4> placed = evaluateWorld(shown);
                const GizmoView at = sceneView->gizmoView();
                std::vector<GizmoFrame> frames(2);
                require(sceneView->selectGraphNode(cube) && sceneView->selectedGizmo(&frames[0]) &&
                            sceneView->selectGraphNode(lift) && sceneView->selectedGizmo(&frames[1]),
                        "The cube and the Transform 3D around it have a gizmo.");
                const std::int32_t cubeRow = shown.find("cube");
                std::optional<QPoint> free; // on the cube, off the handles
                for (int y = 0; y < at.height && !free; y += 4) {
                    for (int px = 0; px < at.width && !free; px += 4) {
                        const auto fx = static_cast<float>(px);
                        const auto fy = static_cast<float>(y);
                        if (pickNode(shown, placed, at, fx, fy) == cubeRow &&
                            std::all_of(frames.begin(), frames.end(), [&](const GizmoFrame& frame) {
                                return pickHandle(frame, sceneView->gizmoMode(), at, fx, fy) == GizmoHandle::None;
                            })) {
                            free = QPoint(px, y);
                        }
                    }
                }
                require(free.has_value(), "The cube is in the picture.");
                sceneView->selectGraphNode(-1);
                for (const int expected : {cube, lift, cube}) {
                    QTest::mouseClick(sceneView, Qt::LeftButton, {}, *free);
                    require(sceneView->selectedGraphNode() == expected, "Clicks go from the object outwards.");
                }
                // A node the scene does not have yet is selected as soon as it comes.
                require(!sceneView->selectGraphNode(9999) && sceneView->selectedGraphNode() == cube, "An unknown node changes nothing.");
                sceneView->selectGraphNode(-1);
            }
            // Nodes and wires.
            const EffectStack whole = clipGraph();
            EffectStack edited = whole;
            edited.disconnect(withLight, EffectPorts::Second);
            timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(edited));
            EffectStack fewer = edited;
            require(fewer.remove(fewer.indexOfNode(light)), "Removing the light failed.");
            timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(fewer));
            require(clipGraph().indexOfNode(light) < 0, "The light is gone.");
            timelineWidget->undo();
            require(clipGraph() == edited, "Undo brings the node back.");
            timelineWidget->undo();
            require(clipGraph() == whole, "Undo brings the wire back.");
            timelineWidget->redo();
            timelineWidget->redo();
            require(clipGraph() == fewer, "Redo takes both away again.");
            QCoreApplication::processEvents();
        }
        // 2D chosen by the user stays 2D when the scene comes and goes.
        bar->setView(ViewportModeBar::View::View2D);
        // 2D keeps its own render type (Final); Simplified in 2D says so.
        require(bar->renderType() == ViewportModeBar::RenderType::Final && hint->text().isEmpty(),
                "2D keeps the Final render type of its own.");
        bar->setRenderType(ViewportModeBar::RenderType::Simplified);
        require(hint->text().startsWith(QStringLiteral("Simplified")), "2D Simplified is marked as not the export picture.");
        {
            // Frontend -> backend: the viewer composes this frame with a
            // Primitive Render 3D, the export (and Final) with the Final one.
            const auto sceneClip = std::find_if(timelineWidget->clips().begin(), timelineWidget->clips().end(),
                                                [clipId](const TimelineClip& c) { return c.id == clipId; });
            require(sceneClip != timelineWidget->clips().end(), "The 3D clip must exist.");
            const int frame = sceneClip->startFrame;
            TimelineFrameLayers layers;
            layers.primary = &*sceneClip;
            const auto shadingOf = [&](bool simplified) {
                const FrameComposition composition = TimelineComposer::composeForViewer(
                    layers, frame, timelineWidget->totalFrames(), EffectStack(), QSize(1920, 1080), {}, simplified);
                const EffectChain chain = composition.primary.chain(); // media() refers into it
                for (const EffectMediaRequest& request : chain.media()) {
                    if (request.scene) {
                        return static_cast<int>(request.scene->render.shading);
                    }
                }
                return -1;
            };
            require(shadingOf(true) == static_cast<int>(Render3DOptions::Shading::Primitive) &&
                        shadingOf(false) == static_cast<int>(Render3DOptions::Shading::Final),
                    "2D Simplified must reach the Render 3D as primitive shading, Final as the export's.");
        }
        bar->setRenderType(ViewportModeBar::RenderType::Final);
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(cut));
        QCoreApplication::processEvents();
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(scene));
        QCoreApplication::processEvents();
        require(bar->sceneAvailable() && bar->view() == ViewportModeBar::View::View2D && hint->text().isEmpty(),
                "A chosen 2D view must stay 2D.");
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(cut));
        QCoreApplication::processEvents();

        // Edit page > Effects > Composition: a free window on the same graph.
        auto* library = descendant<TimelineEffectsLibrary>(window);
        require(library && library->entryCount(TimelineEffectsLibrary::Category::Composition) == 1,
                "The Composition category must hold the Composition tool.");
        {
            QListWidget* tools = library->listOf(TimelineEffectsLibrary::Category::Composition);
            QListWidgetItem* tool = tools->item(0);
            std::unique_ptr<QMimeData> dragged(
                tools->model()->mimeData({tools->model()->index(0, 0)}));
            require((tool->flags() & Qt::ItemIsDragEnabled) && dragged &&
                        dragged->hasFormat(QLatin1String(TimelineCompositionMimeType)),
                    "The Composition tool must be draggable onto the timeline.");
        }
        library->openTool(QLatin1String(TimelineEffectsLibrary::ToolComposition));
        QCoreApplication::processEvents();
        auto* composition = descendant<CompositionWindow>(window);
        require(composition && composition->isVisible() && composition->panel()->stack().size() == cut.size() &&
                    composition->panel()->stack().outputState() == EffectStack::OutputState::MediaOutOpen,
                "The Composition window must open on the clip's graph.");
        composition->resize(900, 560);
        require(composition->width() == 900, "The Composition window must be freely resizable.");
        composition->close();
        window.activateWindow();
        static_cast<void>(QTest::qWaitForWindowActive(&window, 2000));
        timelineWidget->setClipEffects(clipId, std::make_shared<const EffectStack>(before));
        QCoreApplication::processEvents();
        require(clipGraph().isConnected(), "Restoring the graph failed.");
    }
    // Auto-snap: a mask module's wire dropped on the body of a node (not on
    // a port) clips into that node's mask port.
    {
        QMimeData mime;
        mime.setData(QLatin1String(EffectNodeGraph::EffectMimeType), QByteArrayLiteral("mask.ellipse"));
        const QPointF dropAt = graph->mapFromScene(graph->portPosition(grade, true) + QPointF(80, 300));
        QDragEnterEvent enter(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(graph->viewport(), &enter);
        QDropEvent drop(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(graph->viewport(), &drop);
    }
    require(effectsPanel->stack().size() == 3, "The mask module was not added.");
    const int ellipse = effectsPanel->stack().instances()[2].nodeId;
    int snapNode = 0;
    int snapPort = -1;
    require(graph->snapTarget(ellipse, true, EffectPorts::Main, graph->nodeCentre(grade),
                              &snapNode, &snapPort) &&
                snapNode == grade && snapPort == EffectPorts::Mask,
            "A mask wire over a node's body must snap to its mask port.");
    dragWire(graph->portPosition(ellipse, true), graph->nodeCentre(grade));
    require(effectsPanel->stack().sourceOf(grade, EffectPorts::Mask) == ellipse &&
                clipGraph().sourceOf(grade, EffectPorts::Mask) == ellipse &&
                clipGraph().isRendered(2) && clipGraph().isConnected(),
            "Dropping a mask wire on a node must connect its mask input.");
    // An image wire on the body of Media Out goes into its only input.
    require(graph->snapTarget(grade, true, EffectPorts::Main, graph->nodeCentre(EffectStack::MediaOut),
                              &snapNode, &snapPort) &&
                snapNode == EffectStack::MediaOut && snapPort == EffectPorts::Main,
            "An image wire over Media Out must snap to its input.");
    // Node positions are kept in the clip (saved with the project).
    require(clipGraph().instances()[1].placed &&
                EffectStack::fromJson(clipGraph().toJson()) == clipGraph(),
            "Node places and wires must be stored with the clip.");
    // --- Keyframes, key time line, mask handles in the viewer -------------
    {
        const TimelineClip& clip = timelineWidget->clips().front();
        auto* strip = descendant<KeyframeStrip>(*effectsPanel);
        require(strip && strip->isVisible() && strip->firstFrame() == clip.sourceStartFrame &&
                    strip->frameCount() == clip.durationFrames,
                "The key time line must span exactly the edited clip.");
        require(strip->mapTo(effectsPanel, QPoint()).y() >
                    graph->mapTo(effectsPanel, QPoint(0, graph->height())).y() - 1,
                "The key time line sits below the graph.");
        // Select the ellipse with a click on its node.
        QTest::mouseClick(graph->viewport(), Qt::LeftButton, {},
                          graph->mapFromScene(graph->nodeCentre(ellipse)));
        QCoreApplication::processEvents();
        const int ellipseIndex = effectsPanel->selectedIndex();
        require(ellipseIndex == 2 && strip->keys().empty() && strip->keyPositions().empty(),
                "A node without keys shows no white lines.");
        // Mask handles appear in the viewer of the current frame.
        auto* viewer = mainViewer(window);
        auto overlay = std::dynamic_pointer_cast<MaskOverlay>(viewer->overlay());
        require(overlay && overlay->kind() == MaskOverlay::Kind::Ellipse,
                "Selecting a mask node shows its handles in the viewer.");

        // Node Viewer: the second viewport, only on the Effects page. A node
        // dropped onto it shows its picture, its tool UI and its state; the
        // render output keeps the final picture.
        auto* nodeViewer = descendant<NodeViewerPanel>(window);
        require(nodeViewer && nodeViewer->isVisible() && !nodeViewer->showsPicture(),
                "The Effects page shows the Node Viewer (empty) beside the render output.");
        const auto dropNode = [&](int endpoint) {
            QMimeData mime;
            mime.setData(QLatin1String(EffectNodeGraph::NodeMimeType), EffectNodeGraph::encodeNode(endpoint));
            const QPointF at(nodeViewer->width() / 2.0, nodeViewer->height() / 2.0);
            QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(nodeViewer, &enter);
            QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(nodeViewer, &drop);
            QCoreApplication::processEvents();
            return enter.isAccepted() && drop.isAccepted();
        };
        // A node dragged past the edge of the graph leaves it (as a drag into
        // the Node Viewer); inside or at the edge it just moves.
        require(graph->isDragOut(QPointF(-40.0, graph->viewport()->height() / 2.0)) &&
                    !graph->isDragOut(QPointF(graph->viewport()->width() / 2.0, graph->viewport()->height() / 2.0)) &&
                    !graph->isDragOut(QPointF(-EffectNodeGraph::DragOutMargin / 2.0, 10.0)),
                "Only a drag past the edge of the graph leaves it.");
        require(dropNode(ellipse) && nodeViewer->title() == endpointName(clipGraph(), ellipse) &&
                    nodeViewer->infoText().contains(QLatin1String("Rendered")) &&
                    nodeViewer->infoText().contains(QLatin1String("Frame")) &&
                    effectsPanel->selectedIndex() == ellipseIndex,
                "A dropped node shows its name and state and is selected.");
        {
            // The info lines are optional: x hides them, Info shows them again;
            // the lines stay current while hidden.
            auto* infoBox = nodeViewer->findChild<QWidget*>(QStringLiteral("nodeViewerInfoBox"));
            auto* toggle = nodeViewer->findChild<QToolButton*>(QStringLiteral("nodeViewerInfoToggle"));
            auto* close = nodeViewer->findChild<QToolButton*>(QStringLiteral("nodeViewerInfoClose"));
            const bool wasShown = nodeViewer->infoVisible();
            nodeViewer->setInfoVisible(true);
            require(infoBox && toggle && close && infoBox->isVisible() && toggle->isChecked(),
                    "The Node Viewer shows its info lines with Info checked.");
            close->click();
            require(!infoBox->isVisible() && !toggle->isChecked() && !nodeViewer->infoVisible() &&
                        nodeViewer->infoText().contains(QLatin1String("Frame")),
                    "x hides the info lines (they stay current).");
            toggle->click();
            require(infoBox->isVisible() && nodeViewer->infoVisible(), "Info shows the lines again.");
            // With a picture and long info lines the viewports still share
            // the width freely: no label fixes a minimum width.
            const QSize windowSize = window.size();
            window.resize(1440, 900); // the app's default size
            QCoreApplication::processEvents();
            auto* area = window.findChild<QSplitter*>(QStringLiteral("viewerArea"));
            require(area && area->count() == 3 && area->widget(0)->isHidden(),
                    "The viewer area splits render output and Node Viewer; the source monitor is hidden here.");
            const int nodeMinimum = nodeViewer->minimumSizeHint().width();
            const int mainMinimum = area->widget(1)->minimumSizeHint().width();
            const QList<int> sizes = area->sizes();
            const int total = sizes[1] + sizes[2];
            area->setSizes({0, total / 5, total - total / 5});
            QCoreApplication::processEvents();
            const int widened = area->sizes()[2];
            area->setSizes({0, total - total / 5, total / 5});
            QCoreApplication::processEvents();
            const int narrowed = area->sizes()[2];
            area->setSizes(sizes);
            window.resize(windowSize);
            QCoreApplication::processEvents();
            nodeViewer->setInfoVisible(wasShown);
            // Moving needs room beyond both minima (the docks may take it).
            const bool room = total > mainMinimum + nodeMinimum + 40;
            require(nodeMinimum <= 220 && mainMinimum <= 220 && (!room || (widened > sizes[2] && narrowed < sizes[2])),
                    QStringLiteral("The splitter moves both ways (minimum %1 / %2 px, %3 -> %4 / %5 of %6).")
                        .arg(mainMinimum).arg(nodeMinimum).arg(sizes[2]).arg(widened).arg(narrowed).arg(total)
                        .toUtf8()
                        .constData());
        }
        const bool viewedPicture = nodeViewer->showsPicture();
        const QString viewedNote = nodeViewer->note();
        if (viewedPicture) {
            // Its handles move along: drawn where the node is shown.
            require(std::dynamic_pointer_cast<MaskOverlay>(nodeViewer->viewer()->overlay()) && !viewer->overlay(),
                    "The tool UI of the viewed node is drawn in the Node Viewer, not over the render output.");
        } else {
            require(!nodeViewer->note().isEmpty(), "Without a picture the Node Viewer says why.");
        }
        // Media In: the clip as decoded; the info lists no inputs of a node.
        require(dropNode(EffectStack::MediaIn) && nodeViewer->title() == QLatin1String("Media In"),
                "Media In can be viewed too.");
        // Clear: the handles come back to the render output.
        window.findChild<QPushButton*>(QStringLiteral("nodeViewerClear"))->click();
        QCoreApplication::processEvents();
        require(!nodeViewer->showsPicture() && std::dynamic_pointer_cast<MaskOverlay>(viewer->overlay()),
                "Cleared: the Node Viewer is empty and the handles are over the render output again.");
        std::printf("node viewer: Effects page only, drop, info, tool UI, clear ok (picture: %s)\n",
                    viewedPicture ? "gpu" : qPrintable(viewedNote));

        // Diamond: key centre X at the playhead.
        const qint64 first = TimelineComposer::clipContext(clip, timelineWidget->playheadFrame()).sourceFrame;
        auto* diamond = window.findChild<QToolButton*>(QStringLiteral("keyframe_centerX"));
        require(diamond, "The keyframe diamond of Center X is missing.");
        diamond->click();
        QCoreApplication::processEvents();
        require(strip->keys() == std::vector<std::int64_t>{first} && strip->keyPositions().size() == 1 &&
                    std::abs(strip->keyPositions()[0] - strip->xOfFrame(first)) < 1e-9,
                "A key shows as one white line exactly at its frame.");
        require(clipGraph().instances()[2].animation.hasKey(0, first), "The key reached the clip.");

        // Another frame: without Auto-Key the animated value refuses edits.
        const int laterFrame = std::min(timelineWidget->playheadFrame() + 12, clip.endFrame() - 1);
        timelineWidget->seekToFrame(laterFrame);
        QCoreApplication::processEvents();
        const qint64 later =
            TimelineComposer::clipContext(timelineWidget->clips().front(), laterFrame).sourceFrame;
        require(timelineWidget->playheadFrame() == laterFrame && later != first, "Seek failed.");
        require(strip->playhead() == later, "The key time line follows the playhead.");
        require(!effectsPanel->editValues(ellipseIndex, {{0, 0.8F}}),
                "Editing an animated value off its keys needs Auto-Key.");
        // Drag the ellipse in the viewer with Auto-Key on: a new key there.
        effectsPanel->setAutoKey(true);
        overlay = std::dynamic_pointer_cast<MaskOverlay>(viewer->overlay());
        require(overlay != nullptr, "The handles must stay after a seek.");
        const ViewerMapping mapping = viewer->viewerMapping();
        const std::vector<float> before = effectsPanel->valuesAt(ellipseIndex);
        const QPointF centre = mapping.fromNormalized({before[0], before[1]});
        require(overlay->press(centre, mapping, {}), "The ellipse body is grabbed.");
        overlay->move(centre + QPointF(mapping.scale() * 2.0, 0.0), mapping, {});
        overlay->release(centre + QPointF(mapping.scale() * 2.0, 0.0), mapping);
        QCoreApplication::processEvents();
        const std::vector<float> after = effectsPanel->valuesAt(ellipseIndex);
        require(after[0] > before[0] + 1e-4F && std::abs(after[1] - before[1]) < 1e-5F,
                "Dragging in the viewer moves centre X (two-way sync).");
        require(strip->keys() == std::vector<std::int64_t>({first, later}) &&
                    clipGraph().instances()[2].animation.hasKey(0, later),
                "Auto-Key adds the dragged key; the strip updates at once.");
        // The key frames are those of EffectKeyframes, also after save / load.
        const EffectStack saved = EffectStack::fromJson(clipGraph().toJson());
        require(saved == clipGraph() && saved.instances()[2].animation.keyFrames() == strip->keys(),
                "Keys survive save / load and are drawn from EffectKeyframes.");
        // Panel edits move the handles (other direction of the sync).
        require(effectsPanel->editValues(ellipseIndex, {{1, 0.25F}}) &&
                    std::abs(overlay->values()[1] - 0.25F) < 1e-6F,
                "Inspector edits must update the viewer handles.");
        // Key jumps: previous key moves the playhead back to the first key.
        // The Effects page's own button (the Composition window has one too).
        effectsPanel->findChild<QPushButton*>(QStringLiteral("effectPreviousKey"))->click();
        QCoreApplication::processEvents();
        require(strip->playhead() == first, qPrintable(QStringLiteral("Jumping to the previous key moves the playhead (%1, key %2, playhead %3).").arg(strip->playhead()).arg(first).arg(timelineWidget->playheadFrame())));
        // Another node: its (no) keys at once, no handles.
        QTest::mouseClick(graph->viewport(), Qt::LeftButton, {},
                          graph->mapFromScene(graph->nodeCentre(grade)));
        QCoreApplication::processEvents();
        require(strip->keys().empty() && !viewer->overlay(),
                "Selecting another node shows its keys (none) and hides the handles.");
        effectsPanel->setAutoKey(false);
    }
    // --- Media from the bin into the graph (no audio) --------------------
    {
        const std::size_t clipsBefore = timelineWidget->clips().size();
        const auto dropBin = [graph](const QString& path, const QString& type) {
            QMimeData mime;
            mime.setData(QLatin1String(EffectNodeGraph::MediaMimeType),
                         EffectNodeGraph::encodeMedia(path, type));
            const QPointF dropAt = graph->mapFromScene(graph->portPosition(EffectStack::MediaIn, false) +
                                                       QPointF(0, 220));
            QDragEnterEvent enter(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(graph->viewport(), &enter);
            QDropEvent drop(dropAt, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(graph->viewport(), &drop);
            return enter.isAccepted();
        };
        const QString stillPath = QString::fromUtf8(timelineWidget->clips().front().sourcePath.c_str());
        require(!dropBin(QStringLiteral("C:/music/song.wav"), QStringLiteral("audio")) &&
                    effectsPanel->stack().size() == 3,
                "Audio from the bin must be refused by the graph.");
        require(dropBin(stillPath, QStringLiteral("image")) && effectsPanel->stack().size() == 4,
                "An image from the bin must become a node.");
        require(dropBin(QStringLiteral("C:/media/shot.mov"), QStringLiteral("video")) &&
                    effectsPanel->stack().size() == 5,
                "A video from the bin must become a node.");
        const EffectStack withMedia = clipGraph();
        const EffectInstance& still = withMedia.instances()[3];
        const EffectInstance& video = withMedia.instances()[4];
        require(still.effectId == QLatin1String("composite.media") && still.media == stillPath &&
                    video.media == QLatin1String("C:/media/shot.mov"),
                "Media nodes reference the bin item (its media id).");
        // Connectable with a merge (foreground) like any image node.
        EffectStack stack = effectsPanel->stack();
        stack.append(QStringLiteral("composite.merge"));
        require(stack.connect(still.nodeId, stack.instances().back().nodeId, EffectPorts::Second),
                "A media node must connect to a merge.");
        require(timelineWidget->clips().size() == clipsBefore &&
                    std::none_of(timelineWidget->clips().cbegin(), timelineWidget->clips().cend(),
                                 [](const TimelineClip& c) {
                                     return c.trackId >= fxtest::FirstAudioTrack;
                                 }),
                "Media nodes must not add clips, audio clips or audio links.");
        // The merge tool: the still behind the clip in one step, connected.
        const int stillIndex = 3;
        require(effectsPanel->runNodeAction(stillIndex, EffectNodeGraph::NodeAction::MergeBehind),
                "Merge behind the clip must succeed for a media node.");
        const EffectStack combined = clipGraph();
        const EffectInstance& merged = combined.instances().back();
        require(merged.effectId == QLatin1String("composite.merge") &&
                    merged.input == clipGraph().instances()[3].nodeId &&
                    clipGraph().sourceOf(EffectStack::MediaOut) == merged.nodeId &&
                    clipGraph().isConnected() && clipGraph().isRendered(stillIndex),
                "The media node is rendered behind the clip through a new merge.");
        require(effectsPanel->runNodeAction(clipGraph().size() - 1,
                                            EffectNodeGraph::NodeAction::SwapInputs) &&
                    clipGraph().instances().back().second == clipGraph().instances()[3].nodeId,
                "Swap puts the media node in front.");
    }
    // --- Math falloff, Background, colour keyframes ------------------------
    {
        const QPointF free = graph->portPosition(EffectStack::MediaIn, false) + QPointF(0, 400);
        const int math = effectsPanel->addModule(QStringLiteral("mask.math"), free);
        require(math >= 0, "The Math node is in the library.");
        const int mathId = effectsPanel->stack().instances()[static_cast<std::size_t>(math)].nodeId;
        QTest::mouseClick(graph->viewport(), Qt::LeftButton, {},
                          graph->mapFromScene(graph->nodeCentre(mathId)));
        QCoreApplication::processEvents();
        auto* plot = effectsPanel->curvePlot();
        require(effectsPanel->selectedIndex() == math && plot->isVisible() && plot->curve() &&
                    plot->message().startsWith(QStringLiteral("f(x) = 1·x + 0")),
                "Selecting a Math node shows its function on a scale.");
        require(plot->yMinimum() == 0.0 && plot->yMaximum() == 1.0 &&
                    plot->yTicks().size() >= 3,
                "A normalized curve is drawn on 0..1 with ticks.");
        // Only the sliders of the chosen function are shown.
        const auto shown = [effectsPanel](const char* id) {
            QWidget* row = effectsPanel->findChild<QWidget*>(QStringLiteral("parameter_%1").arg(QLatin1String(id)));
            return row && row->isVisible();
        };
        require(shown("slope") && !shown("rate") && !shown("expression"),
                "Linear shows its own sliders only.");
        auto* function = effectsPanel->findChild<QWidget*>(QStringLiteral("parameter_function"))
                             ->findChild<QComboBox*>();
        function->setCurrentIndex(static_cast<int>(MathFunction::Custom));
        QCoreApplication::processEvents();
        require(shown("expression") && shown("customA") && !shown("slope"),
                "Custom shows the expression and a, b, c.");
        auto* expression = effectsPanel->findChild<QLineEdit*>(QStringLiteral("parameterText"));
        require(expression && expression->text() == QLatin1String("x^a"), "Default expression.");
        expression->selectAll();
        QTest::keyClicks(expression, QStringLiteral("x +"));
        QCoreApplication::processEvents();
        require(!plot->curve() && !plot->message().isEmpty(),
                "A broken expression shows its error instead of a curve.");
        expression->clear();
        QTest::keyClicks(expression, QStringLiteral("x^3 * 4"));
        QCoreApplication::processEvents();
        require(plot->curve() && effectsPanel->stack().instances()[static_cast<std::size_t>(math)].text ==
                                     QLatin1String("x^3 * 4") &&
                    clipGraph().instances()[static_cast<std::size_t>(math)].text == QLatin1String("x^3 * 4"),
                "The expression reaches the clip and the plot.");
        if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
            plot->resize(420, 260);
            plot->grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-math.png"));
        }
        // Wire the curve into the ellipse's Falloff port with the mouse.
        dragWire(graph->portPosition(mathId, true),
                 graph->portPosition(ellipse, false, EffectPorts::Second));
        require(clipGraph().sourceOf(ellipse, EffectPorts::Second) == mathId,
                "The Math node drives the feather of the mask.");
        // Background with a keyed colour: one diamond keys all three channels.
        const int background =
            effectsPanel->addModule(QStringLiteral("composite.background"), free + QPointF(240, 0));
        const int backgroundId =
            effectsPanel->stack().instances()[static_cast<std::size_t>(background)].nodeId;
        QTest::mouseClick(graph->viewport(), Qt::LeftButton, {},
                          graph->mapFromScene(graph->nodeCentre(backgroundId)));
        QCoreApplication::processEvents();
        auto* colourKey = effectsPanel->findChild<QToolButton*>(QStringLiteral("keyframe_color"));
        require(colourKey && colourKey->isVisible(), "Colour parameters have a keyframe diamond.");
        colourKey->click();
        QCoreApplication::processEvents();
        const EffectStack keyed = clipGraph();
        const EffectAnimation& keys = keyed.instances()[static_cast<std::size_t>(background)].animation;
        const qint64 now = effectsPanel->time();
        require(keys.hasKey(0, now) && keys.hasKey(1, now) && keys.hasKey(2, now) &&
                    descendant<KeyframeStrip>(*effectsPanel)->keys() == std::vector<std::int64_t>{now},
                "The colour diamond keys R, G and B together (one line on the strip).");
        colourKey->click();
        QCoreApplication::processEvents();
        require(!clipGraph().instances()[static_cast<std::size_t>(background)].animation.isAnimated(0),
                "A second click removes the colour key.");
    }
    // --- Selection rectangle, group move, pan, zoom, graph shortcuts --------
    {
        graph->setFocus();
        graph->frameAll();
        QCoreApplication::processEvents();
        QWidget* viewport = graph->viewport();
        const EffectStack& shown = effectsPanel->stack();
        const auto view = [graph](QPointF scene) { return graph->mapFromScene(scene); };
        // Scene box around every node and pool.
        QRectF box(graph->nodePosition(0), QSizeF(1, 1));
        for (int i = 0; i < graph->nodeCount(); ++i) {
            box = box.united(QRectF(graph->nodePosition(i), QSizeF(150, 66)));
        }
        for (const int pool : {EffectStack::MediaIn, EffectStack::MediaOut}) {
            box = box.united(QRectF(graph->portPosition(pool, pool == EffectStack::MediaIn),
                                    QSizeF(1, 1)));
        }
        const auto marquee = [&](QPointF from, QPointF to, Qt::KeyboardModifiers keys = {}) {
            QTest::mousePress(viewport, Qt::LeftButton, keys, view(from));
            QTest::mouseMove(viewport, view((from + to) / 2));
            QTest::mouseMove(viewport, view(to));
            QTest::mouseRelease(viewport, Qt::LeftButton, keys, view(to));
            QCoreApplication::processEvents();
        };
        marquee(box.topLeft() - QPointF(40, 40), box.bottomRight() + QPointF(40, 40));
        require(static_cast<int>(graph->markedEndpoints().size()) == graph->nodeCount() + 2 &&
                    graph->selectedIndex() == 0,
                "The selection rectangle must mark every node it touches (pools included).");
        // A rectangle over nothing clears it.
        marquee(box.topLeft() - QPointF(400, 400), box.topLeft() - QPointF(300, 300));
        require(graph->markedEndpoints().empty() && graph->selectedIndex() == -1,
                "A rectangle over the empty canvas clears the selection.");
        // Mark all again, Shift-click takes node 0 out of the group.
        marquee(box.topLeft() - QPointF(40, 40), box.bottomRight() + QPointF(40, 40));
        const int outside = shown.instances()[0].nodeId;
        const int leader = shown.instances()[1].nodeId;
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::ShiftModifier,
                          view(graph->nodeCentre(outside) + QPointF(0, 8)));
        QCoreApplication::processEvents();
        require(static_cast<int>(graph->markedEndpoints().size()) == graph->nodeCount() + 1,
                "Shift-click must take one node out of the group.");

        // Drag one marked node: the whole group moves by the same offset,
        // the connections stay.
        const EffectStack before = clipGraph();
        const auto wiring = [](const EffectStack& stack) {
            std::vector<int> inputs{stack.sourceOf(EffectStack::MediaOut)};
            for (const EffectInstance& node : stack.instances()) {
                for (const int port : {EffectPorts::Main, EffectPorts::Second, EffectPorts::Mask}) {
                    inputs.push_back(node.inputAt(port));
                }
            }
            return inputs;
        };
        const QPoint grab = view(graph->nodeCentre(leader) + QPointF(0, 8));
        const QPoint drop = grab + QPoint(60, 40);
        const QPointF offset = graph->mapToScene(drop) - graph->mapToScene(grab);
        QTest::mousePress(viewport, Qt::LeftButton, {}, grab);
        QTest::mouseMove(viewport, grab + QPoint(30, 20));
        QTest::mouseMove(viewport, drop);
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, drop);
        QCoreApplication::processEvents();
        const EffectStack after = clipGraph();
        const auto near = [](QPointF a, QPointF b) { return QLineF(a, b).length() < 1.5; };
        bool groupMoved = near(QPointF(after.mediaInPosition().x, after.mediaInPosition().y),
                               QPointF(before.mediaInPosition().x, before.mediaInPosition().y) +
                                   offset) &&
                          near(QPointF(after.mediaOutPosition().x, after.mediaOutPosition().y),
                               QPointF(before.mediaOutPosition().x, before.mediaOutPosition().y) +
                                   offset);
        for (int i = 0; i < after.size(); ++i) {
            const EffectInstance& was = before.instances()[static_cast<std::size_t>(i)];
            const EffectInstance& is = after.instances()[static_cast<std::size_t>(i)];
            groupMoved = groupMoved &&
                         near(QPointF(is.x, is.y), QPointF(was.x, was.y) + (i == 0 ? QPointF() : offset));
        }
        require(groupMoved && wiring(after) == wiring(before) && after.size() == before.size(),
                "Dragging a marked node must move the group (not the unmarked node), keep the "
                "wires and save the places.");
        // A plain click into the group (no drag) selects just that node.
        QTest::mouseClick(viewport, Qt::LeftButton, {}, view(graph->nodeCentre(leader) + QPointF(0, 8)));
        QCoreApplication::processEvents();
        require(graph->markedEndpoints() == std::vector<int>{leader} && graph->selectedIndex() == 1,
                "A click into a group must select only the clicked node.");

        // Pan with the pressed wheel; the state ends on release.
        const QPointF anchor = graph->nodeCentre(leader);
        const QPoint start = view(anchor);
        QTest::mousePress(viewport, Qt::MiddleButton, {}, start);
        QTest::mouseMove(viewport, start + QPoint(25, 10));
        QTest::mouseMove(viewport, start + QPoint(50, 20));
        require(graph->isPanning(), "The pressed wheel must pan.");
        QTest::mouseRelease(viewport, Qt::MiddleButton, {}, start + QPoint(50, 20));
        require(!graph->isPanning() && view(anchor) == start + QPoint(50, 20) &&
                    clipGraph().instances()[1].x == after.instances()[1].x,
                "Panning moves the view (not the nodes) and ends on release.");
        // A release missed elsewhere: the next move without the button ends it.
        QTest::mousePress(viewport, Qt::MiddleButton, {}, start);
        QMouseEvent lost(QEvent::MouseMove, QPointF(start), viewport->mapToGlobal(QPointF(start)),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &lost);
        require(!graph->isPanning(), "Panning must end when the button is no longer held.");
        QTest::mouseRelease(viewport, Qt::MiddleButton, {}, start);

        // Wheel zoom around the cursor, within the limits.
        const auto wheel = [viewport](QPoint at, int units) {
            QWheelEvent event(QPointF(at), viewport->mapToGlobal(QPointF(at)), QPoint(),
                              QPoint(0, units), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                              false);
            QApplication::sendEvent(viewport, &event);
        };
        const QPoint cursor = view(anchor);
        const qreal zoomBefore = graph->zoom();
        wheel(cursor, 120);
        require(graph->zoom() > zoomBefore * 1.1 && QLineF(graph->mapFromScene(anchor), cursor).length() <= 1.5,
                "The wheel zooms in around the cursor.");
        for (int i = 0; i < 40; ++i) {
            wheel(cursor, 120);
        }
        require(std::abs(graph->zoom() - EffectNodeGraph::MaxZoom) < 1e-6, "Zoom stops at MaxZoom.");
        for (int i = 0; i < 80; ++i) {
            wheel(cursor, -120);
        }
        require(std::abs(graph->zoom() - EffectNodeGraph::MinZoom) < 1e-6, "Zoom stops at MinZoom.");

        // The registered shortcuts (Edit > Settings > Keyboard Shortcuts).
        window.activateWindow();
        graph->setFocus();
        QTest::keyClick(graph, Qt::Key_0, Qt::ControlModifier);
        require(std::abs(graph->zoom() - 1.0) < 1e-6, "Ctrl+0 resets the graph zoom.");
        QTest::keyClick(graph, Qt::Key_Plus, Qt::ControlModifier);
        require(graph->zoom() > 1.2, "Ctrl++ zooms the graph in.");
        QTest::keyClick(graph, Qt::Key_A, Qt::ControlModifier);
        require(static_cast<int>(graph->markedEndpoints().size()) == graph->nodeCount() + 2,
                "Ctrl+A marks every node of the graph.");
        QTest::keyClick(graph, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
        require(graph->markedEndpoints().empty(), "Ctrl+Shift+A clears the selection.");
        const QPoint beforePan = view(anchor);
        QTest::keyClick(graph, Qt::Key_Left, Qt::AltModifier);
        require(view(anchor).x() > beforePan.x(), "Alt+Left pans the graph.");
        QTest::keyClick(graph, Qt::Key_F);
        require(graph->zoom() <= 1.0 + 1e-6 &&
                    viewport->rect().contains(view(graph->nodeCentre(leader))),
                "F frames all nodes.");
    }
    // Without a clip at the playhead there is nothing to edit.
    timelineWidget->removeSelection();
    QCoreApplication::processEvents();
    require(timelineWidget->clips().empty() && graph->nodeCount() == 0 && !graph->isEnabled(),
            "With no clip at the playhead the graph must be empty and locked.");
    page("audio")->click();
    auto* mixer = window.findChild<QWidget*>(QStringLiteral("audioMixerPanel"));
    require(mixer && mixer->isVisible(), "The Audio page did not open the mixer.");
    require(timelineWidget->isVisible() &&
                timelineWidget->parentWidget() ==
                    window.findChild<QWidget*>(QStringLiteral("audioTimelineHost")),
            "The Audio page must show the timeline's audio tracks.");
    for (int track = 5; track <= 8; ++track) {
        require(window.findChild<QWidget*>(QStringLiteral("mixerStrip_%1").arg(track)),
                "A channel strip of an audio track is missing.");
    }
    auto* fader = window.findChild<QWidget*>(QStringLiteral("mixerStrip_6"))
                      ->findChild<QSlider*>(QStringLiteral("mixerFader"));
    fader->setValue(-60);
    require(std::abs(descendant<AudioMixer>(window)->mix()
                         .track(6).gain.at(0) + 6.0F) < 1e-4F,
            "The mixer fader did not reach the audio mixer.");
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        window.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-audio.png"));
        page("effects")->click();
        window.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-effects.png"));
        page("color")->click();
        window.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-color.png"));
    }
    page("edit")->click();
    require(timelineWidget->isVisible(), "The Edit page did not bring the timeline back.");
    require(descendant<NodeViewerPanel>(window) &&
                !descendant<NodeViewerPanel>(window)->isVisible(),
            "Off the Effects page there is one viewport (the Node Viewer is hidden).");
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        window.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-edit.png"));
    }

    QLabel* label = frameLabel(timeline);
    QPushButton* play = timeline->findChild<QPushButton*>(QStringLiteral("timelinePlay"));
    QPushButton* stop = timeline->findChild<QPushButton*>(QStringLiteral("timelineStop"));
    QPushButton* cut = timeline->findChild<QPushButton*>(QStringLiteral("timelineCut"));
    QPushButton* magnet = timeline->findChild<QPushButton*>(QStringLiteral("timelineMagnet"));
    QPushButton* remove = timeline->findChild<QPushButton*>(QStringLiteral("timelineRemove"));
    QPushButton* setIn = timeline->findChild<QPushButton*>(QStringLiteral("timelineSetIn"));
    QPushButton* setOut = timeline->findChild<QPushButton*>(QStringLiteral("timelineSetOut"));
    QSlider* zoom = timeline->findChild<QSlider*>(QStringLiteral("timelineZoomSlider"));
    QAbstractScrollArea* scrollArea = timeline->findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    require(label, "Timeline frame label is missing.");
    require(play, "Timeline Play button is missing.");
    require(stop, "Timeline Stop button is missing.");
    require(cut, "Timeline Cut button is missing.");
    require(magnet, "Timeline magnet button is missing.");
    require(!cut->icon().pixmap(QSize(20, 20)).isNull() &&
                !magnet->icon().pixmap(QSize(20, 20)).isNull(),
            "The cut and magnet SVG tool icons were not rendered.");
    require(remove, "Timeline Remove button is missing.");
    require(setIn, "Timeline In control is missing.");
    require(setOut, "Timeline Out control is missing.");
    require(zoom, "Timeline zoom slider is missing.");
    require(scrollArea, "Timeline scroll area is missing.");
    require(dock->width() >= window.width() - 10,
            "Timeline dock does not span the window width.");
    require(scrollArea->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOn,
            "Timeline horizontal scrollbar is not persistent.");
    require(scrollArea->verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
            "Timeline does not allow scrolling to additional channels.");
    require(!play->isEnabled(), "Importing media must not place it on the timeline.");

    QWidget* canvas = scrollArea->findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    require(canvas, "Timeline track canvas was not created.");
    dropMedia(canvas, imagePath, 19, 0);
    require(play->isEnabled(), "Dropped media did not create a timeline clip.");
    require(currentFrame(label) == 19, "Dropping media did not position the playhead.");

    QTest::keyClick(&window, Qt::Key_Right);
    require(currentFrame(label) == 20, "Right arrow did not advance one frame.");
    QTest::keyClick(&window, Qt::Key_Left);
    require(currentFrame(label) == 19, "Left arrow did not step back one frame.");

    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(232, 60));
    QTest::mouseMove(canvas, QPoint(292, 108), 20);
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(292, 108));
    QTest::qWait(20);
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(292, 60));
    require(!remove->isEnabled(), "Moving a clip did not clear its previous channel.");
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(292, 108));
    require(remove->isEnabled(), "Dragging a clip to another channel failed.");

    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(619, 108));
    QTest::mouseMove(canvas, QPoint(529, 108), 20);
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(529, 108));
    QTest::qWait(20);

    for (int frame = 0; frame < 200; ++frame) {
        QTest::keyClick(&window, Qt::Key_Right);
    }
    require(currentFrame(label) == 128, "Dragging the clip edge did not trim its out point.");
    QTest::keyClick(&window, Qt::Key_Left);
    const std::size_t clipCountBeforeCut = timelineWidget->clips().size();
    QTest::mouseClick(cut, Qt::LeftButton);
    require(cut->isChecked(), "The cut tool did not stay active after selection.");
    require(!canvas->cursor().pixmap().isNull(),
            "The cut tool did not install its scissors cursor.");
    const QPoint cutHoverPosition(
        TimelineOriginX + 90 * PixelsPerFrame,
        TrackTop + TrackHeight + TrackHeight / 2);
    moveMouse(canvas, cutHoverPosition);
    require(canvas->toolTip() == QStringLiteral("Cut at 00:00:03:18"),
            "The cut cursor did not show its current frame.");
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier,
                      cutHoverPosition);
    require(timelineWidget->clips().size() == clipCountBeforeCut + 1,
            "The active cut tool did not split the clip under the pointer.");
    require(cut->isChecked(), "Cutting unexpectedly deactivated the cut tool.");
    QTest::mouseClick(cut, Qt::LeftButton);
    require(!cut->isChecked(), "Clicking Cut again did not exit cut mode.");

    dropMedia(canvas, imagePath, 200, 1);
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(526, 108));
    require(remove->isEnabled(), "Clicking a clip did not select it.");
    QTest::keyClick(&window, Qt::Key_Backspace);
    require(!remove->isEnabled(), "Backspace did not remove the selected clip.");

    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, QPoint(592, 108));
    require(!remove->isEnabled(), "Removing a clip should leave a selectable gap.");

    // The canvas is the visible area; zoomed in there is more to scroll over.
    require(canvas->size() == scrollArea->viewport()->size(), "The timeline does not fill the bottom area.");
    const int oldReach = scrollArea->horizontalScrollBar()->maximum();
    timelineWidget->setZoom(20.0);
    require(scrollArea->horizontalScrollBar()->maximum() > oldReach, "Zoom-in did not expand the timeline.");
    timelineWidget->setZoom(6.0);
    QTest::mouseClick(setIn, Qt::LeftButton);
    QTest::mouseClick(setOut, Qt::LeftButton);
    require(setIn->text().contains(QStringLiteral("In: 150")),
            "In point was not marked at the playhead.");
    require(setOut->text().contains(QStringLiteral("Out: 151")),
            "Out point was not marked after the playhead.");

    QTest::mouseClick(play, Qt::LeftButton);
    QTest::qWait(150);
    require(currentFrame(label) > 150, "Play did not advance the timeline.");
    QTest::mouseClick(stop, Qt::LeftButton);
    require(currentFrame(label) == 0, "Stop did not return the playhead to frame zero.");

    const QString audioPath = temporaryDirectory.filePath(QStringLiteral("music.wav"));
    timelineWidget->registerAudioMedia(audioPath, 5000);
    timelineWidget->setZoom(PixelsPerFrame);
    scrollArea->horizontalScrollBar()->setValue(0);
    dropMedia(canvas, audioPath, 5, 0);
    require(currentFrame(label) == 0,
            "Audio media was incorrectly placed on a video channel.");
    require(window.statusBar()->currentMessage().contains(QStringLiteral("matching")),
            "Rejecting an audio clip on a video channel did not explain why.");
    dropMedia(canvas, audioPath, 5, FirstAudioRow);
    require(currentFrame(label) == 5,
            "Audio media could not be placed on the first audio channel.");
    const QPoint audioClipPosition(TimelineOriginX + 10 * PixelsPerFrame,
                                   TrackTop + FirstAudioRow * TrackHeight + TrackHeight / 2);
    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, audioClipPosition);
    QTest::mouseMove(canvas, QPoint(audioClipPosition.x(), TrackTop + TrackHeight / 2), 20);
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier,
                        QPoint(audioClipPosition.x(), TrackTop + TrackHeight / 2));
    require(window.statusBar()->currentMessage().contains(QStringLiteral("matching")),
            "An audio clip was allowed to move onto a video channel.");

    const QJsonArray savedClips = TimelineJson::clips(timelineWidget->timeline());
    TimelineWidget restoredTimeline;
    require(restoredTimeline.loadClips(savedClips),
            "Saved timeline clips could not be restored.");
    require(TimelineJson::clips(restoredTimeline.timeline()) == savedClips,
            "Restored timeline clips did not preserve their timing data.");

    TimelineWidget separatedTimeline;
    const QString videoPath = temporaryDirectory.filePath(
        QStringLiteral("video-with-audio.mp4"));
    separatedTimeline.registerVideoMedia(videoPath, FrameRate(0, 1), 0);
    QAbstractScrollArea* separatedScroll =
        separatedTimeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    require(separatedScroll && separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")),
            "The separate audio/video timeline was not created.");
    dropMedia(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), videoPath, 20, 0);
    const TimelineClip* separatedVideo = nullptr;
    const TimelineClip* separatedAudio = nullptr;
    for (const TimelineClip& clip : separatedTimeline.clips()) {
        if (clip.trackId == fxtest::FirstVideoTrack) {
            separatedVideo = &clip;
        } else if (clip.trackId == fxtest::FirstAudioTrack) {
            separatedAudio = &clip;
        }
    }
    require(separatedVideo && !separatedAudio &&
                separatedVideo->durationFrames == 120,
            "The video clip did not wait for its media metadata.");
    separatedTimeline.registerVideoMedia(videoPath, FrameRate(24, 1), 72, true);
    separatedVideo = nullptr;
    separatedAudio = nullptr;
    for (const TimelineClip& clip : separatedTimeline.clips()) {
        if (clip.trackId == fxtest::FirstVideoTrack) {
            separatedVideo = &clip;
        } else if (clip.trackId == fxtest::FirstAudioTrack) {
            separatedAudio = &clip;
        }
    }
    require(separatedVideo && separatedAudio &&
                separatedVideo->durationFrames == 72 &&
                separatedAudio->durationFrames == 72 &&
                separatedVideo->linkGroupId > 0 &&
                separatedVideo->linkGroupId == separatedAudio->linkGroupId,
            "Loaded media metadata did not clamp and align the separate tracks.");
    require(separatedVideo->startFrame == separatedAudio->startFrame,
            "The separated video and audio clips are not aligned.");
    separatedTimeline.registerVideoMedia(videoPath, FrameRate(24, 1), 72, true);
    require(separatedTimeline.clips().size() == 2,
            "Refreshing video metadata duplicated the companion audio clip.");
    QPushButton* linkedEditing =
        separatedTimeline.findChild<QPushButton*>(QStringLiteral("timelineLink"));
    QPushButton* separatedCut =
        separatedTimeline.findChild<QPushButton*>(QStringLiteral("timelineCut"));
    QPushButton* selectTool =
        separatedTimeline.findChild<QPushButton*>(QStringLiteral("timelineSelect"));
    require(linkedEditing && linkedEditing->isChecked() &&
                !linkedEditing->icon().pixmap(QSize(20, 20)).isNull() &&
                separatedCut && selectTool,
            "Linked audio/video editing was not enabled by default.");
    const QPoint cutPosition(TimelineOriginX + 30 * PixelsPerFrame,
                             TrackTop + TrackHeight / 2);
    QTest::mouseClick(separatedCut, Qt::LeftButton);
    moveMouse(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), cutPosition);
    require(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas"))->toolTip() ==
                QStringLiteral("Cut at 00:00:01:06"),
            "The cut preview did not show the frame time in its tooltip.");
    QTest::mouseClick(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), Qt::LeftButton, Qt::NoModifier,
                      cutPosition);
    QLabel* separatedFrameLabel = frameLabel(&separatedTimeline);
    require(separatedFrameLabel, "The linked timeline has no frame counter.");
    require(separatedTimeline.clips().size() == 4 &&
                currentFrame(separatedFrameLabel) == 30,
            "The linked cut did not split both tracks at the playhead.");
    const TimelineClip* splitVideo = nullptr;
    const TimelineClip* splitAudio = nullptr;
    for (const TimelineClip& clip : separatedTimeline.clips()) {
        if (clip.trackId == fxtest::FirstVideoTrack &&
            clip.startFrame == 30) {
            splitVideo = &clip;
        } else if (clip.trackId == fxtest::FirstAudioTrack &&
                   clip.startFrame == 30) {
            splitAudio = &clip;
        }
    }
    require(splitVideo && splitAudio &&
                splitVideo->sourceStartFrame == 10 &&
                splitAudio->sourceStartFrame == 10 &&
                splitVideo->linkGroupId > 0 &&
                splitVideo->linkGroupId == splitAudio->linkGroupId,
            "The linked audio/video segments lost their source offset at the cut.");

    QTest::mouseClick(linkedEditing, Qt::LeftButton);
    const QPoint unlinkedCutPosition(TimelineOriginX + 50 * PixelsPerFrame,
                                     TrackTop + TrackHeight / 2);
    QTest::mouseMove(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), unlinkedCutPosition);
    QTest::mouseClick(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), Qt::LeftButton, Qt::NoModifier,
                      unlinkedCutPosition);
    require(separatedTimeline.clips().size() == 5,
            "Disabling linked editing still split the companion track.");
    QTest::mouseClick(linkedEditing, Qt::LeftButton);
    const QPoint relinkedCutPosition(
        TimelineOriginX + 60 * PixelsPerFrame,
        TrackTop + FirstAudioRow * TrackHeight + TrackHeight / 2);
    QTest::mouseMove(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), relinkedCutPosition);
    QTest::mouseClick(separatedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), Qt::LeftButton, Qt::NoModifier,
                      relinkedCutPosition);
    require(separatedTimeline.clips().size() == 7,
            "Linked editing did not resume after being disabled and re-enabled.");

    const QJsonArray linkedClips = TimelineJson::clips(separatedTimeline.timeline());
    TimelineWidget reloadedLinkedTimeline;
    require(reloadedLinkedTimeline.loadClips(linkedClips),
            "Could not reload linked clip metadata.");
    int persistedLinkGroup = 0;
    for (const TimelineClip& clip : reloadedLinkedTimeline.clips()) {
        if (clip.linkGroupId > 0) {
            if (persistedLinkGroup == 0) {
                persistedLinkGroup = clip.linkGroupId;
            } else {
                require(clip.linkGroupId == persistedLinkGroup,
                        "Linked clip groups did not survive project reload.");
            }
        }
    }

    require(separatedCut->isChecked() && !selectTool->isChecked(),
            "Selecting the cut tool did not provide active-state feedback.");
    QTest::mouseClick(selectTool, Qt::LeftButton);
    require(!separatedCut->isChecked() && selectTool->isChecked(),
            "Selecting another tool did not deactivate the scissors tool.");

    std::vector<TimelineClip> audioAtCut;
    separatedTimeline.setAudioPlaybackHandler(
        [&audioAtCut](const std::vector<TimelineClip>& clips, int, bool playing) {
            if (playing) {
                audioAtCut = clips;
            }
        });
    separatedTimeline.togglePlayback();
    require(audioAtCut.size() == 1 && audioAtCut.front().sourceStartFrame == 40,
            "Audio playback did not resume from the cut segment's source offset.");
    separatedTimeline.stopAndReset();

    TimelineWidget boundedTimeline;
    const QString boundedVideoPath = temporaryDirectory.filePath(
        QStringLiteral("bounded-video.mp4"));
    boundedTimeline.registerVideoMedia(boundedVideoPath, FrameRate(24, 1), 72);
    QAbstractScrollArea* boundedScroll = boundedTimeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    require(boundedScroll && boundedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")),
            "The source-boundary timeline was not created.");
    dropMedia(boundedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")), boundedVideoPath, 20, 0);
    const TimelineClip boundedClip = boundedTimeline.clips().front();
    QWidget* boundedCanvas = boundedScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    const int clipStartX = TimelineOriginX + boundedClip.startFrame * PixelsPerFrame;
    const int clipEndX = TimelineOriginX + boundedClip.endFrame() * PixelsPerFrame;
    const int clipY = TrackTop + TrackHeight / 2;
    QTest::mousePress(boundedCanvas, Qt::LeftButton, Qt::NoModifier,
                      QPoint(clipStartX, clipY));
    QTest::mouseMove(boundedCanvas,
                     QPoint(TimelineOriginX + 10 * PixelsPerFrame, clipY), 20);
    QTest::mouseRelease(boundedCanvas, Qt::LeftButton, Qt::NoModifier,
                        QPoint(TimelineOriginX + 10 * PixelsPerFrame, clipY));
    QTest::mousePress(boundedCanvas, Qt::LeftButton, Qt::NoModifier,
                      QPoint(clipEndX, clipY));
    QTest::mouseMove(boundedCanvas,
                     QPoint(TimelineOriginX + 110 * PixelsPerFrame, clipY), 20);
    QTest::mouseRelease(boundedCanvas, Qt::LeftButton, Qt::NoModifier,
                        QPoint(TimelineOriginX + 110 * PixelsPerFrame, clipY));
    require(boundedTimeline.clips().front().sourceStartFrame == 0 &&
                boundedTimeline.clips().front().durationFrames == boundedClip.durationFrames,
            "Trimming extended beyond the source video's start or end.");

    TimelineWidget linkedTrimTimeline;
    const QString linkedTrimPath =
        temporaryDirectory.filePath(QStringLiteral("linked-trim.mp4"));
    linkedTrimTimeline.registerVideoMedia(linkedTrimPath, FrameRate(24, 1), 72, true);
    QAbstractScrollArea* linkedTrimScroll =
        linkedTrimTimeline.findChild<QAbstractScrollArea*>(QStringLiteral("timelineScrollArea"));
    require(linkedTrimScroll && linkedTrimScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas")),
            "The linked trim timeline was not created.");
    QWidget* linkedTrimCanvas = linkedTrimScroll->findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    dropMedia(linkedTrimCanvas, linkedTrimPath, 20, 0);
    require(linkedTrimTimeline.clips().size() == 2,
            "The video did not create its linked audio clip.");
    const int linkedTrimEnd = linkedTrimTimeline.clips().front().endFrame();
    const int linkedTrimY = TrackTop + TrackHeight / 2;
    int previewUpdates = 0;
    linkedTrimTimeline.setFrameChangedHandler(
        [&previewUpdates](const QImage&, int, bool) { ++previewUpdates; });
    const int previewUpdatesBeforeTrim = previewUpdates;
    QTest::mousePress(linkedTrimCanvas, Qt::LeftButton, Qt::NoModifier,
                      QPoint(TimelineOriginX + linkedTrimEnd * PixelsPerFrame,
                             linkedTrimY));
    QTest::mouseMove(linkedTrimCanvas,
                     QPoint(TimelineOriginX + 80 * PixelsPerFrame, linkedTrimY), 20);
    require(previewUpdates == previewUpdatesBeforeTrim,
            "Trimming caused unnecessary video frame updates.");
    QTest::mouseRelease(linkedTrimCanvas, Qt::LeftButton, Qt::NoModifier,
                        QPoint(TimelineOriginX + 80 * PixelsPerFrame, linkedTrimY));
    require(linkedTrimTimeline.clips().size() == 2,
            "Trimming linked video added cuts to its audio clip.");
    require(linkedTrimTimeline.clips()[0].durationFrames == 60 &&
                linkedTrimTimeline.clips()[1].durationFrames == 60,
            "Linked video and audio were not trimmed together.");
    require(previewUpdates == previewUpdatesBeforeTrim + 1,
            "The end of a trim did not update the picture exactly once.");

    TimelineWidget bufferedTimeline;
    const QString bufferedVideoPath =
        temporaryDirectory.filePath(QStringLiteral("buffered.mp4"));
    bufferedTimeline.registerVideoMedia(bufferedVideoPath, FrameRate(24, 1), 72);
    QJsonObject videoClip;
    videoClip.insert(QStringLiteral("source"), bufferedVideoPath);
    videoClip.insert(QStringLiteral("trackId"), fxtest::FirstVideoTrack);
    videoClip.insert(QStringLiteral("startFrame"), 0);
    videoClip.insert(QStringLiteral("durationFrames"), 72);
    videoClip.insert(QStringLiteral("sourceStartFrame"), 0);
    require(bufferedTimeline.loadClips(QJsonArray{videoClip}),
            "Could not create a video clip for the buffering test.");
    int playRequests = 0;
    bufferedTimeline.setVideoPlaybackHandler(
        [&playRequests](const QString& path, const TimelineWidget::SourceFrameRequest&, bool playing) {
            if (!path.isEmpty() && playing) {
                ++playRequests;
            }
        });
    QLabel* bufferedFrameCounter = frameLabel(&bufferedTimeline);
    require(bufferedFrameCounter, "Buffering test has no frame counter.");
    bufferedTimeline.togglePlayback();
    QTest::qWait(120);
    require(playRequests > 0, "Video playback was not requested.");
    require(currentFrame(bufferedFrameCounter) == 0,
            "The playhead advanced before the first video frame was buffered.");
    bufferedTimeline.setVideoPlaybackReady(true);
    QTest::qWait(100);
    require(currentFrame(bufferedFrameCounter) > 0,
            "The playhead did not start after the first video frame was buffered.");
    bufferedTimeline.stopAndReset();

    // The playhead follows the installed master clock (the audio mixer in
    // the application), not the sampling timer.
    class ManualClock final : public PlaybackClock {
    public:
        void prepare(const std::vector<TimelineClip>& audioClips) override {
            preparedAudioClips = audioClips.size();
        }
        void start(qint64 positionUs, double playbackSpeed) override {
            speed = playbackSpeed;
            ++starts;
            startUs = positionUs;
            nowUs = positionUs;
            running = true;
        }
        void stop() override { running = false; }
        qint64 positionUs() override { return nowUs; }
        bool isAudioMaster() const override { return running; }

        std::size_t preparedAudioClips = 0;
        int starts = 0;
        double speed = 0.0;
        qint64 startUs = -1;
        qint64 nowUs = 0;
        bool running = false;
    };
    ManualClock manualClock;
    TimelineWidget clockTimeline;
    clockTimeline.setPlaybackClock(&manualClock);
    clockTimeline.registerImageMedia(imagePath, sourceImage);
    const QString clockAudioPath = temporaryDirectory.filePath(QStringLiteral("clock.wav"));
    clockTimeline.registerAudioMedia(clockAudioPath, 5000);
    QJsonObject stillClip;
    stillClip.insert(QStringLiteral("source"), imagePath);
    stillClip.insert(QStringLiteral("trackId"), fxtest::FirstVideoTrack);
    stillClip.insert(QStringLiteral("startFrame"), 0);
    stillClip.insert(QStringLiteral("durationFrames"), 96);
    stillClip.insert(QStringLiteral("sourceStartFrame"), 0);
    QJsonObject clockAudioClip;
    clockAudioClip.insert(QStringLiteral("source"), clockAudioPath);
    clockAudioClip.insert(QStringLiteral("trackId"), fxtest::FirstAudioTrack);
    clockAudioClip.insert(QStringLiteral("startFrame"), 0);
    clockAudioClip.insert(QStringLiteral("durationFrames"), 96);
    clockAudioClip.insert(QStringLiteral("sourceStartFrame"), 0);
    require(clockTimeline.loadClips(QJsonArray{stillClip, clockAudioClip}),
            "Could not create clips for the master clock test.");
    QLabel* clockFrameCounter = frameLabel(&clockTimeline);
    require(clockFrameCounter, "Master clock test has no frame counter.");
    clockTimeline.togglePlayback();
    require(manualClock.starts == 1 && manualClock.startUs == 0 &&
                manualClock.preparedAudioClips == 1,
            "Playback did not start the master clock with the audio clips.");
    require(clockTimeline.isAudioClockMaster(),
            "The timeline did not report the audio clock as master.");
    QTest::qWait(80);
    require(currentFrame(clockFrameCounter) == 0,
            "The playhead advanced although the master clock stood still.");
    manualClock.nowUs = PlaybackClock::frameToUs(30, FrameRate(24, 1));
    QTest::qWait(60);
    require(currentFrame(clockFrameCounter) == 30,
            "The playhead does not follow the master clock position.");
    manualClock.nowUs = PlaybackClock::frameToUs(30, FrameRate(24, 1)) + 41000;
    QTest::qWait(40);
    require(currentFrame(clockFrameCounter) == 30,
            "The playhead advanced before the clock reached the next frame.");
    clockTimeline.stepFrames(10);
    require(!manualClock.running, "Stepping did not stop the master clock.");
    clockTimeline.togglePlayback();
    require(manualClock.starts == 2 &&
                manualClock.startUs == PlaybackClock::frameToUs(40, FrameRate(24, 1)),
            "Restarting playback did not re-anchor the master clock at the playhead.");
    require(PlaybackClock::usToFrame(PlaybackClock::frameToUs(40, FrameRate(24, 1)), FrameRate(24, 1)) == 40,
            "Frame/µs conversion is not exact.");
    // Held by the host (it waits for an analysis): the playback stays on,
    // clock and playhead stand still, and it goes on from the same frame.
    const int startsBefore = manualClock.starts;
    clockTimeline.setPlaybackHeld(true);
    require(clockTimeline.isPlaybackHeld() && !manualClock.running,
            "Holding the playback did not stop the master clock.");
    manualClock.nowUs = PlaybackClock::frameToUs(60, FrameRate(24, 1));
    clockTimeline.setVideoPlaybackReady(true);
    QTest::qWait(60);
    require(currentFrame(clockFrameCounter) == 40 && !manualClock.running, "A held playback moved on.");
    clockTimeline.setPlaybackHeld(false);
    require(manualClock.running && manualClock.starts == startsBefore + 1 &&
                manualClock.startUs == PlaybackClock::frameToUs(40, FrameRate(24, 1)),
            "The playback did not go on from the held frame.");
    clockTimeline.setPlaybackHeld(true);
    clockTimeline.togglePlayback();
    require(!clockTimeline.isPlaying() && !clockTimeline.isPlaybackHeld(), "Stopping did not end the hold.");
    clockTimeline.togglePlayback();
    clockTimeline.stopAndReset();
    require(!manualClock.running, "Stopping playback did not stop the master clock.");
    clockTimeline.setPlaybackClock(nullptr);

    // Timeline settings page: presets, bit depth and OCIO color spaces.
    SettingsDialog settingsDialog(nullptr, TimelineSettings());
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        settingsDialog.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-settings.png"));
        settingsDialog.findChild<QTabWidget*>()->setCurrentIndex(1);
        settingsDialog.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-shortcuts.png"));
        settingsDialog.findChild<QTabWidget*>()->setCurrentIndex(0);
    }
    auto* presetCombo =
        settingsDialog.findChild<QComboBox*>(QStringLiteral("timelineResolutionPreset"));
    auto* bitDepthCombo =
        settingsDialog.findChild<QComboBox*>(QStringLiteral("timelineBitDepth"));
    auto* workingCombo =
        settingsDialog.findChild<QComboBox*>(QStringLiteral("timelineWorkingColorSpace"));
    auto* viewCombo = settingsDialog.findChild<QComboBox*>(QStringLiteral("timelineView"));
    require(presetCombo && bitDepthCombo && workingCombo && viewCombo,
            "The timeline settings page is incomplete.");
    {
        // Memory page: shows what it is given, "Save" hands it back, and
        // QSettings keep it; nonsense there falls back to the defaults.
        SettingsDialog dialog(nullptr, TimelineSettings());
        MemorySettings memory;
        memory.hostPercent = 45;
        memory.spill = false;
        memory.scratchDirectory = QStringLiteral("C:/scratch");
        memory.scratchGigabytes = 200;
        memory.exportGigabytes = 8;
        memory.partMinutes = 5;
        memory.mostTries = 7;
        dialog.setMemorySettings(memory);
        auto* percent = dialog.findChild<QSpinBox*>(QStringLiteral("memoryHostPercent"));
        auto* spill = dialog.findChild<QCheckBox*>(QStringLiteral("memorySpill"));
        auto* folder = dialog.findChild<QLineEdit*>(QStringLiteral("memoryScratchDirectory"));
        require(percent && spill && folder, "The memory settings page is incomplete.");
        // The folder also holds baked simulations: it can be chosen without spilling.
        auto* limit = dialog.findChild<QSpinBox*>(QStringLiteral("memoryScratchLimit"));
        require(percent->value() == 45 && !spill->isChecked() && folder->isEnabled() && limit && !limit->isEnabled(),
                "The memory page does not show its settings.");
        auto* exports = dialog.findChild<QSpinBox*>(QStringLiteral("memoryExportLimit"));
        auto* minutes = dialog.findChild<QSpinBox*>(QStringLiteral("memoryPartMinutes"));
        auto* tries = dialog.findChild<QSpinBox*>(QStringLiteral("memoryMostTries"));
        require(exports && minutes && tries && exports->value() == 8 && minutes->value() == 5 && tries->value() == 7, "The memory page does not show the limits of an export.");
        if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
            minutes->parentWidget()->parentWidget()->grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-memory.png"));
        }
        percent->setValue(70);
        spill->setChecked(true);
        require(dialog.memorySettings() == memory, "The memory settings changed before they were saved.");
        const QTemporaryDir directory;
        QSettings file(directory.filePath(QStringLiteral("memory.ini")), QSettings::IniFormat);
        memory.save(file);
        require(MemorySettings::load(file) == memory, "The memory settings were not kept.");
        file.setValue(QStringLiteral("memory/hostPercent"), QStringLiteral("much"));
        file.setValue(QStringLiteral("memory/scratchGigabytes"), -5);
        file.setValue(QStringLiteral("memory/partMinutes"), 1000);
        file.setValue(QStringLiteral("memory/mostTries"), 0);
        const MemorySettings repaired = MemorySettings::load(file);
        require(repaired.hostPercent == 60 && repaired.scratchGigabytes == 1 && repaired.partMinutes == 60 && repaired.mostTries == 1, "Invalid memory settings were taken.");
    }
    // Fixed resolutions: presets only, no free width/height entry.
    require(!settingsDialog.findChild<QSpinBox*>(QStringLiteral("timelineWidth")) &&
                presetCombo->count() ==
                    static_cast<int>(TimelineSettings::resolutionPresets().size()),
            "The timeline settings still offer a free resolution.");
    require(presetCombo->currentData().toSize() == QSize(1920, 1080),
            "The timeline settings do not default to Full HD.");
    presetCombo->setCurrentIndex(presetCombo->findText(QStringLiteral("UHD 4K"),
                                                       Qt::MatchStartsWith));
    require(presetCombo->currentData().toSize() == QSize(3840, 2160),
            "Selecting the UHD preset did not set the resolution.");
    {
        // A project with a non-preset size keeps it as a fixed entry.
        TimelineSettings legacy;
        legacy.resolution = QSize(2000, 1000);
        TimelineSettingsPage legacyPage(legacy);
        require(legacyPage.settings().resolution == QSize(2000, 1000),
                "A project resolution outside the presets was changed.");
    }
    bitDepthCombo->setCurrentIndex(bitDepthCombo->findData(QStringLiteral("half16")));
    require(workingCombo->count() > 1 && viewCombo->count() > 0,
            "No color spaces or views are offered.");
#ifdef FX_WITH_OCIO
    require(ColorManagement::instance().isOcioAvailable(),
            "OpenColorIO did not load a config.");
    require(workingCombo->findText(QStringLiteral("ACEScg")) >= 0,
            "The OCIO config does not offer ACEScg.");
    // Default chain (sRGB texture -> working -> sRGB display, untone-mapped)
    // must leave sRGB media visually unchanged.
    QImage colorProbe(4, 4, QImage::Format_RGB32);
    colorProbe.fill(QColor(200, 100, 50));
    const QImage managed = ColorManagement::instance().apply(colorProbe, {});
    const QColor managedColor = managed.pixelColor(1, 1);
    require(std::abs(managedColor.red() - 200) <= 2 &&
                std::abs(managedColor.green() - 100) <= 2 &&
                std::abs(managedColor.blue() - 50) <= 2,
            "The default OCIO viewer transform changes sRGB media.");

    // Colour pipeline: input -> working -> output, unclamped in between.
    ColorTransformRequest toneMapped = ColorManagement::instance().resolved({});
    for (const QString& view : ColorManagement::instance().views(toneMapped.display)) {
        if (view != toneMapped.view) {
            toneMapped.view = view;
            break;
        }
    }
    toneMapped.floatPrecision = true;
    const ColorManagement& color = ColorManagement::instance();
    // Stages compose to the complete transform.
    QImage lutProbe(1, 1, QImage::Format_RGB32);
    lutProbe.fill(QColor(180, 90, 45));
    const QColor cpuColor = color.apply(lutProbe, toneMapped).pixelColor(0, 0);
    const QColor staged =
        color.toOutput(color.toWorking(lutProbe, toneMapped), toneMapped, false).pixelColor(0, 0);
    require(std::abs(staged.red() - cpuColor.red()) <= 1 &&
                std::abs(staged.green() - cpuColor.green()) <= 1 &&
                std::abs(staged.blue() - cpuColor.blue()) <= 1,
            "toWorking + toOutput differ from the complete transform.");
    // The working space is float and not clipped: a scene-linear input of
    // 4.0 stays far above 1.0 and the tone-mapping view shows it brighter.
    ColorTransformRequest linearInput = toneMapped;
    for (const QString& space : color.colorSpaces()) {
        if (color.isLinear(space)) {
            linearInput.inputColorSpace = space;
            break;
        }
    }
    require(color.isLinear(linearInput.inputColorSpace), "The config has no linear space.");
    QImage highlight(1, 1, QImage::Format_RGBA32FPx4);
    highlight.fill(QColor::fromRgbF(4.0F, 4.0F, 4.0F));
    QImage unity(1, 1, QImage::Format_RGBA32FPx4);
    unity.fill(QColor::fromRgbF(1.0F, 1.0F, 1.0F));
    const QImage workingHighlight = color.toWorking(highlight, linearInput);
    require(workingHighlight.pixelColor(0, 0).redF() > 2.0F,
            "The working space clipped a highlight at 1.0.");
    const float highlightOut =
        color.toOutput(workingHighlight, linearInput, false, nullptr, true).pixelColor(0, 0).redF();
    const float unityOut = color.toOutput(color.toWorking(unity, linearInput), linearInput,
                                          false, nullptr, true).pixelColor(0, 0).redF();
    require(highlightOut > unityOut + 0.01F, "The display transform clipped the highlight.");
    // Export to a target colour space instead of the display.
    ColorTransformRequest toTarget = linearInput;
    toTarget.outputColorSpace = linearInput.inputColorSpace;
    const float roundTrip =
        color.toOutput(workingHighlight, toTarget, false, nullptr, true).pixelColor(0, 0).redF();
    require(std::abs(roundTrip - 4.0F) < 0.01F,
            "Working -> target colour space did not round-trip the highlight.");

    // GPU form: two shaped stages; scene-linear stages use the log2 shaper,
    // whose lattice covers values far above 1.0.
    const ColorPipelineLuts luts = color.bakePipeline(linearInput, 33);
    require(luts.toOutput && luts.toOutput->isValid() && luts.toOutput->size == 33,
            "The display stage did not bake.");
    const ColorLutShaper& shaper = luts.toOutput->shaper;
    require(color.isLinear(linearInput.workingColorSpace)
                ? shaper.kind == ColorLutShaper::Kind::Log2 && shaper.decode(1.0F) > 100.0F
                : shaper.kind == ColorLutShaper::Kind::Linear,
            "The display stage has the wrong shaper.");
    require(std::abs(shaper.decode(shaper.encode(4.0F)) - 4.0F) < 1e-3F, "Shaper round trip.");
    const std::size_t last = static_cast<std::size_t>(33) * 33 * 33 - 1;
    const std::size_t nodeOne = static_cast<std::size_t>(
        std::lround(shaper.encode(1.0F) * 32.0F)) * (1 + 33 + 33 * 33);
    require(luts.toOutput->rgb[last * 3] > luts.toOutput->rgb[nodeOne * 3] + 0.01F,
            "The display LUT holds no highlights above 1.0.");
    require(luts.toWorking && luts.toWorking->shaper.kind == ColorLutShaper::Kind::Log2,
            "A linear input stage must use the log2 shaper.");
    const ColorPipelineLuts identity = color.bakePipeline(ColorTransformRequest{
        linearInput.workingColorSpace, linearInput.workingColorSpace, linearInput.display,
        linearInput.view, linearInput.workingColorSpace});
    require(identity.isIdentity(), "Identity stages must be skipped (null).");
#endif
    auto* settingsButtons = settingsDialog.findChild<QDialogButtonBox*>();
    require(settingsButtons, "The settings dialog has no buttons.");
    settingsButtons->button(QDialogButtonBox::Save)->click();
    require(settingsDialog.result() == QDialog::Accepted,
            "Saving valid timeline settings was rejected.");
    const TimelineSettings acceptedSettings = settingsDialog.timelineSettings();
    require(acceptedSettings.resolution == QSize(3840, 2160) &&
                acceptedSettings.bitDepth == TimelineBitDepth::Half16 &&
                acceptedSettings.workingColorSpace.isEmpty(),
            "The settings dialog did not return the edited timeline settings, or fixed the default colours.");
    require(timelineSettingsSummary(acceptedSettings).startsWith(QStringLiteral("3840 × 2160")),
            "The timeline format summary is wrong.");

    // Export options: codec-fixed bit depth is locked, orientation swaps.
    VideoExportOptionsDialog exportOptions(QString(), QSize(3840, 2160));
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        exportOptions.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-export.png"));
    }
    auto* exportCodec = exportOptions.findChild<QComboBox*>(QStringLiteral("exportCodec"));
    auto* exportContainer =
        exportOptions.findChild<QComboBox*>(QStringLiteral("exportContainer"));
    auto* exportBits = exportOptions.findChild<QComboBox*>(QStringLiteral("exportBitDepth"));
    auto* exportPreset =
        exportOptions.findChild<QComboBox*>(QStringLiteral("exportResolutionPreset"));
    auto* exportSize = exportOptions.findChild<QLabel*>(QStringLiteral("exportSize"));
    auto* portrait = exportOptions.findChild<QAbstractButton*>(QStringLiteral("exportPortrait"));
    auto* square = exportOptions.findChild<QAbstractButton*>(QStringLiteral("exportSquare"));
    auto* landscape =
        exportOptions.findChild<QAbstractButton*>(QStringLiteral("exportLandscape"));
    require(exportCodec && exportContainer && exportBits && exportPreset && exportSize &&
                portrait && square && landscape,
            "The export options dialog is incomplete.");
    require(!exportOptions.findChild<QSpinBox*>(QStringLiteral("exportWidth")),
            "The export dialog still offers a free resolution.");
    require(exportOptions.format().resolution == QSize(3840, 2160) &&
                exportPreset->currentIndex() == 0 && landscape->isChecked(),
            "The export does not default to the timeline resolution.");
    {
        // Written in parts: how many, or as Yosu likes; not for pictures, which are files anyway.
        auto* inParts = exportOptions.findChild<QCheckBox*>(QStringLiteral("exportInParts"));
        auto* parts = exportOptions.findChild<QSpinBox*>(QStringLiteral("exportParts"));
        require(inParts && parts && inParts->isChecked() && exportOptions.inParts() && exportOptions.parts() == 0, "An export is not saved in parts by itself.");
        parts->setValue(24);
        require(exportOptions.parts() == 24 && parts->maximum() == 99, "The number of parts is not taken.");
        inParts->setChecked(false);
        require(!exportOptions.inParts() && !parts->isEnabled(), "Parts cannot be switched off.");
        inParts->setChecked(true);
        const int before = exportCodec->currentIndex();
        if (const int pictures = exportCodec->findData(exportCodecSpec(ExportCodec::OpenExr).id); pictures >= 0) {
            exportCodec->setCurrentIndex(pictures);
            require(!exportOptions.inParts() && !inParts->isEnabled(), "Pictures would be written in parts.");
            exportCodec->setCurrentIndex(before);
        }
        require(exportOptions.inParts(), "Parts do not come back with a video.");
    }
    exportCodec->setCurrentIndex(exportCodec->findData(QStringLiteral("prores422hq")));
    require(!exportBits->isEnabled() && exportBits->count() == 1 &&
                exportBits->currentData().toInt() == 10 && exportContainer->count() == 2 &&
                exportContainer->findData(QStringLiteral("mxf")) == 1,
            "ProRes 422 HQ must lock 10 bit and offer .mov and .mxf.");
    require(exportOptions.format().bitDepth == 10 &&
                exportOptions.format().container == QStringLiteral("mov"),
            "The ProRes export format is not codec-fixed.");
    exportCodec->setCurrentIndex(exportCodec->findData(QStringLiteral("ffv1")));
    require(exportBits->isEnabled() && exportBits->count() == 4,
            "FFV1 must offer a choice of bit depths.");
    exportBits->setCurrentIndex(exportBits->findData(12));
    portrait->click();
    require(exportOptions.format().resolution == QSize(2160, 3840) &&
                exportSize->text().startsWith(QStringLiteral("2160 × 3840")) &&
                portrait->isChecked(),
            "Portrait did not swap the export resolution.");
    square->click();
    require(exportOptions.format().resolution == QSize(2160, 2160),
            "Square did not use the short side.");
    landscape->click();
    require(exportOptions.format().resolution == QSize(3840, 2160),
            "Landscape after square did not restore the fixed preset.");
    exportPreset->setCurrentIndex(exportPreset->findData(QStringLiteral("vertical1080")) >= 0
                                      ? exportPreset->findData(QStringLiteral("vertical1080"))
                                      : 0);
    const ExportFormat ffv1Format = exportOptions.format();
    require(ffv1Format.codec == ExportCodec::FFV1 && ffv1Format.bitDepth == 12 &&
                ffv1Format.container == QStringLiteral("mkv"),
            "The FFV1 export format lost its bit depth or container.");
    // Alpha follows the codec like the bit depth: locked off where the codec
    // has no alpha channel, kept where it has one.
    auto* exportAlpha = exportOptions.findChild<QCheckBox*>(QStringLiteral("exportAlpha"));
    require(exportAlpha && exportAlpha->isEnabled(), "FFV1 must offer an alpha channel.");
    exportAlpha->setChecked(true);
    require(exportOptions.format().alpha, "The FFV1 export lost its alpha option.");
    exportCodec->setCurrentIndex(exportCodec->findData(QStringLiteral("prores4444")));
    require(exportAlpha->isEnabled() && exportOptions.format().alpha,
            "ProRes 4444 must keep the alpha channel.");
    exportCodec->setCurrentIndex(exportCodec->findData(QStringLiteral("prores422hq")));
    require(exportOptions.format().bitDepth == 10,
            "Switching back to ProRes did not restore its fixed 10 bit.");
    require(!exportAlpha->isEnabled() && !exportAlpha->isChecked() &&
                !exportOptions.format().alpha && !exportAlpha->toolTip().isEmpty(),
            "ProRes 422 HQ must lock the alpha channel off and explain why.");

    // The audio stream: codecs of the container, the project layout or its
    // downmix, and a word where the codec cannot hold the project.
    auto* exportAudio = exportOptions.findChild<QComboBox*>(QStringLiteral("exportAudioCodec"));
    auto* exportLayout = exportOptions.findChild<QComboBox*>(QStringLiteral("exportAudioLayout"));
    auto* exportNote = exportOptions.findChild<QLabel*>(QStringLiteral("exportAudioNote"));
    require(exportAudio && exportLayout && exportNote, "The export dialog has no audio options.");
    require(exportOptions.format().audio == ExportAudio{} && !exportLayout->isEnabled(),
            "A stereo project must be exported as 24 bit stereo PCM in MOV.");
    exportOptions.setProjectLayout(SpeakerLayout::Surround91);
    require(exportOptions.format().audio.layout == SpeakerLayout::Surround91 && exportLayout->count() == 2,
            "The project layout is not preselected.");
    exportLayout->setCurrentIndex(1);
    exportAudio->setCurrentIndex(exportAudio->findData(static_cast<int>(ExportAudioCodec::PcmFloat)));
    require((exportOptions.format().audio == ExportAudio{ExportAudioCodec::PcmFloat, SpeakerLayout::Stereo}),
            "Another codec must keep the stereo downmix.");
    exportLayout->setCurrentIndex(0);
    exportContainer->setCurrentIndex(exportContainer->findData(QStringLiteral("mxf")));
    require((exportOptions.format().audio == ExportAudio{ExportAudioCodec::Pcm24, SpeakerLayout::Surround91}) &&
                exportNote->text().contains(QStringLiteral("Lw Rw")),
            "MXF must write 24 bit PCM and name the channel order.");
    exportCodec->setCurrentIndex(exportCodec->findData(QStringLiteral("hevc")));
    require((exportOptions.format().audio == ExportAudio{ExportAudioCodec::Aac, SpeakerLayout::Stereo}) &&
                exportNote->text().contains(QStringLiteral("9.1")),
            "MP4 cannot hold 9.1 and must say so.");
    exportOptions.setProjectLayout(SpeakerLayout::Surround51);
    require(exportOptions.format().audio.layout == SpeakerLayout::Surround51 && exportNote->text().isEmpty(),
            "AAC must hold 5.1.");
    if (qEnvironmentVariableIsSet("FX_UI_GRAB")) {
        exportOptions.grab().save(qEnvironmentVariable("FX_UI_GRAB") + QStringLiteral("-export-audio.png"));
    }

    const QString secondImagePath =
        temporaryDirectory.filePath(QStringLiteral("remove-from-project.png"));
    require(sourceImage.save(secondImagePath), "Could not create a second test image.");
    window.openImagePath(secondImagePath);
    QApplication::processEvents();
    QListWidget* mediaBin =
        window.findChild<QListWidget*>(QStringLiteral("projectMediaBin"));
    QLabel* inspectorFileName =
        window.findChild<QLabel*>(QStringLiteral("inspectorFileName"));
    QLabel* inspectorResolution =
        window.findChild<QLabel*>(QStringLiteral("inspectorResolution"));
    QLabel* inspectorFormat =
        window.findChild<QLabel*>(QStringLiteral("inspectorFormat"));
    require(mediaBin && mediaBin->count() == 2,
            "Imported media was not added to the project bin.");
    require(inspectorFileName && inspectorFileName->text() ==
                QStringLiteral("remove-from-project.png") &&
                inspectorResolution && inspectorResolution->text() ==
                    QStringLiteral("16 × 16") &&
                inspectorFormat && inspectorFormat->text() == QStringLiteral("PNG"),
            "The inspector did not show metadata for the selected media.");
    require(window.styleSheet().contains(QStringLiteral("#30343a")),
            "The menu palette does not provide readable foreground/background colors.");
    mediaBin->setFocus();
    QTest::keyClick(mediaBin, Qt::Key_Delete);
    QApplication::processEvents();
    require(mediaBin->count() == 1 && QFileInfo::exists(secondImagePath),
            "Delete did not remove the media from the project without deleting its file.");

    QTimer::singleShot(0, [] {
        auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (prompt) {
            prompt->button(QMessageBox::Discard)->click();
        }
    });
    window.close();
    return 0;
}
