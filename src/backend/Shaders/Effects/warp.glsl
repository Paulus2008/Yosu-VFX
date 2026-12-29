// Kernels that bend a picture, and the channel routing (parameters:
// Effects/Warp/WarpProgram.h; CPU reference: Effects/Kernels/WarpKernels.cpp).

// Between these minifications the sharp filter gives way to the average.
const float SharpUpTo = 1.25;
const float AveragedFrom = 1.75;

vec4 warpSample(float ix, float iy, vec4 j, float samples) {
    float averaged = clamp((sqrt(max(dot(j.xy, j.xy), dot(j.zw, j.zw))) - SharpUpTo) / (AveragedFrom - SharpUpTo), 0.0, 1.0);
    vec4 sum = vec4(0.0);
    if (averaged < 1.0) {
        sum = footprintSum(ix, iy, 0.0, 0.0, 0.0, 0.0, 0, samples);
    }
    if (averaged > 0.0) {
        sum += (footprintSum(ix, iy, j.x, j.y, j.z, j.w, 0, samples) - sum) * averaged;
    }
    sum.a = clamp(sum.a, 0.0, 1.0);
    return unpremultiplied(sum);
}

// --- Kernel 24: LensDistort --------------------------------------------------------
const int LensAcross = 0;
const int LensAcrossShift = 1;
const int LensDown = 2;
const int LensDownShift = 3;
const int LensK1 = 4;
const int LensMode = 9;
const int LensReadAcross = 10;
const int LensReadAcrossShift = 11;
const int LensReadDown = 12;
const int LensReadDownShift = 13;
const int LensFilter = 14;
const int LensLimit = 15;
const int LensIterations = 12;

float lensRadial(float r2) {
    return 1.0 + r2 * (parameter(LensK1) + r2 * (parameter(LensK1 + 1) + r2 * parameter(LensK1 + 2)));
}

vec2 lensMoved(vec2 u, float radial) {
    float r2 = dot(u, u);
    float p1 = parameter(LensK1 + 3);
    float p2 = parameter(LensK1 + 4);
    return vec2(u.x * radial + 2.0 * p1 * u.x * u.y + p2 * (r2 + 2.0 * u.x * u.x),
                u.y * radial + p1 * (r2 + 2.0 * u.y * u.y) + 2.0 * p2 * u.x * u.y);
}

// Jacobian entries a, b, b, d of lensMoved().
vec3 lensSlopes(vec2 u, float radial) {
    float r2 = dot(u, u);
    float p1 = parameter(LensK1 + 3);
    float p2 = parameter(LensK1 + 4);
    float slope = 2.0 * (parameter(LensK1) + r2 * (2.0 * parameter(LensK1 + 1) + r2 * 3.0 * parameter(LensK1 + 2)));
    return vec3(radial + u.x * u.x * slope + 2.0 * p1 * u.y + 6.0 * p2 * u.x,
                u.x * u.y * slope + 2.0 * p1 * u.x + 2.0 * p2 * u.y,
                radial + u.y * u.y * slope + 6.0 * p1 * u.y + 2.0 * p2 * u.x);
}

// The position the picture is read at for `at`, and its change per step of it.
// False where the lens has no picture.
bool lensRay(vec2 at, out vec2 ray, out vec4 j) {
    ray = vec2(0.0);
    j = vec4(0.0);
    float limit = parameter(LensLimit);
    if ((int(parameter(LensMode) + 0.5) & 1) == 0) {
        float r2 = dot(at, at);
        if (r2 > limit) {
            return false;
        }
        float radial = lensRadial(r2);
        vec3 s = lensSlopes(at, radial);
        ray = lensMoved(at, radial);
        j = vec4(s.x, s.y, s.y, s.z);
        return true;
    }
    vec2 u = at;
    float start = dot(at, at);
    if (start > 0.8 * limit) {
        u *= sqrt(0.8 * limit / start);
    }
    vec3 s = vec3(1.0, 0.0, 1.0);
    float determinant = 1.0;
    for (int i = 0; i < LensIterations; ++i) {
        float radial = lensRadial(dot(u, u));
        vec2 e = lensMoved(u, radial) - at;
        s = lensSlopes(u, radial);
        determinant = s.x * s.z - s.y * s.y;
        if (abs(determinant) < 1e-6) {
            return false;
        }
        u -= vec2(s.z * e.x - s.y * e.y, s.x * e.y - s.y * e.x) / determinant;
    }
    vec2 back = abs(lensMoved(u, lensRadial(dot(u, u))) - at);
    if (!(back.x + back.y < 1e-3) || dot(u, u) > limit) {
        return false;
    }
    ray = u;
    j = vec4(s.z, -s.y, -s.y, s.x) / determinant;
    return true;
}

vec4 lensDistorted(ivec2 position) {
    float w = float(pass.width);
    float h = float(pass.height);
    vec2 ray;
    vec4 j;
    if (!lensRay(vec2((float(position.x) + 0.5) / w * parameter(LensAcross) + parameter(LensAcrossShift),
                      (float(position.y) + 0.5) / h * parameter(LensDown) + parameter(LensDownShift)), ray, j)) {
        return vec4(0.0);
    }
    float u = ray.x * parameter(LensReadAcross) + parameter(LensReadAcrossShift);
    float v = ray.y * parameter(LensReadDown) + parameter(LensReadDownShift);
    if (parameter(LensMode) > 1.5) {
        return vec4(u, 1.0 - v, 0.0, 1.0);
    }
    vec4 scale = vec4(parameter(LensAcross) * parameter(LensReadAcross), parameter(LensAcross) * parameter(LensReadDown) * h / w,
                      parameter(LensDown) * parameter(LensReadAcross) * w / h, parameter(LensDown) * parameter(LensReadDown));
    return warpSample(u * w - 0.5, v * h - 0.5, j * scale, parameter(LensFilter));
}

// --- Kernel 57: GridWarp -----------------------------------------------------------
const int GridColumns = 0;
const int GridRows = 1;
const int GridMix = 2;
const int GridFilter = 3;
const int GridOutside = 4;
const int GridBounds = 5;
const int GridFormat = 9;
const int GridHeader = 13;
const int GridLattice = 48;
const int GridSteps = 5;
const int WarpPointFloats = 6;

struct WarpSurface {
    vec2 at;
    vec2 ds;
    vec2 dt;
};

// The bicubic mesh whose points start at parameter `first` (Warp/WarpMesh.cpp).
WarpSurface warpSurface(int first, int columns, int rows, vec2 st) {
    int column = clamp(int(floor(st.x)), 0, columns - 2);
    int row = clamp(int(floor(st.y)), 0, rows - 2);
    float x = st.x - float(column);
    float y = 1.0 - x;
    vec4 bu = vec4(y * y * y, 3.0 * x * y * y, 3.0 * x * x * y, x * x * x);
    vec4 du = vec4(-3.0 * y * y, 3.0 * y * y - 6.0 * x * y, 6.0 * x * y - 3.0 * x * x, 3.0 * x * x);
    x = st.y - float(row);
    y = 1.0 - x;
    vec4 bv = vec4(y * y * y, 3.0 * x * y * y, 3.0 * x * x * y, x * x * x);
    vec4 dv = vec4(-3.0 * y * y, 3.0 * y * y - 6.0 * x * y, 6.0 * x * y - 3.0 * x * x, 3.0 * x * x);
    WarpSurface result = WarpSurface(vec2(0.0), vec2(0.0), vec2(0.0));
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            int p = first + ((row + j) * columns + column + i) * WarpPointFloats;
            vec2 at = vec2(parameter(p), parameter(p + 1));
            vec2 handleU = vec2(parameter(p + 2), parameter(p + 3)) * (i == 0 ? 1.0 : -1.0);
            vec2 handleV = vec2(parameter(p + 4), parameter(p + 5)) * (j == 0 ? 1.0 : -1.0);
            float wholeU = bu[i * 3] + bu[1 + i];
            float wholeV = bv[j * 3] + bv[1 + j];
            float slopeU = du[i * 3] + du[1 + i];
            float slopeV = dv[j * 3] + dv[1 + j];
            result.at += at * wholeU * wholeV + handleU * bu[1 + i] * wholeV + handleV * bv[1 + j] * wholeU;
            result.ds += at * slopeU * wholeV + handleU * du[1 + i] * wholeV + handleV * bv[1 + j] * slopeU;
            result.dt += at * wholeU * slopeV + handleU * bu[1 + i] * slopeV + handleV * dv[1 + j] * wholeU;
        }
    }
    return result;
}

vec2 gridNode(int first, int x, int y) {
    int at = first + (y * GridLattice + x) * 2;
    return vec2(parameter(at), parameter(at + 1));
}

vec4 gridWarped(ivec2 position) {
    vec2 size = vec2(pass.width, pass.height);
    int columns = int(parameter(GridColumns));
    int rows = int(parameter(GridRows));
    int source = GridHeader;
    int target = source + columns * rows * WarpPointFloats;
    int lattice = target + columns * rows * WarpPointFloats;
    vec2 origin = vec2(parameter(GridFormat), parameter(GridFormat + 1));
    vec2 format = vec2(parameter(GridFormat + 2), parameter(GridFormat + 3));
    vec2 at = ((vec2(position) + 0.5) / size - origin) / format;
    vec4 plain = fetch(position);
    vec4 warped = parameter(GridOutside) > 0.5 ? plain : vec4(0.0);
    vec2 low = vec2(parameter(GridBounds), parameter(GridBounds + 1));
    vec2 high = vec2(parameter(GridBounds + 2), parameter(GridBounds + 3));
    vec2 g = (at - low) / (high - low) * float(GridLattice - 1);
    if (all(greaterThanEqual(g, vec2(-0.01))) && all(lessThanEqual(g, vec2(float(GridLattice) - 0.99)))) {
        ivec2 cell = clamp(ivec2(floor(g)), ivec2(0), ivec2(GridLattice - 2));
        vec2 f = g - vec2(cell);
        vec2 st = mix(mix(gridNode(lattice, cell.x, cell.y), gridNode(lattice, cell.x + 1, cell.y), f.x),
                      mix(gridNode(lattice, cell.x, cell.y + 1), gridNode(lattice, cell.x + 1, cell.y + 1), f.x), f.y);
        vec2 end = vec2(columns - 1, rows - 1);
        WarpSurface here = warpSurface(target, columns, rows, st);
        float determinant = 0.0;
        for (int step = 0; step < GridSteps; ++step) {
            determinant = here.ds.x * here.dt.y - here.ds.y * here.dt.x;
            if (abs(determinant) < 1e-12) {
                break;
            }
            vec2 e = here.at - at;
            vec2 move = vec2(here.dt.y * e.x - here.dt.x * e.y, here.ds.x * e.y - here.ds.y * e.x) / determinant;
            st = clamp(st - clamp(move, vec2(-0.5), vec2(0.5)), vec2(-0.5), end + 0.5);
            here = warpSurface(target, columns, rows, st);
        }
        determinant = here.ds.x * here.dt.y - here.ds.y * here.dt.x;
        const float Reach = 1e-3; // on the border counts as inside
        if (all(greaterThanEqual(st, vec2(-Reach))) && all(lessThanEqual(st, end + Reach)) &&
            all(lessThan(abs(here.at - at) * size * format, vec2(0.5))) && abs(determinant) > 1e-12) {
            WarpSurface from = warpSurface(source, columns, rows, st);
            vec2 dx = vec2(here.dt.y, -here.ds.y) / determinant; // of (s, t) per step across
            vec2 dy = vec2(-here.dt.x, here.ds.x) / determinant;
            vec2 across = from.ds * dx.x + from.dt * dx.y;
            vec2 down = from.ds * dy.x + from.dt * dy.y;
            float shape = size.x * format.x / (size.y * format.y);
            vec2 texel = (from.at * format + origin) * size - 0.5;
            warped = warpSample(texel.x, texel.y, vec4(across.x, across.y / shape, down.x * shape, down.y), parameter(GridFilter));
        }
    }
    if (parameter(GridMix) >= 1.0) {
        return warped;
    }
    vec4 a = premultipliedTexel(plain);
    vec4 b = premultipliedTexel(warped);
    return unpremultiplied(a + (b - a) * parameter(GridMix));
}

// --- Kernel 58: CornerPin ----------------------------------------------------------
// Held: the full picture. Current: its level, whose size follows the matrices.
vec4 cornerPinned(ivec2 position) {
    float w = float(pass.width);
    float h = float(pass.height);
    int moments = clamp(int(parameter(PinMoments) + 0.5), 1, 16);
    float smaller = exp2(parameter(PinLevel));
    float ox = (float(position.x) + 0.5 - 0.5 * w) / h;
    float oy = (float(position.y) + 0.5 - 0.5 * h) / h;
    float taps = float(FootprintTaps);
    vec4 sum = vec4(0.0);
    for (int moment = 0; moment < moments; ++moment) {
        int m = PinMatrices + moment * 9;
        float X = parameter(m) * ox + parameter(m + 1) * oy + parameter(m + 2);
        float Y = parameter(m + 3) * ox + parameter(m + 4) * oy + parameter(m + 5);
        float Z = parameter(m + 6) * ox + parameter(m + 7) * oy + parameter(m + 8);
        if (!(Z > 1e-6)) {
            continue; // behind the projection centre
        }
        float zz = Z * Z;
        float ix = X / Z * h + 0.5 * w;
        float iy = Y / Z * h + 0.5 * h;
        vec4 j = vec4(parameter(m) * Z - X * parameter(m + 6), parameter(m + 3) * Z - Y * parameter(m + 6),
                      parameter(m + 1) * Z - X * parameter(m + 7), parameter(m + 4) * Z - Y * parameter(m + 7)) / zz;
        float longest = sqrt(max(dot(j.xy, j.xy), dot(j.zw, j.zw)));
        float far = smaller > 1.5 ? clamp((longest - 0.75 * taps) / (0.25 * taps), 0.0, 1.0) : 0.0;
        if (far < 1.0) {
            readsHeld = true;
            sum += footprintSum(ix - 0.5, iy - 0.5, j.x, j.y, j.z, j.w, 0, parameter(PinFilter)) * (1.0 - far);
            readsHeld = false;
        }
        if (far > 0.0) {
            j /= smaller;
            sum += footprintSum(ix / smaller - 0.5, iy / smaller - 0.5, j.x, j.y, j.z, j.w, 0, 0.0) * far;
        }
    }
    sum /= float(moments);
    sum.a = clamp(sum.a, 0.0, 1.0);
    return unpremultiplied(sum);
}

// --- Kernel 85: Displace -----------------------------------------------------------
// Current: the map. Held: the picture.
const int DisplaceChannelX = 0;
const int DisplaceChannelY = 1;
const int DisplaceSlopes = 2;
const int DisplaceMiddle = 3;
const int DisplaceScaleX = 4;
const int DisplaceScaleY = 5;
const int DisplaceLimit = 6;
const int DisplaceEdge = 7;
const int DisplaceFilter = 8;

float mapValue(int channel, ivec2 position) {
    vec4 t = fetch(position);
    float value = channel < 4 ? t[max(channel, 0)] : dot(t.rgb, vec3(0.2126, 0.7152, 0.0722));
    return (value - parameter(DisplaceMiddle)) * (channel == 3 ? 1.0 : t.a);
}

vec2 shiftAt(ivec2 position) {
    int channelX = int(parameter(DisplaceChannelX) + 0.5);
    int channelY = int(parameter(DisplaceChannelY) + 0.5);
    vec2 scale = vec2(parameter(DisplaceScaleX), parameter(DisplaceScaleY));
    vec2 d;
    if (parameter(DisplaceSlopes) > 0.5) {
        d = vec2(mapValue(channelX, position + ivec2(1, 0)) - mapValue(channelX, position - ivec2(1, 0)),
                 mapValue(channelY, position + ivec2(0, 1)) - mapValue(channelY, position - ivec2(0, 1))) * 0.5 * scale;
    } else {
        d = vec2(mapValue(channelX, position), -mapValue(channelY, position)) * scale;
    }
    float limit = parameter(DisplaceLimit);
    return vec2(d.x > -limit ? min(d.x, limit) : -limit, d.y > -limit ? min(d.y, limit) : -limit);
}

vec4 displaced(ivec2 position) {
    vec2 here = vec2(position) - shiftAt(position);
    vec2 across = (shiftAt(position + ivec2(1, 0)) - shiftAt(position - ivec2(1, 0))) * 0.5;
    vec2 down = (shiftAt(position + ivec2(0, 1)) - shiftAt(position - ivec2(0, 1))) * 0.5;
    readsHeld = true;
    return footprint(here.x, here.y, 1.0 - across.x, -across.y, -down.x, 1.0 - down.y, int(parameter(DisplaceEdge) + 0.5),
                     parameter(DisplaceFilter));
}

// --- Kernel 59: Shuffle ------------------------------------------------------------
// Per output channel: 0..3 = r g b a of the current picture, 4..7 of the held
// one, 8 = 0, 9 = 1.
vec4 shuffled(ivec2 position) {
    vec4 current = fetch(position);
    vec4 held = secondTexel(position);
    vec4 result;
    for (int c = 0; c < 4; ++c) {
        int route = int(parameter(c) + 0.5);
        result[c] = route < 4 ? current[max(route, 0)] : route < 8 ? held[route - 4] : (route == 9 ? 1.0 : 0.0);
    }
    return result;
}
