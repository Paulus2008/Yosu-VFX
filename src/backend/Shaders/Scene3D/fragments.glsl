// See-through surfaces of a picture: a list of fragments for each pixel, as long as it
// takes, and what the full-screen passes read. Set 2. Included after scene.glsl.
//
// The picture may be made in bands from top to bottom, one after the other out of the
// same buffer: that is what is left to do when all of it needs more memory than there is.

#ifdef FX_MULTISAMPLE
layout(set = 2, binding = 0) uniform sampler2DMS opaqueDepth;
layout(set = 2, binding = 1) uniform sampler2DMS opaqueColor;
layout(set = 2, binding = 2) uniform sampler2DMS discsColor;
layout(constant_id = 0) const int Samples = 4;
#else
layout(set = 2, binding = 0) uniform sampler2D opaqueDepth;
layout(set = 2, binding = 1) uniform sampler2D opaqueColor;
layout(set = 2, binding = 2) uniform sampler2D discsColor;
const int Samples = 1;
#endif
const int MostSamples = 8;

struct Fragment {
    uint next;
    float depth;   // reversed, at the middle of the pixel
    uint rg;       // premultiplied half floats
    uint ba;
    uint coverage; // bit per sample; of water also InWater, IntoWater and its draw
    uint bend;     // of water: how far off what lies behind is seen, 2 x 16 bit of BendRange
};
const uint ListEnd = 0xFFFFFFFFu;
const int MostBands = 64;
layout(set = 2, binding = 3, std430) buffer Heads {
    uint wanted[MostBands]; // fragments of a band, also those there was no room for
    uint heads[];
};
layout(set = 2, binding = 4, std430) buffer Fragments { Fragment fragments[]; };

uint headOf(ivec2 pixel) { return uint(pixel.y) * uint(camera.size.x) + uint(pixel.x); }
// Water: light goes through it, and gets the colour of what it has passed. Its surfaces
// say where a ray enters and leaves it.
const uint SampleBits = 0xFFu;
const uint InWater = 0x100u;
const uint IntoWater = 0x200u;
const int WaterDraw = 10; // bits from here on
const float BendRange = 0.25; // of the height of the picture
bool isWater(Fragment f) { return (f.coverage & InWater) != 0u; }
vec3 takenIn(uint index) { return bodyOf(draws[index], 0.0).lost; } // 1 / m
vec3 takenIn(Fragment f) { return takenIn(f.coverage >> WaterDraw); }
bool startsInWater() { return camera.position.w > 0.5; }
vec3 takenAtStart() { return startsInWater() ? takenIn(uint(camera.position.w) - 1u) : vec3(0.0); }
// Metres from the camera to a reversed depth in a pixel; 0: nothing is there.
float metresTo(float depth, vec2 pixel) {
    if (depth <= 0.0) return 0.0;
    vec3 x = vec3(camera.viewProjection[0][0], camera.viewProjection[1][0], camera.viewProjection[2][0]);
    vec3 y = vec3(camera.viewProjection[0][1], camera.viewProjection[1][1], camera.viewProjection[2][1]);
    vec4 z = vec4(camera.viewProjection[0][2], camera.viewProjection[1][2], camera.viewProjection[2][2], camera.viewProjection[3][2]);
    vec4 w = vec4(camera.viewProjection[0][3], camera.viewProjection[1][3], camera.viewProjection[2][3], camera.viewProjection[3][3]);
    float a = dot(z.xyz, w.xyz);
    float away = (z.w - a * w.w) / (depth - a);
    vec2 shift = vec2(dot(x, w.xyz), dot(y, w.xyz)); // of the lens
    vec2 slope = (pixel * camera.size.zw * 2.0 - 1.0 - pass.jitter - shift) / vec2(length(x - shift.x * w.xyz), length(y - shift.y * w.xyz));
    return away * sqrt(1.0 + dot(slope, slope));
}

vec4 colorOf(Fragment f) { return vec4(unpackHalf2x16(f.rg), unpackHalf2x16(f.ba)); }
