// What a ray meets: the corners of a triangle and the pictures of its draw as a Surface.

struct Hit {
    float t;
    uint draw;
    uint triangle;
    vec2 bary; // of the second and third corner
};
struct Point {
    Surface surface;
    vec3 origin;   // where rays start on a surface that is smooth but made of flat triangles
    vec3 facet;    // of the triangle, to the viewer's side
    float transmission;
    float ior;
    float opacity; // of a shadow catcher
    int shading;
    bool front;
    bool missing;  // an occluded projection: nothing is here
    bool water;    // SurfaceWater
    WaterBody body;
};

vec4 pictureOf(PathDraw d, int slot, vec2 uv, float level) {
    int row = d.pictures[slot];
    vec2 size = vec2(textureSize(nonuniformEXT(sampler2D(pictures[row], tiled)), 0));
    float lod = max(level + 0.5 * log2(size.x * size.y), 0.0);
    return d.clamps != 0 ? textureLod(nonuniformEXT(sampler2D(pictures[row], clamped)), uv, lod)
                         : textureLod(nonuniformEXT(sampler2D(pictures[row], tiled)), uv, lod);
}
vec2 pictureAt(vec2 uv) { return vec2(uv.x, 1.0 - uv.y); }

// Colour and alpha (straight) of the base, as baseColorOf() in Scene3D/surface.glsl.
// `outward`: the normal where a projection asks for it. `seen`: whether the projector
// has to be asked whether something is in its way.
vec4 baseOf(DrawRecord draw, PathDraw d, vec3 position, vec2 uv, vec3 outward, float level, out bool asks, out vec3 toProjector) {
    vec4 value = vec4(draw.baseColor.rgb, 1.0);
    asks = false;
    toProjector = vec3(0.0);
    if (draw.flags.w >= 0) {
        vec4 seenFrom = draw.projectorModel * vec4(position, 1.0);
        ProjectorRecord projector = projectors[draw.flags.w];
        vec4 projected = projector.viewProjection * seenFrom;
        vec2 at = projected.xy / max(projected.w, 1e-6) * 0.5 + 0.5;
        bool hit = projected.w > 1e-6 && all(greaterThanEqual(at, vec2(0.0))) && all(lessThanEqual(at, vec2(1.0)));
        toProjector = projector.position.xyz - seenFrom.xyz;
        hit = hit && ((draw.bits & FrontOnly) == 0 || dot(outward, toProjector) > 0.0);
        asks = hit && (draw.bits & Occluded) != 0;
        vec4 picture = hit ? pictureOf(d, 0, at, -99.0) : vec4(0.0);
        if (draw.flags.y == AlphaOpaque) {
            return vec4(draw.baseColor.rgb * (1.0 - picture.a) + picture.rgb, 1.0);
        }
        value = picture.a > 0.0 ? vec4(picture.rgb / picture.a, picture.a) : vec4(0.0);
    } else if (d.pictures[0] >= 0) {
        vec4 picture = pictureOf(d, 0, pictureAt(uv), level);
        value = picture.a > 0.0 ? vec4(picture.rgb / picture.a, picture.a) : vec4(0.0);
        value.rgb *= draw.baseColor.rgb;
    }
    value.a *= draw.baseColor.a;
    return draw.flags.y == AlphaOpaque ? vec4(value.rgb, 1.0) : value;
}

vec3 mixed(vec3 a, vec3 b, vec3 c, vec2 bary) { return a * (1.0 - bary.x - bary.y) + b * bary.x + c * bary.y; }
vec2 mixed(vec2 a, vec2 b, vec2 c, vec2 bary) { return a * (1.0 - bary.x - bary.y) + b * bary.x + c * bary.y; }

// How much of a surface that is not everywhere is at a point of a triangle.
float alphaAt(uint index, uint triangle, vec2 bary) {
    DrawRecord draw = draws[index];
    PathDraw d = pathDraws[index];
    uvec3 at = cornersOf(d, triangle);
    vec2 uv = mixed(vec2Of(d.mesh, d.uvs + at.x * 2u), vec2Of(d.mesh, d.uvs + at.y * 2u), vec2Of(d.mesh, d.uvs + at.z * 2u), bary);
    vec3 position = vec3(0.0);
    vec3 outward = vec3(0.0);
    if (draw.flags.w >= 0) {
        vec3 a = vec3Of(d.mesh, at.x * 3u);
        vec3 b = vec3Of(d.mesh, at.y * 3u);
        vec3 c = vec3Of(d.mesh, at.z * 3u);
        position = mixed(a, b, c, bary);
        outward = mat3(draw.normal) * cross(b - a, c - a);
    }
    bool asks;
    vec3 toProjector;
    float alpha = baseOf(draw, d, position, uv, outward, -99.0, asks, toProjector).a;
    return draw.flags.y == AlphaCutout ? (alpha >= draw.emission.w ? 1.0 : 0.0) : clamp(alpha, 0.0, 1.0);
}

float dielectricOf(float ior) {
    float r = (ior - 1.0) / (ior + 1.0);
    return r * r;
}
// Water (Scene3D/fragments.glsl): what a metre of it takes, and the foam on it.
float foamOf(DrawRecord draw, PathDraw d, uvec3 at, vec2 bary) {
    float foam = mixed(vec3(vec2Of(d.mesh, d.uvs + at.x * 2u), 0.0), vec3(vec2Of(d.mesh, d.uvs + at.y * 2u), 0.0), vec3(vec2Of(d.mesh, d.uvs + at.z * 2u), 0.0), bary).x;
    return clamp(foam * draw.water.y, 0.0, 1.0);
}
bool isGlass(DrawRecord draw) { return draw.glass.x > 0.0 && draw.flags.x == ShadingPbr; }

// `width`: metres the ray covers here, for the size of what is read of the pictures.
Point pointOf(Hit hit, vec3 eye, vec3 way, float width, out bool asks, out vec3 toProjector) {
    DrawRecord draw = draws[hit.draw];
    PathDraw d = pathDraws[hit.draw];
    uvec3 at = cornersOf(d, hit.triangle);
    vec3 corner[3];
    vec3 position[3];
    for (int i = 0; i < 3; ++i) {
        corner[i] = vec3Of(d.mesh, at[i] * 3u);
        position[i] = (draw.model * vec4(corner[i], 1.0)).xyz;
    }
    vec3 inside = mixed(corner[0], corner[1], corner[2], hit.bary);
    Point p;
    Surface s;
    s.position = mixed(position[0], position[1], position[2], hit.bary);
    s.view = -way;
    vec3 facet = unit(mat3(draw.normal) * cross(corner[1] - corner[0], corner[2] - corner[0]));
    p.front = dot(facet, way) < 0.0;
    float side = p.front ? 1.0 : -1.0;
    p.facet = facet * side;
    p.origin = s.position;

    vec3 smooth_ = facet;
    if ((draw.bits & FacesCamera) == 0) {
        vec3 n[3];
        for (int i = 0; i < 3; ++i) {
            n[i] = unit(mat3(draw.normal) * vec3Of(d.mesh, d.normals + at[i] * 3u));
        }
        vec3 between = mixed(n[0], n[1], n[2], hit.bary);
        if (dot(between, between) > 1e-12) {
            smooth_ = normalize(between);
            // Off the flat triangle to the round surface it stands for (Hanika 2021):
            // no edges where the light goes away.
            vec3 lift[3];
            for (int i = 0; i < 3; ++i) {
                vec3 from = s.position - position[i];
                lift[i] = from - min(dot(from, n[i] * side), 0.0) * n[i] * side;
            }
            p.origin = s.position + mixed(lift[0] - (s.position - position[0]), lift[1] - (s.position - position[1]),
                                          lift[2] - (s.position - position[2]), hit.bary);
        }
    }
    vec3 normal = smooth_ * side;
    vec2 uvs[3];
    for (int i = 0; i < 3; ++i) {
        uvs[i] = vec2Of(d.mesh, d.uvs + at[i] * 2u);
    }
    vec2 uv = mixed(uvs[0], uvs[1], uvs[2], hit.bary);
    vec2 du = uvs[1] - uvs[0];
    vec2 dv = uvs[2] - uvs[0];
    float across = abs(du.x * dv.y - du.y * dv.x);
    float covered = max(length(cross(position[1] - position[0], position[2] - position[0])), 1e-20);
    float level = 0.5 * log2(max(across, 1e-20) / covered) + log2(max(width, 1e-9) / max(abs(dot(way, facet)), 0.05));

    vec4 base = baseOf(draw, d, inside, uv, smooth_, level, asks, toProjector);
    s.geometric = normal;
    s.normal = normal;
    if (d.pictures[3] >= 0 && d.tangents != None) {
        vec4 tangents[3];
        for (int i = 0; i < 3; ++i) {
            tangents[i] = vec4Of(d.mesh, d.tangents + at[i] * 4u);
        }
        vec3 tangent = mixed(unit(mat3(draw.model) * tangents[0].xyz), unit(mat3(draw.model) * tangents[1].xyz),
                             unit(mat3(draw.model) * tangents[2].xyz), hit.bary);
        float turn = tangents[0].w * ((draw.bits & Mirrored) != 0 ? -1.0 : 1.0);
        if (dot(tangent, tangent) >= 0.25) { // as mappedNormal() in Scene3D/surface.glsl
            vec3 t = pictureOf(d, 3, pictureAt(uv), level).xyz * 2.0 - 1.0;
            t.xy *= draw.surface.z;
            vec3 mapped = t.x * tangent + t.y * turn * cross(smooth_, tangent) + t.z * smooth_;
            s.normal = dot(mapped, mapped) > 0.0 ? normalize(mapped) * side : normal;
        }
    }
    // Never away from who looks: nothing would be reflected.
    float facing = dot(s.normal, s.view);
    s.normal = facing < 1e-3 ? normalize(s.normal + s.view * (2e-3 - facing)) : s.normal;

    s.base = max(base.rgb, 0.0);
    s.alpha = base.a;
    s.emission = draw.emission.rgb;
    if (d.pictures[4] >= 0) {
        s.emission *= pictureOf(d, 4, pictureAt(uv), level).rgb;
    }
    s.metallic = clamp(draw.surface.x * (d.pictures[1] >= 0 ? pictureOf(d, 1, pictureAt(uv), level).b : 1.0), 0.0, 1.0);
    s.roughness = clamp(draw.surface.y * (d.pictures[2] >= 0 ? pictureOf(d, 2, pictureAt(uv), level).g : 1.0), 0.045, 1.0);
    float footprint = width / max(abs(dot(way, normal)), 0.12);
    addRock(draw, s.position, footprint, side, s.normal, s.base, s.roughness);
    WaterLayers water;
    if (isWaterDraw(draw)) {
        water = waterAt(draw, s.position, uv.x, uv.y, footprint, s.normal, s.roughness);
        s.normal = water.normal;
        s.roughness = water.roughness;
    }
    float turned = dot(s.normal, s.view);
    s.normal = turned < 1e-3 ? normalize(s.normal + s.view * (2e-3 - turned)) : s.normal;
    p.surface = s;
    p.shading = draw.flags.x;
    p.transmission = isGlass(draw) ? clamp(draw.glass.x, 0.0, 1.0) * (1.0 - s.metallic) : 0.0;
    p.ior = draw.glass.y;
    p.opacity = draw.baseColor.a;
    p.missing = false;
    p.water = isWaterDraw(draw);
    if (p.water) {
        p.body = bodyOf(draw, water.bubbles);
        p.transmission = 1.0 - water.foam;
        p.surface.base = vec3(0.85);
        p.surface.roughness = mix(p.surface.roughness, 0.9, water.foam);
    }
    return p;
}

// Beyond the rounding of a point, to the side of `n` (Waechter and Binder 2019).
vec3 beside(vec3 p, vec3 n) {
    ivec3 steps = ivec3(1024.0 * n);
    vec3 moved = intBitsToFloat(floatBitsToInt(p) + ivec3(p.x < 0.0 ? -steps.x : steps.x, p.y < 0.0 ? -steps.y : steps.y, p.z < 0.0 ? -steps.z : steps.z));
    return mix(moved, p + n * (1.0 / 16384.0), lessThan(abs(p), vec3(1.0 / 32.0)));
}
