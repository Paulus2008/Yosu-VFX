#include "WaveSpeakers.h"

#include "backend/Audio/Spatial/AdmSpeakers.h"

#include <QByteArray>
#include <QFile>
#include <QtEndian>

extern "C" {
#include <libavutil/channel_layout.h>
}

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace {

// The start of the axml chunk is enough: objects have positions without end,
// but the bed is defined before them.
struct Chunks {
    QByteArray chna;
    QByteArray axml;
};

Chunks chunksOf(const QString& path) {
    constexpr qint64 MostBytes = 4 << 20;
    Chunks result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return result;
    }
    const QByteArray head = file.read(12);
    const bool large = head.startsWith("RF64") || head.startsWith("BW64");
    if (head.size() < 12 || (!large && !head.startsWith("RIFF")) || head.mid(8) != "WAVE") {
        return result;
    }
    qint64 dataBytes = -1; // of a file beyond 4 GB
    while (true) {
        const QByteArray chunk = file.read(8);
        if (chunk.size() < 8) {
            return result;
        }
        qint64 bytes = qFromLittleEndian<quint32>(chunk.constData() + 4);
        if (chunk.startsWith("chna") || chunk.startsWith("axml")) {
            (chunk.startsWith("chna") ? result.chna : result.axml) = file.peek(std::min(bytes, MostBytes));
        }
        if (chunk.startsWith("ds64")) {
            const QByteArray sizes = file.peek(16);
            if (sizes.size() == 16) {
                dataBytes = qFromLittleEndian<qint64>(sizes.constData() + 8);
            }
        }
        if (chunk.startsWith("data") && bytes == 0xFFFFFFFFLL) {
            bytes = dataBytes;
        }
        if (bytes < 0 || !file.seek(file.pos() + bytes + bytes % 2)) {
            return result;
        }
    }
}

// Mask bit of the speaker of an audioTrackFormatID, -1: none we know.
int maskBitOf(const QByteArray& trackFormat, const QByteArray& axml) {
    constexpr int FirstOwn = 0x1001; // numbers below: common definitions
    bool isNumber = false;
    const int number = trackFormat.mid(7, 4).toInt(&isNumber, 16);
    if (!trackFormat.startsWith("AT_0001") || !isNumber) {
        return -1;
    }
    if (number < FirstOwn) {
        return maskBitOfAdmSpeaker(number);
    }
    const qsizetype format =
        axml.indexOf("audioChannelFormatID=\"AC_0001" + trackFormat.mid(7, 4) + '"');
    const qsizetype end = format < 0 ? -1 : axml.indexOf("</audioChannelFormat>", format);
    const QByteArray definition = end < 0 ? QByteArray() : axml.mid(format, end - format);
    constexpr const char* Open = "<speakerLabel>";
    const qsizetype label = definition.indexOf(Open);
    const qsizetype close = definition.indexOf("</speakerLabel>");
    if (label < 0 || close < label) {
        return -1;
    }
    const qsizetype start = label + static_cast<qsizetype>(std::strlen(Open));
    const QByteArray name = definition.mid(start, close - start).trimmed();
    const AtmosBedSpeaker* speaker =
        atmosBedSpeaker(std::string_view(name.constData(), static_cast<std::size_t>(name.size())));
    return speaker ? speaker->maskBit : -1;
}

} // namespace

void applyWaveSpeakers(const QString& path, AVChannelLayout* layout) {
    constexpr int EntryBytes = 40;
    const Chunks chunks = chunksOf(path);
    const QByteArray& chna = chunks.chna;
    const int channels = layout->nb_channels;
    std::vector<int> speakers(static_cast<std::size_t>(channels), -1);
    for (qsizetype at = 4; at + EntryBytes <= chna.size(); at += EntryBytes) {
        const int track = qFromLittleEndian<quint16>(chna.constData() + at); // from 1; 0: unused
        if (track == 0) {
            continue;
        }
        if (track > channels) {
            return;
        }
        speakers[static_cast<std::size_t>(track - 1)] = maskBitOf(chna.mid(at + 14, 14), chunks.axml);
    }
    std::uint64_t mask = 0;
    for (const int speaker : speakers) {
        if (speaker < 0 || (mask >> speaker & 1U) != 0) {
            return;
        }
        mask |= std::uint64_t{1} << speaker;
    }
    AVChannelLayout named{};
    if (mask == 0 || av_channel_layout_custom_init(&named, channels) < 0) {
        return;
    }
    for (int channel = 0; channel < channels; ++channel) {
        named.u.map[channel].id = static_cast<AVChannel>(speakers[static_cast<std::size_t>(channel)]);
    }
    av_channel_layout_uninit(layout);
    *layout = named;
}
