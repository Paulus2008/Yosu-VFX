// The pictures of a draw (set 1) and what they make of its surface. Pictures with
// colours are premultiplied, so nothing from under a transparent pixel bleeds in;
// row 0 is their top, v = 1.

layout(set = 1, binding = 0) uniform sampler2D baseColorPicture;
layout(set = 1, binding = 1) uniform sampler2D metallicPicture;
layout(set = 1, binding = 2) uniform sampler2D roughnessPicture;
layout(set = 1, binding = 3) uniform sampler2D normalPicture;
layout(set = 1, binding = 4) uniform sampler2D emissionPicture;

vec2 pictureAt(vec2 uv) { return vec2(uv.x, 1.0 - uv.y); }

// Colour and alpha of the base (straight).
vec4 baseColorOf(DrawRecord draw, vec2 uv, vec4 projected, vec3 seenFrom, vec3 normal) {
    vec4 value = vec4(draw.baseColor.rgb, 1.0);
    if (draw.flags.w >= 0) {
        // A projection: the picture where the projector sees the point, else the
        // plain colour (opaque surfaces) or nothing.
        vec2 at = projected.xy / max(projected.w, 1e-6) * 0.5 + 0.5;
        vec4 picture = texture(baseColorPicture, at);
        bool hit = projected.w > 1e-6 && all(greaterThanEqual(at, vec2(0.0))) && all(lessThanEqual(at, vec2(1.0)));
        ProjectorRecord projector = projectors[draw.flags.w];
        vec3 toProjector = projector.position.xyz - seenFrom;
        if ((draw.bits & FrontOnly) != 0) {
            hit = hit && dot(normal, toProjector) > 0.0;
        }
#ifndef FX_SHADOW // the maps are being made: a projected picture casts whole
        if (hit && (draw.bits & Occluded) != 0 && projector.position.w >= 0.0) {
            int layer = int(projector.position.w);
            vec4 shape = shadowViews[layer].shape;
            vec3 side = dot(normal, toProjector) >= 0.0 ? normal : -normal;
            picture *= shadowTap(layer, seenFrom + side * 2.0 * shape.y * length(toProjector));
        }
#endif
        picture *= hit ? 1.0 : 0.0;
        if (draw.flags.y == AlphaOpaque) {
            return vec4(draw.baseColor.rgb * (1.0 - picture.a) + picture.rgb, 1.0);
        }
        value = picture.a > 0.0 ? vec4(picture.rgb / picture.a, picture.a) : vec4(0.0);
    } else if ((draw.flags.z & HasBaseColor) != 0) {
        vec4 picture = texture(baseColorPicture, pictureAt(uv));
        value = picture.a > 0.0 ? vec4(picture.rgb / picture.a, picture.a) : vec4(0.0);
        value.rgb *= draw.baseColor.rgb;
    }
    value.a *= draw.baseColor.a;
    return draw.flags.y == AlphaOpaque ? vec4(value.rgb, 1.0) : value;
}

// What alpha leaves of a surface: false = nothing is here.
bool isThere(DrawRecord draw, float alpha) {
    return draw.flags.y == AlphaOpaque || (draw.flags.y == AlphaCutout ? alpha >= draw.emission.w : alpha > 1.0 / 1024.0);
}

vec3 mappedNormal(DrawRecord draw, vec2 uv, vec3 normal, vec4 tangent, float side) {
    if ((draw.flags.z & HasNormal) == 0 || dot(tangent.xyz, tangent.xyz) < 0.25) {
        return normal;
    }
    vec3 t = texture(normalPicture, pictureAt(uv)).xyz * 2.0 - 1.0;
    t.xy *= draw.surface.z;
    // The bitangent as MikkTSpace has it, from the interpolated vectors as they
    // are; the back of a surface sees the same bumps from behind.
    vec3 n = normal * side;
    vec3 b = tangent.w * cross(n, tangent.xyz);
    vec3 mapped = t.x * tangent.xyz + t.y * b + t.z * n;
    return dot(mapped, mapped) > 0.0 ? normalize(mapped) * side : normal;
}
