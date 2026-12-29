#include "MulticamSync.h"

#include "backend/Audio/Sync/SoundSync.h"
#include "backend/Time/TimeText.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <thread>

namespace MulticamSync {

namespace {

constexpr qint64 DayUs = 24LL * 3600 * 1000000;
constexpr unsigned MostReaders = 4; // more only fight for the drive

std::optional<qint64> timecodeUs(const Source& source) {
    if (source.timecode.isEmpty() || !source.rate.isValid()) {
        return std::nullopt;
    }
    const std::optional<TimecodeInput> typed = parseTimecode(source.timecode, source.rate);
    return typed && !typed->relative ? std::optional(source.rate.timeOfFrame(typed->frames).toMicroseconds()) : std::nullopt;
}

Result byTimecode(const std::vector<Source>& sources) {
    Result result;
    std::vector<qint64> known;
    for (const Source& source : sources) {
        const std::optional<qint64> time = timecodeUs(source);
        result.offsetsUs.push_back(time.value_or(-1));
        if (time) {
            known.push_back(*time);
        } else {
            result.unsure.append(source.path);
        }
    }
    const qint64 first = known.empty() ? 0 : *std::min_element(known.begin(), known.end());
    const qint64 last = known.empty() ? 0 : *std::max_element(known.begin(), known.end());
    // A night shoot: those after midnight come after those before it.
    const bool midnight = last - first > DayUs / 2;
    for (qint64& offset : result.offsetsUs) {
        offset = offset < 0 ? (midnight ? last : first) : midnight && offset < DayUs / 2 ? offset + DayUs : offset;
    }
    return result;
}

Result bySound(const std::vector<Source>& sources, const std::atomic<bool>& cancelled, std::atomic<int>* done) {
    std::vector<SoundSync::SoundCourse> courses(sources.size());
    std::atomic<std::size_t> next{0};
    const auto read = [&] {
        for (std::size_t index = next++; index < sources.size() && !cancelled; index = next++) {
            if (sources[index].sound) {
                courses[index] = SoundSync::courseOf(sources[index].path, cancelled);
            }
            if (done) {
                ++*done;
            }
        }
    };
    std::vector<std::thread> readers;
    const unsigned count = std::min({MostReaders, std::max(1U, std::thread::hardware_concurrency() / 2), static_cast<unsigned>(sources.size())});
    for (unsigned index = 1; index < count; ++index) {
        readers.emplace_back(read);
    }
    read();
    for (std::thread& reader : readers) {
        reader.join();
    }

    // From the longest on: each is compared with those that have a place, until
    // one fits. Two cameras that never ran together are joined by a third.
    Result result;
    result.offsetsUs.assign(sources.size(), 0);
    std::vector<bool> placed(sources.size(), false);
    const auto longest = std::max_element(courses.begin(), courses.end(), [](const auto& a, const auto& b) { return a.size() < b.size(); });
    placed[static_cast<std::size_t>(longest - courses.begin())] = true;
    std::vector<std::vector<bool>> tried(sources.size(), std::vector<bool>(sources.size(), false));
    for (bool found = true; found && !cancelled;) {
        found = false;
        for (std::size_t from = 0; from < sources.size(); ++from) {
            for (std::size_t to = 0; to < sources.size() && placed[from] && !cancelled; ++to) {
                if (placed[to] || tried[from][to]) {
                    continue;
                }
                tried[from][to] = true;
                const std::optional<SoundSync::Match> match = SoundSync::match(courses[from], courses[to], cancelled);
                if (match && match->sure()) {
                    placed[to] = true;
                    const double seconds = SoundSync::refine({sources[from].path, courses[from]}, {sources[to].path, courses[to]}, *match, cancelled)
                                               .value_or(match->seconds);
                    result.offsetsUs[to] = result.offsetsUs[from] + std::llround(seconds * 1.0e6);
                    found = true;
                }
            }
        }
    }
    const qint64 first = *std::min_element(result.offsetsUs.begin(), result.offsetsUs.end());
    for (std::size_t index = 0; index < sources.size(); ++index) {
        if (!placed[index]) {
            result.offsetsUs[index] = first;
            result.unsure.append(sources[index].path);
        }
    }
    return result;
}

} // namespace

QStringList apart(const std::vector<Source>& sources, const std::vector<qint64>& offsetsUs) {
    QStringList alone;
    const auto meets = [&](std::size_t a, std::size_t b) {
        const auto endsBefore = [&](std::size_t first, std::size_t second) {
            return sources[first].lengthUs > 0 && offsetsUs[first] + sources[first].lengthUs <= offsetsUs[second];
        };
        return !endsBefore(a, b) && !endsBefore(b, a);
    };
    for (std::size_t index = 0; index < sources.size(); ++index) {
        bool any = sources.size() < 2;
        for (std::size_t other = 0; other < sources.size() && !any; ++other) {
            any = other != index && meets(index, other);
        }
        if (!any) {
            alone.append(sources[index].path);
        }
    }
    return alone;
}

bool canUseMarkers(const std::vector<Source>& sources) {
    return std::all_of(sources.begin(), sources.end(), [](const Source& source) { return source.markerUs.has_value(); });
}

bool canUseTimecode(const std::vector<Source>& sources) {
    return std::all_of(sources.begin(), sources.end(), [](const Source& source) { return timecodeUs(source).has_value(); });
}

Result offsets(const std::vector<Source>& sources, Method method, const std::atomic<bool>& cancelled, std::atomic<int>* done) {
    if (sources.empty() || method == Method::Start) {
        return {std::vector<qint64>(sources.size(), 0), {}};
    }
    if (method == Method::Marker) {
        Result result;
        for (const Source& source : sources) {
            result.offsetsUs.push_back(-source.markerUs.value_or(0)); // the markers meet
            if (!source.markerUs) {
                result.unsure.append(source.path);
            }
        }
        return result;
    }
    return method == Method::Timecode ? byTimecode(sources) : bySound(sources, cancelled, done);
}

} // namespace MulticamSync
