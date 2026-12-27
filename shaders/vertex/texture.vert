#version 450
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aTexcoord;
layout(location = 0) out vec2 vTexcoord;
layout(push_constant) uniform Transform { mat4 mvp; };

void main() {
    gl_Position = mvp * vec4(aPosition, 1.0);
    vTexcoord = aTexcoord;
}
