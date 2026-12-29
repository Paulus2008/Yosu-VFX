#pragma once

#include "VideoEncoder.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/ImageIO/ImageSequence.h"

#include <vector>

// One OpenEXR file per frame (`shot.1001.exr`, `shot.1002.exr` ...): the
// picture and, if wanted, every layer (ExportLayer) in float or half,
// scene-linear, colours times alpha. The frame is read where the renderer left
// it (ExportPixelLayout::Model::Rgba); OpenEXR compresses its rows on several
// cores.
//
// A part per layer is written as soon as its picture is there, so memory does
// not grow with the layers. All layers in one part can only be written
// together: their pictures are held until the last one (heldFrames()).
//
// With ExportExr::Layers::Deep a file holds the samples of a frame instead
// (R G B A Z ZBack), at the size they have.
class ExrSequenceWriter final : public VideoEncoder {
public:
    // The number of the first frame, as sequences are counted in VFX.
    static constexpr int FirstNumber = 1001;

    // `colorSpace`: of the frames, noted in every file.
    explicit ExrSequenceWriter(QString colorSpace);
    ~ExrSequenceWriter() override;

    void setLayers(std::vector<ExportLayer> layers) override;
    // `path` names the sequence (ImageSequence::toWrite()).
    bool open(const QString& path, const ExportFormat& format, const FrameRate& frameRate, bool includeAudio,
              QString* error) override;
    std::optional<ExportPixelLayout> pixelLayout() const override;
    int heldFrames() const override;
    bool encodePlanes(const ExportPlanes& planes, qint64 frameIndex, std::function<void()> release,
                      QString* error) override;
    bool encodeVideoFrame(const QImage& image, qint64 frameIndex, QString* error) override;
    bool encodeDeep(const DeepImage& image, qint64 frameIndex, QString* error) override;
    bool finish(QString* error) override;
    void discard() override;
    QString encoderName() const override { return QStringLiteral("OpenEXR"); }

private:
    // A rendered layer; `release` gives its memory back.
    struct Picture {
        const float* rgba = nullptr;
        std::function<void()> release;
    };

    QString beginFile(qint64 frameIndex);
    bool take(Picture picture, qint64 frameIndex, QString* error);
    bool write(const std::vector<Picture>& pictures, std::size_t firstLayer, const std::string& path, std::string* reason);
    ExrPart partOf(std::size_t layer, const float* rgba) const;
    void releaseHeld();

    QString colorSpace_;
    std::vector<ExportLayer> layers_{ExportLayer{}};
    bool parts_ = false; // one per layer
    ImageSequence names_;
    ExportFormat format_;
    ExrWriteOptions options_;
    ExrWriter file_;
    std::size_t next_ = 0; // layer of the frame being written
    std::vector<Picture> held_;
    qint64 written_ = 0; // files 0 .. written_ - 1 are ours
};
