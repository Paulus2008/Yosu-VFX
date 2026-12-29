#pragma once

#include <QString>

#include <vector>

// A line or block of text over a span of time, in seconds: what caption files and
// streams hold. On the timeline it is a Caption, in frames.
struct TimedText {
    double start = 0.0;
    double end = 0.0;
    QString text; // lines apart by '\n'

    bool operator==(const TimedText& o) const { return start == o.start && end == o.end && text == o.text; }
};

using TimedTexts = std::vector<TimedText>; // sorted by start
