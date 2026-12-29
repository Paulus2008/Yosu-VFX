// The environment light: a lat-long picture round the scene.
#ifndef FX_ENVIRONMENT
#define FX_ENVIRONMENT

layout(set = 0, binding = 7) uniform sampler2D environmentPicture;

vec3 environmentAt(vec3 direction, float lod) {
    const float Turn = 3.14159265358979;
    vec3 d = mat3(camera.environmentFromWorld) * direction;
    vec2 uv = vec2(atan(d.x, -d.z) / (2.0 * Turn) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / Turn);
    return max(textureLod(environmentPicture, uv, lod).rgb, 0.0) * camera.environment.rgb;
}

#endif
