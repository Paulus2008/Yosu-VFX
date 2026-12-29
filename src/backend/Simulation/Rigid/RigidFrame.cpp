#include "RigidFrame.h"

#include <cmath>

Mat4 RigidMotion::place() const {
    const float x = rotation[0], y = rotation[1], z = rotation[2], w = rotation[3];
    Mat4 m;
    m.at(0, 0) = 1.0F - 2.0F * (y * y + z * z);
    m.at(0, 1) = 2.0F * (x * y - z * w);
    m.at(0, 2) = 2.0F * (x * z + y * w);
    m.at(1, 0) = 2.0F * (x * y + z * w);
    m.at(1, 1) = 1.0F - 2.0F * (x * x + z * z);
    m.at(1, 2) = 2.0F * (y * z - x * w);
    m.at(2, 0) = 2.0F * (x * z - y * w);
    m.at(2, 1) = 2.0F * (y * z + x * w);
    m.at(2, 2) = 1.0F - 2.0F * (x * x + y * y);
    m.at(0, 3) = position.x;
    m.at(1, 3) = position.y;
    m.at(2, 3) = position.z;
    return m;
}

Mat4 RigidMotion::placeAfter(float seconds) const {
    const float speed = length(spin);
    const float half = 0.5F * speed * seconds;
    const float s = speed > 1e-9F ? std::sin(half) / speed : 0.5F * seconds;
    RigidMotion turn;
    turn.rotation[0] = spin.x * s;
    turn.rotation[1] = spin.y * s;
    turn.rotation[2] = spin.z * s;
    turn.rotation[3] = std::cos(half);
    // About the centre of mass, which goes on.
    return translation(centre + velocity * seconds) * turn.place() * translation(centre * -1.0F) * place();
}
