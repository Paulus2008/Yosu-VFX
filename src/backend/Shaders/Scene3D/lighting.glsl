// Light on the surfaces of the rasteriser. Reflectances are scaled by pi: a light of
// intensity 1 shows a white diffuse surface that faces it as 1.

#include "brdf.glsl"
#include "environment.glsl"

// What an even surrounding reflects off the coat (Karis, mobile split sum).
vec3 environmentCoat(vec3 f0, float roughness, float nv) {
    vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

vec3 evenSurrounding(Surface s, vec3 radiance) {
    vec3 coat = environmentCoat(dielectricBase(s), s.roughness, max(dot(s.normal, s.view), 0.0));
    return radiance * (coat + (1.0 - coat) * (1.0 - s.metallic) * s.base);
}

vec2 hammersley(uint i, uint count) {
    return vec2((float(i) + 0.5) / float(count), float(bitfieldReverse(i)) * 2.3283064365386963e-10);
}

// What of the environment's light objects leave: of the light that a matt surface
// scatters, and of that around the mirrored direction. `matt`: all of the first.
struct DomeShadow {
    vec3 matt;
    vec3 openMatt;
    vec3 openCoat;
};
DomeShadow domeShadow(Surface s) {
    vec3 mirrored = reflect(-s.view, s.normal);
    float a = max(s.roughness * s.roughness, 1e-3);
    float narrow = clamp(2.0 / (a * a) - 2.0, 1.0, 12.0); // more would show single lights
    float turn = pixelTurn();
    vec3 matt = vec3(1e-9);
    vec3 coat = vec3(1e-9);
    vec3 openMatt = matt;
    vec3 openCoat = coat;
    for (int i = 0; i < DomeLights; ++i) {
        ShadowRecord light = shadowViews[camera.display.z + i];
        float cosine = dot(s.normal, light.toLight.xyz);
        if (cosine <= 0.0) {
            continue;
        }
        vec3 toMatt = light.color.rgb * cosine;
        vec3 toCoat = light.color.rgb * pow(max(dot(mirrored, light.toLight.xyz), 0.0), narrow);
        // A normal map may turn a pixel to a light its surface faces away from.
        vec3 side = dot(s.geometric, light.toLight.xyz) >= 0.0 ? s.geometric : -s.geometric;
        float open = domeOpen(i, s.position, side, turn);
        matt += toMatt;
        coat += toCoat;
        openMatt += toMatt * open;
        openCoat += toCoat * open;
    }
    return DomeShadow(matt * camera.environment.rgb, openMatt / matt, openCoat / coat);
}

// The environment integrated at the pixel: directions where the surface reflects
// most, each read from the mip level that covers its share (no noise, no baked
// maps to keep).
vec3 environmentLight(Surface s) {
    const uint Count = 32u;
    vec3 up = abs(s.normal.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(up, s.normal));
    vec3 bitangent = cross(s.normal, tangent);
    ivec2 size = textureSize(environmentPicture, 0);
    float texelAngle = 4.0 * Pi / (float(size.x) * float(size.y));
    float nv = max(dot(s.normal, s.view), 1e-4);
    vec3 f0 = dielectricBase(s);
    float a = max(s.roughness * s.roughness, 1e-3);
    vec3 diffuse = vec3(0.0);
    vec3 specular = vec3(0.0);
    for (uint i = 0u; i < Count; ++i) {
        vec2 u = hammersley(i, Count);
        float phi = 2.0 * Pi * u.y;
        vec2 round = vec2(cos(phi), sin(phi));
        // Diffuse: by the cosine.
        float r = sqrt(u.x);
        float z = sqrt(max(1.0 - u.x, 0.0));
        vec3 l = tangent * (round.x * r) + bitangent * (round.y * r) + s.normal * z;
        float angle = Pi / (max(z, 1e-3) * float(Count));
        diffuse += environmentAt(l, 0.5 * log2(angle / texelAngle) + 1.0);
        // Coat: by the distribution of the micro facets.
        float cosine = sqrt((1.0 - u.x) / (1.0 + (a * a - 1.0) * u.x));
        float sine = sqrt(max(1.0 - cosine * cosine, 0.0));
        vec3 h = tangent * (round.x * sine) + bitangent * (round.y * sine) + s.normal * cosine;
        float vh = max(dot(s.view, h), 1e-4);
        vec3 mirrored = 2.0 * vh * h - s.view;
        float nl = dot(s.normal, mirrored);
        if (nl > 0.0) {
            float density = distribution(cosine, a) * cosine / (4.0 * vh);
            float share = 1.0 / (float(Count) * density + 1e-6);
            float weight = 4.0 * visibility(nl, nv, a) * nl * vh / cosine;
            specular += environmentAt(mirrored, 0.5 * log2(share / texelAngle) + 1.0) * fresnel(f0, vh) * weight;
        }
    }
    vec3 coat = environmentCoat(f0, s.roughness, nv);
    diffuse *= (1.0 - coat) * (1.0 - s.metallic) * s.base;
    if (camera.display.z >= 0) {
        DomeShadow dome = domeShadow(s);
        diffuse *= dome.openMatt;
        specular *= dome.openCoat;
    }
    return (diffuse + specular) / float(Count);
}

// Direction to the light and what arrives of it without shadows.
vec3 arriving(LightRecord light, vec3 position, out vec3 toLight, out float distanceToLight) {
    int kind = int(light.position.w);
    if (kind == 0) {
        toLight = -light.direction.xyz;
        distanceToLight = 1.0;
        return light.color.rgb;
    }
    vec3 d = light.position.xyz - position;
    distanceToLight = max(length(d), 1e-4);
    toLight = d / distanceToLight;
    return light.color.rgb * falloffOf(light, toLight, distanceToLight * distanceToLight) * fadeOf(light, distanceToLight);
}

// What gets through to a surface: shadow maps, and smoke on the way. A parallel light
// is further than any volume.
vec3 openTo(int light, vec3 position, vec3 side, vec3 toLight, float distanceToLight) {
    return shadowOf(lights[light], position, side, toLight, distanceToLight) *
           shadowOfVolumes(light, position, toLight, int(lights[light].position.w) == 0 ? 1e30 : distanceToLight, -1);
}

vec3 lit(Surface s) {
    vec3 sum = evenSurrounding(s, camera.ambient.rgb);
    Range near = lightsAt(s.position);
    for (int n = 0; n < near.count; ++n) {
        int i = entryOf(near, n);
        vec3 toLight;
        float distanceToLight;
        vec3 light = arriving(lights[i], s.position, toLight, distanceToLight);
        vec3 reflection = reflected(s, toLight) * light;
        if (max(reflection.r, max(reflection.g, reflection.b)) > 0.0) {
            // A normal map may turn a pixel to a light its surface faces away from.
            vec3 side = dot(s.geometric, toLight) >= 0.0 ? s.geometric : -s.geometric;
            sum += reflection * openTo(i, s.position, side, toLight, distanceToLight);
        }
    }
    if (camera.counts.z != 0) {
        sum += environmentLight(s);
    } else if (camera.counts.x == 0 && camera.ambient.w > 0.5) {
        sum += reflected(s, s.view); // headlight
    }
    return sum;
}

// Share of the light that shadows take away here.
float shadowed(Surface s) {
    float all = 0.0;
    float open = 0.0;
    if (camera.display.z >= 0) {
        DomeShadow dome = domeShadow(s);
        const vec3 Bright = vec3(0.2126, 0.7152, 0.0722);
        all = dot(dome.matt, Bright);
        open = dot(dome.matt * dome.openMatt, Bright);
    }
    Range near = lightsAt(s.position);
    for (int n = 0; n < near.count; ++n) {
        int i = entryOf(near, n);
        vec3 toLight;
        float distanceToLight;
        vec3 light = arriving(lights[i], s.position, toLight, distanceToLight);
        float amount = dot(light, vec3(0.2126, 0.7152, 0.0722)) * max(dot(s.normal, toLight), 0.0);
        if (amount > 0.0) {
            all += amount;
            open += amount * dot(openTo(i, s.position, s.geometric, toLight, distanceToLight), vec3(1.0 / 3.0));
        }
    }
    return all > 0.0 ? 1.0 - open / all : 0.0;
}
