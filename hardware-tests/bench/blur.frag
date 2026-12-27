#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
layout(binding = 0) uniform sampler2D tex;
void main() {
    vec2 s = vec2(1.0 / 256.0);
    vec4 c = texture(tex, vUv) * 0.25;
    c += (texture(tex, vUv + s * vec2(1.0, 0.0)) + texture(tex, vUv - s * vec2(1.0, 0.0)) + texture(tex, vUv + s * vec2(0.0, 1.0)) + texture(tex, vUv - s * vec2(0.0, 1.0))) * 0.125;
    c += (texture(tex, vUv + s) + texture(tex, vUv - s) + texture(tex, vUv + s * vec2(1.0, -1.0)) + texture(tex, vUv + s * vec2(-1.0, 1.0))) * 0.0625;
    colour = c;
}
