// Kernel 25: a program per channel over A (held) and B (source), unclamped
// (CPU reference and variable slots: Effects/Kernels/PixelMathKernel).
vec4 pixelMath(ivec2 position) {
    vec4 a = secondTexel(position);
    vec4 b = fetch(position);
    int format = 4 + int(parameter(1)); // behind the program: the format, shares
    curveVariables[0] = ((float(position.x) + 0.5) / float(pass.width) - parameter(format)) / parameter(format + 2);
    curveVariables[1] = ((float(position.y) + 0.5) / float(pass.height) - parameter(format + 1)) / parameter(format + 3);
    for (int c = 0; c < 4; ++c) {
        curveVariables[4 + c] = a[c];
        curveVariables[8 + c] = b[c];
    }
    int channels = int(parameter(0) + 0.5);
    vec4 result = a;
    for (int c = 0; c < 4; ++c) {
        if (((channels >> c) & 1) != 0) {
            curveVariables[2] = a[c];
            curveVariables[3] = b[c];
            result[c] = evalCurve(1, curveVariables[0]);
        }
    }
    return result;
}
