#include "MackieSurface.h"

std::unique_ptr<MackieSurface> MackieSurface::open(const QString& input, const QString& output, EventHandler handler, QString* error) {
    std::unique_ptr<MackieSurface> surface(new MackieSurface(input, std::move(handler)));
    surface->port_ = MidiPort::open(input, output, [self = surface.get()](std::uint8_t status, std::uint8_t first, std::uint8_t second) {
        std::optional<SurfaceEvent> event;
        {
            const std::lock_guard<std::mutex> lock(self->mutex_);
            event = self->protocol_.receive(status, first, second);
        }
        if (event) {
            self->handler_(*event);
        }
    }, error);
    return surface->port_ ? std::move(surface) : nullptr;
}

void MackieSurface::show(const SurfaceState& state) {
    std::vector<MackieProtocol::Bytes> messages;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        messages = protocol_.show(state);
    }
    for (const MackieProtocol::Bytes& message : messages) {
        port_->send(message);
    }
}
