#include "TimelineBook.h"

#include <QCoreApplication>

#include <algorithm>
#include <utility>

void TimelineBook::reset(std::vector<ProjectSnapshot::Timeline> timelines, int open) {
    pages_.clear();
    open_ = 0;
    if (timelines.empty()) {
        timelines.emplace_back();
    }
    for (ProjectSnapshot::Timeline& each : timelines) {
        const QString name = each.name.isEmpty() ? QCoreApplication::translate("TimelineBook", "Timeline 1") : each.name;
        pages_.push_back({freeName(name), {std::move(each.record), std::nullopt, 0.0, {}}, 0});
    }
    open_ = std::clamp(open, 0, count() - 1);
    pages_[static_cast<std::size_t>(open_)].parked = {};
}

QStringList TimelineBook::names() const {
    QStringList names;
    for (const Page& page : pages_) {
        names.append(page.name);
    }
    return names;
}

QString TimelineBook::freeName(const QString& wish) const {
    const auto taken = [this](const QString& name) {
        return std::any_of(pages_.begin(), pages_.end(), [&name](const Page& page) { return page.name == name; });
    };
    if (!taken(wish)) {
        return wish;
    }
    // "Timeline 1" goes on with "Timeline 2", "Reel" with "Reel 2".
    QString base = wish;
    int number = 2;
    if (const qsizetype space = wish.lastIndexOf(QLatin1Char(' ')); space > 0) {
        bool counts = false;
        const int last = wish.mid(space + 1).toInt(&counts);
        if (counts && last > 0 && last < 100000) {
            base = wish.left(space);
            number = last + 1;
        }
    }
    while (taken(QStringLiteral("%1 %2").arg(base).arg(number))) {
        ++number;
    }
    return QStringLiteral("%1 %2").arg(base).arg(number);
}

void TimelineBook::rename(int index, const QString& name) {
    QString& current = pages_[static_cast<std::size_t>(index)].name;
    if (!name.trimmed().isEmpty() && name.trimmed() != current) {
        current.clear();
        current = freeName(name.trimmed());
    }
}

void TimelineBook::move(int from, int to) {
    if (from == to || from < 0 || to < 0 || from >= count() || to >= count()) {
        return;
    }
    const auto first = pages_.begin();
    if (from < to) {
        std::rotate(first + from, first + from + 1, first + to + 1);
    } else {
        std::rotate(first + to, first + from, first + from + 1);
    }
    if (open_ == from) {
        open_ = to;
    } else if (open_ > from && open_ <= to) {
        --open_;
    } else if (open_ < from && open_ >= to) {
        ++open_;
    }
}

void TimelineBook::insert(int index, const QString& name, std::shared_ptr<const TimelineRecord> record) {
    pages_.insert(pages_.begin() + index + 1, Page{freeName(name), {std::move(record), std::nullopt, 0.0, {}}, 0});
    open_ += open_ > index ? 1 : 0;
}

bool TimelineBook::remove(int index) {
    if (index < 0 || index >= count() || index == open_) {
        return false;
    }
    pages_.erase(pages_.begin() + index);
    open_ -= open_ > index ? 1 : 0;
    return true;
}

TimelineBook::Parked TimelineBook::take(int index) { return std::exchange(pages_[static_cast<std::size_t>(index)].parked, {}); }

void TimelineBook::open(int index, Parked previous) {
    Page& leaving = pages_[static_cast<std::size_t>(open_)];
    leaving.parked = std::move(previous);
    leaving.used = ++clock_;
    open_ = index;
    boundHistories();
}

void TimelineBook::shiftAngle(int group, const QString& path, qint64 byUs) {
    for (Page& page : pages_) {
        if (!page.parked.record) {
            continue;
        }
        const FrameRate& rate = page.parked.record->model.frameRate();
        const int frames = static_cast<int>(rate.nearestFrame(RationalTime::fromMicroseconds(byUs)));
        auto changed = std::make_shared<TimelineRecord>(*page.parked.record);
        if (changed->model.shiftAngle(group, path.toStdString(), frames).shifted > 0) {
            page.parked.record = std::move(changed);
            page.parked.history.reset(); // it knows the old frames only
        }
    }
}

bool TimelineBook::replaceMedia(const QHash<QString, QString>& names) {
    bool any = false;
    for (Page& page : pages_) {
        if (!page.parked.record) {
            continue;
        }
        // A snapshot may be reading the record: it gets a new one.
        auto changed = std::make_shared<TimelineRecord>(*page.parked.record);
        const bool effects = changed->processing.effects.replaceMedia(names);
        if (changed->model.replaceSources(names) || effects) {
            page.parked.record = std::move(changed);
            page.parked.history.reset(); // it knows the old names only
            any = true;
        }
    }
    return any;
}

void TimelineBook::removeMedia(const QString& path) {
    const std::string source = path.toStdString();
    for (Page& page : pages_) {
        if (!page.parked.record) {
            continue;
        }
        if (page.parked.history && page.parked.history->mentions(source)) {
            page.parked.history.reset(); // undo could only bring back clips without a file
        }
        const std::vector<TimelineClip>& clips = page.parked.record->model.clips();
        if (std::any_of(clips.begin(), clips.end(), [&source](const TimelineClip& clip) { return clip.sourcePath == source; })) {
            auto changed = std::make_shared<TimelineRecord>(*page.parked.record);
            changed->model.removeClipsFromSourcePath(source);
            page.parked.record = std::move(changed);
        }
    }
}

bool TimelineBook::shows(const QString& path) const {
    const std::string source = path.toStdString();
    return std::any_of(pages_.begin(), pages_.end(), [&source](const Page& page) {
        return page.parked.record && std::any_of(page.parked.record->model.clips().begin(), page.parked.record->model.clips().end(),
                                                 [&source](const TimelineClip& clip) { return clip.sourcePath == source; });
    });
}

std::size_t TimelineBook::historyBytes() const noexcept {
    std::size_t bytes = 0;
    for (const Page& page : pages_) {
        bytes += page.parked.history ? page.parked.history->bytes() : 0;
    }
    return bytes;
}

void TimelineBook::boundHistories() {
    while (historyBytes() > MaximumHistoryBytes) {
        Page* oldest = nullptr;
        for (Page& page : pages_) {
            if (page.parked.history && page.parked.history->bytes() > 0 && (!oldest || page.used < oldest->used)) {
                oldest = &page;
            }
        }
        oldest->parked.history.reset();
    }
}
