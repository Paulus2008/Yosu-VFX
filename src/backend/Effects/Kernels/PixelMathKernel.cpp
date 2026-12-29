#include "PixelMathKernel.h"

namespace EffectKernels {

MathSymbols pixelSymbols(const std::array<float, 3>& k, const MathFrame& frame) {
    MathSymbols symbols{{QStringLiteral("a"), 0.0F, PixelSlot::A},
                        {QStringLiteral("b"), 0.0F, PixelSlot::B},
                        {QStringLiteral("y"), 0.0F, PixelSlot::Y}};
    const char* channels[] = {"r", "g", "b", "a"};
    for (int c = 0; c < 4; ++c) {
        symbols.push_back({QLatin1String("a") + QLatin1String(channels[c]), 0.0F, PixelSlot::ChannelsA + c});
        symbols.push_back({QLatin1String("b") + QLatin1String(channels[c]), 0.0F, PixelSlot::ChannelsB + c});
    }
    for (int i = 0; i < 3; ++i) {
        symbols.push_back({QStringLiteral("k%1").arg(i + 1), k[static_cast<std::size_t>(i)]});
    }
    const MathSymbols names = frameSymbols(frame);
    symbols.insert(symbols.end(), names.begin(), names.end());
    return symbols;
}

Pixel pixelMath(const std::vector<float>& p, const Pixel& a, const Pixel& b, int width, int height,
                int x, int y) {
    float variables[PixelSlot::Count]{};
    const float* format = p.data() + 1 + MathCurve::HeaderFloats + static_cast<std::size_t>(p[1]);
    variables[PixelSlot::X] = ((static_cast<float>(x) + 0.5F) / static_cast<float>(width) - format[0]) / format[2];
    variables[PixelSlot::Y] = ((static_cast<float>(y) + 0.5F) / static_cast<float>(height) - format[1]) / format[3];
    for (std::size_t c = 0; c < 4; ++c) {
        variables[PixelSlot::ChannelsA + c] = a[c];
        variables[PixelSlot::ChannelsB + c] = b[c];
    }
    const int channels = static_cast<int>(p[0] + 0.5F);
    Pixel out = a;
    for (std::size_t c = 0; c < 4; ++c) {
        if (((channels >> c) & 1) != 0) {
            variables[PixelSlot::A] = a[c];
            variables[PixelSlot::B] = b[c];
            out[c] = MathCurve::evaluate(&p[1], variables, PixelSlot::Count);
        }
    }
    return out;
}

} // namespace EffectKernels
