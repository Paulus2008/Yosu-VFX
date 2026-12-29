#pragma once

#include "TimedText.h"
#include "backend/Time/RationalTime.h"

#include <QJsonObject>
#include <QString>

#include <array>
#include <cstdint>
#include <vector>

// A caption on the timeline: frames [start, end), of the timeline.
struct Caption {
    std::int64_t start = 0;
    std::int64_t end = 0;
    QString text; // lines apart by '\n'

    bool operator==(const Caption& o) const { return start == o.start && end == o.end && text == o.text; }
};

// How the captions of a track look in the picture. Lengths are pixels of a picture
// with 1080 lines, colours are working space.
struct CaptionStyle {
    enum class Place : int { Bottom, Middle, Top };
    QString font; // empty: the one of the system
    float size = 52.0F;
    bool bold = false;
    bool italic = false;
    int alignment = 1; // 0 left, 1 centred, 2 right
    Place place = Place::Bottom;
    float margin = 80.0F; // from the edges
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F};
    float outline = 4.0F;
    float shadow = 0.5F;  // opacity
    float box = 0.0F;     // opacity of a dark field behind the text
    int lineLength = 42;  // letters; longer lines are broken between words

    bool operator==(const CaptionStyle& o) const {
        return font == o.font && size == o.size && bold == o.bold && italic == o.italic && alignment == o.alignment && place == o.place &&
               margin == o.margin && colour == o.colour && outline == o.outline && shadow == o.shadow && box == o.box && lineLength == o.lineLength;
    }
};

// The captions of a timeline, with one look for all. A plain value; the timeline
// shares it between its copies.
struct CaptionTrack {
    std::vector<Caption> captions; // sorted, none over another (settle())
    CaptionStyle style;
    QString language = QStringLiteral("eng"); // ISO 639-2, for files
    bool shown = true; // in the picture

    bool operator==(const CaptionTrack& o) const { return captions == o.captions && style == o.style && language == o.language && shown == o.shown; }

    // The caption at `frame`, -1: none. A binary search.
    int at(std::int64_t frame) const noexcept;
    // Sorts, cuts each where the next begins and drops what is empty.
    void settle();
    void rescale(const FrameRate& from, const FrameRate& to);
    // Starts and ends to `map(frame)`; what has no length left goes.
    template<typename Map>
    void move(const Map& map) {
        for (Caption& caption : captions) {
            caption.start = map(caption.start);
            caption.end = map(caption.end);
        }
        settle();
    }

    // `offset`: seconds taken off (files that count from the timecode of a programme).
    void take(const TimedTexts& texts, const FrameRate& rate, double offset = 0.0);
    // Those in the first `frames`, as a file has them.
    TimedTexts texts(const FrameRate& rate, std::int64_t frames) const;

    QJsonObject toJson() const;
    static CaptionTrack fromJson(const QJsonObject& json);
};
