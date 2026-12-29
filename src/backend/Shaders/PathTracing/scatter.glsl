// How a surface sends light on: the reflection model of the rasteriser
// (Scene3D/brdf.glsl) as something to choose directions by, and glass, whose light is
// bent by the same micro facets (Walter 2007; chosen as they are seen, Heitz 2018).

float squareRoughness(Surface s) { return s.roughness * s.roughness; }

// What the coat reflects; inside a body towards its surface all beyond some angle.
vec3 coatOf(Point p, float cosine) {
    if (p.transmission <= 0.0) {
        return fresnel(dielectricBase(p.surface), cosine);
    }
    if (!p.front) {
        float sine = p.ior * p.ior * (1.0 - cosine * cosine);
        if (sine >= 1.0) {
            return vec3(1.0);
        }
        cosine = sqrt(1.0 - sine);
    }
    return fresnel(mix(vec3(dielectricOf(p.ior)), p.surface.base, p.surface.metallic), cosine);
}

struct Lobes {
    float coat;
    float through;
    float matt;
};
Lobes lobesOf(Point p) {
    Surface s = p.surface;
    float coat = clamp(luminance(coatOf(p, max(dot(s.normal, s.view), 0.0))), 0.0, 1.0);
    float through = (1.0 - coat) * p.transmission;
    float matt = (1.0 - coat) * (1.0 - p.transmission) * (1.0 - s.metallic) * clamp(luminance(s.base), 0.0, 1.0);
    float rest = through + matt;
    if (rest <= 1e-5) {
        return Lobes(1.0, 0.0, 0.0);
    }
    coat = clamp(coat / (coat + rest), 0.1, 0.95);
    return Lobes(coat, (1.0 - coat) * through / rest, (1.0 - coat) * matt / rest);
}

// Of the facets seen along the view.
float facetPdf(float nh, float nv, float vh, float a) {
    float shown = 2.0 * nv / (nv + sqrt(a * a + (1.0 - a * a) * nv * nv));
    return distribution(nh, a) * shown * vh / nv;
}

// The share of light from `l` that goes to the viewer, with the cosine, and how likely
// `scatter` takes that way.
vec3 reflectance(Point p, Lobes lobes, vec3 l, out float pdf) {
    Surface s = p.surface;
    float nl = dot(s.normal, l);
    pdf = 0.0;
    if (nl <= 0.0) {
        return vec3(0.0);
    }
    float nv = max(dot(s.normal, s.view), 1e-4);
    vec3 h = normalize(l + s.view);
    float nh = clamp(dot(s.normal, h), 0.0, 1.0);
    float vh = clamp(dot(s.view, h), 1e-4, 1.0);
    float a = squareRoughness(s);
    vec3 f = coatOf(p, vh);
    pdf = lobes.coat * facetPdf(nh, nv, vh, a) / (4.0 * vh) + lobes.matt * nl / Pi;
    return ((1.0 - f) * (1.0 - s.metallic) * (1.0 - p.transmission) * s.base / Pi + f * distribution(nh, a) * visibility(nl, nv, a)) * nl;
}

vec3 facetSeen(vec3 view, float a, vec2 r) { // both in the frame of the normal
    vec3 v = normalize(vec3(a * view.xy, view.z));
    float z = 1.0 - r.y * (1.0 + v.z); // on the cap that is seen (Dupuy 2023)
    float out_ = sqrt(clamp(1.0 - z * z, 0.0, 1.0));
    vec3 h = vec3(out_ * cos(2.0 * Pi * r.x), out_ * sin(2.0 * Pi * r.x), z) + v;
    return normalize(vec3(a * h.xy, max(h.z, 1e-6)));
}

// A way on: what it leaves of the light, its chance (0: through the surface).
bool scatter(Point p, Lobes lobes, out vec3 way, out vec3 weight, out float pdf) {
    Surface s = p.surface;
    float pick = random2().x;
    vec2 r = random2();
    mat3 frame = frameOf(s.normal);
    float a = squareRoughness(s);
    pdf = 0.0;
    if (pick < lobes.matt) {
        float out_ = sqrt(r.x);
        way = frame * vec3(out_ * cos(2.0 * Pi * r.y), out_ * sin(2.0 * Pi * r.y), sqrt(max(1.0 - r.x, 0.0)));
    } else {
        vec3 h = frame * facetSeen(transpose(frame) * s.view, a, r);
        if (pick >= lobes.matt + lobes.through) {
            way = reflect(-s.view, h);
        } else {
            way = refract(-s.view, h, p.front ? 1.0 / p.ior : p.ior);
            float nl = -dot(s.normal, way);
            if (nl <= 0.0 || dot(p.facet, way) >= 0.0) {
                return false;
            }
            float nv = max(dot(s.normal, s.view), 1e-4);
            float shown = 2.0 * nv / (nv + sqrt(a * a + (1.0 - a * a) * nv * nv));
            float both = 4.0 * nl * nv * visibility(nl, nv, a);
            weight = (1.0 - coatOf(p, clamp(dot(s.view, h), 0.0, 1.0))) * p.transmission * (p.water ? vec3(1.0) : tintOf(s)) * min(both / shown, 1.0) / lobes.through;
            return true;
        }
    }
    vec3 share = reflectance(p, lobes, way, pdf);
    if (pdf <= 1e-9 || dot(way, s.geometric) <= 0.0) {
        return false;
    }
    weight = share / pdf;
    return true;
}
