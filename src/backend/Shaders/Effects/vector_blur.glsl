// Kernels 78..80: motion blur along a layer of motion vectors (layout and idea:
// Kernels/VectorBlur.h, CPU reference: VectorBlur.cpp).

const int BlurTile = 16;

// The way over the whole shutter and its length; y down.
vec3 wayOf(vec4 vector) {
    vec2 way = vec2(vector[int(parameter(0))], -vector[int(parameter(1))]) * parameter(2);
    float size = sqrt(dot(way, way));
    if (!(size < 1e15)) {
        return vec3(0.0); // no number
    }
    float longest = parameter(3);
    return size > longest ? vec3(way * (longest / size), longest) : vec3(way, size);
}

vec4 velocityTiles(ivec2 tile) {
    ivec2 end = min((tile + 1) * BlurTile, ivec2(parameter(4), parameter(5)));
    vec3 longest = vec3(0.0);
    for (int y = tile.y * BlurTile; y < end.y; ++y) {
        for (int x = tile.x * BlurTile; x < end.x; ++x) {
            vec3 way = wayOf(sourceTexel(ivec2(x, y)));
            if (way.z > longest.z) {
                longest = way;
            }
        }
    }
    return vec4(longest, 1.0);
}

vec4 velocitySpread(ivec2 position) {
    int reach = int(parameter(0));
    vec3 longest = vec3(0.0);
    for (int j = -reach; j <= reach; ++j) {
        for (int i = -reach; i <= reach; ++i) {
            vec3 tile = fetchBorder(position + ivec2(i, j), ivec2(pass.width, pass.height)).xyz;
            float gap = float((max(abs(i), abs(j)) - 1) * BlurTile);
            if (tile.z > longest.z && tile.z * parameter(1) >= gap) {
                longest = tile;
            }
        }
    }
    return vec4(longest, 1.0);
}

vec4 vectorBlur(ivec2 position) {
    vec3 tile = secondTexel(position / BlurTile).xyz;
    if (tile.z < 0.5) {
        return thirdTexel(position);
    }
    int samples = int(parameter(4));
    // Different in neighbouring pixels: steps become fine noise.
    float noise = fract(52.9829189 * fract(0.06711056 * float(position.x) + 0.00583715 * float(position.y)));
    vec3 own = wayOf(sourceTexel(position));
    vec4 here = premultipliedTexel(thirdTexel(position));
    ivec2 last = ivec2(pass.width, pass.height) - 1;
    vec4 sum = vec4(0.0);
    for (int i = 0; i < samples; ++i) {
        float moment = parameter(6) - 0.5 + (float(i) + noise) / float(samples);
        vec2 way = ((i & 1) != 0 && own.z > 0.5 ? own.xy : tile.xy) * moment;
        // What is here at this moment if it moves as `way` was at this place.
        ivec2 at = clamp(ivec2(floor(vec2(position) - way + 0.5)), ivec2(0), last);
        vec2 miss = vec2(at - position) + wayOf(sourceTexel(at)).xy * moment;
        float hits = clamp(2.0 - length(miss) / (0.75 + parameter(5) * length(way)), 0.0, 1.0);
        float left = clamp(own.z * abs(moment) - 0.5, 0.0, 1.0); // moved away itself
        sum += here + (premultipliedTexel(thirdTexel(at)) - here) * max(hits, left);
    }
    return unpremultiplied(sum / float(samples));
}
