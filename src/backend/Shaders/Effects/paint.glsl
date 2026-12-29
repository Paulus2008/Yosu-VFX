// Kernel 64: brush strokes on a grid (layout: Roto/PaintProgram.h, CPU
// reference: Kernels/PaintKernel.cpp). Current: where strokes take pictures
// from, held: the painting.
const int PaintHeader = 8;
const int PaintStrokeFloats = 15;

vec4 paintSample(bool painting, vec2 at) {
    vec2 low = floor(at - 0.5);
    vec2 f = at - 0.5 - low;
    vec4 sum = vec4(0.0);
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            ivec2 p = ivec2(low) + ivec2(dx, dy);
            if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, ivec2(pass.width, pass.height)))) {
                continue;
            }
            sum += premultipliedTexel(painting ? secondTexel(p) : sourceTexel(p)) * (dx == 1 ? f.x : 1.0 - f.x) * (dy == 1 ? f.y : 1.0 - f.y);
        }
    }
    return sum;
}

// Stroke `index` onto `result` (times alpha).
bool paintStroke(int index, float cover, ivec2 position, inout vec4 result) {
    int s = PaintHeader + index * PaintStrokeFloats;
    cover *= parameter(s + 2);
    if (cover <= 0.0) {
        return false;
    }
    int from = int(parameter(s + 7));
    vec4 top = vec4(parameterVector(s + 4), 1.0);
    if (from > 0) {
        if (parameter(s + 8) < 0.5) {
            top = premultipliedTexel(from == 1 ? sourceTexel(position) : secondTexel(position));
        } else {
            float h = float(pass.height);
            vec3 at = vec3((vec2(position) + 0.5) / h, 1.0);
            top = paintSample(from == 2, vec2(dot(parameterVector(s + 9), at), dot(parameterVector(s + 12), at)) * h);
        }
    }
    int mode = int(parameter(s + 3));
    if (from > 0 && mode == 0) {
        result = cover >= 1.0 ? top : result + (top - result) * cover; // exact where both are equal
    } else {
        result = mergePremultiplied(mode, false, top * cover, result);
    }
    return true;
}

vec4 paint(ivec2 position) {
    vec4 before = secondTexel(position);
    vec2 size = vec2(pass.width, pass.height);
    vec2 p = vec2(position) + 0.5;
    ivec2 cells = ivec2(parameter(1), parameter(2));
    ivec2 at = ivec2(floor((p / size - vec2(parameter(3), parameter(4))) / vec2(parameter(5), parameter(6)) * vec2(cells)));
    if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, cells))) {
        return before;
    }
    int cell = int(parameter(7)) + (at.y * cells.x + at.x) * 2;
    int first = int(parameter(cell));
    int entries = int(parameter(cell + 1));
    vec4 result = premultipliedTexel(before);
    bool painted = false;
    int stroke = -1;
    float cover = 0.0;
    for (int i = 0; i < entries; ++i) {
        int piece = int(parameter(first + i));
        int next = int(parameter(piece));
        if (next != stroke) {
            if (stroke >= 0) {
                painted = paintStroke(stroke, cover, position, result) || painted;
            }
            stroke = next;
            cover = 0.0;
        }
        int s = PaintHeader + stroke * PaintStrokeFloats;
        int vertex = int(parameter(piece + 1));
        int edges = int(parameter(piece + 2));
        vec3 a = parameterVector(vertex);
        for (int e = 1; e <= edges; ++e) {
            vec3 b = parameterVector(vertex + e * 3);
            vec2 edge = (b.xy - a.xy) * size;
            vec2 way = p - a.xy * size;
            float t = clamp(dot(way, edge) / max(dot(edge, edge), 1e-12), 0.0, 1.0);
            float radius = parameter(s) * size.y * (a.z + (b.z - a.z) * t);
            float soft = max(radius * (1.0 - parameter(s + 1)), 1.0);
            float ramp = clamp((radius + 0.5 - length(way - edge * t)) / soft, 0.0, 1.0);
            cover = max(cover, ramp * ramp * (3.0 - 2.0 * ramp) * min(2.0 * radius, 1.0));
            a = b;
        }
    }
    if (stroke >= 0) {
        painted = paintStroke(stroke, cover, position, result) || painted;
    }
    return painted ? unpremultiplied(result) : before;
}
