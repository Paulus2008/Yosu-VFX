// Kernel 55: Text (layout: backend/Text/TextProgram.h, CPU reference:
// TextProgram::shade()). secondImage is the atlas of distance fields.
const int TextFilled = 1;
const int TextMatrix = 2;
const int TextScale = 11;
const int TextFill = 12;
const int TextOutline = 16;
const int TextWidth = 20;
const int TextSoftness = 21;
const int TextUv = 22;
const int TextRuns = 28;
const int TextHeader = 29;
const int TextRunFloats = 6;
const int TextGlyphFloats = 8;
const float TexelsPerEm = 48.0;

float textMedian(vec3 v) {
    return max(min(v.r, v.g), min(max(v.r, v.g), v.b));
}

// The filling picture, premultiplied; nothing beyond its edge.
vec4 textFill(vec2 at) {
    vec2 p = at - 0.5;
    vec2 corner = floor(p);
    vec2 t = p - corner;
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 texel = ivec2(corner) + ivec2(i, j);
            if (any(lessThan(texel, ivec2(0))) || any(greaterThanEqual(texel, ivec2(pass.width, pass.height)))) {
                continue;
            }
            vec4 value = sourceTexel(texel);
            float weight = (i == 0 ? 1.0 - t.x : t.x) * (j == 0 ? 1.0 - t.y : t.y);
            sum += weight * vec4(value.rgb * value.a, value.a);
        }
    }
    return sum;
}

vec4 textAt(ivec2 position) {
    vec2 size = vec2(pass.width, pass.height);
    vec2 p = vec2(position) + 0.5 - 0.5 * size;
    float z = parameter(TextMatrix + 6) * p.x + parameter(TextMatrix + 7) * p.y + parameter(TextMatrix + 8);
    if (!(z > 1e-6)) {
        return vec4(0.0); // behind the camera of a turned surface
    }
    vec2 em = vec2(parameter(TextMatrix) * p.x + parameter(TextMatrix + 1) * p.y + parameter(TextMatrix + 2),
                   parameter(TextMatrix + 3) * p.x + parameter(TextMatrix + 4) * p.y + parameter(TextMatrix + 5)) / z;
    float scale = parameter(TextScale) * z * sqrt(z);
    float sharpest = 1e6;
    float rounded = 1e6;
    float opacity = 1.0;
    int runs = int(parameter(TextRuns));
    for (int run = 0; run < runs; ++run) {
        int r = TextHeader + run * TextRunFloats;
        if (em.x < parameter(r) || em.y < parameter(r + 1) || em.x >= parameter(r + 2) || em.y >= parameter(r + 3)) {
            continue;
        }
        int first = int(parameter(r + 4));
        int count = int(parameter(r + 5));
        for (int glyph = 0; glyph < count; ++glyph) {
            int g = first + glyph * TextGlyphFloats;
            vec2 low = vec2(parameter(g), parameter(g + 1));
            vec2 high = vec2(parameter(g + 2), parameter(g + 3));
            if (any(lessThan(em, low)) || any(greaterThanEqual(em, high))) {
                continue;
            }
            float glyphSize = parameter(g + 6);
            vec2 at = (em - low) * (TexelsPerEm / glyphSize) - 0.5;
            ivec2 last = ivec2((high - low) * (TexelsPerEm / glyphSize) + 0.5) - 1;
            ivec2 origin = ivec2(parameter(g + 4), parameter(g + 5));
            vec2 corner = floor(at);
            vec2 t = at - corner;
            ivec2 a = origin + clamp(ivec2(corner), ivec2(0), last);
            ivec2 b = origin + clamp(ivec2(corner) + 1, ivec2(0), last);
            vec4 field = mix(mix(secondTexel(a), secondTexel(ivec2(b.x, a.y)), t.x),
                             mix(secondTexel(ivec2(a.x, b.y)), secondTexel(b), t.x), t.y);
            float distance = textMedian(field.rgb);
            if (distance * field.a < 0.0 && abs(field.a) > 1.0) {
                distance = field.a;
            }
            sharpest = min(sharpest, distance * glyphSize);
            if (field.a * glyphSize < rounded) {
                rounded = field.a * glyphSize;
                opacity = parameter(g + 7);
            }
        }
    }
    float inside = clamp(0.5 - sharpest * scale, 0.0, 1.0);
    float fillAlpha = inside * parameter(TextFill + 3);
    vec4 fill = vec4(parameterVector(TextFill) * fillAlpha, fillAlpha);
    if (parameter(TextFilled) > 0.5 && fillAlpha > 0.0) {
        fill *= textFill(vec2(parameter(TextUv) * p.x + parameter(TextUv + 1) * p.y + (parameter(TextUv + 2) + 0.5) * size.x,
                              parameter(TextUv + 3) * p.x + parameter(TextUv + 4) * p.y + (parameter(TextUv + 5) + 0.5) * size.y));
    }
    float outline = 0.0;
    if (parameter(TextWidth) > 0.0 && parameter(TextOutline + 3) > 0.0) {
        float edge = max(1.0, parameter(TextSoftness) * scale);
        outline = clamp(0.5 - (rounded - parameter(TextWidth)) * scale / edge, 0.0, 1.0);
        outline = max(outline - inside, 0.0) * parameter(TextOutline + 3);
    }
    float alpha = fill.a + outline;
    return alpha <= 0.0 ? vec4(0.0) : vec4((fill.rgb + parameterVector(TextOutline) * outline) / alpha, alpha * opacity);
}
