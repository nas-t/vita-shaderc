#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
layout(binding = 0) uniform sampler2D tex;
void main() {
    vec3 n = normalize(vec3(vUv * 2.0 - 1.0, 1.0));
    vec3 l = normalize(vec3(0.3, 0.6, 0.8) - vec3(vMaskUv, 0.0));
    vec3 h = normalize(l + vec3(0.0, 0.0, 1.0));
    vec3 base = texture(tex, vUv).rgb;
    float diffuse = max(dot(n, l), 0.0), shine = pow(max(dot(n, h), 0.0001), 24.0);
    colour = vec4(base * (0.1 + diffuse) + 0.5 * shine, 1.0);
}
