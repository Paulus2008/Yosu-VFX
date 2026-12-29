// Light in smoke that has been scattered more than once, for the rasteriser and the path
// tracer. Each octave stands for light after some more turns: less of it, but it comes
// through thicker smoke and has forgotten where it came from (Wrenninge et al., "Oz: The
// Great and Volumetric", 2013; Hillaire, "Physically Based Sky", 2016).

const int ScatterOctaves = 4;
const float ScatterThinner = 0.45; // optical depth of an octave to that before
const float ScatterRounder = 0.5;  // and its anisotropy

// Henyey-Greenstein, 1 in every direction for g = 0.
float lobe(float g, float cosine) {
    float d = max(1.0 + g * g - 2.0 * g * cosine, 1e-4);
    return (1.0 - g * g) / (d * sqrt(d));
}
// `scatter`: share that goes on, g forward, g backward, share of that lobe.
float phaseOf(vec4 scatter, float rounder, float cosine) {
    return mix(lobe(scatter.y * rounder, cosine), lobe(-scatter.z * rounder, cosine), scatter.w);
}
// How much of a light gets to a place behind the optical depth `depth` and from there on
// into the way of the look. `cosine`: between the ways of the light before and after.
// Thin smoke is as bright as with light that is scattered once.
vec3 scattered(vec4 scatter, vec3 depth, float cosine) {
    vec3 sum = vec3(0.0);
    float all = 0.0;
    float share = 1.0;
    float thinner = 1.0;
    float rounder = 1.0;
    for (int i = 0; i < ScatterOctaves && share > 0.0; ++i) {
        sum += share * phaseOf(scatter, rounder, cosine) * exp(-thinner * depth);
        all += share;
        share *= scatter.x;
        thinner *= ScatterThinner;
        rounder *= ScatterRounder;
    }
    return sum / all;
}

// The sky as eight lights, out of the corners of a cube.
const int SkyWays = 8;
vec3 skyWay(int i) { return vec3((i & 1) == 0 ? -1.0 : 1.0, (i & 2) == 0 ? -1.0 : 1.0, (i & 4) == 0 ? -1.0 : 1.0) * 0.57735026919; }

// A black body, linear sRGB, brightest channel 1 (Kim et al., 1667 K to 25000 K).
vec3 blackBody(float kelvin) {
    float t = clamp(kelvin, 1000.0, 25000.0);
    float x = t < 4000.0 ? -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910
                         : -3.0258469e9 / (t * t * t) + 2.1070379e6 / (t * t) + 0.2226347e3 / t + 0.240390;
    float y = t < 2222.0 ? -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683
              : t < 4000.0 ? -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867
                           : 3.0817580 * x * x * x - 5.87338670 * x * x + 3.75112997 * x - 0.37001483;
    vec3 xyz = vec3(x / y, 1.0, (1.0 - x - y) / y);
    vec3 rgb = mat3(3.2404542, -0.9692660, 0.0556434, -1.5371385, 1.8760108, -0.2040259, -0.4985314, 0.0415560, 1.0572252) * xyz;
    rgb = max(rgb, 0.0);
    return rgb / max(rgb.r, max(rgb.g, rgb.b));
}
// Fire at a temperature: its colour, and brighter the hotter it is (a black body: near the fourth power).
vec3 fireOf(float temperature, float kelvin, float heatLight) {
    float t = clamp(temperature, 0.3, 3.0);
    return blackBody(kelvin * t) * (heatLight > 0.0 ? pow(t, heatLight) : 1.0);
}
