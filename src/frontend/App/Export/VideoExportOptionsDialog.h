#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"
#include "backend/Export/Format/ExportFormat.h"

#include <QDialog>
#include <QSize>
#include <QString>
#include <QStringList>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QSpinBox;

// Collects codec, container, resolution/orientation, bit depth and the audio
// stream for an export. Codec rules come from ExportFormat: a codec-fixed bit depth is
// shown but cannot be changed, and format() always returns a normalized
// format.
class VideoExportOptionsDialog final : public QDialog {
public:
    VideoExportOptionsDialog(QString initialDirectory, QSize timelineResolution,
                             QWidget* parent = nullptr);

    // Preselects a format (normalized first); the resolution preset follows.
    void setFormat(const ExportFormat& format);
    ExportFormat format() const;
    // What the timeline is mixed in; offered beside its stereo downmix and
    // preselected where the audio codec carries it. Stereo until set.
    void setProjectLayout(SpeakerLayout layout);
    QString outputPath() const;
    // Written in parts, to go on after a stop; how many, 0 = as Yosu likes.
    bool inParts() const;
    int parts() const;
    // Output stage of the colour pipeline: empty = the viewer's display/view,
    // otherwise one of `colorSpaces` (the export target space).
    void setOutputColorSpaces(const QStringList& colorSpaces);
    void setOutputColorSpace(const QString& colorSpace);
    QString outputColorSpace() const;
    // Shown under the format, e.g. the OCIO display/view the export bakes in.
    void setColorSummary(const QString& summary);

protected:
    void accept() override;

private:
    void browseForOutput();
    void updateOutputExtension();
    void updateCodecControls();
    void updateEncoderInfo();
    void updateAudioCodecs();
    void updateAudioLayouts();
    void updateCaptions();
    void updateResolutionControls();
    void applyPreset();
    void setResolution(const QSize& size);
    QSize presetSize(const QString& id) const;
    void applyOrientation(int orientation);
    QSize currentResolution() const;

    QString initialDirectory_;
    QSize timelineResolution_;
    QComboBox* codecCombo_ = nullptr;
    QComboBox* containerCombo_ = nullptr;
    QComboBox* presetCombo_ = nullptr;
    QLabel* sizeLabel_ = nullptr;
    // Fixed resolution: a preset (or the timeline size) and an orientation.
    QSize baseResolution_;
    ExportOrientation orientation_ = ExportOrientation::Landscape;
    QButtonGroup* orientationGroup_ = nullptr;
    QComboBox* bitDepthCombo_ = nullptr;
    QLabel* chromaLabel_ = nullptr;
    QCheckBox* alphaCheck_ = nullptr;
    QFormLayout* form_ = nullptr;
    QComboBox* layersCombo_ = nullptr; // EXR only, as the next one
    QComboBox* compressionCombo_ = nullptr;
    QLabel* lockLabel_ = nullptr;
    SpeakerLayout projectLayout_ = SpeakerLayout::Stereo;
    // Last chosen codec; a container without it shows its own default.
    ExportAudioCodec audioChoice_ = ExportAudioCodec::Pcm24;
    QComboBox* audioCodecCombo_ = nullptr;
    QComboBox* audioLayoutCombo_ = nullptr;
    QComboBox* audioLoudnessCombo_ = nullptr;
    QLabel* audioNote_ = nullptr;
    QComboBox* captionsCombo_ = nullptr;
    QLabel* colorLabel_ = nullptr;
    QComboBox* outputColorCombo_ = nullptr;
    QLineEdit* outputPathEdit_ = nullptr;
    QCheckBox* partsCheck_ = nullptr;
    QSpinBox* partsSpin_ = nullptr;
    bool updating_ = false;
};
