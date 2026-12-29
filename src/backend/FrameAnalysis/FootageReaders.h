#pragma once

#include "AnalysisRequest.h"

#include <list>

// The open footage of an analysis: the few files its nodes read at the same
// time. Beyond that the least recently used one is closed.
class FootageReaders final {
public:
    static constexpr std::size_t Maximum = 2;

    // The picture of `frame` (as FootageReader::frame) at most `height` px
    // high; null with *error set.
    QImage frame(const FootageReader::Options& options, int height, std::int64_t frame, QString* error);

private:
    std::list<FootageReader> readers_; // most recently used first
};
