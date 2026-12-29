#include "App/Project/ProjectDocument.h"
#include "App/Settings/TimelineSettings.h"

#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cassert>

int main() {
    QTemporaryDir directory;
    assert(directory.isValid());

    const QString mediaPath = directory.filePath(QStringLiteral("plate.exr"));
    QFile media(mediaPath);
    assert(media.open(QIODevice::WriteOnly));
    assert(media.write("media") == 5);
    media.close();

    ProjectDocument original;
    original.name = QStringLiteral("Feature Test");
    original.media.append({mediaPath, QStringLiteral("image")});
    original.current().clips.append(QJsonObject{
        {QStringLiteral("source"), mediaPath},
        {QStringLiteral("trackId"), 1},
        {QStringLiteral("startFrame"), 12},
        {QStringLiteral("durationFrames"), 48},
        {QStringLiteral("sourceStartFrame"), 3}});

    const QString projectPath = directory.filePath(QStringLiteral("feature.yosuvfx"));
    QString errorMessage;
    assert(original.save(projectPath, &errorMessage));

    ProjectDocument loaded;
    assert(ProjectDocument::load(projectPath, &loaded, &errorMessage));
    assert(loaded.name == original.name);
    assert(loaded.media.size() == 1);
    assert(loaded.media.constFirst().filePath == mediaPath);
    assert(loaded.media.constFirst().type == QStringLiteral("image"));
    assert(loaded.current().clips.size() == 1);
    assert(loaded.current().clips.at(0).toObject()
               .value(QStringLiteral("sourceStartFrame")).toInt() == 3);

    // Projects without timeline settings open with the defaults.
    assert(loaded.current().settings.isEmpty());
    const TimelineSettings defaults = TimelineSettings::fromJson(loaded.current().settings);
    assert(defaults.resolution == QSize(1920, 1080));
    assert(defaults.bitDepth == TimelineBitDepth::UInt8);
    assert(defaults.frameRate == FrameRate(24, 1));
    assert(defaults.frameRateConversion == FrameRateConversion::Hold);

    // Timeline settings round-trip through the project file.
    TimelineSettings settings;
    settings.resolution = QSize(4096, 2160);
    settings.bitDepth = TimelineBitDepth::Half16;
    settings.inputColorSpace = QStringLiteral("sRGB - Texture");
    settings.workingColorSpace = QStringLiteral("ACEScg");
    settings.display = QStringLiteral("sRGB - Display");
    settings.view = QStringLiteral("Un-tone-mapped");
    settings.frameRate = FrameRate(30000, 1001);
    settings.frameRateConversion = FrameRateConversion::Blend;
    settings.startTimecode = QStringLiteral("01:00:00;00");
    settings.signalLimit = SignalLimit::Rec709Ire100;
    original.current().settings = settings.toJson();
    assert(original.save(projectPath, &errorMessage));
    ProjectDocument withSettings;
    assert(ProjectDocument::load(projectPath, &withSettings, &errorMessage));
    assert(TimelineSettings::fromJson(withSettings.current().settings) == settings);

    // Invalid values fall back to the defaults instead of failing.
    QJsonObject invalid = settings.toJson();
    invalid.insert(QStringLiteral("width"), 1921);
    invalid.insert(QStringLiteral("bitDepth"), QStringLiteral("uint9"));
    invalid.insert(QStringLiteral("frameRate"), QStringLiteral("0/0"));
    const TimelineSettings repaired = TimelineSettings::fromJson(invalid);
    assert(repaired.resolution == QSize(1920, 1080));
    assert(repaired.bitDepth == TimelineBitDepth::UInt8);
    assert(repaired.frameRate == FrameRate(24, 1));
    assert(repaired.frameRateConversion == FrameRateConversion::Blend);
    assert(repaired.workingColorSpace == QStringLiteral("ACEScg"));

    for (TimelineBitDepth depth : TimelineSettings::bitDepths()) {
        TimelineBitDepth parsed = TimelineBitDepth::UInt8;
        assert(TimelineSettings::bitDepthFromId(TimelineSettings::bitDepthId(depth), &parsed));
        assert(parsed == depth);
    }
    assert(TimelineSettings::intermediateBitsPerChannel(TimelineBitDepth::UInt12) == 32);
    assert(TimelineSettings::intermediateBitsPerChannel(TimelineBitDepth::UInt10) == 16);

    // Project files: "*.yosuvfx"; the former "*.fxstudio" still opens.
    assert(ProjectDocument::fileExtension() == QStringLiteral("yosuvfx"));
    assert(ProjectDocument::isProjectPath(QStringLiteral("C:/a/Shot.YOSUVFX")));
    assert(ProjectDocument::isProjectPath(QStringLiteral("C:/a/Shot.fxstudio")));
    assert(!ProjectDocument::isProjectPath(QStringLiteral("C:/a/plate.exr")));
    assert(ProjectDocument::withProjectExtension(QStringLiteral("C:/a/Shot")) ==
           QStringLiteral("C:/a/Shot.yosuvfx"));
    assert(ProjectDocument::withProjectExtension(QStringLiteral("C:/a/Shot.fxstudio")) ==
           QStringLiteral("C:/a/Shot.yosuvfx"));
    assert(ProjectDocument::withProjectExtension(QStringLiteral("C:/a/Shot.yosuvfx")) ==
           QStringLiteral("C:/a/Shot.yosuvfx"));
    assert(ProjectDocument::fileDialogFilter().contains(QStringLiteral("*.fxstudio")));
    {
        const QString legacyPath = directory.filePath(QStringLiteral("old.fxstudio"));
        QFile legacy(legacyPath);
        assert(legacy.open(QIODevice::WriteOnly));
        legacy.write(R"({"format":"fxstudio-project","version":1,"name":"Old","media":[],"clips":[]})");
        legacy.close();
        ProjectDocument old;
        assert(ProjectDocument::load(legacyPath, &old, &errorMessage));
        assert(old.name == QStringLiteral("Old"));
        QFile saved(projectPath);
        assert(saved.open(QIODevice::ReadOnly));
        assert(saved.readAll().contains("\"yosuvfx-project\""));
    }
    return 0;
}
