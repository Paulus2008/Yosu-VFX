#pragma once

#include <vector>

// The one parameter of a Cryptomatte node: what it puts out.
enum class CryptoOutput : int {
    Picture = 0, // its input, the matte as alpha
    Matte = 1,   // the matte alone, white on black
    Colours = 2  // every object in a colour, to choose from
};
inline constexpr const char* CryptoNodeId = "keying.cryptomatte";

inline CryptoOutput cryptoOutputOf(const std::vector<float>& values) noexcept {
    const int index = values.empty() ? 0 : static_cast<int>(values[0] + 0.5F);
    return index == 1 ? CryptoOutput::Matte : index == 2 ? CryptoOutput::Colours : CryptoOutput::Picture;
}
