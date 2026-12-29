// Kernels 60..63: depth of field (parameters and method:
// Defocus/DefocusProgram.h, CPU reference: Kernels/DefocusKernels.cpp).
const int DefocusLevelCount = 5;
const float DefocusClassRadius = 8.0;
const int DefocusTile = 32;
const int DefocusFront = 1;
const int DefocusBehind = 2;
const int DefocusFill = 3;

int dividedUp(int length, int by) { return (length + by - 1) / by; }

// The atlas of a picture of `size`.
int defocusColumn(ivec2 size) { return 2 * dividedUp(size.x, 4); }
int defocusTop(ivec2 size, int level) {
    int row = 0;
    for (int k = 1; k < level; ++k) {
        row += dividedUp(size.y, 1 << k);
    }
    return row;
}

float defocusSmooth(float low, float high, float x) {
    float t = clamp((x - low) / (high - low), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
float defocusClass(float radius) {
    return clamp(log2(max(radius, 1e-3) / DefocusClassRadius), 0.0, float(DefocusLevelCount));
}
float defocusWeight(int part, int level, float coc) {
    float front = defocusSmooth(0.0, 1.0, coc);
    return part == DefocusFill ? 1.0 - front
                               : (part == DefocusFront ? front : 1.0 - front) *
                                     max(0.0, 1.0 - abs(defocusClass(abs(coc)) - float(level)));
}

// part, level, x, y of a texel of the atlas; part 0 = nothing.
ivec4 defocusPlace(ivec2 size, ivec2 position) {
    int column = defocusColumn(size);
    int right = position.x >= column ? 1 : 0;
    int inside = position.x - right * column;
    int top = 0;
    for (int level = 1; level <= DefocusLevelCount; ++level) {
        int width = dividedUp(size.x, 1 << level);
        int height = dividedUp(size.y, 1 << level);
        int row = position.y - top;
        top += height;
        if (row < 0 || row >= height) {
            continue;
        }
        if (inside < width) {
            return ivec4(right == 1 ? DefocusBehind : DefocusFront, level, inside, row);
        }
        int fill = inside - column / 2;
        if (level >= 2 && right == 0 && fill >= 0 && fill < width) {
            return ivec4(DefocusFill, level, fill, row);
        }
    }
    return ivec4(0);
}

vec4 defocusLit(vec4 straight, float radius, float gain, float threshold) {
    vec4 result = premultipliedTexel(straight);
    if (gain > 0.0) {
        float peak = max(straight.r, max(straight.g, straight.b));
        result.rgb *= 1.0 + max(peak - threshold, 0.0) / max(peak, 1e-6) * gain * defocusSmooth(0.5, 2.0, radius);
    }
    return result;
}

vec4 defocusCoc(ivec2 position) {
    vec4 depth = fetch(position);
    float value = depth[clamp(int(parameter(1)), 0, 3)];
    int convention = int(parameter(0));
    bool there = depth.a > 0.0 && !isnan(value) && !isinf(value);
    float z = 0.0;
    if (there) {
        z = convention == 1 ? (value > 0.0 ? 1.0 / value : 0.0)
                            : (convention == 2 ? parameter(2) + value * (parameter(3) - parameter(2)) : value);
    }
    float front = max(parameter(4) - parameter(5), 1e-6);
    float behind = max(parameter(4) + parameter(5), 1e-6);
    float radius = 0.0;
    if (!(z > 0.0)) {
        radius = -parameter(6);
    } else if (z < front) {
        radius = parameter(6) * (front / z - 1.0);
    } else if (z > behind) {
        radius = parameter(6) * (behind / z - 1.0);
    }
    radius = clamp(radius, -parameter(7), parameter(7));
    return vec4(vec3(radius), 1.0);
}

// Appended: width and height of the picture.
vec4 defocusPack(ivec2 position) {
    ivec2 size = ivec2(parameter(0), parameter(1));
    int column = defocusColumn(size);
    vec4 result = vec4(0.0);
    if (all(lessThan(position, size))) {
        result.r = sourceTexel(position).r;
    }
    ivec4 place = defocusPlace(size, position);
    if (place.x != 0) {
        int block = 1 << place.y;
        ivec2 begin = place.zw * block;
        ivec2 end = min(begin + block, size);
        float weights = 0.0;
        float radii = 0.0;
        for (int y = begin.y; y < end.y; ++y) {
            for (int x = begin.x; x < end.x; ++x) {
                float c = sourceTexel(ivec2(x, y)).r;
                float w = defocusWeight(place.x, place.y, c);
                weights += w;
                radii += w * abs(c);
            }
        }
        result.g = weights > 0.0 ? radii / weights : 0.0;
        result.b = weights / float((end.x - begin.x) * (end.y - begin.y));
    }
    bool right = position.x >= column;
    ivec2 tile = ivec2(position.x - (right ? column : 0), position.y);
    if (tile.x < dividedUp(size.x, DefocusTile) && tile.y < dividedUp(size.y, DefocusTile)) {
        int mask = 0;
        ivec2 end = min((tile + 1) * DefocusTile, size);
        for (int y = tile.y * DefocusTile; y < end.y; ++y) {
            for (int x = tile.x * DefocusTile; x < end.x; ++x) {
                float c = sourceTexel(ivec2(x, y)).r;
                if (right ? c >= 1.0 : c <= 0.0) {
                    continue;
                }
                float at = defocusClass(abs(c));
                mask |= (1 << int(floor(at))) | (1 << int(ceil(at)));
            }
        }
        result.a = float(mask);
    }
    return result;
}

// p0, p1: gain, threshold; appended: size of the picture.
vec4 defocusLevels(ivec2 position) {
    ivec2 size = ivec2(parameter(2), parameter(3));
    ivec4 place = defocusPlace(size, position);
    if (place.x != 0) {
        int block = 1 << place.y;
        ivec2 begin = place.zw * block;
        ivec2 end = min(begin + block, size);
        vec4 sum = vec4(0.0);
        float weights = 0.0;
        for (int y = begin.y; y < end.y; ++y) {
            for (int x = begin.x; x < end.x; ++x) {
                float c = sourceTexel(ivec2(x, y)).r;
                float w = defocusWeight(place.x, place.y, c);
                if (w > 0.0) {
                    sum += defocusLit(secondTexel(ivec2(x, y)), abs(c), parameter(0), parameter(1)) * w;
                    weights += w;
                }
            }
        }
        return weights > 0.0 ? sum / weights : vec4(0.0);
    }
    int column = defocusColumn(size);
    ivec2 tile = position - ivec2(column + column / 2, defocusTop(size, 2));
    ivec2 tiles = ivec2(dividedUp(size.x, DefocusTile), dividedUp(size.y, DefocusTile));
    if (any(lessThan(tile, ivec2(0))) || any(greaterThanEqual(tile, tiles))) {
        return vec4(0.0);
    }
    ivec2 masks = ivec2(0);
    const int most = 1 << (DefocusLevelCount - 1);
    for (int dy = -most; dy <= most; ++dy) {
        for (int dx = -most; dx <= most; ++dx) {
            ivec2 at = tile + ivec2(dx, dy);
            if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, tiles))) {
                continue;
            }
            int away = max(abs(dx), abs(dy));
            int reaching = 0;
            for (int k = 0; k <= DefocusLevelCount; ++k) {
                reaching |= away <= max(1, (1 << k) / 2) ? 1 << k : 0;
            }
            masks |= ivec2(int(sourceTexel(at).a), int(sourceTexel(at + ivec2(column, 0)).a)) & reaching;
        }
    }
    return vec4(vec2(masks), 0.0, 1.0);
}

// p3 blades, p4 curvature, p5 p6 turn, p7 squeeze. The share of a disc of
// `radius` texels around the middle at `at`; `eye`: the second disc of a cat's eye.
float defocusDisc(vec2 at, float radius, vec2 eye) {
    at.x *= parameter(7);
    float size = length(at);
    float distance = size;
    int blades = int(parameter(3));
    if (blades > 0) {
        vec2 turned = vec2(parameter(5) * at.x + parameter(6) * at.y, -parameter(6) * at.x + parameter(5) * at.y);
        float wedge = 6.2831853 / float(blades);
        // The blade whose middle is nearest.
        float angle = floor(atan(turned.y, turned.x) / wedge + 0.5) * wedge;
        float along = max(dot(turned, vec2(cos(angle), sin(angle))), 0.0);
        float edge = cos(0.5 * wedge) * size / max(along, 1e-6);
        distance = size / max(edge + (1.0 - edge) * parameter(4), 1e-6);
    }
    float result = clamp(radius - distance + 0.5, 0.0, 1.0);
    if (eye != vec2(0.0)) {
        result *= clamp(radius - length(at - eye * radius) + 0.5, 0.0, 1.0);
    }
    return result;
}

// Adds what class `k` in front of the focus or behind it gives to `position`.
void defocusCollect(ivec2 position, ivec2 size, int k, bool front, float limit, vec2 eye, float share, inout vec4 sum,
                    inout float weights) {
    float texel = float(1 << k);
    vec2 u = (vec2(position) + 0.5) / texel;
    float reach = min(min(2.0 * DefocusClassRadius * texel, parameter(2)), limit) / texel + 1.0;
    ivec2 last = ivec2(dividedUp(size.x, 1 << k), dividedUp(size.y, 1 << k)) - 1;
    ivec2 origin = k == 0 ? ivec2(0) : ivec2(front ? 0 : defocusColumn(size), defocusTop(size, k));
    ivec2 begin = ivec2(floor(u - reach));
    ivec2 end = ivec2(floor(u + reach));
    for (int y = begin.y; y <= end.y; ++y) {
        for (int x = begin.x; x <= end.x; ++x) {
            ivec2 at = origin + clamp(ivec2(x, y), ivec2(0), last);
            vec4 packed_ = secondTexel(at);
            float weight = packed_.b;
            float r = packed_.g;
            if (k == 0) {
                weight = defocusWeight(front ? DefocusFront : DefocusBehind, 0, packed_.r);
                r = abs(packed_.r);
            }
            if (weight <= 0.0) {
                continue;
            }
            float disc = max(min(r, limit) / texel, 0.5);
            weight *= defocusDisc(u - vec2(x, y) - 0.5, disc, eye);
            if (weight <= 0.0) {
                continue;
            }
            weight /= max(3.14159265 * (disc * disc + 1.0 / 12.0) * share, 1.0);
            sum += (k == 0 ? defocusLit(sourceTexel(at), r, parameter(0), parameter(1)) : thirdTexel(at)) * weight;
            weights += weight;
        }
    }
}

vec4 defocusGather(ivec2 position) {
    ivec2 size = ivec2(pass.width, pass.height);
    int column = defocusColumn(size);
    float radius = abs(secondTexel(position).r);
    ivec2 masks = ivec2(thirdTexel(ivec2(column + column / 2, defocusTop(size, 2)) + position / DefocusTile).rg);
    vec4 own = sourceTexel(position);
    if (masks.x == 0 && radius < 0.5) {
        return own;
    }
    vec2 eye = vec2(0.0);
    float share = parameter(9);
    if (parameter(8) > 0.0) {
        vec2 at = (vec2(position) + 0.5) / vec2(size);
        eye = parameter(8) * (((at - vec2(parameter(10), parameter(11))) / vec2(parameter(12), parameter(13))) * 2.0 - 1.0) * 0.70710678;
        float halfway = min(0.5 * length(eye), 0.999);
        share *= 0.63661977 * (acos(halfway) - halfway * sqrt(1.0 - halfway * halfway));
    }
    vec4 front = vec4(0.0);
    vec4 back = vec4(0.0);
    float frontWeight = 0.0;
    float backWeight = 0.0;
    int deepest = int(ceil(defocusClass(radius)));
    for (int k = 0; k <= DefocusLevelCount; ++k) {
        if ((masks.x & (1 << k)) != 0) {
            defocusCollect(position, size, k, true, 1e9, eye, share, front, frontWeight);
        }
        // What lies behind this pixel is no wider here than the pixel itself.
        if (k <= deepest + 1 && (masks.y & (1 << k)) != 0) {
            defocusCollect(position, size, k, false, max(radius, 0.5), eye, share, back, backWeight);
        }
    }
    if (frontWeight <= 0.0 && radius < 0.5) {
        return own; // to the bit
    }
    float cover = min(frontWeight * 1.06, 1.0);
    if (cover < 1.0 && backWeight < 1e-3) {
        // Uncovered by a blurred edge: what lies around it further back.
        int k = clamp(deepest, 2, DefocusLevelCount);
        float texel = float(1 << k);
        vec2 u = (vec2(position) + 0.5) / texel;
        float reach = max(radius / texel, 1.0) + 1.0;
        ivec2 levelSize = ivec2(dividedUp(size.x, 1 << k), dividedUp(size.y, 1 << k));
        ivec2 origin = ivec2(column / 2, defocusTop(size, k));
        ivec2 begin = max(ivec2(floor(u - reach)), ivec2(0));
        ivec2 end = min(ivec2(floor(u + reach)), levelSize - 1);
        for (int y = begin.y; y <= end.y; ++y) {
            for (int x = begin.x; x <= end.x; ++x) {
                ivec2 at = origin + ivec2(x, y);
                float nearer = max(1.0 - length(u - vec2(x, y) - 0.5) / (reach + 0.5), 0.0);
                float weight = secondTexel(at).b * nearer * nearer;
                if (weight > 0.0) {
                    back += thirdTexel(at) * weight;
                    backWeight += weight;
                }
            }
        }
    }
    if (frontWeight <= 0.0 && backWeight <= 0.0) {
        return own;
    }
    vec4 sum = vec4(0.0);
    if (frontWeight > 0.0) {
        sum += front / frontWeight * (backWeight > 0.0 ? cover : 1.0);
    }
    if (backWeight > 0.0) {
        sum += back / backWeight * (1.0 - cover);
    }
    sum.a = clamp(sum.a, 0.0, 1.0);
    return unpremultiplied(sum);
}
