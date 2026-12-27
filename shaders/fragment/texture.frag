#version 450
layout(location = 0) in vec2 vTexcoord;
layout(location = 0) out vec4 fColor;
layout(binding = 0) uniform sampler2D uTexture;
layout(push_constant) uniform Tint { vec4 tint; float cutoff; };

void main() {
    vec4 c = texture(uTexture, vTexcoord) * tint;
    if (c.a < cutoff) discard;
    fColor = c;
}
