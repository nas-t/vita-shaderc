#version 450
layout(location = 0) in vec2 vTexcoord;
layout(location = 0) out vec4 fColor;
layout(push_constant) uniform Args { vec2 center; float scale; int steps; };

// Mandelbrot set: a loop whose length is only known at run time.
void main() {
    vec2 c = (vTexcoord - 0.5) * scale + center, z = vec2(0.0);
    int n = 0;
    for (; n < steps; ++n) {
        z = vec2(z.x * z.x - z.y * z.y, 2.0 * z.x * z.y) + c;
        if (dot(z, z) > 4.0) break;
    }
    float t = n == steps ? 0.0 : float(n) / float(steps);
    fColor = vec4(t, t * t, sqrt(t), 1.0);
}
