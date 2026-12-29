#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <cstdint>
#include <string>

struct Scene3D;

enum class UpAxis : std::uint8_t { Y = 0, Z = 1 };
enum class Handedness : std::uint8_t { Right = 0, Left = 1 };

// Axes and units of a source file. The internal convention of the whole 3D
// path is CoordinateConvention::internal(): right-handed, Y up, metres.
// Every importer converts into it while loading, so Merge3D, cameras and
// shaders never see format quirks:
//   OBJ   no metadata: the import settings say (default Y up, metres)
//   USD   upAxis + metersPerUnit of the stage (default Y up, centimetres)
//   FBX   the file's axis system and unit (often Y up, centimetres)
struct CoordinateConvention {
    UpAxis up = UpAxis::Y;
    Handedness handedness = Handedness::Right;
    double metersPerUnit = 1.0;

    static constexpr CoordinateConvention internal() { return {}; }
    bool operator==(const CoordinateConvention& o) const {
        return up == o.up && handedness == o.handedness && metersPerUnit == o.metersPerUnit;
    }
    bool operator!=(const CoordinateConvention& o) const { return !(*this == o); }
    bool isInternal() const { return *this == internal(); }

    // Settings / project form: "y" / "z", "right" / "left".
    static std::string upName(UpAxis axis);
    static UpAxis upFromName(const std::string& name, UpAxis fallback = UpAxis::Y);
    static std::string handednessName(Handedness value);
    static Handedness handednessFromName(const std::string& name,
                                         Handedness fallback = Handedness::Right);
};

// The matrix C that maps a point of `source` into the internal convention:
// unit scale, Z-up -> Y-up (rotation -90 deg about X: +Z becomes +Y and +Y
// becomes -Z) and a left-handed source mirrored on Z (det C < 0).
Mat4 conversionToInternal(const CoordinateConvention& source);

// Converts a whole imported scene in place. Vertices are baked (positions
// and normals transformed, winding flipped for mirroring conventions, so
// front faces stay counter-clockwise) and every local matrix is conjugated,
// L' = C L C^-1, so world' = C W C^-1 and world' * C v = C (W v). With a
// uniform unit scale the rotation part of cameras stays a pure rotation and
// only translations scale: camera optics (near/far in metres) stay valid.
// Shared meshes (used by several nodes) are converted once.
void normalizeScene(Scene3D& scene, const CoordinateConvention& source);
