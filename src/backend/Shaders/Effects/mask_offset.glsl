// Kernels 66..68: a mask grown or shrunk by a true distance (layout and idea:
// Kernels/MaskOffset.h, CPU reference: MaskOffset.cpp). The size of a picture that
// is read at another size comes after the parameters.

float maskLevel(ivec2 position, ivec2 size) {
    return clamp(sourceTexel(clamp(position, ivec2(0), size - 1)).a, 0.0, 1.0);
}

vec4 distanceSeed(ivec2 cell) {
    ivec2 size = ivec2(parameter(0), parameter(1));
    // The crossing nearest to the middle of the cell, and the pixel beside it
    // that is cut more evenly.
    float nearest = 1e30;
    ivec2 at = ivec2(0);
    vec2 offset = vec2(0.0);
    bool ramp = false; // both sides are cut: the edge is wider than a pixel
    for (int i = 0; i < 4; ++i) {
        ivec2 inCell = ivec2(i & 1, i >> 1);
        ivec2 p = 2 * cell + inCell;
        if (any(greaterThanEqual(p, size))) {
            continue;
        }
        float a = maskLevel(p, size);
        for (int axis = 0; axis < 2; ++axis) {
            ivec2 direction = ivec2(1 - axis, axis);
            float b = maskLevel(p + direction, size);
            if ((a >= 0.5) == (b >= 0.5)) {
                continue;
            }
            float t = (0.5 - a) / (b - a);
            vec2 crossing = vec2(inCell) - 0.5 + t * vec2(direction);
            float d = dot(crossing, crossing);
            if (d < nearest) {
                nearest = d;
                offset = crossing;
                at = p + (t > 0.5 ? direction : ivec2(0));
                ramp = min(a, b) > 0.0 && max(a, b) < 1.0;
            }
        }
    }
    if (nearest > 1e29) {
        return vec4(0.0);
    }
    float nw = maskLevel(at + ivec2(-1, -1), size);
    float ne = maskLevel(at + ivec2(1, -1), size);
    float sw = maskLevel(at + ivec2(-1, 1), size);
    float se = maskLevel(at + ivec2(1, 1), size);
    float n = maskLevel(at + ivec2(0, -1), size);
    float s = maskLevel(at + ivec2(0, 1), size);
    float w = maskLevel(at + ivec2(-1, 0), size);
    float e = maskLevel(at + ivec2(1, 0), size);
    vec2 slope = vec2(ne + 2.0 * e + se - nw - 2.0 * w - sw, sw + 2.0 * s + se - nw - 2.0 * n - ne); // Sobel
    if (length(slope) < 1e-4) {
        return vec4(offset, 0.0, 1.0);
    }
    float cut = maskLevel(at, size);
    if (!ramp && cut > 0.0 && cut < 1.0) {
        // An antialiased edge runs through this pixel as far from its middle as
        // the pixel is covered more than half.
        offset = vec2(at - 2 * cell) - 0.5 - normalize(slope) * (cut - 0.5);
    }
    return vec4(offset, atan(slope.y, slope.x), 1.0);
}

vec4 distanceFlood(ivec2 cell) {
    int stride = int(parameter(0));
    vec4 best = vec4(0.0);
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            ivec2 moved = stride * ivec2(i, j);
            vec4 seed = fetchBorder(cell + moved, ivec2(pass.width, pass.height));
            seed.xy += vec2(2 * moved);
            if (seed.w > 0.5 && (best.w < 0.5 || dot(seed.xy, seed.xy) < dot(best.xy, best.xy))) {
                best = seed;
            }
        }
    }
    return best;
}

vec4 distanceMask(ivec2 position) {
    ivec2 size = ivec2(parameter(3), parameter(4));
    ivec2 cell = position / 2;
    float nearest = 1e30;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            ivec2 at = cell + ivec2(i, j);
            vec4 seed = fetchBorder(at, size);
            if (seed.w < 0.5) {
                continue;
            }
            // From the pixel to the middle of the piece, then along it.
            vec2 offset = vec2(2 * at - position) + 0.5 + seed.xy;
            vec2 tangent = vec2(-sin(seed.z), cos(seed.z));
            offset += clamp(-dot(offset, tangent), -parameter(2), parameter(2)) * tangent;
            nearest = min(nearest, dot(offset, offset));
        }
    }
    float d = sqrt(nearest) * (clamp(secondTexel(position).a, 0.0, 1.0) >= 0.5 ? -1.0 : 1.0);
    float softness = parameter(1);
    float t = clamp(0.5 - (d - parameter(0)) / max(softness, 1.0), 0.0, 1.0);
    return vec4(softness > 1.0 ? t * t * (3.0 - 2.0 * t) : t);
}
