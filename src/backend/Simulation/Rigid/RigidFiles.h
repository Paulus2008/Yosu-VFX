#pragma once

#include "RigidFrame.h"

#include <QByteArray>

#include <functional>

// Rigid bodies as files of a bake: a shape once, where its pieces are for every frame.
// Without loss and checked, as the rest of it (PackedArrays.h).
namespace RigidFiles {

QByteArray packSolid(const RigidSolid& solid); // without its bonds: only a world needs them
RigidSolidHandle unpackSolid(const QByteArray& file); // null: damaged

QByteArray packFrame(const RigidFrame& frame);
// `solidOf` finds the shapes by their keys. False: damaged, or one is missing.
bool unpackFrame(const QByteArray& file, const std::function<RigidSolidHandle(std::uint64_t)>& solidOf, RigidFrame* frame);

} // namespace RigidFiles
