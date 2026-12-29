#pragma once

#include <QString>

#include <array>

// What the code values of a picture stand for: how they become light, and in which
// primaries. Scopes, the legalizer and the tags of a file all read it from here.
enum class SignalTransfer { Gamma24, Gamma26, Srgb, Pq, Hlg, Linear, AcesCct };
enum class SignalPrimaries { Rec709, P3D65, Rec2020, AcesAp1, AcesAp0 };

// Light 1.0 is 100 nits: the white of an SDR signal. Numbers and formulas as in
// Shaders/Signal/transfer.glsl.
struct VideoSignal {
    static constexpr float WhiteNits = 100.0F;
    static constexpr float PqPeakNits = 10000.0F;
    static constexpr float HlgPeakNits = 1000.0F; // the display HLG is rated for

    // Weights of red and blue in Y' (BT.709 or BT.2020); green has the rest.
    struct Weights {
        float red = 0.2126F;
        float blue = 0.0722F;
        float luma(const float* rgb) const { return red * rgb[0] + (1.0F - red - blue) * rgb[1] + blue * rgb[2]; }
        float cb(const float* rgb) const { return (rgb[2] - luma(rgb)) / (2.0F - 2.0F * blue); }
        float cr(const float* rgb) const { return (rgb[0] - luma(rgb)) / (2.0F - 2.0F * red); }
    };
    using Matrix = std::array<float, 9>; // rows

    SignalTransfer transfer = SignalTransfer::Gamma24;
    SignalPrimaries primaries = SignalPrimaries::Rec709;

    // From the name of an OpenColorIO colour space or display; Rec.709 where it
    // says nothing.
    static VideoSignal of(const QString& name);

    float toLight(float code) const { return decode(transfer, code); }
    float fromLight(float light) const { return encode(transfer, light); }
    bool isWide() const { return primaries == SignalPrimaries::Rec2020; }
    bool isHdr() const { return transfer == SignalTransfer::Pq || transfer == SignalTransfer::Hlg; }
    Weights weights() const { return isWide() ? Weights{0.2627F, 0.0593F} : Weights(); }

    // To CIE XYZ, white at D65 (ACES adapted to it).
    static Matrix toXyz(SignalPrimaries primaries);
    static Matrix between(SignalPrimaries from, SignalPrimaries to);

    static float decode(SignalTransfer transfer, float code);
    static float encode(SignalTransfer transfer, float light);

    bool operator==(const VideoSignal& o) const { return transfer == o.transfer && primaries == o.primaries; }
    bool operator!=(const VideoSignal& o) const { return !(*this == o); }
};
