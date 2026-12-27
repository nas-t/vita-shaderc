#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
void main() {
    float a = sin(vUv.x * 20.0) + cos(vUv.y * 17.0), b = sin((vUv.x + vUv.y) * 11.0 + a);
    float d = exp2(-abs(b)), r = sqrt(dot(vUv, vUv));
    colour = vec4(0.5 + 0.25 * a, 0.5 + 0.5 * b, d * fract(r * 8.0), 1.0);
}
