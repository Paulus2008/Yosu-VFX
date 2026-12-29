#include "BakedFrames.h"

#include <QObject>

#include <algorithm>
#include <utility>

BakedFrames::Entry& BakedFrames::ask(std::uint64_t identity, std::int32_t step, bool preview) {
    const auto known = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.identity == identity && e.step == step && e.preview == preview; });
    if (known != entries_.end()) {
        return *known;
    }
    entries_.push_back({identity, step, preview, std::async(std::launch::async, [&store = store_, identity, step, preview] {
                            Read read;
                            read.frame = store.load(identity, step, &read.error, preview);
                            return read;
                        }).share()});
    return entries_.back();
}

std::shared_ptr<const SimulationFrame> BakedFrames::frame(std::uint64_t identity, std::int32_t step, bool preview, QString* error) {
    const SimulationStore::Bake bake = store_.find(identity);
    if (!bake) {
        *error = QObject::tr("The simulation is not baked.");
        return nullptr;
    }
    step = std::clamp(step, 0, bake.last);
    const bool changed = std::exchange(revision_, store_.revision()) != store_.revision();
    const std::int32_t way = step < last_ ? -1 : 1;
    last_ = step;
    // What is on its way stays until it is there: letting go would wait for it.
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& e) {
                       const std::int32_t off = (e.step - step) * way;
                       return e.isDone() && (changed || (e.identity == identity && (off < 0 || off > Ahead || e.preview != preview)) || entries_.size() > 16);
                   }), entries_.end());
    Entry& entry = ask(identity, step, preview);
    ready_ += entry.isDone() ? 1 : 0;
    const std::shared_future<Read> wanted = entry.read;
    for (std::int32_t n = 1; n <= Ahead; ++n) {
        if (const std::int32_t next = step + n * way; next >= 0 && next <= bake.last) {
            ask(identity, next, preview);
        }
    }
    const Read& read = wanted.get();
    *error = read.error;
    return read.frame;
}
