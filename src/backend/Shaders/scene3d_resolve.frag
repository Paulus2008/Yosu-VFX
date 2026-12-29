#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

// Everything over each other, sample by sample, and their mean as straight alpha:
// discs, then see-through surfaces with the smoke between them (FX_VOLUMES), then what
// is opaque, and the fog before each of them. Water colours what lies behind its surface and bends the way to it. Discs come first although they lie among the others: they already hold
// what is in front of each of them (scene3d_particle.frag).

#include "Scene3D/scene.glsl"
#include "Scene3D/detail.glsl"
#include "Scene3D/water.glsl"
#include "Scene3D/fragments.glsl"
#include "Scene3D/straight.glsl"
#include "Scene3D/lists.glsl"
#include "Scene3D/shadow.glsl"
#include "Scene3D/volumes.glsl"
#include "Scene3D/lighting.glsl"
#include "Scene3D/fog.glsl"
#ifdef FX_VOLUMES
#include "Scene3D/march.glsl"
#endif

layout(constant_id = 1) const bool HasDiscs = false;
layout(constant_id = 2) const bool HasSurfaces = false;
layout(constant_id = 3) const bool Shares = false; // premultiplied, one of pass.layer moments
layout(constant_id = 4) const bool HasWater = false;
layout(location = 0) out vec4 outColor;

vec3 light[MostSamples];
float open[MostSamples];
float seen[MostSamples];    // of a holdout: what its particles cover
vec3 tint[MostSamples];     // what the water before leaves
vec3 thick[MostSamples];    // of the water it is in, 1 / m
float entered[MostSamples]; // where, metres; -1: it is not in water
uint bends[MostSamples];    // of the first surface of water
float waters[MostSamples];  // and its depth

void put(int s, vec4 color) { // premultiplied, under what is there
    light[s] += open[s] * (HasWater ? tint[s] * color.rgb : color.rgb);
    seen[s] += open[s] * (HasWater ? max(tint[s].r, max(tint[s].g, tint[s].b)) : 1.0) * color.a;
    open[s] *= 1.0 - color.a;
}
// The same of what a holdout does not show.
void cover(int s, vec4 color) {
    if (isHoldout()) {
        open[s] *= 1.0 - color.a;
    } else {
        put(s, color);
    }
}

// The fog of the pixel: the light it sends, and to where each sample is through it.
bool fogs = false;
vec3 fogWay;
vec3 fogSent;
float fogDone[MostSamples]; // how much of what lies there it hides
vec3 wayThrough(vec2 pixel) { // as metresTo()
    vec3 x = vec3(camera.viewProjection[0][0], camera.viewProjection[1][0], camera.viewProjection[2][0]);
    vec3 y = vec3(camera.viewProjection[0][1], camera.viewProjection[1][1], camera.viewProjection[2][1]);
    vec3 w = vec3(camera.viewProjection[0][3], camera.viewProjection[1][3], camera.viewProjection[2][3]);
    vec2 shift = vec2(dot(x, w), dot(y, w));
    x -= shift.x * w;
    y -= shift.y * w;
    vec2 slope = (pixel * camera.size.zw * 2.0 - 1.0 - pass.jitter - shift) / vec2(dot(x, x), dot(y, y));
    return normalize(w + slope.x * x + slope.y * y);
}
float farOf(float depth) { return depth > 0.0 ? metresTo(depth, gl_FragCoord.xy) : FogEnd; }
void fogUpTo(int s, float far) {
    float hides = fogHides(fogFrom(camera.position.xyz, fogWay), far);
    if (hides > fogDone[s]) {
        float more = (hides - fogDone[s]) / max(1.0 - fogDone[s], 1e-6);
        cover(s, vec4(fogSent * more, more));
        fogDone[s] = hides;
    }
}

#ifdef FX_VOLUMES
// The way through the volumes, taken up where it was left.
struct March {
    float piece; // where the piece begins that it is in: the same ones in every segment
    float at;
    float end; // of that piece, if it has been looked at: what it has there
    float absorbed;
    vec3 sent;
};
float alongTo(float depth) { // metres along the ray to a reversed depth
    if (depth <= 0.0) {
        return 1e30;
    }
    vec4 there = volumes.worldFromClip * vec4(gl_FragCoord.xy * camera.size.zw * 2.0 - 1.0 - pass.jitter, depth, 1.0);
    return length(there.xyz / there.w - camera.position.xyz);
}
vec4 smokeTo(Ray ray, float to, float turn, inout March march) {
    vec3 sum = vec3(0.0);
    float clear = 1.0;
    int most = mostPieces(ray);
    to = min(to, ray.to);
    for (int i = 0; i < most && clear > 0.002 && march.at < to; ++i) {
        if (march.end <= march.piece) {
            if (!nextPiece(ray, march.piece, march.end)) {
                break;
            }
            mediaAt(ray, ray.eye + ray.way * mix(march.piece, march.end, turn), march.absorbed, march.sent);
        }
        float a = max(march.piece, march.at);
        float b = min(march.end, to);
        if (b > a) {
            pass_(march.absorbed, march.sent, b - a, sum, clear);
        }
        if (march.end > to) {
            break;
        }
        march.piece = march.end;
    }
    march.at = max(march.at, to);
    return vec4(sum, 1.0 - clear);
}
#endif

// Water to the opaque surface that is seen at `there`.
void deepen(int s, float behind, ivec2 there) {
    if (entered[s] >= 0.0 && behind <= 0.0) { // a sea without a ground
        tint[s] = vec3(0.0);
    } else if (entered[s] >= 0.0) {
        tint[s] *= exp(-thick[s] * max(metresTo(behind, vec2(there) + 0.5) - entered[s], 0.0));
    }
}

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    float most = 1.0; // of what still gets through
    for (int s = 0; s < Samples; ++s) {
        light[s] = vec3(0.0);
        open[s] = 1.0;
        seen[s] = 0.0;
        if (HasWater) {
            tint[s] = vec3(1.0);
            entered[s] = startsInWater() ? 0.0 : -1.0;
            thick[s] = takenAtStart();
            waters[s] = 0.0;
        }
        if (HasDiscs) {
            put(s, texelFetch(discsColor, pixel, s));
        }
    }
    if (isHoldout()) { // most pixels have no sphere: then the discs are all there is
        bool solid = false;
        vec4 discs = vec4(0.0);
        for (int s = 0; s < Samples; ++s) {
            solid = solid || texelFetch(opaqueColor, pixel, s).a > 0.0;
            discs += vec4(light[s], seen[s]) / float(Samples);
        }
        if (!solid) {
            outColor = Shares ? discs / float(max(pass.layer, 1)) : straightOf(discs);
            return;
        }
    }
    fogs = fogThere() && !startsInWater();
    if (fogs) {
        // Its light, for all of the way that is in it.
        float far = 0.0;
        for (int s = 0; s < Samples; ++s) {
            far = max(far, farOf(texelFetch(opaqueDepth, pixel, s).r));
            fogDone[s] = 0.0;
        }
        for (uint at = HasSurfaces && HasWater ? heads[headOf(pixel)] : ListEnd; at != ListEnd; at = fragments[at].next) {
            if (isWater(fragments[at])) {
                far = min(far, farOf(fragments[at].depth));
                break;
            }
        }
        fogWay = wayThrough(gl_FragCoord.xy);
        fogSent = fogAlong(fogFrom(camera.position.xyz, fogWay), far, int(camera.fogLook.w), pixelTurn() / (2.0 * Pi));
    }
#ifdef FX_VOLUMES
    Ray ray = rayOf(gl_FragCoord.xy);
    bool smokes = ray.to > ray.from;
    float turn = turnOf(gl_FragCoord.xy);
    March march = March(ray.from, ray.from, 0.0, 0.0, vec3(0.0));
#endif
    if (HasSurfaces) {
        for (uint at = heads[headOf(pixel)]; at != ListEnd && most > 0.0;) {
            Fragment f = fragments[at];
            at = f.next;
#ifdef FX_VOLUMES
            if (smokes) {
                float reached = max(march.at, ray.from);
                float there = min(alongTo(f.depth), ray.to);
                vec4 smoke = smokeTo(ray, there, turn, march);
                for (int s = 0; s < Samples; ++s) {
                    if (fogs && there > reached && smoke.a > 0.0 && !(HasWater && entered[s] >= 0.0)) {
                        fogUpTo(s, 0.5 * (reached + there));
                    }
                    cover(s, smoke);
                }
            }
#endif
            most = 0.0;
            for (int s = 0; s < Samples; ++s) {
                if ((f.coverage & (1u << s)) != 0u) {
                    if (fogs && !(HasWater && entered[s] >= 0.0)) {
                        fogUpTo(s, farOf(f.depth));
                    }
                    if (HasWater && isWater(f)) {
                        float at_ = metresTo(f.depth, gl_FragCoord.xy);
                        if ((f.coverage & IntoWater) != 0u) {
                            entered[s] = at_;
                            thick[s] = takenIn(f);
                            if (waters[s] == 0.0) {
                                waters[s] = f.depth;
                                bends[s] = f.bend;
                            }
                        } else {
                            tint[s] *= entered[s] >= 0.0 ? exp(-takenIn(f) * (at_ - entered[s])) : vec3(1.0);
                            entered[s] = -1.0;
                        }
                    }
                    cover(s, colorOf(f));
                }
                most = max(most, open[s]);
            }
        }
    }
#ifdef FX_VOLUMES
    if (smokes && most > 0.002) {
        // Through it once: where a sample ends, it gets what was gathered until there. Of a
        // pixel with dust in it every sample ends somewhere else.
        float ends[MostSamples];
        for (int s = 0; s < Samples; ++s) {
            ends[s] = min(alongTo(texelFetch(opaqueDepth, pixel, s).r), ray.to);
        }
        vec3 sent = vec3(0.0);
        float clear = 1.0;
        for (int left = Samples; left > 0;) {
            float next = 1e30;
            for (int s = 0; s < Samples; ++s) {
                next = min(next, ends[s]);
            }
            if (clear > 0.002) {
                vec4 smoke = smokeTo(ray, next, turn, march);
                sent += clear * smoke.rgb;
                clear *= 1.0 - smoke.a;
            }
            for (int s = 0; s < Samples; ++s) {
                if (ends[s] <= next) {
                    if (fogs && next > ray.from && !(HasWater && entered[s] >= 0.0)) {
                        fogUpTo(s, 0.5 * (ray.from + next));
                    }
                    cover(s, vec4(sent, 1.0 - clear));
                    ends[s] = 1e30;
                    --left;
                }
            }
        }
    }
#endif
    vec4 sum = vec4(0.0);
    for (int s = 0; s < Samples; ++s) {
        if (fogs && !(HasWater && entered[s] >= 0.0)) {
            fogUpTo(s, farOf(texelFetch(opaqueDepth, pixel, s).r));
        }
        if (HasWater && waters[s] > 0.0) {
            ivec2 there = pixel + ivec2(round(unpackSnorm2x16(bends[s]) * BendRange * camera.size.y));
            there = clamp(there, ivec2(0), ivec2(camera.size.xy) - 1);
            float behind = texelFetch(opaqueDepth, there, s).r;
            if (behind > waters[s]) { // that is before the water
                there = pixel;
                behind = texelFetch(opaqueDepth, there, s).r;
            }
            deepen(s, behind, there);
            put(s, texelFetch(opaqueColor, there, s));
        } else {
            if (HasWater) {
                deepen(s, texelFetch(opaqueDepth, pixel, s).r, pixel);
            }
            put(s, texelFetch(opaqueColor, pixel, s));
        }
        sum += vec4(light[s], isHoldout() ? seen[s] : 1.0 - (HasWater ? open[s] * max(tint[s].r, max(tint[s].g, tint[s].b)) : open[s]));
    }
    sum /= float(Samples);
    outColor = Shares ? sum / float(max(pass.layer, 1)) : straightOf(sum);
}
