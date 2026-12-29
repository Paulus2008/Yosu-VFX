// Kernel 30: Bézier shapes as polylines (layout: MaskPathProgram.h, CPU
// reference: maskPath() in MaskKernels.cpp). Chunks of edges are skipped by
// their bounding box unless they can be nearer or are crossed by the ray.
const int PathHeader = 7;
const int PathShapeFloats = 4;
const int PathChunkFloats = 6;

// How deep the pixel lies in shape `s`: 0 at the outer end of its feather, 1 at
// the inner one.
float pathDepth(int s, vec2 p, vec2 size) {
    int shape = PathHeader + s * PathShapeFloats;
    int firstChunk = int(parameter(shape));
    int chunks = int(parameter(shape + 1));
    float halfStroke = parameter(shape + 3);
    float nearest = 1e30; // squared
    float feather = 0.0;  // of the nearest place
    bool inside = false;
    for (int c = 0; c < chunks; ++c) {
        int chunk = firstChunk + c * PathChunkFloats;
        vec2 low = vec2(parameter(chunk + 2), parameter(chunk + 3)) * size;
        vec2 high = vec2(parameter(chunk + 4), parameter(chunk + 5)) * size;
        vec2 outside = max(max(low - p, p - high), vec2(0.0));
        bool crosses = p.y >= low.y && p.y <= high.y && p.x <= high.x;
        if (!crosses && dot(outside, outside) >= nearest) {
            continue;
        }
        int first = int(parameter(chunk));
        int edges = int(parameter(chunk + 1));
        vec3 a = parameterVector(first) * size.xyy;
        for (int e = 1; e <= edges; ++e) {
            vec3 b = parameterVector(first + e * 3) * size.xyy;
            vec2 edge = b.xy - a.xy;
            vec2 w = p - a.xy;
            float t = clamp(dot(w, edge) / max(dot(edge, edge), 1e-12), 0.0, 1.0);
            vec2 r = w - edge * t;
            float d = dot(r, r);
            if (d < nearest) {
                nearest = d;
                feather = a.z + (b.z - a.z) * t;
            }
            if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (p.y - a.y) * edge.x / edge.y) {
                inside = !inside;
            }
            a = b;
        }
    }
    float edgeDistance = sqrt(nearest);
    // A shape that is taken away shrinks where the mask grows.
    float grown = int(parameter(shape + 2)) == 1 ? -parameter(6) : parameter(6);
    float d = (halfStroke > 0.0 ? edgeDistance - halfStroke : (inside ? -edgeDistance : edgeDistance)) - grown;
    float whole = parameter(1) + feather;
    return whole <= 0.0 ? (d <= 0.0 ? 1.0 : 0.0) : clamp((0.5 * parameter(1) + feather - d) / whole, 0.0, 1.0);
}

vec4 maskPath(ivec2 position) {
    vec2 size = vec2(pass.width, pass.height);
    vec2 p = vec2(position) + 0.5;
    int shapes = int(parameter(0));
    int moments = int(parameter(5));
    int curve = int(parameter(4));
    float sum = 0.0;
    for (int moment = 0; moment < moments; ++moment) {
        float depth = 0.0;
        for (int s = 0; s < shapes; ++s) {
            float own = pathDepth(moment * shapes + s, p, size);
            int combine = int(parameter(PathHeader + (moment * shapes + s) * PathShapeFloats + 2));
            depth = combine == 1 ? min(depth, 1.0 - own) : (combine == 2 ? min(depth, own) : max(depth, own));
        }
        sum += int(parameter(curve)) > 0 ? evalCurve(curve, depth) : depth * depth * (3.0 - 2.0 * depth);
    }
    return maskValue(sum / float(moments), parameter(2), parameter(3));
}
