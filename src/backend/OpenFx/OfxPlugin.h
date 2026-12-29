#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <array>
#include <string>
#include <vector>

// What an OpenFX plugin says about itself, as data: read once by a process of its
// own (OfxLibrary) and kept in a file, so that the program starts without loading a
// single plugin.

struct OfxParameterInfo {
    enum class Kind { Double, Integer, Boolean, Choice, Color, String, File };
    // What a value is measured in. Places in the picture are kept as shares of it and
    // handed to the plugin in its units, so they fit any size of timeline.
    enum class Unit { Plain, Width, Height };

    std::string name;
    Kind kind = Kind::Double;
    QString label;
    QString hint;
    QString group;
    int dimension = 1; // Color: 3 or 4
    std::array<QString, 4> parts; // labels of the dimensions
    std::array<double, 4> value{};
    std::array<double, 4> minimum{};
    std::array<double, 4> maximum{};
    std::array<double, 4> shownMinimum{};
    std::array<double, 4> shownMaximum{};
    std::array<Unit, 4> units{};
    double step = 0.0;
    int decimals = -1;
    bool animates = true;
    bool multiline = false;
    QStringList choices;
    QString text;

    bool isText() const noexcept { return kind == Kind::String || kind == Kind::File; }
};

struct OfxClipInfo {
    std::string name;
    QString label;
    bool optional = false;
    bool mask = false;
};

struct OfxPluginInfo {
    QString file; // its binary
    std::string id;
    int major = 1;
    int minor = 0;
    QString label;
    QString group;
    QString description;
    std::string context;
    bool temporal = false; // it may read other frames of its inputs (OfxFrames.h)
    std::vector<OfxClipInfo> clips; // inputs
    std::vector<OfxParameterInfo> parameters; // those a user sets
    QString refusal; // why it cannot be used; empty: it can

    // Of its node in a project: stays through minor versions and other folders.
    QString nodeId() const { return QStringLiteral("ofx.%1.%2").arg(QString::fromStdString(id)).arg(major); }

    QJsonObject toJson() const;
    static OfxPluginInfo fromJson(const QJsonObject& json);
};
