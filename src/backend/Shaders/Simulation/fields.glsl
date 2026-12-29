// Fields that are computed or painted (Simulation/Fields/FieldProgram.h, SimulationField.h):
// their numbers lie in `distances` like those of surfaces.

const int FieldDistance = 0; // FieldRecord::kind
const int FieldPainted = 1;
const int FieldPaintedVector = 2;
const int FieldComputed = 3;

struct FieldPlace {
    vec3 position;
    vec3 velocity;
    vec4 matter; // density, temperature, fuel
    float time;
};

vec3 dividedBy(vec3 a, vec3 b) { return mix(a / mix(b, vec3(1.0), equal(b, vec3(0.0))), vec3(0.0), equal(b, vec3(0.0))); }
float powerOf(float a, float b) {
    if (a > 0.0) {
        return exp2(b * log2(a));
    }
    if (a == 0.0) {
        return b == 0.0 ? 1.0 : 0.0;
    }
    if (b != floor(b)) {
        return 0.0;
    }
    float size = exp2(b * log2(-a));
    return mod(b, 2.0) == 0.0 ? size : -size;
}

vec3 computedAt(FieldRecord field, FieldPlace place) {
    vec3 stack[16];
    int top = -1;
    int end = field.size.w + field.kind.y;
    for (int at = field.size.w; at < end; ++at) {
        int op = int(distances[at]);
        if (op == 0) {
            stack[++top] = vec3(distances[++at]);
            continue;
        }
        if (op == 1) {
            int name = int(distances[++at]);
            ++top;
            if (name == 0) stack[top] = place.position;
            else if (name == 1) stack[top] = place.velocity;
            else if (name < 5) stack[top] = vec3(place.matter[name - 2]);
            else if (name == 5) stack[top] = vec3(place.time);
            else stack[top] = vec3(field.origin[name - 6]);
            continue;
        }
        if (op == 2) {
            vec3 picked = stack[int(distances[++at])];
            stack[++top] = picked;
            continue;
        }
        if (op < 21) { // of two
            vec3 b = stack[top--];
            vec3 a = stack[top];
            vec3 r;
            switch (op) {
            case 3: r = a + b; break;
            case 4: r = a - b; break;
            case 5: r = a * b; break;
            case 6: r = dividedBy(a, b); break;
            case 7: r = a - b * floor(dividedBy(a, b)); break;
            case 8: r = vec3(powerOf(a.x, b.x), powerOf(a.y, b.y), powerOf(a.z, b.z)); break;
            case 9: r = min(a, b); break;
            case 10: r = max(a, b); break;
            case 11: r = vec3(lessThan(a, b)); break;
            case 12: r = vec3(lessThanEqual(a, b)); break;
            case 13: r = vec3(equal(a, b)); break;
            case 14: r = vec3(notEqual(a, vec3(0.0))) * vec3(notEqual(b, vec3(0.0))); break;
            case 15: r = max(vec3(notEqual(a, vec3(0.0))), vec3(notEqual(b, vec3(0.0)))); break;
            case 16: r = vec3(a.x == 0.0 && b.x == 0.0 ? 0.0 : atan(a.x, b.x), a.y == 0.0 && b.y == 0.0 ? 0.0 : atan(a.y, b.y), a.z == 0.0 && b.z == 0.0 ? 0.0 : atan(a.z, b.z)); break;
            case 17: r = vec3(dot(a, b)); break;
            case 18: r = cross(a, b); break;
            case 19: r = vec3(turningNoise(a, b.x, 0u)); break;
            default: r = curlNoise(a, b.x); break;
            }
            stack[top] = r;
            continue;
        }
        if (op < 38) { // of one
            vec3 a = stack[top];
            switch (op) {
            case 21: a = -a; break;
            case 22: a = vec3(equal(a, vec3(0.0))); break;
            case 23: a = abs(a); break;
            case 24: a = sign(a); break;
            case 25: a = floor(a); break;
            case 26: a = a - floor(a); break;
            case 27: a = sqrt(max(a, 0.0)); break;
            case 28: a = exp(min(a, 60.0)); break;
            case 29: a = mix(vec3(0.0), log(max(a, 1e-30)), greaterThan(a, vec3(0.0))); break;
            case 30: a = sin(a); break;
            case 31: a = cos(a); break;
            case 32: a = tan(a); break;
            case 33: a = vec3(length(a)); break;
            case 34: a = length(a) > 1e-12 ? normalize(a) : vec3(0.0); break;
            default: a = vec3(a[op - 35]); break;
            }
            stack[top] = a;
            continue;
        }
        vec3 c = stack[top--];
        vec3 b = stack[top--];
        vec3 a = stack[top];
        if (op == 38) {
            a = mix(c, b, notEqual(a, vec3(0.0)));
        } else if (op == 39) {
            a = vec3(a.x, b.x, c.x);
        } else if (op == 40) {
            a = a + (b - a) * c;
        } else {
            vec3 t = clamp(dividedBy(c - a, b - a), 0.0, 1.0);
            a = t * t * (3.0 - 2.0 * t);
        }
        stack[top] = a;
    }
    vec3 value = top < 0 ? vec3(0.0) : stack[top];
    return clamp(mix(value, vec3(0.0), isnan(value)), -1e6, 1e6);
}

float paintedPart(FieldRecord field, ivec3 base, vec3 t, int part) {
    ivec3 size = field.size.xyz;
    int first = field.size.w + part * size.x * size.y * size.z;
    float value = 0.0;
    for (int i = 0; i < 8; ++i) {
        ivec3 o = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        ivec3 p = min(base + o, size - 1);
        vec3 w = mix(1.0 - t, t, equal(o, ivec3(1)));
        value += w.x * w.y * w.z * distances[first + p.x + size.x * (p.y + size.y * p.z)];
    }
    return value;
}
// A scalar three times, or a vector; nothing outside of what is painted.
vec3 fieldValueAt(int index, FieldPlace place) {
    FieldRecord field = fields[index];
    if (field.kind.x == FieldComputed) {
        return computedAt(field, place);
    }
    vec3 local = (place.position - field.origin.xyz) / field.origin.w;
    if (any(lessThan(local, vec3(0.0))) || any(greaterThan(local, vec3(field.size.xyz - 1)))) {
        return vec3(0.0);
    }
    ivec3 base = ivec3(local);
    vec3 t = local - vec3(base);
    if (field.kind.x == FieldPaintedVector) {
        return vec3(paintedPart(field, base, t, 0), paintedPart(field, base, t, 1), paintedPart(field, base, t, 2));
    }
    return vec3(paintedPart(field, base, t, 0));
}
bool isVectorField(int index) { return fields[index].kind.x == FieldPaintedVector || (fields[index].kind.x == FieldComputed && fields[index].kind.z != 0); }
// How much of something: of a vector its length.
float fieldAmountAt(int index, FieldPlace place) {
    vec3 value = fieldValueAt(index, place);
    return isVectorField(index) ? length(value) : value.x;
}
