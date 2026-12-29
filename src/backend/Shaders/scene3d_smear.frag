#version 450
#extension GL_GOOGLE_include_directive : require

// A picture smeared along the motion of its surfaces (tiles as in McGuire et al. 2012):
//   FX_TILES   the longest motion in each tile of the picture
//   FX_AROUND  the longest of a tile and its neighbours
//   else       every pixel asks at each time what is there: something that has come, itself
//              if it stands, or else what it hid

#include "Scene3D/straight.glsl"

layout(constant_id = 1) const int Inverse = 0; // the distance layer holds 1 / metres
layout(set = 0, binding = 0) uniform sampler2D picture; // or what the tiles are made of
layout(set = 0, binding = 1) uniform sampler2D motion;   // pixels a frame
layout(set = 0, binding = 2) uniform sampler2D distance_;
layout(set = 0, binding = 3) uniform sampler2D around;
layout(push_constant) uniform Pass {
    vec2 shutter; // opens, closes: frames
    int tile;     // pixels
    int steps;
} pass;
layout(location = 0) out vec4 outColor;

vec2 inPicture(vec2 v, float most) {
    float size = length(v);
    return size > most ? v * most / size : v;
}

#if defined(FX_TILES) || defined(FX_AROUND)
void main() {
    vec2 longest = vec2(0.0);
#ifdef FX_TILES
    ivec2 from = ivec2(gl_FragCoord.xy) * pass.tile;
    ivec2 to = min(from + pass.tile, textureSize(picture, 0));
#else
    ivec2 from = max(ivec2(gl_FragCoord.xy) - 1, ivec2(0));
    ivec2 to = min(ivec2(gl_FragCoord.xy) + 2, textureSize(picture, 0));
#endif
    for (int y = from.y; y < to.y; ++y) {
        for (int x = from.x; x < to.x; ++x) {
            vec2 v = texelFetch(picture, ivec2(x, y), 0).xy;
            longest = dot(v, v) > dot(longest, longest) ? v : longest;
        }
    }
    outColor = vec4(longest, 0.0, 1.0);
}
#else
float metresAt(ivec2 at) {
    vec4 d = texelFetch(distance_, at, 0);
    return d.a <= 0.0 ? 1e30 : Inverse != 0 ? 1.0 / max(d.r, 1e-30) : d.r;
}
float nearer(float a, float b) { return clamp(1.0 - (a - b) / (0.02 * min(a, b) + 1e-6), 0.0, 1.0); }

void main() {
    ivec2 size = textureSize(picture, 0);
    ivec2 here = ivec2(gl_FragCoord.xy);
    vec4 own = texelFetch(picture, here, 0);
    float reach = max(abs(pass.shutter.x), abs(pass.shutter.y));
    float most = float(pass.tile) / max(reach, 1e-6);
    vec2 way = inPicture(texelFetch(around, here / pass.tile, 0).xy, most);
    if (length(way) * (pass.shutter.y - pass.shutter.x) < 0.5) {
        outColor = own;
        return;
    }
    vec2 ownWay = inPicture(texelFetch(motion, here, 0).xy, most);
    float ownMetres = metresAt(here);
    vec4 mine = vec4(own.rgb * own.a, own.a);
    float turn = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec4 sum = vec4(0.0);
    for (int i = 0; i < pass.steps; ++i) {
        // What moves with the tile and is here at the time t was there at 0.
        float t = mix(pass.shutter.x, pass.shutter.y, (float(i) + turn) / float(pass.steps));
        vec2 offset = way * t;
        ivec2 at = clamp(ivec2(floor(gl_FragCoord.xy - offset)), ivec2(0), size - 1);
        vec4 color = texelFetch(picture, at, 0);
        color.rgb *= color.a;
        vec2 itsWay = inPicture(texelFetch(motion, at, 0).xy, most);
        float loose = 1.5 + 0.1 * length(offset);
        float arrives = clamp(loose - length(offset - itsWay * t), 0.0, 1.0);
        float stays = clamp(1.5 - length(ownWay * t), 0.0, 1.0);
        float front = nearer(metresAt(at), ownMetres);
        float takes = arrives * max(front, 1.0 - stays);
        // Neither of them is here: what was hidden looks like what is behind and beside it.
        vec4 hidden = mix(color, mine, front);
        sum += mix(mix(hidden, mine, stays), color, takes);
    }
    sum /= float(pass.steps);
    outColor = straightOf(sum);
}
#endif
