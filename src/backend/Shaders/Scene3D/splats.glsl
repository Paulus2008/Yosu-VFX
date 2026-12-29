// The particles of all simulations as they are drawn: spheres (solid) or discs that
// face the viewer (RenderCore/Particles/ParticleSplats.h). Those that can be seen are
// taken out of their chunks into one list of splats: the spheres from its start on, the
// discs from its end backwards.

const int LookSamples = 128;
struct ParticleLook {
    vec4 shape; // variation of the size, seconds of motion a streak shows, elongation, variation of the spin
    ivec4 kind; // ParticleLookKind, unused, simulation, seed
    vec4 color[LookSamples]; // over the life: rgb, opacity
    vec4 form[LookSamples];  // diameter (metres), turn of a disc (for a life of one second), share of its own light, share of the colour it was born with
};
const int LookSolid = 0;
const int LookSoft = 1;
const int LookGlow = 2;
const int LookHidden = 3; // only others need them

struct SimulationRecord {
    mat4 model;     // simulation to world
    mat4 nextModel; // a frame later
    vec4 time;      // seconds a frame, seconds since the step that is drawn
};

struct Splat {
    vec4 position; // of the simulation; share of the life that is over
    vec4 velocity; // life, seconds
    uint look;
    uint sizeSeed; // chunks.glsl
    uint color;
    uint place;
};

float scaleOf(mat4 model) { return pow(max(abs(determinant(mat3(model))), 1e-18), 1.0 / 3.0); }
float sizeOf(uint sizeSeed) { return unpackHalf2x16(sizeSeed & 0xFFFFu).x; }
float randomOfSplat(uint sizeSeed) { return (float(sizeSeed >> 16u) + 0.5) / 65536.0; }
uint hashOf(uint v) {
    uint h = v * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
