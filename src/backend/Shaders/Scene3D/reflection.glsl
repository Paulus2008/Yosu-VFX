// Reflections of what the picture itself shows (camera.display.w): rays through the
// levels of its nearest depths (scene3d_seen.comp). What they do not meet - outside the
// picture, behind what stands in front - stays what the environment reflects.
// Included after lighting.glsl.

layout(set = 0, binding = 12) uniform sampler2D seenColor;
layout(set = 0, binding = 13) uniform sampler2D seenNear;

const int MostCells = 96;
const uint RoughRays = 4u;

// Colour, premultiplied by how much of it there is, along a ray from a surface.
// `spread`: tangent of the half angle it stands for.
vec4 seenAlong(vec3 from, vec3 way, float spread) {
    vec4 start = camera.viewProjection * vec4(from, 1.0);
    vec4 step_ = camera.viewProjection * vec4(way, 0.0);
    if (start.w <= 0.0) {
        return vec4(0.0);
    }
    // To far away, or almost to the plane of the camera.
    float reach = step_.w < 0.0 ? min(1e4 * start.w, 0.98 * start.w / -step_.w) : 1e4 * start.w;
    vec4 end = start + step_ * reach;
    vec3 p = start.xyz / start.w;
    vec3 d = end.xyz / end.w;
    p.xy = (p.xy * 0.5 + 0.5) * camera.size.xy;
    d.xy = (d.xy * 0.5 + 0.5) * camera.size.xy;
    d -= p;
    d.xy = mix(d.xy, vec2(1e-5), lessThan(abs(d.xy), vec2(1e-5)));
    vec2 edges = (mix(vec2(0.0), camera.size.xy, greaterThan(d.xy, vec2(0.0))) - p.xy) / d.xy;
    float last = min(min(edges.x, edges.y), 1.0);
    // Reversed depth is a + b / w.
    vec4 z = vec4(camera.viewProjection[0][2], camera.viewProjection[1][2], camera.viewProjection[2][2], camera.viewProjection[3][2]);
    vec4 w = vec4(camera.viewProjection[0][3], camera.viewProjection[1][3], camera.viewProjection[2][3], camera.viewProjection[3][3]);
    float a = dot(z.xyz, w.xyz) / dot(w.xyz, w.xyz);
    float b = z.w - a * w.w;

    int levels = textureQueryLevels(seenNear);
    vec2 forward = step(vec2(0.0), d.xy);
    vec2 beyond = sign(d.xy) * 0.002;
    // Out of its own pixel first.
    vec2 leave = (floor(p.xy) + forward + beyond - p.xy) / d.xy;
    float s = max(min(leave.x, leave.y), 0.0);
    int level = 0;
    for (int i = 0; i < MostCells && s < last; ++i) {
        float side = float(1 << level);
        vec2 cell = floor((p.xy + d.xy * s) / side);
        vec2 out_ = ((cell + forward) * side + beyond - p.xy) / d.xy;
        float next = min(max(min(out_.x, out_.y), s), last);
        float surface = texelFetch(seenNear, clamp(ivec2(cell), ivec2(0), textureSize(seenNear, level) - 1), level).r;
        float here = p.z + d.z * s;
        float there = p.z + d.z * next;
        if (surface <= 0.0 || min(here, there) > surface) { // nothing there, or before all of it
            s = next;
            level = min(level + 1, levels - 1);
        } else if (level > 0) {
            --level;
        } else {
            float away = b / (surface - a);
            float nearest = b / (max(here, there) - a);
            float farthest = b / (max(min(here, there), 1e-9) - a);
            if (nearest <= away * 1.015 + (farthest - nearest)) {
                float met = abs(there - here) > 0.0 ? clamp((surface - p.z) / d.z, s, next) : s;
                vec2 at = p.xy + d.xy * met;
                vec2 rim = min(at, camera.size.xy - at) / (0.04 * camera.size.y);
                float held = clamp(min(rim.x, rim.y), 0.0, 1.0);
                return textureLod(seenColor, at * camera.size.zw, log2(max(length(d.xy) * met * spread, 1.0))) * held;
            }
            s = next; // behind it
        }
    }
    return vec4(0.0);
}

// What the coat reflects of the picture instead of the surroundings.
vec3 seenReflection(Surface s) {
    if (camera.display.w == 0 || s.roughness > 0.75) {
        return vec3(0.0);
    }
    float a = max(s.roughness * s.roughness, 1e-3);
    uint count = s.roughness < 0.12 ? 1u : RoughRays;
    vec3 up = abs(s.normal.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(up, s.normal));
    vec3 bitangent = cross(s.normal, tangent);
    ivec2 size = textureSize(environmentPicture, 0);
    float texelAngle = 4.0 * Pi / (float(size.x) * float(size.y));
    // Off the surface by what a pixel covers there: a nearer ray would meet the rest of
    // its own pixel.
    vec3 upwards = vec3(camera.viewProjection[0][1], camera.viewProjection[1][1], camera.viewProjection[2][1]);
    float covers = 2.0 * length(camera.position.xyz - s.position) / (length(upwards) * camera.size.y);
    vec3 from = s.position + s.geometric * 1.5 * covers;
    float turn = pixelTurn();
    vec3 sum = vec3(0.0);
    vec3 hidden = vec3(0.0); // of the environment, behind what is met
    vec3 f0 = dielectricBase(s);
    float nv = max(dot(s.normal, s.view), 1e-4);
    for (uint i = 0u; i < count; ++i) {
        vec2 u = count == 1u ? vec2(0.0) : hammersley(i, count);
        float phi = 2.0 * Pi * u.y + turn;
        float cosine = sqrt((1.0 - u.x) / (1.0 + (a * a - 1.0) * u.x));
        float sine = sqrt(max(1.0 - cosine * cosine, 0.0));
        vec3 h = tangent * (cos(phi) * sine) + bitangent * (sin(phi) * sine) + s.normal * cosine;
        float vh = max(dot(s.view, h), 1e-4);
        vec3 way = 2.0 * vh * h - s.view;
        float nl = dot(s.normal, way);
        // Towards the camera only backs are met, which the picture does not show.
        float turned = dot(way, s.view);
        if (nl <= 0.0 || dot(s.geometric, way) <= 0.0 || turned > 0.5) {
            continue;
        }
        float share = 1.0 / (float(count) * distribution(cosine, a) * cosine / (4.0 * vh) + 1e-6); // sr
        vec4 met = seenAlong(from, way, count == 1u ? a : sqrt(share / Pi)) * (1.0 - smoothstep(0.2, 0.5, turned));
        if (met.a > 0.0) {
            // As environmentLight() weighs what it reflects.
            vec3 weight = fresnel(f0, vh) * (4.0 * visibility(nl, nv, a) * nl * vh / cosine);
            sum += (met.rgb - met.a * camera.ambient.rgb) * weight;
            if (camera.counts.z != 0) {
                hidden += environmentAt(way, 0.5 * log2(share / texelAngle) + 1.0) * met.a * weight;
            }
        }
    }
    // Only what the shadows of the environment left there can be taken away again.
    if (camera.display.z >= 0 && max(hidden.r, max(hidden.g, hidden.b)) > 0.0) {
        hidden *= domeShadow(s).openCoat;
    }
    sum -= hidden;
    return sum / float(count) * (1.0 - smoothstep(0.55, 0.75, s.roughness));
}
