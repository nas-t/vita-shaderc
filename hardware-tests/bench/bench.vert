#version 450
layout(location = 0) in vec4 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec2 aMaskUv;
layout(location = 3) in vec4 aValues;
layout(location = 0) out vec2 vUv;
layout(location = 1) out vec2 vMaskUv;
layout(location = 2) out vec4 vValues;
void main() { gl_Position = aPosition; vUv = aUv; vMaskUv = aMaskUv; vValues = aValues; }
