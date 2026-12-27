#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec2 vMaskUv;
layout(location = 2) in vec4 vValues;
layout(location = 0) out vec4 colour;
layout(binding = 0) uniform sampler2D tex;
void main() {
    vec4 c = texture(tex, vUv);
    if (c.x > 0.5) c.rgb = c.gbr * c.rgb + 0.1;
    else if (c.y > 0.5) c.rgb = sqrt(c.rgb);
    else c.rgb = 1.0 - c.rgb * c.rgb;
    colour = vec4(c.rgb, 1.0);
}
