#pragma once

#include "SpeakerSends.h"

#include "backend/Audio/Dsp/ChannelStrip.h"
#include "backend/Audio/Dsp/RoomResponse.h"

#include <QJsonArray>
#include <QJsonObject>

// The project form of the processing settings. What is missing in a file has
// its default, what is out of range is clamped.
namespace mixjson {

QJsonObject toJson(const StripSettings& strip); // only the parts that differ from the default
StripSettings stripFromJson(const QJsonObject& object);
QJsonArray toJson(const EqSettings& eq);
EqSettings eqFromJson(const QJsonArray& array);
QJsonObject toJson(const RoomSettings& room);
RoomSettings roomFromJson(const QJsonObject& object);
QJsonArray toJson(const SpeakerSends& sends);
SpeakerSends sendsFromJson(const QJsonArray& array);

} // namespace mixjson
