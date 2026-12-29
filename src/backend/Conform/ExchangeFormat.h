#pragma once

#include "ExchangeTimeline.h"

#include <QByteArray>

#include <optional>
#include <vector>

// The files cuts are exchanged with. Each format is one pair of functions on
// bytes; read() and write() choose by the ending and handle the file. Any
// thread. A damaged file gives a message, never half a timeline.
namespace ExchangeFormat {

enum class Kind { Otio, FcpXml, Edl, Aaf };

struct Description {
    Kind kind;
    const char* filter; // for file dialogs
    const char* ending;
};
const std::vector<Description>& all();
std::optional<Kind> kindOf(const QString& path);

// `rate`: of the timeline, for formats that do not say it (EDL).
std::optional<ExchangeTimeline> read(const QString& path, const FrameRate& rate, QString* error);
// `written`: the files made (an EDL holds one video track: one file each).
bool write(ExchangeTimeline& timeline, const QString& path, QString* error, QStringList* written = nullptr);

// One format each: nothing and a message if the data is damaged.
std::optional<ExchangeTimeline> readOtio(const QByteArray& data, QString* error);
QByteArray writeOtio(const ExchangeTimeline& timeline);
std::optional<ExchangeTimeline> readFcpXml(const QByteArray& data, QString* error);
QByteArray writeFcpXml(ExchangeTimeline& timeline); // adds notes
std::optional<ExchangeTimeline> readEdl(const QByteArray& data, const FrameRate& rate, QString* error);
QByteArray writeEdl(ExchangeTimeline& timeline, int videoTrack); // index into tracks, -1: none
std::optional<ExchangeTimeline> readAaf(const QByteArray& data, QString* error);
QByteArray writeAaf(ExchangeTimeline& timeline);

} // namespace ExchangeFormat
