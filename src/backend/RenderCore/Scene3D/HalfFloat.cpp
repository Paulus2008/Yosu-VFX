#include "HalfFloat.h"

#include <algorithm>
#include <cmath>
#include <cstring>

float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000U) << 16;
    std::uint32_t exponent = (half >> 10) & 0x1FU;
    std::uint32_t mantissa = half & 0x3FFU;
    std::uint32_t bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else { // subnormal: normalise
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x400U) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFU;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000U | (mantissa << 13); // inf / nan
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

std::uint8_t displayByteOf(float linear) {
    const float v = linear > 0.0F ? std::min(linear, 1.0F) : 0.0F; // NaN fails > 0
    const float encoded = v <= 0.0031308F ? 12.92F * v : 1.055F * std::pow(v, 1.0F / 2.4F) - 0.055F;
    return static_cast<std::uint8_t>(std::lround(encoded * 255.0F));
}

const std::array<std::uint8_t, 65536>& halfToDisplayByte() {
    static const std::array<std::uint8_t, 65536> table = [] {
        std::array<std::uint8_t, 65536> bytes{};
        for (std::uint32_t h = 0; h < 65536; ++h) {
            bytes[h] = displayByteOf(halfToFloat(static_cast<std::uint16_t>(h)));
        }
        return bytes;
    }();
    return table;
}

std::uint16_t floatToHalf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    const auto sign = static_cast<std::uint16_t>(bits >> 16 & 0x8000U);
    const std::uint32_t size = bits & 0x7FFFFFFFU;
    if (size > 0x7F800000U) {
        return sign | 0x7E00U; // no number
    }
    if (size >= 0x477FF000U) { // rounds beyond the largest
        return sign | 0x7C00U;
    }
    std::uint32_t mantissa = size & 0x7FFFFFU;
    int exponent = static_cast<int>(size >> 23) - 127 + 15;
    int shift = 13;
    if (exponent <= 0) { // finer steps than a normal half has
        if (exponent < -10) {
            return sign;
        }
        mantissa |= 0x800000U;
        shift = 14 - exponent;
        exponent = 0;
    }
    std::uint32_t half = (static_cast<std::uint32_t>(exponent) << 10) + (mantissa >> shift);
    const std::uint32_t rest = mantissa & ((1U << shift) - 1U);
    const std::uint32_t middle = 1U << (shift - 1);
    half += rest > middle || (rest == middle && (half & 1U) != 0) ? 1U : 0U; // to even
    return static_cast<std::uint16_t>(sign | half);
}
