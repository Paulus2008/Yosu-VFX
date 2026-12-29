#include "OutputFormat.h"

#include "backend/Time/TimeText.h"

#include <algorithm>
#include <cstring>

namespace {

std::uint32_t wordAt(const std::byte* row, int index) noexcept {
    std::uint32_t word = 0;
    std::memcpy(&word, row + static_cast<std::ptrdiff_t>(index) * 4, 4);
    return word;
}

std::uint16_t part(std::uint32_t word, int shift) noexcept { return static_cast<std::uint16_t>(word >> shift & 0x3FFU); }

} // namespace

std::size_t outputRowBytes(OutputPacking packing, int width) noexcept {
    const auto pixels = static_cast<std::size_t>(std::max(width, 0));
    switch (packing) {
    case OutputPacking::Yuv422: return (pixels + 47) / 48 * 128;
    case OutputPacking::Rgb444: return (pixels + 63) / 64 * 256;
    case OutputPacking::Deep422: break;
    }
    return (pixels + 1) / 2 * 4;
}

QString OutputFormat::label() const {
    return QStringLiteral("%1 × %2, %3, %4")
        .arg(size.width())
        .arg(size.height())
        .arg(frameRateLabel(rate), packing == OutputPacking::Yuv422   ? QStringLiteral("10 bit YUV 4:2:2")
                                   : packing == OutputPacking::Rgb444 ? QStringLiteral("10 bit RGB 4:4:4")
                                                                      : QStringLiteral("16 bit YUV 4:2:2"));
}

QString OutputFormat::id() const {
    return QStringLiteral("%1x%2@%3 %4")
        .arg(size.width())
        .arg(size.height())
        .arg(QString::fromStdString(rate.id()), packing == OutputPacking::Yuv422   ? QStringLiteral("yuv422")
                                                     : packing == OutputPacking::Rgb444 ? QStringLiteral("rgb444")
                                                                                        : QStringLiteral("deep422"));
}

std::vector<OutputFormat> OutputFormat::common(const std::vector<OutputPacking>& packings) {
    std::vector<OutputFormat> formats;
    for (const QSize& size : {QSize(1920, 1080), QSize(2048, 1080), QSize(3840, 2160), QSize(4096, 2160)}) {
        for (const FrameRate& rate : {FrameRate(24000, 1001), FrameRate(24, 1), FrameRate(25, 1), FrameRate(30000, 1001), FrameRate(30, 1), FrameRate(50, 1),
                                      FrameRate(60000, 1001), FrameRate(60, 1)}) {
            for (const OutputPacking packing : packings) {
                formats.push_back({size, rate, packing});
            }
        }
    }
    return formats;
}

OutputTimecode OutputTimecode::of(const QString& text) {
    int fields[4] = {};
    int field = 0;
    for (const QChar c : text) {
        if (c == QLatin1Char(':') || c == QLatin1Char(';')) {
            if (++field > 3) {
                return {};
            }
        } else if (c >= QLatin1Char('0') && c <= QLatin1Char('9')) {
            fields[field] = std::min(fields[field] * 10 + c.unicode() - '0', 255);
        } else {
            return {};
        }
    }
    if (field != 3) {
        return {};
    }
    const auto byte = [&fields](int index) { return static_cast<std::uint8_t>(fields[index]); };
    return {byte(0), byte(1), byte(2), byte(3), text.contains(QLatin1Char(';'))};
}

void unpackRow(const OutputPicture& picture, int y, std::uint16_t* first, std::uint16_t* second, std::uint16_t* third) noexcept {
    const std::size_t rowBytes = picture.format.rowBytes();
    const std::byte* const row = picture.bytes.get() + rowBytes * static_cast<std::size_t>(y);
    const int width = picture.format.size.width();
    if (picture.format.packing == OutputPacking::Deep422) {
        const std::byte* const pairs = row + rowBytes * static_cast<std::size_t>(picture.format.size.height());
        for (int x = 0; x < width; ++x) {
            const std::uint32_t color = wordAt(pairs, x / 2);
            first[x] = static_cast<std::uint16_t>(wordAt(row, x / 2) >> (x & 1) * 16);
            second[x] = static_cast<std::uint16_t>(color);
            third[x] = static_cast<std::uint16_t>(color >> 16);
        }
        return;
    }
    if (picture.format.packing == OutputPacking::Rgb444) {
        for (int x = 0; x < width; ++x) {
            const std::uint32_t word = wordAt(row, x);
            first[x] = part(word, 22);
            second[x] = part(word, 12);
            third[x] = part(word, 2);
        }
        return;
    }
    for (int x = 0; x < width; x += 6) {
        const std::uint32_t w[4] = {wordAt(row, x / 6 * 4), wordAt(row, x / 6 * 4 + 1), wordAt(row, x / 6 * 4 + 2), wordAt(row, x / 6 * 4 + 3)};
        const std::uint16_t luma[6] = {part(w[0], 10), part(w[1], 0), part(w[1], 20), part(w[2], 10), part(w[3], 0), part(w[3], 20)};
        const std::uint16_t cb[3] = {part(w[0], 0), part(w[1], 10), part(w[2], 20)};
        const std::uint16_t cr[3] = {part(w[0], 20), part(w[2], 0), part(w[3], 10)};
        for (int i = 0; i < std::min(6, width - x); ++i) {
            first[x + i] = luma[i];
            second[x + i] = cb[i / 2];
            third[x + i] = cr[i / 2];
        }
    }
}
