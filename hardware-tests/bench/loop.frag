#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
void main() {
    vec2 c = vUv * 3.0 - vec2(2.2, 1.5), z = vec2(0.0);
    float n = 0.0;
    for (int k = 0; k < 16; ++k) {
        if (dot(z, z) > 4.0) break;
        z = vec2(z.x * z.x - z.y * z.y, 2.0 * z.x * z.y) + c;
        n += 1.0;
    }
    colour = vec4(n / 16.0, n / 32.0, 0.25, 1.0);
}
