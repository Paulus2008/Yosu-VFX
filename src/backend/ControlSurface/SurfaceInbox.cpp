#include "SurfaceInbox.h"

std::vector<SurfaceEvent> SurfaceInbox::take() {
    awake_.store(false, std::memory_order_release); // before reading: what comes now wakes again
    std::vector<SurfaceEvent> result;
    // Of each control: its last event in `result`, plus one. Turns and settings of
    // different controls may change places, buttons keep theirs.
    std::array<std::size_t, SurfaceControlCount> last{};
    SurfaceEvent event;
    while (ring_.pop(&event)) {
        if (indexOf(event.control) >= SurfaceControlCount) {
            continue;
        }
        std::size_t& at = last[indexOf(event.control)];
        const bool moves = event.kind == SurfaceEvent::Kind::Turn || event.kind == SurfaceEvent::Kind::Set;
        if (at > 0 && moves && result[at - 1].kind == event.kind) {
            float& value = result[at - 1].value;
            value = event.kind == SurfaceEvent::Kind::Turn ? value + event.value : event.value;
            continue;
        }
        if (!moves) {
            last.fill(0); // nothing after a button moves before it
        }
        result.push_back(event);
        at = moves ? result.size() : 0;
    }
    return result;
}
