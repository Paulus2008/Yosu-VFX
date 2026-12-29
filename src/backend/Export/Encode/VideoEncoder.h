#pragma once

#include "backend/Captions/TimedText.h"
#include "backend/Export/Format/ExportFormat.h"
#include "backend/Export/Format/ExportLayer.h"
#include "backend/Export/Format/ExportPixelLayout.h"
#include "backend/Time/RationalTime.h"

#include <QImage>
#include <QString>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

struct DeepImage;

// What a file says about its picture beside the format.
struct ExportDelivery {
    // The code values that arrive: tags and Y'CbCr matrix of the stream.
    VideoSignal signal;
    // Of the first frame ("01:00:00:00", drop-frame "01:00:00;00"): a timecode track
    // in MOV, MP4 and MXF, a tag in MKV. Empty: none.
    QString timecode;
    // A subtitle stream (MP4, MOV, MKV); none without captions.
    TimedTexts captions;
    QString language; // of them, ISO 639-2
};

// Stage 3 of the export: takes finished frames in order and writes the file,
// or the files of a sequence. One thread.
class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;

    // Before open(): the GPU that renders (VulkanContext::deviceUuid()). An
    // encoder on that GPU then reads the frames from device memory.
    virtual void shareDevice(const std::array<std::uint8_t, 16>& /*uuid*/) {}
    // Before open(): with more than one, every frame comes as that many
    // pictures in this order, all with the same frameIndex.
    virtual void setLayers(std::vector<ExportLayer> /*layers*/) {}
    // Before open(); without it Rec.709 and no timecode.
    virtual void setDelivery(ExportDelivery /*delivery*/) {}
    // frameRate is exact (e.g. 24000/1001): frame n has the time n * den / num.
    virtual bool open(const QString& path, const ExportFormat& format, const FrameRate& frameRate,
                      bool includeAudio, QString* error) = 0;

    // After open(): the first frame it wants; those before are there from an export that stopped.
    virtual qint64 firstFrame() const { return 0; }
    // After open(): the samples encodePlanes() takes; none if only
    // encodeVideoFrame() works.
    virtual std::optional<ExportPixelLayout> pixelLayout() const = 0;
    // encodePlanes() expects ExportPlanes::sharedMemory instead of data.
    virtual bool readsDeviceMemory() const { return false; }
    // Frames the encoder may still read after encodePlanes() returned.
    virtual int heldFrames() const { return 0; }

    // Read in place; `release` is called exactly once, on any thread, when
    // the encoder is done with the memory.
    virtual bool encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release,
                              QString* error) = 0;
    // Any QImage; deep ones keep their precision up to that of the output.
    virtual bool encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) = 0;
    // Instead of a picture its samples (ExportExr::Layers::Deep).
    virtual bool encodeDeep(const DeepImage& /*image*/, qint64 /*frameIndex*/, QString* error) {
        *error = QStringLiteral("Not a deep format.");
        return false;
    }
    // Interleaved in the layout of the (normalized) format at 48 kHz, block
    // after block. Only after open() with includeAudio.
    virtual bool encodeAudioSamples(const float* /*samples*/, qint64 /*sampleCount*/, QString* /*error*/) { return true; }

    virtual bool finish(QString* error) = 0;
    // After a failure or a cancel: closes and removes what it has written.
    virtual void discard() = 0;
    virtual QString encoderName() const = 0; // for the user
};
