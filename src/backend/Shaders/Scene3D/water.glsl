// Water (SurfaceWater), for the rasteriser and for paths: one body made of layers, from above
//   waves     its mesh: the liquid that was simulated and the sea round it
//   ripples   the waves too short for the mesh
//   foam      a lace of bubbles on it
//   bubbles   what the same foam has beaten under the surface, fewer the deeper
//   body      takes light in and turns it: its colour
// waterAt() finds the layers of a point once, all else asks them. Included after detail.glsl.

struct WaterLayers {
    vec3 normal;     // of waves and ripples
    float roughness; // of ripples too small to be seen
    float foam;      // 0 to 1
    float bubbles;   // 0 to 1, at the surface
};
struct WaterBody {
    vec3 lost;       // 1 / m, taken in and turned elsewhere, without the bubbles
    float scattered; // 1 / m, turned
    float bubbles;   // 1 / m, turned by bubbles at the surface
};

bool isWaterDraw(DrawRecord draw) { return draw.water.x > 0.0; }

// --- bubbles and body ---------------------------------------------------------------

const float TurnedByBubbles = 15.0; // times what the body does, where a wave has just broken
const float BubbleDepth = 1.2;      // metres in which they become a third

WaterBody bodyOf(DrawRecord draw, float bubbles) {
    vec3 takenIn = -log(clamp(draw.baseColor.rgb, 1e-4, 1.0)) / max(draw.water.x, 1e-4);
    return WaterBody(takenIn + draw.scatter, draw.scatter, draw.scatter * TurnedByBubbles * bubbles);
}
float bubblesAt(WaterBody body, float depth) { return body.bubbles * exp(-max(depth, 0.0) / BubbleDepth); } // 1 / m
// What is left of light after `far` metres that lead from one depth to another.
vec3 throughBody(WaterBody body, float from, float to, float far) {
    float between = max(to, 0.0) - max(from, 0.0);
    float mean = abs(between) > 1e-3 ? BubbleDepth * (bubblesAt(body, from) - bubblesAt(body, to)) / between : bubblesAt(body, from);
    return exp(-(body.lost + mean) * far);
}

// --- ripples ------------------------------------------------------------------------

// The waves too short for the mesh, whose points are `spacing` metres apart, down to those of a
// finger's width: moving as fast as water of that length does, in groups. At 1 as steep as in a wind of 15 m/s (Cox and Munk 1954).
const float LongestRipple = 145.0; // metres; the 7 shortest of 14 are below 1.7 m
void addRipples(DrawRecord draw, vec3 position, float spacing, float footprint, inout vec3 normal, inout float roughness) {
    float strength = draw.water.z;
    if (strength <= 0.0 || abs(normal.y) < 0.05) { // a side of its container
        return;
    }
    float seconds = draw.water.w;
    float gust = 1.0 + 0.8 * detailNoise(vec3(position.xz / 23.0, 0.11 * seconds)).x + 0.4 * detailNoise(vec3(position.xz / 5.1, 0.3 * seconds + 9.0)).x;
    vec2 slope = vec2(0.0);
    float lost = 0.0;
    float length_ = LongestRipple;
    for (int i = 0; i < 14; ++i, length_ *= 0.53) {
        float missing = 1.0 - smoothstep(2.5, 6.0, length_ / max(spacing, 1e-3)); // the mesh has the others
        if (missing <= 0.0) {
            continue;
        }
        float turn = 0.35 + 1.1 * (fract(float(i) * 0.618034) - 0.5) * 2.0;
        vec2 along = vec2(cos(turn), sin(turn));
        float k = 6.2831853 / length_;
        float speed = sqrt(9.81 / k + 7.4e-5 * k);
        vec2 q = position.xz - along * speed * seconds;
        // Crests twice as wide as they are long, that change as they go.
        vec3 at = vec3(dot(q, along) / length_ * 2.0, dot(q, vec2(-along.y, along.x)) / length_ * 0.9, seconds * speed / length_ * 0.35 + float(i) * 13.7);
        vec4 n = detailNoise(at);
        float each = 0.115 * strength * max(gust, 0.15) * missing;
        float seen = detailSeen(0.5 * length_, footprint);
        vec2 way = along * n.y + vec2(-along.y, along.x) * n.z * 0.45;
        slope += seen * each * way * 0.5;
        lost += (1.0 - seen) * each * each * 0.25;
    }
    float up = normal.y;
    normal = normalize(normal - vec3(slope.x, 0.0, slope.y) * up * sign(up));
    roughness = rougherBy(roughness, lost);
}
// --- foam ---------------------------------------------------------------------------

// Foam is a lace of bubbles that thins to threads before it goes, not a veil.
float laceOf(DrawRecord draw, vec3 position, float footprint, float foam) {
    float strength = min(draw.water.z, 1.0);
    if (strength <= 0.0 || foam <= 0.0 || foam >= 1.0) {
        return foam;
    }
    float holes = 0.0;
    float sum = 0.0;
    float length_ = 1.9;
    vec3 p = vec3(position.x, 0.12 * draw.water.w, position.z);
    p += 0.5 * detailNoise(p / 2.7).yzw;
    for (int i = 0; i < 5; ++i) {
        float seen = detailSeen(length_, footprint);
        float n = detailNoise(p / length_ + float(i) * 7.77).x;
        float w = 1.0 / (1.0 + 0.35 * float(i));
        holes += w * mix(0.30, abs(n), seen); // threads lie where the noise turns
        sum += w;
        length_ *= 0.45;
    }
    holes = holes / sum / 0.30; // 1 on the whole
    float lace = smoothstep(0.0, 0.55, foam * 1.55 - 0.42 * holes);
    float near = detailSeen(1.9, footprint);
    return mix(foam, lace, strength * near);
}

// --- all of them --------------------------------------------------------------------

// `foam`, `spacing`: the uv of the mesh; `normal`, `roughness`: of its waves.
WaterLayers waterAt(DrawRecord draw, vec3 position, float foam, float spacing, float footprint, vec3 normal, float roughness) {
    WaterLayers layers;
    layers.normal = normal;
    layers.roughness = roughness;
    addRipples(draw, position, spacing, footprint, layers.normal, layers.roughness);
    layers.bubbles = clamp(foam * draw.water.y, 0.0, 1.0);
    layers.foam = laceOf(draw, position, footprint, layers.bubbles);
    return layers;
}
