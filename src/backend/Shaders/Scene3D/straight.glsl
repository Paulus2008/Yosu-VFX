// Premultiplied light as the straight alpha every picture of a 3D scene has. Light that
// covers nothing (glowing particles) would be lost by it: it gets a trace of cover, as in
// deep pictures.

const float TraceOfCover = 1.0 / 1024.0; // of light as bright as white

vec4 straightOf(vec4 sum) {
    float cover = clamp(max(sum.a, max(sum.r, max(sum.g, sum.b)) * TraceOfCover), 0.0, 1.0);
    return cover > 0.0 ? vec4(sum.rgb / cover, cover) : vec4(0.0);
}
