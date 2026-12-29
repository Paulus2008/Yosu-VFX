// Mask generators and mask mix (CPU reference: Effects/Kernels/MaskKernels.cpp).
// A mask is (m, m, m, m).

// Mask value from a signed distance (px, negative inside): t runs 0 -> 1
// across `feather` px centred on the edge (a step without feather). The
// falloff program at `curve` shapes it; without one (length 0) smoothstep.
float maskCoverage(float distance, float feather, int curve) {
    float t = feather <= 0.0 ? (distance <= 0.0 ? 1.0 : 0.0)
                             : clamp(0.5 - distance / feather, 0.0, 1.0);
    if (int(parameter(curve)) > 0) {
        return evalCurve(curve, t);
    }
    return t * t * (3.0 - 2.0 * t);
}

vec4 maskValue(float m, float invert, float opacity) {
    if (invert > 0.5) {
        m = 1.0 - m;
    }
    return vec4(m * opacity);
}

// Signed distance to an ellipse with half axes a, b: the nearest point is
// moved along the circle of curvature (6 steps reach float precision).
float ellipseDistance(vec2 position, float a, float b) {
    vec2 p = abs(position);
    vec2 axes = vec2(a, b);
    vec2 t = vec2(0.70710678);
    for (int i = 0; i < 6; ++i) {
        vec2 e = vec2((a * a - b * b) * (t.x * t.x * t.x) / a,
                      (b * b - a * a) * (t.y * t.y * t.y) / b);
        vec2 r = axes * t - e;
        vec2 q = p - e;
        float scale = sqrt(dot(r, r) / max(dot(q, q), 1e-12));
        t = clamp((q * scale + e) / axes, vec2(0.0), vec2(1.0));
        t /= max(length(t), 1e-6);
    }
    float distance = length(axes * t - p);
    vec2 u = position / axes;
    return dot(u, u) < 1.0 ? -distance : distance;
}

// Kernel 17: rectangle / ellipse (1 approximate, 2 true distance); rotation arrives as cos, sin.
vec4 maskShape(ivec2 position) {
    float w = float(pass.width);
    float h = float(pass.height);
    float dx = float(position.x) + 0.5 - parameter(1) * w;
    float dy = float(position.y) + 0.5 - parameter(2) * h;
    float hx = max(parameter(3) * w * 0.5, 1e-3);
    float hy = max(parameter(4) * h * 0.5, 1e-3);
    float lx = parameter(5) * dx + parameter(6) * dy;
    float ly = -parameter(6) * dx + parameter(5) * dy;
    float distance;
    if (parameter(0) > 1.5) {
        distance = ellipseDistance(vec2(lx, ly), hx, hy);
    } else if (parameter(0) > 0.5) {
        float ex = lx / hx;
        float ey = ly / hy;
        distance = (sqrt(ex * ex + ey * ey) - 1.0) * min(hx, hy);
    } else {
        float qx = abs(lx) - hx;
        float qy = abs(ly) - hy;
        float ox = max(qx, 0.0);
        float oy = max(qy, 0.0);
        distance = sqrt(ox * ox + oy * oy) + min(max(qx, qy), 0.0);
    }
    return maskValue(maskCoverage(distance - parameter(10), parameter(7), 11), parameter(8), parameter(9));
}

const int SplineSteps = 8;
const int MaskSplinePoints = 8;
const int SplineOffset = 4 + 2 * MaskSplinePoints;

float splinePoint(int index, int count, int axis) {
    int i = (index + count) % count; // index >= -1; GLSL % is undefined below 0
    return parameter(4 + i * 2 + axis) * (axis == 0 ? float(pass.width) : float(pass.height));
}

vec2 splineVertex(int count, int k) {
    int segment = k / SplineSteps;
    float t = float(k % SplineSteps) / float(SplineSteps);
    vec2 result;
    for (int axis = 0; axis < 2; ++axis) {
        float p0 = splinePoint(segment - 1, count, axis);
        float p1 = splinePoint(segment, count, axis);
        float p2 = splinePoint(segment + 1, count, axis);
        float p3 = splinePoint(segment + 2, count, axis);
        result[axis] = 0.5 * (2.0 * p1 + (p2 - p0) * t +
                              (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t +
                              (3.0 * p1 - p0 - 3.0 * p2 + p3) * t * t * t);
    }
    return result;
}

// Kernel 18: closed Catmull-Rom curve as a polygon; inside by crossings.
vec4 maskSpline(ivec2 position) {
    int count = clamp(int(parameter(0) + 0.5), 3, MaskSplinePoints);
    int vertices = count * SplineSteps;
    float px = float(position.x) + 0.5;
    float py = float(position.y) + 0.5;
    bool inside = false;
    float nearest = 1e30;
    vec2 a = splineVertex(count, 0);
    for (int i = 0; i < vertices; ++i) {
        vec2 b = splineVertex(count, (i + 1) % vertices);
        float ex = b.x - a.x;
        float ey = b.y - a.y;
        float wx = px - a.x;
        float wy = py - a.y;
        float t = clamp((wx * ex + wy * ey) / max(ex * ex + ey * ey, 1e-12), 0.0, 1.0);
        float rx = wx - ex * t;
        float ry = wy - ey * t;
        nearest = min(nearest, sqrt(rx * rx + ry * ry));
        if ((a.y > py) != (b.y > py)) {
            float crossing = a.x + (py - a.y) * ex / ey;
            if (px < crossing) {
                inside = !inside;
            }
        }
        a = b;
    }
    return maskValue(maskCoverage((inside ? -nearest : nearest) - parameter(SplineOffset), parameter(1), SplineOffset + 1),
                     parameter(2), parameter(3));
}

vec4 maskInvert(ivec2 position) {
    return vec4(1.0 - clamp(fetch(position).a, 0.0, 1.0));
}

// Kernel 16: mask (source alpha), effect result (top held), its input
// (below): the result where the mask is set.
vec4 maskMix(ivec2 position) {
    float m = clamp(fetch(position).a, 0.0, 1.0);
    vec4 e = premultipliedTexel(secondTexel(position));
    vec4 a = premultipliedTexel(thirdTexel(position));
    return unpremultiplied(a * (1.0 - m) + e * m);
}

// Kernel 33: the held picture with its alpha times the mask (source).
vec4 maskApply(ivec2 position) {
    float m = clamp(fetch(position).a, 0.0, 1.0);
    vec4 picture = secondTexel(position);
    return vec4(picture.rgb, picture.a * m);
}
