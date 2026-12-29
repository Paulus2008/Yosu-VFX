#include "MasterMetadata.h"

#include <cstring>

namespace {

// id, size (little endian), content, checksum: size and content add up to 0.
void appendSegment(QByteArray& chunk, int id, const QByteArray& content) {
    int sum = static_cast<int>(content.size());
    for (const char byte : content) {
        sum += static_cast<unsigned char>(byte);
    }
    chunk.append(static_cast<char>(id));
    chunk.append(static_cast<char>(content.size() & 0xFF));
    chunk.append(static_cast<char>(content.size() >> 8));
    chunk.append(content);
    chunk.append(static_cast<char>(-sum & 0xFF));
}

int frameRateCode(const FrameRate& rate) {
    struct Code {
        std::int64_t num;
        std::int64_t den;
        int code;
    };
    // 4 is 29.97 drop frame.
    constexpr Code Codes[] = {{24000, 1001, 1}, {24, 1, 2}, {25, 1, 3}, {30000, 1001, 5}, {30, 1, 6}};
    for (const Code& each : Codes) {
        if (rate.num * each.den == each.num * rate.den) {
            return each.code;
        }
    }
    return 0; // not indicated
}

// E-AC-3: a 5.1 programme, nothing else stated.
QByteArray digitalPlus() {
    QByteArray content(96, '\0');
    content[1] = 0x47;
    content[5] = 0x60;
    content[8] = 0x24;
    content[9] = 0x24;
    return content;
}

QByteArray atmos(const FrameRate& frameRate) {
    QByteArray content(248, '\0');
    std::memcpy(content.data(), "Created with Yosu VFX", 21);
    std::memcpy(content.data() + 32, "Yosu VFX", 8);
    content[96] = 1; // version of the tool
    content[103] = 3;
    content[106] = 1;
    content[111] = static_cast<char>(0x20 | frameRateCode(frameRate));
    content[112] = static_cast<char>(0xFF); // no first frame of action
    content[152] = 4; // 5.1 downmix: not indicated
    return content;
}

QByteArray supplemental(int channels) {
    constexpr int Configurations = 9; // 2.0 to 9.1.6
    QByteArray content("\xBD\x6F\x72\xF8", 4);
    content.append(static_cast<char>(channels & 0xFF));
    content.append(static_cast<char>(channels >> 8));
    content.append('\0');
    for (int index = 0; index < Configurations; ++index) {
        content.append('\x01'); // automatic trim
        content.append(14, '\0');
    }
    content.append(channels, '\0'); // trim applies to every channel
    // Headphones: no head tracking and no distance stated.
    content.append(channels, static_cast<char>(0x84));
    return content;
}

} // namespace

QByteArray masterMetadata(int channels, const FrameRate& frameRate) {
    QByteArray chunk("\x06\x00\x00\x01", 4); // version 1.0.0.6
    appendSegment(chunk, 7, digitalPlus());
    appendSegment(chunk, 9, atmos(frameRate));
    appendSegment(chunk, 10, supplemental(channels));
    chunk.append('\0'); // end
    if (chunk.size() % 2 != 0) {
        chunk.append('\0');
    }
    return chunk;
}
