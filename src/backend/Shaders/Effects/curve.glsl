// Math curves (MathCurve.cpp is the reference). A program of floats at
// `first`: length, scale, offset, then stack ops (MathOp numbering).
const float CurveLimit = 1e30;
const int CurveStack = 16;

float curveFinite(float value) {
    return isnan(value) ? 0.0 : clamp(value, -CurveLimit, CurveLimit);
}

float curvePower(float a, float b) {
    if (a > 0.0) {
        return pow(a, b);
    }
    if (a == 0.0) {
        return b > 0.0 ? 0.0 : (b == 0.0 ? 1.0 : CurveLimit);
    }
    if (floor(b) != b) {
        return 0.0; // negative base, fractional power: undefined
    }
    float magnitude = pow(-a, b);
    return mod(abs(b), 2.0) == 1.0 ? -magnitude : magnitude;
}

float curveDivide(float a, float b) {
    if (b == 0.0) {
        return a == 0.0 ? 0.0 : (a > 0.0 ? CurveLimit : -CurveLimit);
    }
    return a / b;
}

// Run-time variables of a pixel program (pixel_math.glsl), by slot.
const int CurveVariables = 12;
float curveVariables[CurveVariables];

float evalCurve(int first, float x) {
    int length = int(parameter(first));
    float stack[CurveStack];
    int top = 0;
    for (int i = 0; i < length; ++i) {
        int op = int(parameter(first + 3 + i));
        if (op == 0) {
            ++i;
            stack[top++] = parameter(first + 3 + i);
            continue;
        }
        if (op == 1) {
            stack[top++] = x;
            continue;
        }
        if (op == 18) {
            ++i;
            int slot = int(parameter(first + 3 + i));
            stack[top++] = slot >= 0 && slot < CurveVariables ? curveVariables[slot] : 0.0;
            continue;
        }
        float value = 0.0;
        if ((op >= 2 && op <= 6) || op == 15 || op == 16) {
            float a = stack[top - 2];
            float b = stack[top - 1];
            --top;
            if (op == 2) value = a + b;
            else if (op == 3) value = a - b;
            else if (op == 4) value = a * b;
            else if (op == 5) value = curveDivide(a, b);
            else if (op == 6) value = curvePower(a, b);
            else if (op == 15) value = min(a, b);
            else value = max(a, b);
        } else {
            float a = stack[top - 1];
            if (op == 7) value = -a;
            else if (op == 8) value = exp(min(a, 69.0));
            else if (op == 9) value = a > 0.0 ? log(a) : 0.0;
            else if (op == 10) value = a >= 0.0 ? sqrt(a) : 0.0;
            else if (op == 11) value = abs(a);
            else if (op == 12) value = sin(a);
            else if (op == 13) value = cos(a);
            else if (op == 14) value = tan(a);
            else value = floor(a);
        }
        stack[top - 1] = curveFinite(value);
    }
    return top > 0 ? curveFinite(stack[top - 1] * parameter(first + 1) + parameter(first + 2))
                   : 0.0;
}
