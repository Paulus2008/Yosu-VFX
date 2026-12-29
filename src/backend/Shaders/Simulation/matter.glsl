// What liquids and grains share: where they come from, and what they flow round. Who
// includes this declares `pass`, with the grid in `origin`, the colliders in `range.zw`,
// and where in the frame of `frame` seconds the step ends in `ended`.

vec3 worldOf(vec3 at) { return pass.origin.xyz + at * pass.origin.w; }

// How far a collider is from a point of the world, its thickness taken off, metres; not
// exact, but no less than `least` if it is farther than that.
float colliderDistance(ColliderRecord c, vec3 world, float least, out vec3 local) {
    // It moves within the frame: seen from where it is at the end, the point does.
    local = (c.inverse * vec4(world, 1.0)).xyz;
    if (pass.ended < 1.0 && c.before != c.world) {
        vec3 back = ((c.world - c.before) * vec4(local, 1.0)).xyz * (1.0 - pass.ended);
        local = (c.inverse * vec4(world + back, 1.0)).xyz;
    }
    float scale = scaleOf(c.world);
    if (c.kind.x == ColliderCard) {
        vec2 off = max(abs(local.xy) - c.shape.xy, 0.0);
        return length(vec3(off, local.z)) * scale - max(c.surface.x, 0.75 * pass.origin.w);
    }
    if (c.kind.x == ColliderFloor) {
        return world.y - c.shape.x - c.surface.x;
    }
    FieldRecord field = fields[c.kind.z];
    vec3 end = field.origin.xyz + vec3(field.size.xyz - 1) * field.origin.w;
    float outside = length(max(max(field.origin.xyz - local, local - end), 0.0)) * scale - c.surface.x;
    return outside >= least ? outside : fieldAt(c.kind.z, local) * scale - c.surface.x;
}
// The nearest collider of a place, -1: none; its velocity and friction.
float nearestCollider(vec3 world, out vec3 velocity, out float friction, out int which) {
    float least = 1e9;
    velocity = vec3(0.0);
    friction = 0.0;
    which = -1;
    vec3 there = vec3(0.0);
    for (int i = 0; i < pass.range.w; ++i) {
        vec3 local;
        float d = colliderDistance(colliders[pass.range.z + i], world, least, local);
        if (d < least) {
            least = d;
            which = pass.range.z + i;
            there = local;
        }
    }
    if (which >= 0) {
        velocity = colliders[which].kind.x == ColliderFloor ? vec3(0.0) : motionOf(colliders[which], there, pass.frame) * colliders[which].surface.z;
        friction = colliders[which].surface.y;
    }
    return least;
}
float nearestCollider(vec3 world, out vec3 velocity, out float friction) {
    int which;
    return nearestCollider(world, velocity, friction, which);
}
// Of a source, in cells; `local`: the place in its space.
float shapeDistance(EmitterRecord e, vec3 at, out vec3 local) {
    local = (inverse(e.world) * vec4(worldOf(at), 1.0)).xyz;
    float scale = scaleOf(e.world);
    int shape = int(e.shape.w);
    vec3 half_ = 0.5 * e.shape.xyz;
    float d;
    if (shape == 0) {
        vec3 q = abs(local) - half_;
        d = length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0);
    } else if (shape == 1) {
        vec3 radii = max(half_, 1e-6);
        d = (length(local / radii) - 1.0) * min(radii.x, min(radii.y, radii.z));
    } else if (shape == 2) { // a nozzle: a round pipe along y
        vec2 q = vec2(length(local.xz) - half_.x, abs(local.y) - half_.y);
        d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0);
    } else {
        d = fieldAt(e.source.z, local);
    }
    return d * scale / pass.origin.w;
}
vec3 shapeSpeed(EmitterRecord e, vec3 local) {
    return e.direction.xyz + ((e.world - e.before) * vec4(local, 1.0)).xyz / pass.frame * e.spread.w;
}
