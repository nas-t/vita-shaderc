#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
void main() {
    colour = vec4(0.25, 0.5, 0.75, 1.0);
}
