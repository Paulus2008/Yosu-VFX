// Cook-Torrance: GGX distribution, height-correlated Smith visibility, Schlick
// Fresnel, Lambert below. For the rasteriser and for paths.

struct Surface {
    vec3 position;
    vec3 normal;    // with the normal map, to the viewer's side
    vec3 geometric; // of the triangle's shading normal, to the viewer's side
    vec3 view;      // to the viewer
    vec3 base;
    vec3 emission;
    float metallic;
    float roughness;
    float alpha;
};

vec3 fresnel(vec3 f0, float cosine) {
    float f = pow(clamp(1.0 - cosine, 0.0, 1.0), 5.0);
    return f0 + (1.0 - f0) * f;
}

float distribution(float nh, float a) {
    float a2 = a * a;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    return a2 / (Pi * d * d);
}

float visibility(float nl, float nv, float a) {
    float a2 = a * a;
    float v = nl * sqrt(nv * nv * (1.0 - a2) + a2);
    float l = nv * sqrt(nl * nl * (1.0 - a2) + a2);
    return 0.5 / max(v + l, 1e-7);
}

vec3 dielectricBase(Surface s) { return mix(vec3(0.04), s.base, s.metallic); }

vec3 reflected(Surface s, vec3 toLight) {
    float nl = dot(s.normal, toLight);
    if (nl <= 0.0) {
        return vec3(0.0);
    }
    // Mirror-smooth surfaces keep a highlight a light without size can make.
    float roughness = max(s.roughness, 0.045);
    float a = roughness * roughness;
    vec3 h = normalize(toLight + s.view);
    float nv = max(dot(s.normal, s.view), 1e-4);
    float nh = clamp(dot(s.normal, h), 0.0, 1.0);
    vec3 f = fresnel(dielectricBase(s), clamp(dot(s.view, h), 0.0, 1.0));
    vec3 diffuse = (1.0 - f) * (1.0 - s.metallic) * s.base;
    vec3 specular = f * (distribution(nh, a) * visibility(nl, nv, a) * Pi);
    return (diffuse + specular) * nl;
}
