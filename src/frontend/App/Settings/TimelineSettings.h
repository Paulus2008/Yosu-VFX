#pragma once

#include "backend/Color/Signal/SignalLimit.h"
#include "backend/Time/RationalTime.h"

#include <QJsonObject>
#include <QList>
#include <QSize>
#include <QString>

// Working bit depth of the timeline. It selects the precision of the
// intermediate image the Vulkan viewer converts decoded video into, and the
// precision of the OpenColorIO processing of still images.
enum class TimelineBitDepth {
    UInt8,
    UInt10,
    UInt12,
    Half16,
    Float32
};

struct TimelineResolutionPreset {
    QString id;
    QString label;
    QSize size;
};

struct TimelineSettings {
    static constexpr int MinimumDimension = 16;
    static constexpr int MaximumDimension = 16384;

    QSize resolution{1920, 1080};
    TimelineBitDepth bitDepth = TimelineBitDepth::UInt8;
    // OpenColorIO color space names. Empty = use the default of the active
    // OCIO config (see ColorManagement).
    QString inputColorSpace;
    QString workingColorSpace;
    QString display;
    QString view;
    // Timeline timebase (exact fraction, e.g. 24000/1001) and the rule for
    // sources whose own rate differs (repeat/drop or frame blending).
    FrameRate frameRate{24, 1};
    FrameRateConversion frameRateConversion = FrameRateConversion::Hold;
    // SMPTE number of the first frame (viewer, timeline, exported files), and whether
    // 29.97 and 59.94 fps count drop-frame (other rates never do).
    QString startTimecode = QStringLiteral("00:00:00:00");
    bool dropFrame = true;
    // What clip effects run on: the clip's own picture (false) or the
    // whole timeline format, the picture lying in it uncut (true).
    bool effectsOnCanvas = false;
    // The broadcast legalizer after the output transform: viewer, scopes, export.
    SignalLimit signalLimit = SignalLimit::Off;

    bool isValid() const noexcept;
    bool operator==(const TimelineSettings& other) const noexcept;
    bool operator!=(const TimelineSettings& other) const noexcept {
        return !(*this == other);
    }

    QJsonObject toJson() const;
    // Missing or invalid keys keep the defaults, so older projects without
    // timeline settings open with Full HD, 8 bit and the config defaults.
    static TimelineSettings fromJson(const QJsonObject& object);
    // As last accepted in the settings dialog (QSettings): new projects.
    static TimelineSettings lastAccepted();

    static QList<TimelineResolutionPreset> resolutionPresets();
    static QString bitDepthId(TimelineBitDepth depth);
    static QString bitDepthLabel(TimelineBitDepth depth);
    static bool bitDepthFromId(const QString& id, TimelineBitDepth* depth);
    static QList<TimelineBitDepth> bitDepths();
    // Bits per channel of the float intermediate that holds this depth
    // without loss: 8 (RGBA8 UNORM), 16 (RGBA16F) or 32 (RGBA32F).
    // 12 bit needs 32 bit float, because half float resolves only 11 bits.
    static int intermediateBitsPerChannel(TimelineBitDepth depth) noexcept;
};
