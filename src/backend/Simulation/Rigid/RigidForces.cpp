#include "RigidForces.h"

#include "backend/Simulation/Fields/FlowNoise.h"

#include <algorithm>
#include <cmath>

void addForce(const ForceRecord& f, const std::optional<SimulationField>& field, const FieldPlace& place, RigidPush* push) {
    const Vec3& p = place.position;
    const Vec3& v = place.velocity;
    const Vec3 off = p - Vec3{f.position[0], f.position[1], f.position[2]};
    const Vec3 way{f.direction[0], f.direction[1], f.direction[2]};
    const float strength = f.direction[3];
    const auto kind = static_cast<ForceKind>(f.kind[0]);
    float falloff = 1.0F;
    if (f.position[3] > 0.0F && kind != ForceKind::Gravity) {
        const float r = std::clamp(1.0F - length(off) / f.position[3], 0.0F, 1.0F);
        falloff = r * r * (3.0F - 2.0F * r);
    }
    const float k = f.shape[0] * falloff;
    if (f.kind[0] == ForceRecord::Field) { // along `way` where it is no vector
        const Vec3 value = !field ? Vec3{} : field->isVector() ? field->at(place) * strength : way * (field->amountAt(place) * strength);
        if (f.shape[0] > 0.0F) {
            push->response += k;
            push->flow = push->flow + value * k;
        } else {
            push->acceleration = push->acceleration + value * falloff;
        }
        return;
    }
    switch (kind) {
    case ForceKind::Gravity: push->acceleration = push->acceleration + way * strength; break;
    case ForceKind::Wind:
        push->response += k;
        push->flow = push->flow + way * (k * strength);
        break;
    case ForceKind::Turbulence:
        push->response += k;
        if (k > 0.0F) {
            push->flow = push->flow + turbulenceAt(p, f.shape[1], place.seconds * f.shape[2], f.kind[1]) * (k * strength);
        }
        break;
    case ForceKind::Vortex: { // round the axis; the pull keeps it on its circle
        const Vec3 arm = off - way * dot(off, way);
        const float r = length(arm);
        if (r > 1e-5F) {
            const Vec3 around = cross(way, arm) * (1.0F / r);
            push->response += k;
            push->flow = push->flow + (around * strength + way * dot(v, way)) * k;
            const float speed = dot(v, around);
            push->acceleration = push->acceleration - arm * (std::min(speed * speed / r, 1.0e4F) * falloff / r);
        }
        break;
    }
    case ForceKind::Attractor: {
        const float r = length(off);
        push->acceleration = push->acceleration - (r > 1e-5F ? off * (strength * falloff / r) : Vec3{});
        break;
    }
    case ForceKind::Drag: push->response += std::max(strength, 0.0F) * falloff; break;
    case ForceKind::Neighbours: break; // of particles alone
    }
}

Vec3 pushed(const Vec3& v, const RigidPush& push, float seconds) {
    if (push.response * seconds > 1e-4F) {
        const Vec3 rest = (push.acceleration + push.flow) * (1.0F / push.response);
        return rest + (v - rest) * std::exp(-push.response * seconds);
    }
    return v + (push.acceleration + push.flow - v * push.response) * seconds;
}
