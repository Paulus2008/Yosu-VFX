#pragma once

#include <QString>
#include <QStringList>

#include <array>

// What the Shuffle and ChannelCopy nodes route, kept as the text of the node
// (EffectInstance::text). Layers go by the names an EXR gives them ("depth",
// "diffuse" ...); the picture itself is `rgba`. A name nothing has gives a
// clear picture.
namespace ChannelRouting {

inline const QString Rgba = QStringLiteral("rgba");
inline const QString Nothing = QStringLiteral("none");

// "R" "G" "B" "A" as rows and columns say it.
QStringList channelNames();

// Shuffle: eight outputs (r g b a of two layers), each fed by one of eight
// inputs or a constant.
struct Shuffle {
    static constexpr int Outputs = 8;
    static constexpr int Inputs = 8;
    static constexpr int Zero = 8;
    static constexpr int One = 9;
    static constexpr int Routes = 10;

    std::array<QString, 2> in{Rgba, Rgba};
    std::array<QString, 2> out{Rgba, Nothing};
    std::array<int, Outputs> route{0, 1, 2, 3, 4, 5, 6, 7};

    static Shuffle parse(const QString& text);
    QString toString() const;
    // Which of the two outputs makes `layer`; -1: it passes through.
    int outputOf(const QString& layer) const;

    bool operator==(const Shuffle& o) const { return in == o.in && out == o.out && route == o.route; }
};

// ChannelCopy: what goes into r g b a of the picture; an empty layer keeps the
// channel as it is.
struct Copy {
    struct Pick {
        QString layer;
        int channel = 0;

        // "depth.Z", "mask.a"; x y z w and u v w name channels too.
        static Pick parse(const QString& name);
        QString toString() const;
        bool operator==(const Pick& o) const { return layer == o.layer && channel == o.channel; }
    };
    std::array<Pick, 4> picks;

    static Copy parse(const QString& text);
    QString toString() const;

    bool operator==(const Copy& o) const { return picks == o.picks; }
};

} // namespace ChannelRouting
