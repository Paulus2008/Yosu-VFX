#pragma once

#include "backend/Time/RationalTime.h"

#include <QString>

// The name of a picture source: the path of a file, or of a numbered sequence
// (`shot.%04d.exr`, see ImageSequence.h), and what is wanted of it. The name
// travels as one string through the Media Bin, clips, media nodes, decoders
// and projects:
//
//   C:/shots/a.%04d.exr|missing=black|rate=24000-1001|range=1001-1100|layer=depth
//
// '|' cannot occur in a file name on Windows, no option contains a '/' (an address
// behaves like a path), and a plain path is its own address. Equal addresses give equal strings, so strings can be compared.
struct MediaAddress {
    // What a sequence shows for a number without a file.
    enum class Missing { Hold, Black, Checkerboard, Error };

    // The layer that stands for the samples of a deep EXR.
    static constexpr QLatin1String DeepLayer{"deep"};

    QString path;
    QString layer; // of an EXR ("depth", "diffuse" ...); empty = the beauty
    Missing missing = Missing::Hold;
    FrameRate rate{0, 1}; // of a sequence; invalid = what its files say, else 24
    // First and last number of a sequence; last < first = as found on the disk.
    int first = 0;
    int last = -1;
    // Pictures the program baked for itself (Simulation/SimulationStore.h): in the
    // working space with straight alpha, bit by bit what was computed. No item of the
    // Media Bin stands behind them.
    bool baked = false;

    static MediaAddress parse(const QString& address);
    QString toString() const;

    bool hasRange() const noexcept { return last >= first; }
    // The same source without a layer: what the Media Bin knows it by.
    static QString sourceOf(const QString& address);
    static bool isBaked(const QString& address) { return parse(address).baked; }
    static QString withLayer(const QString& address, const QString& layer);
    // "a.%04d.exr", with the layer in brackets.
    static QString displayName(const QString& address);
};
