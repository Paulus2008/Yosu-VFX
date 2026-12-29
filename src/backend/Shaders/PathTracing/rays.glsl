// What is in the way of a ray: asked of the GPU (FX_RAY_QUERY) or found in trees the
// CPU has built (Scene3D/Render/RayTree.h). Both see the same.
//
//   seen()     the nearest surface
//   glowing()  what glowing particles before it send
//   reaches()  how much of light gets through: surfaces that are there in part and
//              glass let some of it pass, as if it did not bend; water does not
//              (caustics.glsl finds the way through it), but for shadow catchers

const uint SeenByAll = 1u;
const uint CastsShadows = 2u;
const uint SeenByCamera = 4u; // shadow catchers
const uint Glows = 8u;        // particles some of which do

bool waterLets = false;
bool gathers = false; // glowing()
vec3 gathered;

vec3 tintOf(Surface s) { return sqrt(s.base); } // of one of the two surfaces of a body

// Of light that crosses one surface of a glass body.
vec3 throughGlass(uint index, vec3 way, uint triangle) {
    DrawRecord draw = draws[index];
    PathDraw d = pathDraws[index];
    uvec3 at = cornersOf(d, triangle);
    vec3 a = vec3Of(d.mesh, at.x * 3u);
    vec3 facet = unit(mat3(draw.normal) * cross(vec3Of(d.mesh, at.y * 3u) - a, vec3Of(d.mesh, at.z * 3u) - a));
    vec3 f = fresnel(vec3(dielectricOf(draw.glass.y)), abs(dot(facet, way)));
    return (1.0 - f) * draw.glass.x * (1.0 - draw.surface.x) * (isWaterDraw(draw) ? vec3(waterLets ? 1.0 : 0.0) : sqrt(max(draw.baseColor.rgb, 0.0)));
}

// A surface that is not simply there. Shadow rays: what it leaves of `open`, true once
// nothing is left. Others: whether the ray ends here.
bool stops(uint index, uint triangle, vec2 bary, vec3 way, bool shadow, inout vec3 open) {
    DrawRecord draw = draws[index];
    if (shadow && isGlass(draw)) {
        open *= throughGlass(index, way, triangle);
        return max(open.r, max(open.g, open.b)) < 1e-4;
    }
    if (draw.flags.y == AlphaOpaque) {
        return true;
    }
    float alpha = alphaAt(index, triangle, bary);
    if (!shadow) {
        return randomOf(index, triangle) < alpha;
    }
    open *= 1.0 - alpha;
    return open.r + open.g + open.b < 1e-4;
}

// The same of a particle, `t` before `farthest`.
bool stopsAt(uint crowd, uint index, vec3 eye, vec3 way, float nearest, float farthest, bool shadow, inout vec3 open, out float t) {
    int kind;
    float alpha;
    if (!meetsParticle(crowd, index, eye, way, kind, t, alpha) || !(t > nearest && t < farthest)) {
        return false;
    }
    if (gathers || kind == LookGlow) {
        gathered += gathers && kind == LookGlow ? max(colorOfParticle(particleWords(crowd, index, 2u)).rgb, 0.0) * alpha : vec3(0.0);
        return false;
    }
    if (kind == LookSolid) {
        return true;
    }
    if (!shadow) {
        return randomOf(InCrowd | crowd, index) < alpha;
    }
    open *= 1.0 - alpha;
    return open.r + open.g + open.b < 1e-4;
}

#ifdef FX_RAY_QUERY
layout(set = 0, binding = 15) uniform accelerationStructureEXT world;

bool follow(vec3 eye, vec3 way, float nearest, float farthest, uint mask, bool culls, bool shadow, inout vec3 open, out Hit hit) {
    rayQueryEXT query;
    uint flags = (culls ? gl_RayFlagsCullBackFacingTrianglesEXT : 0u) | (shadow ? gl_RayFlagsTerminateOnFirstHitEXT : 0u);
    rayQueryInitializeEXT(query, world, flags, mask, eye, nearest, way, farthest);
    while (rayQueryProceedEXT(query)) {
        uint index = rayQueryGetIntersectionInstanceCustomIndexEXT(query, false);
        uint primitive = rayQueryGetIntersectionPrimitiveIndexEXT(query, false);
        if (HasMatter && rayQueryGetIntersectionTypeEXT(query, false) == gl_RayQueryCandidateIntersectionAABBEXT) {
            float t;
            float before = rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT ? farthest : rayQueryGetIntersectionTEXT(query, true);
            if (stopsAt(index & (InCrowd - 1u), primitive, eye, way, nearest, before, shadow, open, t)) {
                rayQueryGenerateIntersectionEXT(query, t);
            }
        } else if (!(HasMatter && gathers) && stops(index, primitive, rayQueryGetIntersectionBarycentricsEXT(query, false), way, shadow, open)) {
            rayQueryConfirmIntersectionEXT(query);
        }
    }
    if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT) {
        return false;
    }
    hit = Hit(rayQueryGetIntersectionTEXT(query, true), rayQueryGetIntersectionInstanceCustomIndexEXT(query, true),
              rayQueryGetIntersectionPrimitiveIndexEXT(query, true), vec2(0.0));
    if (!HasMatter || rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionTriangleEXT) {
        hit.bary = rayQueryGetIntersectionBarycentricsEXT(query, true);
    }
    return true;
}
#else
layout(std430, set = 0, binding = 15) readonly buffer World { uint world[]; }; // nodes, then a row of 16 words a body

const int StackSize = 64;    // RayTree::MostDepth of both levels
const uint NodeWords = 16u;
const uint TriangleWords = 12u;
const uint OpaqueBody = 0x100u; // of a body's flags, below them its mask
const uint CullsBack = 0x200u;
const uint CullsFront = 0x400u;

struct Node {
    vec3 low[2];
    vec3 high[2];
    int child[2]; // below 0: ~(first * 8 + count - 1) of what the leaf holds
};
vec3 floatsAt(int tree, uint at) {
    return tree < 0 ? uintBitsToFloat(uvec3(world[at], world[at + 1u], world[at + 2u])) : vec3Of(tree, at);
}
Node nodeAt(int tree, uint index) {
    uint at = index * NodeWords;
    Node node;
    node.low[0] = floatsAt(tree, at);
    node.high[0] = floatsAt(tree, at + 4u);
    node.low[1] = floatsAt(tree, at + 8u);
    node.high[1] = floatsAt(tree, at + 12u);
    node.child[0] = int(tree < 0 ? world[at + 3u] : wordOf(tree, at + 3u));
    node.child[1] = int(tree < 0 ? world[at + 7u] : wordOf(tree, at + 7u));
    return node;
}
// Where a ray enters a box; farther than anything if it does not.
float entered(vec3 low, vec3 high, vec3 eye, vec3 slow, float nearest, float farthest) {
    vec3 a = (low - eye) * slow;
    vec3 b = (high - eye) * slow;
    vec3 near = min(a, b);
    vec3 far = max(a, b);
    float from = max(max(near.x, near.y), max(near.z, nearest));
    float to = min(min(far.x, far.y), min(far.z, farthest)) * 1.0000004;
    return from <= to ? from : 1e38;
}
vec3 slowOf(vec3 way) {
    vec3 safe = mix(way, vec3(1e-20), lessThan(abs(way), vec3(1e-20)));
    return 1.0 / safe;
}

int stack[StackSize];

bool follow(vec3 eye, vec3 way, float nearest, float farthest, uint mask, bool culls, bool shadow, inout vec3 open, out Hit hit) {
    bool found = false;
    hit = Hit(farthest, 0u, 0u, vec2(0.0));
    if (path.sky.z == 0) { // no bodies
        return false;
    }
    int tree = -1; // the one above all
    vec3 o = eye;
    vec3 w = way;
    vec3 slow = slowOf(w);
    uint row = 0u; // of the body it is in
    int depth = 0;
    int entry = 0;  // depth at which it went into it
    int next = 0;
    bool more = true;
    while (more) {
        if (next >= 0) {
            Node node = nodeAt(tree, uint(next));
            float first = entered(node.low[0], node.high[0], o, slow, nearest, hit.t);
            float second = entered(node.low[1], node.high[1], o, slow, nearest, hit.t);
            bool swap = second < first;
            int closer = node.child[swap ? 1 : 0];
            int other = node.child[swap ? 0 : 1];
            if (max(first, second) < 1e38 && depth < StackSize) {
                stack[depth++] = other;
            }
            if (min(first, second) < 1e38) {
                next = closer;
                continue;
            }
        } else {
            uint leaf = uint(~next);
            uint from = leaf >> 3;
            uint count = (leaf & 7u) + 1u;
            if (tree < 0) {
                // One body a leaf.
                uint at = uint(path.sky.z) + from * 16u;
                uint flags = world[at + 15u];
                if ((flags & mask) != 0u) {
                    row = at;
                    entry = depth;
                    vec4 r[3];
                    for (uint i = 0u; i < 3u; ++i) {
                        r[i] = uintBitsToFloat(uvec4(world[at + i * 4u], world[at + i * 4u + 1u], world[at + i * 4u + 2u], world[at + i * 4u + 3u]));
                    }
                    o = vec3(dot(r[0], vec4(eye, 1.0)), dot(r[1], vec4(eye, 1.0)), dot(r[2], vec4(eye, 1.0)));
                    w = vec3(dot(r[0].xyz, way), dot(r[1].xyz, way), dot(r[2].xyz, way)); // not made a unit: t stays
                    slow = slowOf(w);
                    tree = int(world[at + 12u]);
                    next = 0;
                    continue;
                }
            } else if (HasMatter && (world[row + 14u] & InCrowd) != 0u) {
                uint draw = world[row + 14u];
                for (uint i = 0u; i < count; ++i) {
                    uint index = wordOf(tree, world[row + 13u] + from + i);
                    float t;
                    if (stopsAt(draw & (InCrowd - 1u), index, eye, way, nearest, hit.t, shadow, open, t)) {
                        hit = Hit(t, draw, index, vec2(0.0));
                        found = true;
                        if (shadow) {
                            return true;
                        }
                    }
                }
            } else {
                uint flags = world[row + 15u];
                for (uint i = 0u; i < count; ++i) {
                    uint at = world[row + 13u] + (from + i) * TriangleWords;
                    vec3 corner = vec3Of(tree, at);
                    vec3 e1 = vec3Of(tree, at + 4u);
                    vec3 e2 = vec3Of(tree, at + 8u);
                    vec3 p = cross(w, e2);
                    float det = dot(e1, p); // > 0: seen from the front
                    if (det == 0.0 || (culls && (((flags & CullsBack) != 0u && det < 0.0) || ((flags & CullsFront) != 0u && det > 0.0)))) {
                        continue;
                    }
                    float turn = 1.0 / det;
                    vec3 s = o - corner;
                    float u = dot(s, p) * turn;
                    vec3 q = cross(s, e1);
                    float v = dot(w, q) * turn;
                    float t = dot(e2, q) * turn;
                    if (u < 0.0 || v < 0.0 || u + v > 1.0 || !(t > nearest && t < hit.t)) {
                        continue;
                    }
                    uint draw = world[row + 14u];
                    uint triangle = wordOf(tree, at + 3u);
                    if ((flags & OpaqueBody) != 0u || stops(draw, triangle, vec2(u, v), way, shadow, open)) {
                        hit = Hit(t, draw, triangle, vec2(u, v));
                        found = true;
                        if (shadow) {
                            return true;
                        }
                    }
                }
            }
        }
        if (depth == 0 && tree < 0) {
            more = false;
        } else if (tree >= 0 && depth == entry) { // out of the body again
            tree = -1;
            o = eye;
            w = way;
            slow = slowOf(w);
            more = depth > 0;
        }
        if (more) {
            next = stack[--depth];
        }
    }
    return found;
}
#endif

bool seen(vec3 eye, vec3 way, float nearest, float farthest, bool camera_, bool catchers_, out Hit hit) {
    vec3 open = vec3(1.0);
    return follow(eye, way, nearest, farthest, SeenByAll | (catchers_ ? SeenByCamera : 0u), camera_, false, open, hit);
}
vec3 glowing(vec3 eye, vec3 way, float farthest) {
    if (!HasMatter || path.limits.w <= 0.0) {
        return vec3(0.0);
    }
    vec3 open = vec3(1.0);
    Hit hit;
    gathered = vec3(0.0);
    gathers = true;
    follow(eye, way, 0.0, farthest, Glows, false, false, open, hit);
    gathers = false;
    return gathered;
}
vec3 reaches(vec3 eye, vec3 way, float farthest) {
    vec3 open = vec3(1.0);
    Hit hit;
    if (follow(eye, way, 0.0, farthest, CastsShadows, false, true, open, hit) || max(open.r, max(open.g, open.b)) < 1e-4) {
        return vec3(0.0);
    }
    return HasMatter && path.sky.w > 0 ? open * throughSmoke(eye, way, farthest) : open;
}
