#include "TimelineSettings.h"

#include "backend/Time/TimeText.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QSettings>

namespace {

QString keyWidth() { return QStringLiteral("width"); }
QString keyHeight() { return QStringLiteral("height"); }
QString keyBitDepth() { return QStringLiteral("bitDepth"); }
QString keyInput() { return QStringLiteral("inputColorSpace"); }
QString keyWorking() { return QStringLiteral("workingColorSpace"); }
QString keyDisplay() { return QStringLiteral("display"); }
QString keyView() { return QStringLiteral("view"); }
QString keyFrameRate() { return QStringLiteral("frameRate"); }
QString keyConversion() { return QStringLiteral("frameRateConversion"); }
QString keyEffectsOnCanvas() { return QStringLiteral("effectsOnCanvas"); }
QString keySignalLimit() { return QStringLiteral("signalLimit"); }
QString keyStartTimecode() { return QStringLiteral("startTimecode"); }
QString keyDropFrame() { return QStringLiteral("dropFrame"); }

bool validDimension(int value) {
    return value >= TimelineSettings::MinimumDimension &&
           value <= TimelineSettings::MaximumDimension;
}

QString tr(const char* text) {
    return QCoreApplication::translate("TimelineSettings", text);
}

} // namespace

bool TimelineSettings::isValid() const noexcept {
    // Even dimensions: 4:2:x chroma subsampling in the encoders needs them.
    return frameRate.isValid() && validDimension(resolution.width()) && validDimension(resolution.height()) &&
           resolution.width() % 2 == 0 && resolution.height() % 2 == 0;
}

bool TimelineSettings::operator==(const TimelineSettings& other) const noexcept {
    return resolution == other.resolution && bitDepth == other.bitDepth &&
           inputColorSpace == other.inputColorSpace &&
           workingColorSpace == other.workingColorSpace &&
           display == other.display && view == other.view &&
           frameRate == other.frameRate && frameRateConversion == other.frameRateConversion &&
           effectsOnCanvas == other.effectsOnCanvas && signalLimit == other.signalLimit &&
           startTimecode == other.startTimecode && dropFrame == other.dropFrame;
}

QJsonObject TimelineSettings::toJson() const {
    QJsonObject object;
    object.insert(keyWidth(), resolution.width());
    object.insert(keyHeight(), resolution.height());
    object.insert(keyBitDepth(), bitDepthId(bitDepth));
    object.insert(keyInput(), inputColorSpace);
    object.insert(keyWorking(), workingColorSpace);
    object.insert(keyDisplay(), display);
    object.insert(keyView(), view);
    object.insert(keyFrameRate(), QString::fromStdString(frameRate.id()));
    object.insert(keyConversion(), QString::fromStdString(frameRateConversionId(frameRateConversion)));
    object.insert(keyEffectsOnCanvas(), effectsOnCanvas);
    object.insert(keySignalLimit(), signalLimitId(signalLimit));
    object.insert(keyStartTimecode(), startTimecode);
    object.insert(keyDropFrame(), dropFrame);
    return object;
}

TimelineSettings TimelineSettings::fromJson(const QJsonObject& object) {
    TimelineSettings settings;
    const int width = object.value(keyWidth()).toInt(settings.resolution.width());
    const int height = object.value(keyHeight()).toInt(settings.resolution.height());
    TimelineSettings candidate = settings;
    candidate.resolution = QSize(width, height);
    if (candidate.isValid()) {
        settings.resolution = candidate.resolution;
    }
    TimelineBitDepth depth = settings.bitDepth;
    if (bitDepthFromId(object.value(keyBitDepth()).toString(), &depth)) {
        settings.bitDepth = depth;
    }
    settings.inputColorSpace = object.value(keyInput()).toString();
    settings.workingColorSpace = object.value(keyWorking()).toString();
    settings.display = object.value(keyDisplay()).toString();
    settings.view = object.value(keyView()).toString();
    settings.frameRate = FrameRate::fromId(
        object.value(keyFrameRate()).toString().toStdString(), settings.frameRate);
    settings.frameRateConversion = frameRateConversionFromId(
        object.value(keyConversion()).toString().toStdString());
    settings.effectsOnCanvas = object.value(keyEffectsOnCanvas()).toBool(false);
    settings.signalLimit = signalLimitFromId(object.value(keySignalLimit()).toString());
    settings.dropFrame = object.value(keyDropFrame()).toBool(true);
    settings.startTimecode = TimecodeCount::of(settings.frameRate, settings.dropFrame, object.value(keyStartTimecode()).toString()).at(0);
    return settings;
}

QList<TimelineResolutionPreset> TimelineSettings::resolutionPresets() {
    return {
        {QStringLiteral("hd720"), tr("HD 720p"), QSize(1280, 720)},
        {QStringLiteral("hd1080"), tr("Full HD 1080p"), QSize(1920, 1080)},
        {QStringLiteral("dci2k"), tr("DCI 2K"), QSize(2048, 1080)},
        {QStringLiteral("uhd"), tr("UHD 4K"), QSize(3840, 2160)},
        {QStringLiteral("dci4k"), tr("DCI 4K"), QSize(4096, 2160)},
        {QStringLiteral("vertical1080"), tr("Vertical 1080 × 1920"), QSize(1080, 1920)},
        {QStringLiteral("square1080"), tr("Square 1080 × 1080"), QSize(1080, 1080)},
    };
}

QList<TimelineBitDepth> TimelineSettings::bitDepths() {
    return {TimelineBitDepth::UInt8, TimelineBitDepth::UInt10, TimelineBitDepth::UInt12,
            TimelineBitDepth::Half16, TimelineBitDepth::Float32};
}

QString TimelineSettings::bitDepthId(TimelineBitDepth depth) {
    switch (depth) {
    case TimelineBitDepth::UInt8: return QStringLiteral("uint8");
    case TimelineBitDepth::UInt10: return QStringLiteral("uint10");
    case TimelineBitDepth::UInt12: return QStringLiteral("uint12");
    case TimelineBitDepth::Half16: return QStringLiteral("half16");
    case TimelineBitDepth::Float32: return QStringLiteral("float32");
    }
    return QStringLiteral("uint8");
}

QString TimelineSettings::bitDepthLabel(TimelineBitDepth depth) {
    switch (depth) {
    case TimelineBitDepth::UInt8: return tr("8 bit integer");
    case TimelineBitDepth::UInt10: return tr("10 bit integer");
    case TimelineBitDepth::UInt12: return tr("12 bit integer");
    case TimelineBitDepth::Half16: return tr("16 bit half float");
    case TimelineBitDepth::Float32: return tr("32 bit float");
    }
    return tr("8 bit integer");
}

bool TimelineSettings::bitDepthFromId(const QString& id, TimelineBitDepth* depth) {
    for (TimelineBitDepth candidate : bitDepths()) {
        if (bitDepthId(candidate) == id) {
            if (depth) {
                *depth = candidate;
            }
            return true;
        }
    }
    return false;
}

int TimelineSettings::intermediateBitsPerChannel(TimelineBitDepth depth) noexcept {
    switch (depth) {
    case TimelineBitDepth::UInt8: return 8;
    case TimelineBitDepth::UInt10: return 16;
    case TimelineBitDepth::Half16: return 16;
    case TimelineBitDepth::UInt12: return 32;
    case TimelineBitDepth::Float32: return 32;
    }
    return 8;
}

TimelineSettings TimelineSettings::lastAccepted() {
    return fromJson(QJsonDocument::fromJson(QSettings().value(QStringLiteral("timeline/defaultSettings")).toByteArray()).object());
}
