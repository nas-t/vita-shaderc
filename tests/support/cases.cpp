#include <functional>
#include "cases.hpp"

#include <cstdlib>
#include <fstream>

#include "vita_shaderc/spirv/es100.hpp"

namespace test {

const std::vector<Shader>& shaders() {
    static const std::vector<Shader> all = [] {
        const std::string fragment_head = R"(#version 450
layout(location = 0) in vec4 a;
layout(location = 1) in vec4 b;
layout(location = 2) in vec2 uv;
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D tex;
layout(binding = 3) uniform sampler2D tex3;
layout(binding = 5) uniform sampler2D soft; // with a linear filter on the console
layout(binding = 1) uniform samplerCube cube;
layout(push_constant) uniform P { vec4 u; vec4 w; mat4 m; mat3 n; ivec4 i; uvec4 k; float s; };
layout(std140, binding = 2) uniform Block { vec4 list[8]; float weights[6]; mat3 turn; layout(row_major) mat4 rows; ivec2 ij; } block;
)";
        const std::string vertex_head = R"(#version 450
layout(location = 0) in vec4 a;
layout(location = 1) in vec3 b;
layout(location = 2) in vec2 uv;
layout(location = 3) in ivec4 e;
layout(location = 0) out vec4 o;
layout(location = 1) out vec3 q;
layout(location = 4) out vec2 t;
layout(push_constant) uniform P { mat4 m; vec4 u; mat3 n; ivec4 i; float s; };
layout(std140, binding = 0) uniform Bones { mat4 bones[4]; vec4 color[4]; };
)";

    std::vector<Shader> list;
    std::string group;
    auto add = [&](vsc::Stage stage, const std::string& head, const std::string& name, const std::string& body, float tolerance) {
        list.push_back({group, name, stage, head + (body.find("void main") == std::string::npos ? "void main() {\n" + body + "\n}\n" : body), tolerance});
    };
    auto fragment = [&](const std::string& name, const std::string& body, float tolerance = 2e-3f) { add(vsc::Stage::Fragment, fragment_head, name, body, tolerance); };
    auto vertex = [&](const std::string& name, const std::string& body, float tolerance = 5e-4f) { add(vsc::Stage::Vertex, vertex_head, name, body, tolerance); };
    group = "arithmetic";
    {
    for (const char* e : {"a", "a + b", "a - b", "a * b", "-a * b", "a * b + u", "u - a * b", "a * b - w", "a.wzyx * b.xxyy + 0.5", "a / (b * b + 1.0)", "a / 4.0", "1.0 / (a * a + 1.0)",
                          "vec4(a.x, b.y, u.z, 1.0)", "vec4(1.0, 2.0, 3.5, -7.25)", "u", "vec4(s)", "a * s + s", "mod(a, 0.75)", "mod(a * 5.0, abs(b) + 0.5)", "a.xxxx + b.yyyy", "vec4(a.xy, b.zw) * 2.0",
                          "vec4(dot(a, b), dot(a.xyz, b.xyz), dot(a.xy, b.xy), dot(a, u))", "vec4(dot(-a, b), dot(abs(a), -b), dot(a.wzy, b.xyz), dot(vec3(a.x, b.y, u.z), b.xyz))", "-abs(a) + abs(-b)"})
        fragment(e, std::string("o = ") + e + ";");
}
    group = "matrices";
    {
    for (const char* e : {"m * a", "a * m", "vec4(n * a.xyz, 1.0)", "vec4(a.xyz * n, 1.0)", "m[1]", "m[2].yyzx * a", "(m * m) * a", "m * (m * a)", "transpose(m) * a", "vec4(transpose(n) * a.xyz, 0.0)",
                          "outerProduct(a, b) * u", "(m * 0.5) * a", "(m + matrixCompMult(m, m)) * a", "vec4(determinant(n), determinant(mat2(a.xy, b.xy)), 0.0, 1.0)",
                          "vec4(determinant(m) * 0.1)", "vec4(block.turn * a.xyz, 1.0)", "block.rows * a", "block.rows[2]", "a * block.rows", "vec4(mat3(m) * a.xyz, 1.0)", "vec4(mat2(a.xy, b.xy) * uv, 0, 1)",
                          "vec4(mat3x2(a.xy, a.zw, b.xy) * b.xyz, 0, 1)", "vec4(block.rows[1][2], block.turn[2][0], 0, 1)"})
        fragment(e, std::string("o = ") + e + ";", 4e-3f);
    fragment("inverse 2", "mat2 x = mat2(a.x, 3.0, 4.0, b.y); o = vec4(inverse(x) * uv, inverse(x)[1]);", 1e-2f);
    fragment("inverse 3", "mat3 x = mat3(5.0, a.x, 0.5, a.y, 6.0, a.z, b.x, 0.25, 7.0); o = vec4(inverse(x) * b.xyz, inverse(x)[2][1]);", 1e-2f);
    fragment("inverse 4", "mat4 x = mat4(5.0, a.x, 0.5, a.y, a.w, 6.0, a.z, b.x, 0.25, b.y, 7.0, 1.0, b.z, 0.5, b.w, 8.0); o = inverse(x) * u;", 1e-2f);
    fragment("inverse of a uniform", "o = inverse(mat4(9.0) + m) * a;", 2e-2f);
}
    group = "functions";
    {
    for (const char* e : {"abs(a)", "sign(a)", "floor(a * 3.0)", "ceil(a * 3.0)", "fract(a * 3.0)", "trunc(a * 3.0)", "round(a * 3.3)", "roundEven(a * 3.3)", "min(a, b)", "max(a, b)", "clamp(a, -0.5, 0.75)",
                          "clamp(a, 0.0, 1.0)", "mix(a, b, 0.25)", "mix(a, b, u)", "step(a, b)", "step(0.5, a)", "smoothstep(-1.0, 1.5, a)", "sqrt(abs(a))", "inversesqrt(abs(a) + 0.1)", "sin(a)", "cos(a * 3.0)",
                          "tan(a * 0.5)", "asin(clamp(a * 0.49, -1.0, 1.0))", "acos(clamp(a * 0.49, -1.0, 1.0))", "atan(a * 3.0)", "atan(a, b)", "sinh(a)", "cosh(a)", "tanh(a)", "asinh(a)", "acosh(abs(a) + 1.1)", "atanh(a * 0.45)",
                          "pow(abs(a) + 0.01, b)", "exp(a)", "log(abs(a) + 0.01)", "exp2(a)", "log2(abs(a) + 0.01)", "radians(a * 40.0)", "degrees(a)", "fma(a, b, u)", "ldexp(a, ivec4(1, -2, 3, 0))",
                          "vec4(length(a), length(a.xy), length(a.x), distance(a.xyz, b.xyz))", "vec4(normalize(a.xyz), 1.0)", "vec4(normalize(a.xy), normalize(a).zw)", "vec4(cross(a.xyz, b.xyz), 1.0)",
                          "vec4(reflect(a.xyz, normalize(b.xyz)), 1.0)", "vec4(refract(normalize(a.xyz), normalize(b.xyz), 0.6), 1.0)", "vec4(faceforward(a.xyz, b.xyz, u.xyz), 1.0)",
                          "unpackUnorm4x8(packUnorm4x8(abs(a) * 0.5))", "unpackSnorm4x8(packSnorm4x8(a * 0.5))", "vec4(unpackUnorm2x16(packUnorm2x16(abs(a.xy) * 0.5)), unpackSnorm2x16(packSnorm2x16(a.zw * 0.5)))"})
        fragment(e, std::string("o = ") + e + ";", 5e-3f);
}
    group = "integers and bits";
    {
    for (const char* e : {"i + 3", "i - i.wzyx", "i * 5", "i * i.yzwx - 7", "-i", "~i", "i / 3", "i % 3", "i / 4", "i / max(abs(i.yzwx), ivec4(1))", "i << 2", "i >> 1", "i & 6", "i | 9", "i ^ i.yxwz", "abs(i)", "sign(i)",
                          "min(i, 2)", "max(i, i.wzyx)", "clamp(i, -2, 3)", "ivec4(a * 10.0)", "ivec4(k / 3u)", "ivec4(k % 5u)", "ivec4(k * 1234567u >> 20)", "ivec4(k / 4u + k % 8u)", "ivec4((k + 100000u) * 40000u / 77777u)",
                          "ivec4(bitfieldExtract(k * 7u, 1, 4))", "bitfieldExtract(i * 5, 1, 3)", "bitfieldInsert(i, ivec4(5), 2, 3)", "ivec4(uvec4(abs(a) * 1000.0))", "ivec4(bitfieldExtract(k * 7u, i.x & 3, 4))",
                          "ivec4(i.x < i.y, i.x >= 0, k.x > k.y, i.z == i.w)", "i * 65537 / 1000", "(i * 100003) % 997", "floatBitsToInt(intBitsToFloat(i + 1065353216)) - 1065353216", "ivec4(lessThan(i, i.yzwx)) + ivec4(notEqual(k, k.wwxx))"})
        fragment(e, std::string("o = vec4(") + e + ");");
    fragment("large differences", "int big = 2000000000 + i.x; o = vec4(big > -2000000000, -big < i.y, uint(big) < uint(-big), uint(i.x) > 5u);");
}
    group = "conditions";
    {
    for (const char* e : {"a.x < b.x ? a : b", "a.x < 0.0 ? a : -b", "mix(a, b, lessThan(a, b))", "mix(a, b, greaterThanEqual(a, vec4(0.25)))", "vec4(a.x > 0.0 && b.x > 0.0)", "vec4(a.x > 0.0 || b.x > 0.0)", "vec4(!(a.x > 0.0))",
                          "vec4(any(lessThan(a, b)), all(lessThan(a, b)), any(equal(a, a)), all(notEqual(a, b)))", "vec4((a.x > 0.0) == (b.x > 0.0), (a.y > 0.0) != (b.y > 0.0), (a.x > 0.0) ^^ (b.y > 0.0), 1.0)",
                          "vec4(equal(ivec4(a), i))", "vec4(isnan(a.x), isinf(a.y), isinf(1.0 / (a.x - a.x)), 1)", "i.x > 2 ? a : i.y > 2 ? b : u", "vec4(not(lessThan(a, b)))", "vec4(lessThanEqual(a, b)) - vec4(greaterThan(a.wzyx, b))"})
        fragment(e, std::string("o = ") + e + ";");
}
    // Differences that do not fit into 32 bits
    for (const char* e : {"vec4(lessThan(ivec4(fract(a) * 4.0e9 - 2.0e9), i << 28))", "vec4(greaterThanEqual(ivec4(fract(a) * 4.0e9 - 2.0e9), i.yzwx << 28))", "vec4(lessThan(uvec4(fract(a) * 4.2e9), uvec4(i) << 28))",
                          "vec4(greaterThan(uvec4(i << 28), uvec4(fract(b) * 4.2e9)))", "vec4(lessThanEqual(ivec4(fract(a) * 4.0e9 - 2.0e9), ivec4(fract(b) * 4.0e9 - 2.0e9)))", "vec4(lessThan(ivec4(fract(a) * 4.0e9 - 2.0e9), ivec4(-2147483647 - 1, 2147483647, 100, -5)))",
                          "vec4(lessThan(uvec4(ivec4(fract(a) * 4.0e9 - 2.0e9)), uvec4(4294967295u, 2147483648u, 7u, 3000000000u)))"})
        fragment(e, std::string("o = ") + e + ";");
    group = "branches";
    {
    // Multiply and add on both ways, short enough for instructions under a condition
    fragment("mad on both ways", "vec2 c; if (b.x > 0.3) c = a.xy * b.zw + a.xy; else c = a.yx * b.xy + a.zw; o = vec4(c, a.z, 1.0);");
    fragment("mad on the other way", "vec2 c = a.xy; if (b.x > 0.3) c = b.zw; else c = a.yx * b.xy + a.zw; o = vec4(c, a.zw);");
    fragment("mad with 16 bits on both ways", "mediump vec4 m = a, n = b, c; if (b.x > 0.3) c = m * n + m; else c = m.wzyx * n + n; o = c;", 1e-2f);
    fragment("if", "o = a; if (a.x > 0.0) { o = sin(b); o.x += texture(tex, o.xy).x; } o.y += 1.0;", 5e-3f);
    fragment("if and else", "if (a.x > b.x) o = texture(tex, a.yx * 2.0) * a; else { o = b; for (int n = 0; n < i.x + 9; ++n) o = o * 0.5 + a; }");
    fragment("nested", "o = vec4(0); if (a.x > 0.0) { if (b.x > 0.0) o = texture(tex, b.yx); else o = texture(tex3, a.zw); o += a; } else if (a.y > 0.0) o = textureLod(tex, a.zw, 1.25); o.w = 1.0;");
    fragment("switch", "switch (i.x & 3) { case 0: o = a; break; case 1: o = b * texture(tex, a.wz); case 2: o = u + a; break; default: o = w; }");
    fragment("switch on a float", "int n = int(abs(a.x) * 4.0); vec4 r = b; switch (n) { case 0: case 1: r += texture(tex, r.xy); break; case 3: r *= texture(tex3, r.zw); break; case 5: r = w; } o = r;");
    // Sides that are so short that no jump is worth it
    for (const char* e : {"a * 2.0 + 0.1", "a.yzwx * a + 0.1", "1.0 - a * a", "sqrt(abs(a))", "inversesqrt(abs(a) + 0.5)", "1.0 / (abs(a) + 0.5)", "exp2(a)", "log2(abs(a) + 0.5)", "a.wzyx", "-a", "abs(a)", "a + b", "a * b", "min(a, u)", "floor(a)", "vec4(dot(a, b))", "mix(a, u, 0.25)", "vec4(0.5, 1, 0, 2)", "vec4(i * 3)", "vec4(i * i.yzwx + i)", "vec4(i << 2)", "vec4(i >> 1)", "vec4(i & 5)", "vec4(i ^ 5)", "unpackUnorm4x8(uint(i.x) * 777777u)"}) {
        const std::string text = e;
        fragment("short: " + text, "o = a; if (b.x > 0.0) o = " + text + ";", 5e-3f);
        fragment("short, not: " + text, "o = a; if (b.x > 0.0) o.y = 3.0; else o = " + text + ";", 5e-3f);
        fragment("short, chain: " + text, "vec4 c = a; if (b.x > 0.5) c.rgb = c.gbr * c.rgb + 0.1; else if (c.y > 0.0) c.rgb = vec4(" + text + ").rgb; else c.rgb = 1.0 - c.rgb * c.rgb; o = vec4(c.rgb, 1.0);", 5e-3f);
    }
    fragment("early return", "vec4 f(vec4 x) { if (x.x > 0.5) return x * texture(tex, x.xy); if (x.y > 0.0) return b; return x + b; }\nvoid main() { o = f(a) + f(b.yzwx); }");
    fragment("swapped values", "vec4 x = a, y = b; if (a.x > b.y) { vec4 z = x; x = y; y = z; o = texture(tex, x.xy); } else o = texture(tex3, y.xy); o += x - y * 2.0;");
}
    group = "loops";
    {
    fragment("known length", "o = vec4(0); for (int n = 0; n < 4; ++n) o += a * float(n);");
    fragment("unknown length", "o = vec4(0); for (int n = 0; n < i.x + 8; ++n) o = o * 0.75 + a;");
    fragment("break and continue", "o = vec4(0); for (int n = 0; n < 20; ++n) { if (n == i.y + 8) break; if ((n & 1) == 1) continue; o += a * float(n); if (o.x > 9.0) break; }");
    fragment("nested", "o = vec4(0); for (int n = 0; n < i.x + 9; ++n) for (int q = n; q < i.y + 9; ++q) { o += vec4(n, q, 1, a.x); if (q > 5) break; }");
    fragment("while", "float x = abs(a.x) + 1.0; int n = 0; while (x < 100.0) { x *= 1.5; ++n; } o = vec4(x, n, 0, 1);");
    fragment("do while", "float x = abs(a.x) + 1.0; int n = 0; do { x *= 1.5; ++n; } while (x < 50.0 && n < 7); o = vec4(x, n, 0, 1);");
    fragment("swap in a loop", "vec2 x = a.xy, y = b.xy; for (int n = 0; n < i.x + 9; ++n) { vec2 z = x; x = y; y = z * 0.9; } o = vec4(x, y);");
    fragment("rotation in a loop", "vec4 x = a; for (int n = 0; n < i.x + 9; ++n) x = x.yzwx; o = x;");
    fragment("texture in a loop", "o = vec4(0); for (int n = 0; n < i.x + 9; ++n) o += texture(tex, uv + float(n) * 0.1) * 0.25 + texture(tex3, uv);", 5e-3f);
    fragment("value of the last round", "vec4 v = a; int n = 0; for (; n < i.z + 10; ++n) { v = v.yzwx + 0.25; if (v.x > 2.0) break; } o = v + float(n);");
}
    group = "arrays";
    {
    fragment("local array, variable index", "float x[4] = float[4](a.x, b.y, 3.0, u.x); x[i.x & 3] = 9.0; o = vec4(x[0], x[1], x[(i.x + 1) & 3], x[3]);");
    fragment("array of vectors", "vec4 x[3]; for (int n = 0; n < 3; ++n) x[n] = a * float(n + 1); o = x[k.x % 3u] + x[1];");
    fragment("constant table", "const vec3 t[4] = vec3[4](vec3(1, 2, 3), vec3(4, 5, 6), vec3(7, 8, 9), vec3(0.5)); o = vec4(t[i.x & 3], t[k.y & 3u].y);");
    fragment("vector, variable index", "o = vec4(a[i.x & 3], u[i.y & 3], 0, 1); o[i.z & 3] += 5.0;");
    fragment("matrix, variable column", "o = m[i.x & 3] + m[1];");
    fragment("uniform block, variable index", "o = block.list[i.x & 7] + vec4(block.weights[k.x % 6u], block.weights[2], block.ij);");
    fragment("uniform block, index in a loop", "o = vec4(0); for (int n = 0; n < i.x + 8 && n < 8; ++n) o += block.list[n] * block.weights[n % 6];");
    fragment("row-major matrix, variable column", "o = block.rows[i.x & 3] + vec4(block.rows[i.y & 3][k.x & 3u]);");
    fragment("structures", "struct S { vec3 p; float w[2]; }; void main() { S x[2]; x[0] = S(a.xyz, float[2](1.0, b.x)); x[1] = S(b.xyz, float[2](u.x, 2.0)); S y = x[i.x & 1]; o = vec4(y.p, y.w[i.y & 1]); }");
    fragment("written in a branch", "float x[4]; x[0] = 0.0; x[1] = 1.0; x[2] = 2.0; x[3] = 3.0; if (a.x > 0.0) { x[i.x & 3] = a.y; o = texture(tex, a.xy); } else o = b; o.x += x[i.y & 3];");
}
    group = "textures";
    {
    for (const char* e : {"texture(tex, uv)", "texture(tex, a.xy) * texture(tex3, uv)", "texture(tex, uv) + texture(tex, uv * 2.0)", "texture(tex, uv.yx)", "texture(tex, a.xy, 1.5)", "texture(cube, a.xyz)", "texture(cube, normalize(b.xyz))",
                          "textureLod(tex, uv, 2.0)", "textureLod(tex, uv, a.x)", "textureProj(tex, vec3(a.xy, 3.0 + a.w * 0.1))", "textureProj(tex, vec3(uv, 2.0))", "vec4(texture(tex, uv).w, texture(tex3, uv).x, 0, 1)", "textureLod(tex, texture(tex3, uv).xy, 0.0)",
                          "texture(tex, u.xy)", "textureLod(cube, u.xyz, 1.0)", "textureGrad(tex, uv, vec2(0.01), vec2(0.02, 0.0))", "textureGrad(tex, uv, vec2(0.35, 0.0), vec2(0.0, 0.1))",
                          "textureGrad(tex, uv, vec2(0.0, 0.1), vec2(0.0, 0.7))", "textureGrad(tex, a.xy, vec2(b.x * 0.001, 0.17), vec2(0.0))", "textureGather(soft, uv)", "textureGather(soft, a.xy, 1)", "textureGather(soft, uv.yx * 3.0, 2)",
                          "textureGather(soft, a.zw, 3).wzyx", "textureGather(soft, uv, 0) - textureGather(soft, uv, 1)"})
        fragment(e, std::string("o = ") + e + ";", 5e-3f);
    // One entry of the varyings has an input for the program and a texture with another one
    for (const char* e : {"texture(tex, uv) * a", "texture(tex, uv) * b.x", "vec4(texture(tex, uv).xyz * a.xyz, 1.0)", "texture(tex, uv) * a + texture(tex3, uv) * b", "texture(tex, uv) * a + texture(tex3, uv)",
                          "texture(cube, a.xyz) * b", "texture(cube, a.xyz) * b.x + texture(tex, uv) * uv.x", "texture(tex, uv) * gl_FragCoord.x * 0.1", "texture(tex, a.xy) * uv.y + texture(tex3, uv)", "texture(tex, uv) * vec4(a.xyz, b.y)"})
        fragment(std::string("one entry: ") + e, std::string("o = ") + e + ";", 5e-3f);
}
    group = "derivatives and built-in inputs";
    {
    for (const char* e : {"vec4(dFdx(a.x), dFdy(a.y), fwidth(a.z), 1.0)", "fwidth(a * b)", "dFdx(sin(a)) * 10.0", "gl_FragCoord * 0.01", "vec4(gl_PointCoord, 0, 1)", "gl_FrontFacing ? a : b", "vec4(gl_FragCoord.xy * 0.01, gl_FrontFacing, 1)"})
        fragment(e, std::string("o = ") + e + ";", 5e-3f);
}
    group = "discard and depth";
    {
    fragment("discard", "o = a; if (a.x < 0.0) discard;");
    fragment("discard with a texture", "vec4 c = texture(tex, uv) * u; if (c.w < s) discard; o = c;");
    fragment("texture to the output", "o = vec4(texture(tex, uv * 2.0).rgb, 1.0);");
    fragment("texture to the output, two sources", "o = vec4(texture(tex, uv * 2.0).rg, a.xy);");
    fragment("texture to the output, alpha of the input", "o = vec4(texture(tex, uv + 0.1).rgb, a.x * 0.5);");
    fragment("texture to the output, used twice", "vec4 c = texture(tex, uv * 2.0); o = vec4(c.rgb, c.a + c.r);");
    fragment("texture to the output, other order", "vec4 c = texture(tex, uv * 2.0); o = vec4(c.r, c.b, c.g, 1.0);");
    // The model knows no level that follows from the coordinates, and these jump.
    fragment("texture to the output, dependent", "float c = textureLod(tex, fract(uv), 0.0).r; if (c < 0.3) discard; o = vec4(textureLod(tex3, vec2((floor(c * 7.0 + 0.5) + 0.5) / 8.0, 0.5), 0.0).rgb, 1.0);");
    fragment("texture to the output, discard behind", "vec4 c = texture(tex, a.xy * 0.5 + 0.1); if (a.z < b.x) discard; o = vec4(c.rgb, 0.25);");
    fragment("texture to the output, behind a branch", "vec2 q = uv; if (a.x > 0.0) q = q.yx * 3.0; for (int n = 0; n < i.x + 9; ++n) q += 0.1; o = vec4(texture(tex, q).rgb, b.y);", 5e-3f);
    fragment("two discards", "if (a.x < -1.0) discard; vec4 c = texture(tex, b.yx); if (c.x < 0.4) discard; o = c + a;");
    fragment("discard in a loop", "o = a; for (int n = 0; n < i.x + 9; ++n) { o.x += 0.25; if (o.x > 1.5) discard; }");
    fragment("discard with more work", "o = a; if (b.x < 0.0) { o = texture(tex, a.xy); if (o.x < 0.5) discard; o *= 2.0; } o.w = 1.0;");
    fragment("discard in a function", "float f(vec2 x) { if (x.x < 0.0) discard; return x.y; } void main() { o = vec4(f(a.xy), f(b.xy), 0, 1); }");
    fragment("depth", "o = a; gl_FragDepth = abs(b.x) * 0.25;");
    fragment("depth and discard", "o = a; gl_FragDepth = 0.5; if (a.y > 0.5) { gl_FragDepth = abs(b.y) * 0.1; if (b.z > 0.0) discard; }");
}
    group = "joined steps";
    {
    // Conditions that become one chain of tests
    for (const char* e : {"a.x < b.y && a.y > b.x", "a.x < b.x || a.y < b.y", "!(a.x < b.x || a.y < b.y)", "a.x < b.y && a.y >= 0.2 && b.z != a.z", "a.x < 0.0 || b.x > 0.5 || a.z <= b.w",
                          "a.x < b.y && (a.y > b.x || a.z < 0.0)", "(a.x < b.y || a.y > b.x) && a.z < b.z", "!(a.x < b.y && !(a.y > b.x))", "a.w == b.w || a.x > b.x", "i.x > 2 && a.x < b.x", "a.y < s && s < b.x"}) {
        fragment(std::string("selection by ") + e, std::string("o = ") + e + " ? a : b;");
        fragment(std::string("branch by ") + e, std::string("o = a; if (") + e + ") { for (int n = 0; n < i.x + 9; ++n) o = o * 0.5 + b; } else o.x = b.y;", 5e-3f);
    }
    add(vsc::Stage::Fragment, "#version 450\nlayout(location = 0) in vec4 a; layout(location = 1) in vec2 uv; layout(location = 0) out mediump vec4 o;\nlayout(binding = 0) uniform mediump sampler2D tex;\n",
        "transparent texels", "mediump vec4 c = texture(tex, uv); if (c.a < 0.5) discard; o = vec4(a.rgb * 0.5, 1.0);", 2e-3f);
    fragment("discard by two conditions", "o = a; if (a.x < b.x && a.y > b.y) discard;");
    fragment("discard by one of two conditions", "o = a; if (a.x < b.x || a.y > b.y) discard;");
    fragment("a joined condition used twice", "bool c = a.x < b.x && a.y > b.y; o = c ? a : b; if (!c) o.w = 0.5;");
    // Tests that compare all lanes with all lanes
    const char* const lane = "xyzw";
    for (int x = 0; x < 4; ++x) for (int y = 0; y < 4; ++y) {
        const std::string l(1, lane[x]), r(1, lane[y]);
        fragment("a." + l + " with b." + r, "o = vec4(a." + l + " < b." + r + " ? 1.0 : 0.0, a." + l + " >= b." + r + " ? a.y : b.z, u." + l + " > b." + r + " ? 0.25 : 0.5, a." + l + " != b." + r + " ? 0.0 : 1.0);");
    }
    // Constant colours, also with very small and large numbers
    for (const char* e : {"vec4(0.1, 0.2, 0.3, 1.0)", "vec4(0.0, 0.0, 1.0, 0.0)", "vec4(1e-7, 2e-6, 3e-5, -1e-7)", "vec4(1000.0, -0.33, 60000.0, 1e-9)", "vec4(0.5)", "vec4(0.7, 0.7, 0.2, 0.2)"}) fragment(std::string("constant ") + e, std::string("o = ") + e + ";");
    // Divisions by uniforms
    for (const char* e : {"a / u", "a.xy / u.xy", "a.x / s", "vec4(a.xy / u.xy, b.xy / u.xy)", "1.0 / u", "a / -u", "a / abs(u)", "(a + b) / u.wzyx", "a / (u * 2.0 + 1.0)"})
        fragment(std::string("reciprocal ") + e, std::string("o = vec4(0); o") + (std::string(e).find(".xy / u.xy, ") != std::string::npos ? "" : std::string(e) == "a.xy / u.xy" ? ".xy" : std::string(e) == "a.x / s" ? ".x" : "") + " = " + e + ";", 5e-3f);
    // Sums that are scaled by a power of two
    for (const char* e : {"(a + 0.5) * 2.0", "(a - 0.3) / 4.0", "(0.7 - a) * 0.5", "(a + 0.5) * -8.0", "-(a + vec4(1, 2, 3, 4)) * 0.25", "0.5 * (a.wzyx - 1.0)", "(floor(a * 4.0 + 0.5) + 0.5) / 8.0", "(a + 0.5) * vec4(1, 2, 4, 8)", "(a + 0.5) * 3.0"})
        fragment(std::string("scaled ") + e, std::string("o = ") + e + ";");
    fragment("scaled, used twice", "vec4 x = a + 0.5; o = x * 2.0 + x;");
    // A power of two in front of a power
    fragment("half of a power", "float p = pow(abs(a.x) + 0.1, 3.0); o = vec4(0.5 * p, 2.0 * pow(abs(a.y), 2.0), 0.25 * pow(abs(b.x), u.x), 4.0 * exp2(a.y * b.y));", 1e-2f);
    fragment("half of a power, used twice", "float p = pow(abs(a.x) + 0.1, 3.0); o = vec4(0.5 * p, p, 0, 1);", 1e-2f);
    // Signs that move to the readers
    fragment("sign, sum", "vec4 x = -(a + b); o = x + u;");
    fragment("sign, product and difference", "vec4 x = -a; x = x * 0.5 - b; o = -x - u;");
    fragment("sign, floor", "vec2 x = a.xy - floor(a.xy); o = vec4(x - 0.5, 0.5 - x);");
    fragment("sign, smallest", "vec4 x = -(a * b); o = max(x, u) + min(-x, b);");
    fragment("sign, difference of vectors", "vec3 l = normalize(u.xyz - vec3(a.xy, 0.0)); vec3 h = normalize(l + vec3(0.0, 0.0, 1.0)); o = vec4(l * 0.5 + h, dot(l, h));", 5e-3f);
    fragment("sign, difference in both orders", "vec4 x = a - b, y = b - a; o = vec4(dot(x, y), dot(x.xyz, u.xyz), dot(y, u), 1.0) + x * y;", 5e-3f);
    // Numbers in single lanes
    fragment("numbers in lanes, sum", "o = a * b + vec4(0, 1, 0.5, 2); o = normalize(o + vec4(0, 0, 1, 0)); o = vec4(dot(o, a), dot(o, b), 0, 1);", 5e-3f);
    fragment("numbers in lanes, clamp", "o = clamp(a.wzyx * b + a, vec4(0, 0.5, 0, 1), vec4(1, 1, 2, 2)) * u + b;", 5e-3f);
    fragment("numbers in lanes, position", "vec4 p = vec4(a.xy, 0.0, 1.0), q = vec4(b.xyz, 1.0); o = vec4(dot(p, u), dot(q, w), dot(p, q), dot(p.xyz, q.zyx));", 5e-3f);
    fragment("lighting", "vec3 n1 = normalize(vec3(a.xy * 2.0 - 1.0, 1.0)), l = normalize(vec3(0.3, 0.6, 0.8) - vec3(b.xy, 0.0)), h = normalize(l + vec3(0.0, 0.0, 1.0)); float d = max(dot(n1, l), 0.0), e = pow(max(dot(n1, h), 0.01), 5.0); o = vec4(texture(tex, uv).rgb * (0.1 + d) + 0.5 * e, 1.0);", 1e-2f);
    // Nested ways to one result
    fragment("three ways", "vec4 c = texture(tex, uv); if (c.x > 0.5) c.rgb = c.gbr * c.rgb + 0.1; else if (c.y > 0.5) c.rgb = sqrt(c.rgb); else c.rgb = 1.0 - c.rgb * c.rgb; o = vec4(c.rgb, 1.0);", 5e-3f);
    fragment("four ways", "vec3 c = a.xyz; if (a.x > 0.3) { if (b.x > 0.0) c = c.yzx * 2.0; else c = b.xyz; } else if (b.y > 0.0) c = exp2(c.zxy); else c = u.xyz - c; o = vec4(c, c.x);", 5e-3f);
    // A constant next to a coordinate
    fragment("palette", "float x = floor(textureLod(tex, uv, 0.0).r * 255.0 + 0.5); o = vec4(textureLod(tex3, vec2((x + 0.5) / 256.0, 0.5), 0.0).rgb, 1.0);");
    fragment("palette, constant first", "float x = floor(abs(a.x) * 7.0); o = textureLod(tex3, vec2(0.25, (x + 0.5) / 8.0), 0.0);");
    fragment("palette, sum and product", "o = textureLod(tex3, vec2(a.x + 0.3, 0.75), 0.0) * 2.0 + textureLod(tex, vec2(0.1, b.y * 0.7), 0.0);", 4e-3f);
    // Sums of texels with 16 bits
    fragment("texels, mean", "o = (texture(tex, uv) + texture(tex, uv + 0.1) + texture(tex, uv - 0.1) + texture(tex3, uv)) * 0.25;");
    fragment("texels, weights", "o = texture(tex, uv + 0.2) * 0.5 + texture(tex, uv * 1.5) * 0.3 + texture(tex3, uv) * 0.2;");
    fragment("texels, first input unused", "o = texture(tex, uv) * 0.75 + texture(tex, uv + 0.1) * 0.25; o = o + texture(tex, uv + 0.3) * 0.125;");
    fragment("texels, other inputs", "o = texture(tex, uv + a.xy * 0.1) * 0.5 + texture(tex3, uv + b.zw * 0.1) * 0.5;");
    fragment("texels, large factor", "o = texture(tex, uv) * 3.0 + texture(tex, uv + 0.1);", 5e-3f);
    fragment("texels, difference", "o = (texture(tex, uv) - texture(tex, uv + 0.1)) * 0.5;");
    fragment("texels, one used again", "vec4 x = textureLod(tex, uv + 0.1, 0.0); o = x * 0.5 + textureLod(tex, uv + x.xy, 0.0) * 0.5;");
    fragment("texels, other order", "o = texture(tex, uv + 0.1).zyxw * 0.5 + texture(tex, uv - 0.1) * 0.5;");
    fragment("texels, own alpha", "o = texture(tex, uv + 0.1) * 0.5 + texture(tex, uv - 0.1) * 0.5; o.w = a.x;");
    fragment("texels, uniform factor", "o = texture(tex, uv + 0.1) * u + texture(tex, uv - 0.1) * 0.5;", 5e-3f);
    fragment("texels and discard", "o = texture(tex, uv + 0.1) * 0.5 + texture(tex, uv - 0.1) * 0.5; if (a.x < 0.0) discard;");
}
    group = "3D";
    {
    // Array indices from numbers, also with fractions, and neighbours in a buffer
    fragment("index from a number", "o = block.list[int(min(abs(a.x) * 2.9, 6.9))] + block.weights[int(min(abs(b.y) * 1.7, 5.4))];");
    fragment("index from a number, unsigned", "o = block.list[uint(min(abs(a.y) * 3.3, 7.9))] * b;");
    fragment("index with factor and sum", "int k = int(min(abs(a.x) * 0.9, 1.0)) * 3; o = block.list[k] * a.x + block.list[k + 1] * a.y + block.list[k + 2] * a.z;", 4e-3f);
    fragment("index with factor and sum, integers", "int k = (i.x & 1) * 2; o = block.list[k + 1] * a.x + block.list[k * 2 + 3] * a.y + block.list[k + 2].wzyx;", 4e-3f);
    fragment("index used twice", "int k = int(min(abs(a.x) * 2.9, 6.9)); o = block.list[k] + float(k);");
    fragment("neighbours in a buffer", "o = block.list[0] * a.x + block.list[1] * a.y + block.list[2] * a.z + block.list[5]; o.x += block.weights[0] * block.weights[1] + block.weights[5];", 5e-3f);
    fragment("neighbours in a buffer, one word twice", "float k = block.list[1].x; if (a.x > 0.0) k += b.x; vec4 c = block.list[1] * a.y + block.list[2]; o = c * block.list[1].x + k;", 5e-3f);
    fragment("neighbours in a buffer, parts", "o = vec4(block.list[3].y, block.list[4].xw, block.list[3].z) * a + block.list[4].yzyz;", 5e-3f);
    // Lanes with constants, matrices with the last number 1
    fragment("constant lanes", "vec4 x = vec4(a.x, 0.5, b.y, 1.0), y = vec4(b.x, 2.0, 1.0, a.w); o = x * y + vec4(0.0, 1.0, a.z, 0.0); o = o * 2.0 - 1.0;");
    fragment("constant lanes, matrix", "vec4 p = m * vec4(a.xy * 2.0 - 1.0, a.z, 1.0); vec4 q = m * vec4(1.0, b.xyz); o = p * 0.5 + q;", 5e-3f);
    // Signs of products with three and four lanes
    fragment("signs, interpolation", "float l = dot(a.xyz, vec3(0.3, 0.6, 0.1)); vec3 c = mix(vec3(l), a.xyz, 1.2); o = vec4(c * c, l);", 5e-3f);
    fragment("signs, interpolation of four", "float l = dot(a, b); vec4 c = mix(vec4(l), a * u, 1.7); o = c - c.wzyx * b.x;", 1e-2f);
    fragment("signs, reflection", "vec3 n1 = normalize(a.xyz + vec3(0.0, 0.0, 3.0)), v = normalize(b.xyz + vec3(0.1)); vec3 r = v - 2.0 * dot(v, n1) * n1; o = vec4(r, dot(-r, u.xyz)); o.xyz -= n1 * o.w;", 1e-2f);
    fragment("signs, products", "vec3 x = a.xyz * b.x, y = b.xyz * a.y; vec3 z = -x * y.x + a.zxy, q = z * -y - x, t = -(q * z) - y; o = vec4(t * 0.1 + q, dot(z, -t));", 2e-2f);
    // Two operations at once: roots, powers and products of vectors next to each other
    fragment("pairs, two lights", "vec3 n1 = normalize(a.xyz + vec3(0.0, 0.0, 2.0)), l1 = u.xyz - b.xyz, l2 = w.xyz - b.xyz; float d1 = dot(l1, l1) + 0.1, d2 = dot(l2, l2) + 0.1; vec3 c = max(dot(n1, l1 * inversesqrt(d1)), 0.0) / d1 * vec3(1.0, 0.5, 0.25) + max(dot(n1, l2 * inversesqrt(d2)), 0.0) / d2 * vec3(0.2, 0.5, 1.0); o = vec4(c, d1);", 1e-2f);
    fragment("pairs, powers", "vec3 c = pow(abs(a.xyz) + 0.1, vec3(2.2)); vec3 d1 = pow(abs(b.xyz) + 0.2, vec3(0.45)); o = vec4(c * d1 + exp2(a.xyz * 0.5), log2(abs(b.w) + 1.0));", 2e-2f);
    fragment("pairs, tone", "vec3 c = abs(a.xyz) * 1.5; c = c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14); float l = dot(c, vec3(0.299, 0.587, 0.114)); c = mix(vec3(l), c, 1.2); vec2 q = b.xy - 0.5; o = vec4(c * (1.0 - dot(q, q) * 0.3), 1.0);", 1e-2f);
    fragment("pairs, surface", "vec3 n1 = normalize(a.xyz + vec3(0.0, 0.0, 2.0)), v = normalize(vec3(0.5, 0.5, 2.0) - b.xyz), l = normalize(vec3(0.3, 0.6, 0.8)), h = normalize(l + v); float r = 0.4, nh = max(dot(n1, h), 0.0), nl = max(dot(n1, l), 0.0), nv = max(dot(n1, v), 0.001), t = nh * nh * (r - 1.0) + 1.0, g = 1.0 / ((nl * 0.7 + 0.3) * (nv * 0.7 + 0.3)); vec3 f = vec3(0.04, 0.3, 0.6) + vec3(0.96, 0.7, 0.4) * pow(1.0 - max(dot(h, v), 0.0), 5.0); o = vec4(f * (r * g * 0.25 / (t * t)) + (1.0 - f) * nl, nv);", 2e-2f);
    fragment("pairs, fractions", "vec3 x = fract(a.xyz * 3.0) - 0.5; float l = 1.0 / (dot(x, x) + 0.5); vec3 y = x * l + fract(b.xyz); o = vec4(y * inversesqrt(l), l);", 1e-2f);
    fragment("pairs, texels", "vec3 x = texture(tex, uv).rgb * 2.0 - 1.0, y = texture(tex3, uv).rgb; float l = inversesqrt(dot(x, x) + 0.1); x *= l; float e = exp2(-dot(y, y)); o = vec4(mix(y, x, e), max(dot(x, y), 0.0));", 1e-2f);
    // Filters with 16 bits whose result goes on with 32 bits
    fragment("filter, mean and power", "vec3 c = (texture(tex, uv + 0.1).rgb + texture(tex, uv - 0.1).rgb) * 0.5; o = vec4(pow(c + 0.1, vec3(1.5)), dot(c, vec3(0.3, 0.6, 0.1)));", 5e-3f);
    fragment("filter, weights and first texel", "vec3 c = texture(tex, uv).rgb * 0.4 + texture(tex, uv + u.xy * 0.1).rgb * 0.3 + texture(tex, uv - u.xy * 0.1).rgb * 0.3; o = vec4(c * a.xyz + b.xyz, c.x);", 5e-3f);
    fragment("filter, first texel used twice", "vec4 t = texture(tex, uv); vec3 c = t.rgb * 0.4 + texture(tex, uv + 0.2).rgb * 0.6; o = vec4(c * a.xyz, t.a * a.w);", 5e-3f);
    fragment("filter, two first texels", "vec3 c = texture(tex3, uv).rgb, d1 = texture(tex, uv).rgb * 0.5 + texture(tex, uv + 0.1).rgb * 0.5; o = vec4((c + d1 * 0.6) * u.w, 1.0); o = o * o;", 5e-3f);
    fragment("filter, two steps", "vec3 x = 0.5 * (texture(tex, uv - 0.1).rgb + texture(tex, uv + 0.1).rgb), y = x * 0.5 + 0.25 * (texture(tex, uv - 0.3).rgb + texture(tex, uv + 0.3).rgb); float l = dot(y, vec3(0.3, 0.6, 0.1)); o = vec4(l < a.x || l > b.x ? x : y, 1.0);", 5e-3f);
    fragment("filter, four components", "vec4 c = (texture(tex, uv + 0.1) + texture(tex3, uv)) * 0.5; o = normalize(c + 0.1) + c.wzyx * a;", 5e-3f);
    fragment("filter, offsets with signs", "vec2 p = u.xy * 0.1; vec3 c = texture(tex, uv + vec2(p.x, -p.y)).rgb * 0.25 + texture(tex, uv + vec2(-p.x, p.y)).rgb * 0.25 + texture(tex, uv + vec2(p.x, 0.0)).rgb * 0.25; o = vec4(sqrt(c), 1.0);", 5e-3f);
    fragment("filter in a loop", "vec3 c = vec3(0); for (int n = 0; n < 5; ++n) c += texture(tex, uv + vec2(float(n) * 0.05, 0.0)).rgb * 0.2; o = vec4(c * c, 1.0);", 5e-3f);
    fragment("filter and discard", "vec3 c = texture(tex, uv).rgb * 0.5 + texture(tex, uv + 0.1).rgb * 0.5; if (a.x < 0.0) discard; o = vec4(c * b.xyz, dot(c, c));", 5e-3f);
    fragment("the same numbers, loaded once", "const vec3 k1 = vec3(0.3, 0.59, 0.11); float p1 = dot(texture(tex, uv).rgb, k1), p2 = dot(texture(tex, uv + 0.1).rgb, k1), p3 = dot(texture(tex, uv - 0.1).rgb, k1), p4 = dot(a.xyz, k1); o = vec4(min(p1, p2), max(p2, p3), p4 - p1, p1 + p2 + p3);", 5e-3f);
    // The larger one of a number and 0 is also tested
    fragment("maximum and test", "float x = max(dot(a, b), 0.0); vec4 c = vec4(x); if (x != 0.0) c += pow(x, 0.5) * u; float y = max(a.y, 0.0); if (y > 0.0) c.xy += b.zw; o = c;", 5e-3f);
    fragment("maximum and test, read before", "float x = max(0.0, a.x + b.y); vec3 c = u.xyz * x; vec3 q1 = w.xyz * x + b.xyz; if (x == 0.0) c += q1; else c -= q1.yzx * x; o = vec4(c, x);", 5e-3f);
    fragment("maximum and test, both words", "vec2 x = max(a.xy + b.zw, 0.0); vec4 c = b; if (x.x > 0.0) c = c * a.y + x.y; if (x.y > 0.0) c = c.wzyx - x.x; o = c + x.xyxy;", 5e-3f);
    // Common factors, with all signs
    fragment("factors, falling light", "float d1 = length(a.xyz) + 0.2; float t = 1.0 / (abs(u.x) + abs(u.y) * d1 + abs(u.z) * d1 * d1 + 0.5); o = vec4(b.xyz * t, t * t);", 5e-3f);
    fragment("factors, signs", "float x = a.x, y = b.x; float p1 = u.x - u.y * x - u.z * x * x, p2 = -(u.x * y) - u.w * y * x, p3 = y * a.y - y * a.z * u.y + y * a.w, p4 = -(x * u.x) - x * u.y; o = vec4(p1, p2, p3, p4);", 5e-3f);
    fragment("factors, vectors", "vec4 c = a * u.x * b.x - a * b.y + w * a; vec4 e1 = b * b.x * u + b * w - u; o = c * e1.x - c * e1;", 2e-2f);
    // Values that go different ways and come together again
    fragment("ways, old value needed later", "vec4 c = a * u; vec4 old = c; if (a.x > 0.0) { c = c + b; if (b.y > 0.0) c = c * old.wzyx + old; else c -= old; } else c = old.yxwz * b; o = c + old;", 5e-3f);
    fragment("ways, two sums", "vec3 p1 = vec3(0), p2 = vec3(0); if (a.x > 0.0) { p1 += u.xyz; if (b.x > 0.0) p2 += w.xyz * b.x; } else { p1 += u.zyx * a.y; if (b.y > 0.0) p2 += w.zyx * b.y; } if (a.y > 0.0) { p1 += u.xyz * b.z; if (b.z > 0.0) p2 += p1 * b.z; } else if (b.w > 0.0) p2 -= p1; o = vec4(p1 + p2, p1.x);", 5e-3f);
    fragment("ways, exchange", "vec2 x = a.xy, y = b.xy; if (a.z > 0.0) { vec2 t = x; x = y; y = t; } if (b.z > 0.0) { vec2 t = x + y; x = y; y = t; } o = vec4(x, y);");
    fragment("ways in a loop", "vec4 c = a, d1 = b; for (int n = 0; n < i.x; ++n) { vec4 t = c; if (c.x > d1.x) { c = d1 * 0.5; d1 = t; } else c += u * 0.25; if (d1.y > 0.5) d1 = c.wzyx - t; } o = c - d1;", 1e-2f);
    // Typical steps of games: a texture from three sides, fog along the view
    fragment("game, three sides", "vec3 n1 = normalize(a.xyz + vec3(0.1, 0.2, 2.0)); vec3 k = pow(abs(n1), vec3(4.0)); k = k / (k.x + k.y + k.z); vec3 p = b.xyz * u.x; vec3 c = texture(tex, p.yz).rgb * k.x + texture(tex3, p.zx).rgb * k.y + texture(tex, p.xy).rgb * k.z; vec4 q = vec4(n1, 1.0); vec3 l = vec3(dot(block.list[0], q), dot(block.list[1], q), dot(block.list[2], q)) + w.xyz * (n1.x * n1.y); o = vec4(c * (l + u.xyz * clamp(dot(n1, normalize(vec3(0.3, 0.6, 0.8))), 0.0, 1.0)), 1.0);", 1e-2f);
    fragment("game, fog", "vec3 d1 = normalize(a.xyz + vec3(0.0, 0.1, 2.0)); vec3 p = vec3(0.0, 1.0, -4.0) + b.xyz; float t = 1.0; vec3 c = vec3(0.0); for (int n = 0; n < 5; ++n) { p += d1 * 0.8; float e = exp(-abs(p.y) * 0.7) * 0.15 + 0.02 * sin(p.x * 2.0 + p.z); float k = exp(-e * 0.8); c += t * (1.0 - k) * u.xyz * (0.5 + 0.5 * dot(d1, vec3(0.3, 0.6, 0.8))); t *= k; } o = vec4(texture(tex, uv).rgb * t + c, 1.0);", 1e-2f);
    // Many more of them, made up
    for (unsigned seed = 1; seed <= 24; ++seed) {
        unsigned state = seed * 2654435761u;
        auto pick = [&](unsigned n) { state = state * 1664525u + 1013904223u; return (state >> 16) % n; };
        auto value = [&]() { static const char* const v[] = {"x", "y", "z", "x", "y", "z", "a", "b", "u", "w"}; return std::string(v[pick(10)]); };
        std::function<std::string(int)> body = [&](int depth) {
            std::string r;
            for (unsigned k = 0, n = 1 + pick(3); k < n; ++k) {
                const std::string to(1, "xyz"[pick(3)]);
                const std::string lane = std::string(".") + "xyzw"[pick(4)];
                if (depth < 3 && pick(5) < 3) {
                    r += "if (" + value() + lane + (pick(2) ? " > " : " < ") + "0.1) { " + body(depth + 1) + "} ";
                    if (pick(2)) r += "else { " + body(depth + 1) + "} ";
                } else switch (pick(5)) {
                    case 0: r += to + " = " + value() + "; "; break;
                    case 1: r += to + " += " + value() + " * 0.5; "; break;
                    case 2: r += to + " = " + value() + " * 0.5 - " + value() + ".wzyx * 0.25; "; break;
                    case 3: r += to + " = vec4(max(" + value() + lane + ", 0.0)) + " + value() + " * 0.5; "; break;
                    default: r += to + ".xz = " + value() + ".yw * 0.5 + " + value() + ".xy * 0.25; "; break;
                }
            }
            return r;
        };
        std::string code = "vec4 x = a, y = b, z = a * b; ";
        for (int k = 0; k < 3; ++k) code += body(0);
        fragment("ways, made up " + std::to_string(seed), code + "o = x * 0.5 + y.yzwx * 0.25 - z;", 1e-2f);
    }
    fragment("pairs, the same factor in both programs", "float x = dot(vec4(u.xyz, 1.0), u), y = dot(vec4(a.xyz, 1.0), u); o = vec4(b.xyz * y + b.zxy * a.x, y + x) * 0.1;", 5e-3f);
    fragment("sums times uniforms", "vec3 p = (a.xyz - u.xyz) * u.w; float q = (a.w * 0.5 - u.x) * u.y * 0.3, r = (u.z - b.x) * b.y * u.w; o = vec4(p * 0.2 + q, r) * 0.2;", 5e-3f);
    fragment("sums times uniforms, both signs", "vec3 p = (u.xyz - a.xyz * u.w) * 0.5; vec2 q = (a.xy + u.zw) * u.x; float r = (b.x + u.y) * u.z; vec3 s = (r + 0.5) * u.xyz; o = vec4(p + s, q.x * q.y + r) * 0.1;", 5e-3f);
    fragment("products with signs", "vec3 n = normalize(a.xyz + vec3(0.0, 0.0, 2.0)); float x = dot(n, b.xyz), y = dot(-n, b.xyz), z = dot(n, -u.xyz), w = dot(-n, -u.xyz); o = vec4(x + 2.0 * y, z, w, x * w) * 0.1;", 5e-3f);
    fragment("reflections with signs", "vec3 n = normalize(a.xyz + vec3(0.0, 0.0, 2.0)); vec3 p = reflect(-b.xyz, n), q = reflect(b.xyz, n), r = reflect(u.xyz, -n); vec2 s = reflect(a.xy, u.zw); o = vec4(p + q.yzx * 0.5 + r, s.x + s.y + dot(n, b.xyz)) * 0.1;", 5e-3f);
    // Sums, products, roots and powers side by side, so that many kinds of pairs come up
    for (unsigned seed = 1; seed <= 60; ++seed) {
        unsigned state = seed * 2246822519u;
        auto pick = [&](unsigned n) { state = state * 1664525u + 1013904223u; return (state >> 16) % n; };
        std::vector<std::string> v{"a.xyz", "b.xyz", "u.xyz", "w.xyz", "a.zxy", "b.yzx"}, f{"a.w", "b.w", "u.x", "w.y"};
        auto vec = [&]() { return v[v.size() > 8 && pick(3) ? v.size() - 1 - pick(4) : pick(unsigned(v.size()))]; };
        auto num = [&]() { return f[f.size() > 6 && pick(3) ? f.size() - 1 - pick(3) : pick(unsigned(f.size()))]; };
        std::string code;
        for (unsigned k = 0; k < 14; ++k) {
            const std::string n = std::to_string(k);
            std::string e;
            if (pick(2)) {
                switch (pick(8)) {
                    case 0: e = vec() + " * " + num() + " + " + vec(); break;
                    case 1: e = vec() + " * " + vec() + " - " + vec(); break;
                    case 2: e = vec() + " * " + num(); break;
                    case 3: e = vec() + " + " + vec(); break;
                    case 4: e = vec() + " - 2.0 * dot(" + vec() + ", " + vec() + ") * " + vec(); break;
                    case 5: e = "mix(" + vec() + ", " + vec() + ", " + num() + ")"; break;
                    case 6: e = "abs(" + vec() + ") * 0.5"; break;
                    default: e = "cross(" + vec() + ", " + vec() + ")"; break;
                }
                code += "vec3 p" + n + " = clamp(" + e + ", -2.0, 2.0); ";
                v.push_back("p" + n);
            } else {
                switch (pick(9)) {
                    case 0: e = "dot(" + vec() + ", " + vec() + ")"; break;
                    case 1: e = "inversesqrt(dot(" + (e = vec()) + ", " + e + ") + 0.2)"; break;
                    case 2: e = "exp2(" + num() + " * 0.5 - 0.3)"; break;
                    case 3: e = "log2(abs(" + num() + ") + 0.5)"; break;
                    case 4: e = "1.0 / (abs(" + num() + ") + 0.4)"; break;
                    case 5: e = num() + " * " + num() + " + " + num(); break;
                    case 6: e = "dot(vec4(" + vec() + ", 1.0), " + (pick(2) ? "u" : "a") + ")"; break;
                    case 7: e = num() + " * " + num(); break;
                    default: e = num() + " - " + num(); break;
                }
                code += "float q" + n + " = " + (pick(3) ? "" : "0.5 * ") + "(" + e + "); ";
                if (pick(2)) code += "q" + n + " = clamp(q" + n + ", -2.0, 2.0); ";
                f.push_back("q" + n);
            }
        }
        fragment("pairs, made up " + std::to_string(seed), code + "o = vec4(" + v.back() + " * " + f.back() + " + " + v[v.size() - 2] + " * " + f[f.size() - 2] + ", " + f.back() + " + " + f[f.size() - 3] + ") * 0.1;", 1e-2f);
    }
}
    group = "vertex programs";
    {
    const std::string rest = " o = a; q = b; t = uv;";
    vertex("transform", "gl_Position = m * a;" + rest);
    vertex("transform with 1", "gl_Position = m * vec4(b, 1.0);" + rest);
    vertex("skinning", "gl_Position = bones[e.x & 3] * a * uv.x + bones[e.y & 3] * a * uv.y; o = color[e.z & 3]; q = mat3(bones[1]) * b; t = uv;");
    vertex("skinning, rows", "int k = (e.x & 1) * 3, l = (e.y & 1) * 3; vec4 r0 = color[k] * uv.x + color[l] * uv.y, r1 = bones[k][1] * uv.x + bones[l][2] * uv.y; gl_Position = vec4(dot(r0, a), dot(r1, a), 0.0, 1.0); o = r0; q = r1.xyz; t = uv;");
    vertex("skinning, numbers", "int k = int(min(abs(a.x) * 1.9, 1.0)), l = int(min(abs(a.y) * 2.7, 2.0)); vec4 r0 = color[k] * uv.x + color[k + 1] * uv.y, r1 = color[l + 1]; gl_Position = r0 * a; o = r0; q = r1.xyz; t = vec2(dot(r0, r1), 1.0);");
    vertex("lighting", "gl_Position = m * a; vec3 l = normalize(n * b); o = u * max(dot(l, vec3(0.0, 0.6, 0.8)), 0.1); q = l; t = uv * 2.0 - 1.0;");
    vertex("built-in inputs", "gl_Position = vec4(gl_VertexIndex, gl_InstanceIndex, float(gl_VertexIndex) * 0.5, 1.0); o = a; q = b; t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);");
    vertex("point size and clip distance", "gl_Position = a; gl_PointSize = 4.0 * s; gl_ClipDistance[0] = dot(a, u); gl_ClipDistance[1] = b.x;" + rest);
    vertex("clip distances of planes", "out float gl_ClipDistance[4];\nvoid main() { vec4 p = m * a; gl_Position = p; for (int k = 0; k < 4; ++k) gl_ClipDistance[k] = dot(p, color[k]);" + rest + " }");
    vertex("eight clip distances", "gl_Position = a; gl_ClipDistance[0] = dot(b, u.xyz); gl_ClipDistance[1] = -dot(a, u); gl_ClipDistance[2] = dot(uv, a.xy); gl_ClipDistance[3] = 1.0; gl_ClipDistance[4] = u.x; gl_ClipDistance[5] = (m * a).z; gl_ClipDistance[6] = abs(b.y) - 0.5; gl_ClipDistance[7] = dot(vec4(b, 1.0), u);" + rest);
    vertex("clip distance in a branch", "gl_Position = a; gl_ClipDistance[0] = 1.0; gl_ClipDistance[1] = dot(a, u); if (a.x > 0.0) { gl_ClipDistance[0] = dot(b, u.xyz); gl_ClipDistance[1] = uv.x; }" + rest);
    vertex("clip distance that is an output, too", "gl_Position = a; float d = dot(a, u); gl_ClipDistance[0] = d; gl_ClipDistance[1] = d; o = vec4(d); q = b; t = uv;");
    vertex("branch", "gl_Position = a; if (a.x > 0.0) gl_Position = m * a; else { o = u; for (int k = 0; k < i.x + 9; ++k) gl_Position.xy += 0.5; } o = b.x > 0.0 ? a : u; q = b; t = uv;");
    vertex("outputs that are read", "gl_Position = a; gl_Position.xy *= 2.0; o = gl_Position; o.x += 1.0; q = o.xyz; t = q.xy;");
    vertex("integer attributes", "gl_Position = vec4(e); o = vec4(e * 3 + i); q = vec3(e.xyz) * 0.5; t = vec2(e.x / 2, e.y % 3);");
    vertex("only the position", "gl_Position = vec4(b, 1.0); o = vec4(1); q = vec3(0); t = vec2(0);");
}
    // Other shaders for experiments on the console: one body in each line
    if (const char* path = std::getenv("VSC_PROBES")) {
        list.clear();
        std::ifstream file(path);
        group = "probe";
        for (std::string line; std::getline(file, line);) if (!line.empty()) fragment(line, line.find(';') == std::string::npos ? "o = vec4(" + line + ");" : line);
    }
    group = "chains";
    {
    // Points through several matrices, whose results are outputs and operands
    vertex("point through two matrices", "vec4 p = vec4(vec4(a.xyz, 1.0) * bones[0]); gl_Position = vec4(p.xyz, 1.0) * m; o = p; q = b; t = uv;", 1e-3f);
    vertex("point through 3x4 and 4x4", "vec3 p = vec3(dot(bones[1][0], vec4(a.xyz, 1.0)), dot(bones[1][1], vec4(a.xyz, 1.0)), dot(bones[1][2], vec4(a.xyz, 1.0)));\n"
           "gl_Position = vec4(dot(m[0], vec4(p, 1.0)), dot(m[1], vec4(p, 1.0)), dot(m[2], vec4(p, 1.0)), dot(m[3], vec4(p, 1.0)));\nt = vec2(dot(bones[2][0], vec4(a.xyz, 1.0)), dot(bones[2][1], vec4(a.xyz, 1.0))); o = u; q = b;", 1e-3f);
    vertex("position is an operand too", "vec4 p = m * a; gl_Position = vec4(p.xy, p.z * 2.0 - p.w, p.w); o = vec4(p.w * s, p.z / (abs(p.w) + 1.0), p.xy * u.xy); q = p.www * b; t = p.xy * p.w;", 1e-3f);
    vertex("fog from the position", "vec4 p = m * vec4(a.xyz, 1.0); gl_Position = p; o = vec4(clamp((p.z - u.x) * u.y, 0.0, 1.0), p.w - s, 0.0, 1.0); q = n * b; t = uv;", 1e-3f);
    vertex("widened by w", "vec4 p = m * vec4(a.xyz, 1.0); o = vec4(u.x * p.w / (u.y * p.w + 9.0 - p.z * 0.01), p.w, u.zw * p.w); q = b; t = uv.yx; gl_Position = vec4(p.xy, 2.0 * p.z + p.w, p.w);", 1e-3f);
    vertex("copies of any word", "gl_Position = a.wzyx; o = vec4(b.z, u.x, a.x, uv.y); q = vec3(b.y, uv.x, u.w); t = vec2(u.y, a.w);");
    vertex("choice of corners", "gl_Position = vec4(a.x > 0.0 ? 1.0 : 0.0, 0.0 < a.y ? u.x : u.y, a.z <= b.z ? 0.5 : a.z, 1.0); o = vec4(a.w < b.x ? a.x : b.y, b.y >= s ? 1.0 : 0.0, 0.5 < a.x ? 2.0 : 0.25, a.x <= 0.0 ? 0.0 : 1.0); q = b; t = uv;");
    for (const char* e : {"a.x < b.x ? 1.0 : 0.0", "a.x <= b.x ? u.x : u.y", "0.25 < a.y ? a.z : b.z", "a.x > b.y ? 0.0 : a.w", "s >= a.x ? 1.0 : 2.0", "a.x < a.x ? 1.0 : 0.0", "a.x <= a.x ? 1.0 : 0.0"})
        fragment(std::string("choice, ") + e, std::string("o = vec4(") + e + ", (" + e + ") + 1.0, a.xy);");
    // Whole numbers are tiny or no numbers at all as real ones, and copies must not change them.
    fragment("exchanged whole numbers", "int x = i.x, y = i.w; uint p = k.x + 0x7fc00000u, q = k.w + 0xff800001u; for (int j = 0; j < i.z * i.z + 3; j++) { int t = x + j; x = y; y = t; uint r = p; p = q; q = r + 1u; } "
             "o = vec4(x, y, p & 0xffffu, q >> 16) / 256.0;");
    fragment("whole numbers in two pairs", "ivec2 x = ivec2(i.y, i.w), y = ivec2(k.z, i.x); if (a.x > 0.0) { x = ivec2(i.w, k.x); y = x.yx; } o = vec4(x, y) / 16.0;");
    fragment("whole powers", "float x = abs(a.x) + 0.2; vec3 v = abs(b.xyz) + 0.3; o = vec4(pow(v, vec3(5.0)) + pow(v.zxy, vec3(4.0)), pow(x, 2.0) + pow(x, 3.0) + pow(x, 7.0) + pow(x, 1.0) + pow(x, 0.0)) / 8.0;", 5e-3f);
    fragment("refraction and reflection share a product", "vec3 n = normalize(a.xyz + vec3(0.0, 0.0, 2.0)), v = normalize(b.xyz - vec3(0.0, 0.0, 1.5)); vec3 r = refract(v, n, u.x), q = reflect(v, n), t = refract(-v, -n, 1.4); o = vec4(r.xy * u.y + q.xy, t.xz) * 0.25 + 0.5;", 5e-3f);
    fragment("refraction with one sign", "vec3 n = normalize(a.xyz + vec3(0.0, 0.0, 2.0)), v = normalize(b.xyz + vec3(0.0, 0.0, 1.5)); o = vec4(refract(-v, n, u.x).xy, refract(v, -n, 0.7).xy) + dot(n, v) * 0.1;", 5e-3f);
    fragment("refraction of one more or less than all", "vec2 d = normalize(vec2(b.x, -0.3)); o = vec4(refract(d, vec2(0.0, 1.0), 1.5), refract(vec2(0.6, -0.8), vec2(0.0, 1.0), a.x + 1.0));", 1e-2f);
    fragment("smallest number as an edge", "o = vec4(step(1e-45, a.x), step(1e-45, a.x * 0.0), step(vec2(1e-45), a.yz));");
    fragment("arithmetic between textures", "vec3 n = normalize(a.xyz + 0.1); vec4 c = texture(tex, uv + n.xy * 0.1); vec3 q = reflect(b.xyz, n); vec4 d = texture(tex, q.xy * 0.5 + 0.5); float s = pow(clamp(dot(q, u.xyz), 0.0, 1.0), 2.5); o = mix(c * u, d, 1.0 - n.z) + s;", 1e-2f);
    fragment("sine and cosine of an angle", "float g = a.x * u.y; o = vec4(b.x * cos(g) - b.y * sin(g), b.x * sin(g) + b.y * cos(g), sin(a.z * 6.0), cos(sin(b.z)));", 5e-3f);
    fragment("sines of vectors", "o = vec4(sin(a.xyz), 0.0) + cos(b) * 0.5; o.x += sin(o.y); if (b.x > 0.0) o.w = sin(a.w) * cos(a.y + 1.0);", 5e-3f);
    fragment("sines in a loop", "float s = 0.0, c = a.x; for (int n = 0; n < 4; ++n) { s += cos(c * 2.0) * 0.3; c = sin(c + b.x) + s * 0.1; } o = vec4(s, c, sin(s), cos(c));", 1e-2f);
    fragment("least and largest of many", "float p = dot(a, u), q = dot(b, u), r = dot(a, w), s = a.x * b.y; float l = min(min(p, q), min(r, s)), h = max(max(p, q), max(r, max(s, 0.25))); o = vec4(l, h, min(l, min(a.x, min(a.y, min(b.x, b.z)))), h - l);");
    fragment("choice of filtered texels", "vec4 c = texture(tex, uv), d = texture(tex, uv + 0.2), e = texture(tex, uv + 0.4); vec3 p = (c.rgb + d.rgb) * 0.5, q = p * 0.5 + (d.rgb + e.rgb) * 0.25; float l = dot(q, vec3(0.299, 0.587, 0.114)); o = vec4((l < u.x || l > u.y) ? p : q, 1.0);", 1e-2f);
    fragment("choice of filtered texels and others", "vec4 c = texture(tex, uv), d = texture(tex, uv + 0.2); vec4 p = c * 0.25 + d * 0.75, q = (d + c) * 0.5; vec4 r = a.x > b.x ? p : q; o = a.y > 0.0 ? r * 0.5 : q; o.w = r.x + a.z;", 1e-2f);
    fragment("sum of vectors from registers", "vec4 c = texture(tex, uv), d = texture(tex, uv + a.xy), e = texture(tex, uv + b.xy); vec3 r = c.rgb * u.x + a.xyz; r += d.rgb * u.y; r += e.rgb * w.z; o = vec4(r * w.xyz, 1.0);", 1e-2f);
    fragment("smoothstep between uniforms", "float d = dot(a.xyz, b.xyz) * 0.5 + 0.25; o = vec4(smoothstep(u.x - 0.4, u.x + 0.6, d), smoothstep(u.y, u.y + 2.0, d), smoothstep(0.1, 0.9, a.w), smoothstep(-1.0, 1.5, b.z - d * u.z));", 5e-3f);
    fragment("smoothstep of vectors", "vec3 l = u.xyz + vec3(0.5, 1.0, 2.0); o = vec4(smoothstep(u.xyz, l, a.xyz), smoothstep(-1.0, 1.0, b.x)) + smoothstep(vec4(-0.5), vec4(1.5), b); o.x += smoothstep(u.x, l.x, o.y);", 5e-3f);
    fragment("smoothstep one behind the other", "float x = smoothstep(-0.5, 1.5, a.x), y = smoothstep(0.1, 0.9, x), z = smoothstep(0.2, 1.1, 1.0 - y); if (a.y > 0.0) z = smoothstep(-1.0, 0.7, 0.3 - b.y * u.y); o = vec4(x, y, z, smoothstep(a.z - 1.0, a.z + 1.0, b.w));", 5e-3f);
    fragment("one colour times several numbers", "vec3 c = w.rgb; float f = 1.0 / (1.0 + a.w * a.w); o = vec4(vec3(0.3 * a.z) + c * 0.95 * max(a.x, 0.0) * f + c * (b.x * b.x) * f - c * (b.y * u.y) * f, 1.0);", 2e-3f);
    fragment("limits of several numbers", "o = vec4(max(dot(a, b), 0.0), max(a.x * b.y, 0.001), clamp(a.y + b.x, 0.0, 1.0), clamp(a.z * 2.0 - b.z, -0.5, 0.5)); o.xy *= min(a.zw - b.xy, 0.7); o.w += max(o.x + a.w, 0.0);", 1e-3f);
    fragment("sums through branches", "vec4 p = vec4(0.0), q = p, r = p; for (int i = 0; i < 3; ++i) { float n = max(dot(a.xyz, w.xyz) + b[i] * 0.5, 0.0); if (b[i] > 0.0) { p += u * 0.1; q += w * n; if (n > 0.3) r += u.wzyx * (n * n); } else { p += a * 0.5; q += w * 0.3; } }\n"
             "o = vec4(p.rgb * b.xyz + q.rgb * b.xyz + r.rgb * b.xyz + u.xyz, 1.0);", 5e-3f);
    fragment("sums through branches that others need", "vec3 p = u.xyz, q = vec3(0.0), r = a.xyz; if (a.x > 0.2) { p += w.xyz * a.y; q += u.zyx * b.x; } if (b.y > 0.0) { q += b.xyz; r += p * 0.5; } o = vec4(p + q + r, q.x);", 2e-3f);
    fragment("colour of two ways", "vec3 c = u.rgb * 0.5, n = normalize(a.xyz + vec3(0.0, 0.0, 3.0)); float d = dot(n, b.xyz); if (d > 0.0) c += w.rgb * d + u.zyx * pow(max(dot(n, normalize(b.xyz + n)), 0.0), 5.0); o = vec4(c, 1.0);", 5e-3f);
    fragment("colour of three ways", "vec3 c = u.rgb; if (a.x > 0.3) c = w.rgb * b.x + u.rgb; else if (a.y > 0.0) c = a.xyz * b.z; o = vec4(c, u.w);", 2e-3f);
    fragment("four lights", "vec3 n = normalize(a.xyz + vec3(0.1, 0.2, 2.0)), e = normalize(b.xyz + vec3(0.0, 0.3, 2.0)), d = u.rgb, s = vec3(0.0); for (int i = 0; i < 4; ++i) { vec3 v = vec3(w[i], u[i], 2.0) - b.xyz; float q = dot(v, v); vec3 l = v / sqrt(q);\n"
             "float t = clamp(1.0 - q * 0.05, 0.0, 1.0); t = t * t; float k = clamp(dot(n, l), 0.0, 1.0); d += u.zxy * (t * k) * float(i + 1); s += w.rgb * (t * k * pow(max(dot(n, normalize(l + e)), 0.001), 32.0)); } o = vec4(d * a.w + s * b.w, 1.0);", 1e-2f);
    fragment("choice of vectors", "o = mix(a, b, lessThan(a, b)) + mix(u, w, greaterThan(a, vec4(0.0)));");
    // Between 16 and 32 bits, and colours with sums of uniforms
    const std::string medium = "#version 450\nprecision mediump float;\nlayout(location = 0) in highp vec4 a;\nlayout(location = 1) in highp vec4 b;\nlayout(location = 2) in highp vec2 uv;\nlayout(location = 0) out vec4 o;\n"
        "layout(binding = 0) uniform sampler2D tex;\nlayout(binding = 3) uniform sampler2D tex3;\nlayout(push_constant) uniform P { vec4 u; vec4 w; vec4 v; float s; };\n";
    auto half = [&](const std::string& name, const std::string& code) { add(vsc::Stage::Fragment, medium, name, code, 1e-2f); };
    half("texel, sum of uniforms", "vec4 c = texture(tex, uv); o = vec4(c.rgb * u.rgb + w.rgb + v.rgb, c.a * u.a);");
    half("texel, sum and alpha of a uniform", "vec4 c = texture(tex, uv); vec4 r; r.rgb = c.rgb * u.rgb; r.a = c.a * u.a; r.rgb = clamp(r.rgb + 0.25 * w.rgb, 0.0, 1.0); r.a = v.a * r.a; r.rgb *= v.rgb; r.a *= w.a; o = r;");
    half("mix with a uniform", "vec4 c = texture(tex, uv); vec4 d = texture(tex3, uv); o = vec4(mix(u.rgb, w.rgb, c.rgb), mix(u.a, w.a, d.a));");
    half("mix and fog", "vec4 c = texture(tex, uv); vec3 r = mix(u.rgb, w.rgb, c.r) + v.rgb; highp float f = clamp(a.x * 0.5 + 0.5, 0.0, 1.0); o = vec4(mix(r, u.bgr, f), c.a * s);");
    half("coordinates from a texel", "vec4 c = texture(tex3, uv); highp vec2 at = uv + (c.rg - 0.5) * 0.125; o = texture(tex3, at) * u + vec4(c.b * a.xyz, 0.0);");
    half("numbers with 32 bits in a colour", "vec4 c = texture(tex, uv); highp vec3 l = a.xyz * b.x + u.xyz; o = vec4(c.rgb * l + w.rgb, c.a * (a.w * s + b.w));");
    half("colour into numbers with 32 bits", "vec4 c = texture(tex, uv) * u + w; highp vec4 r = a * c + b; o = r * r + a;");
    // Choices between uniforms, tested with 16 bits
    for (const char* e : {"c.r > 0.5", "c.g <= s", "0.4 < c.b", "u.x >= c.a", "c.r > c.g", "abs(1.0 - c.r) < 0.6", "c.r - 0.5 > 0.0", "a.x > c.r", "c.r == 0.0", "c.r != c.r"})
        half(std::string("uniforms chosen by a texel, ") + e, std::string("vec4 c = texture(tex3, uv); vec4 k = ") + e + " ? u : w; o = vec4(c.rgb * k.rgb + v.rgb, k.a);");
    half("chosen number in a sum", "vec4 c = texture(tex3, uv); vec4 d = texture(tex, uv); vec4 r = vec4(clamp(u.rgb + (c.r - d.r > 0.1 ? 0.75 : 0.0), 0.0, 1.0), d.a); r.rgb = mix(r.rgb, w.rgb, c.g); o = r;");
    half("chosen number, scaled", "vec4 c = texture(tex3, uv); o = vec4(c.rgb * (u.rgb * (c.a < 0.6 ? s : 1.0) - w.rgb), abs(c.g < 0.5 ? -1.0 : 0.5));");
    half("two choices by one number", "vec4 c = texture(tex3, uv); float d = c.r - 0.5; vec4 k = d > 0.0 ? u : w; vec4 l = d < 0.0 ? v : u; o = c * k + l * d;");
    half("opaque colours", "vec4 c = texture(tex3, uv); highp vec3 l = a.xyz * b.xyz + u.xyz; o = vec4(l * (b.w * s + w.x), 1.0);");
    half("opaque sum", "highp vec3 l = a.xyz * b.xyz + u.xyz; highp vec3 k = b.zxy * l + w.xyz; o = vec4(l * k.x + a.yzx, 1.0);");
    half("opaque texel", "vec4 c = texture(tex3, uv); o = vec4(c.rgb * u.rgb + c.gbr * w.rgb, 1.0);");
    half("texel without alpha", "vec4 c = texture(tex3, uv); o = vec4(clamp(c.rgb + w.rgb, 0.0, 1.0) * c.rgb, 0.0);");
    half("opaque, with limits", "highp vec3 l = a.xyz * b.xyz + u.xyz; o = vec4(max(min(l, 1.0), 0.0), 1.0);");
    half("the same colour everywhere", "o = vec4(u.xyz, w.y);");
    half("the same colour everywhere, with limits", "o = vec4(clamp(u.zyx + v.xyz, 0.0, 1.0), 0.0);");
    half("coordinates in another order", "highp vec3 p = a.xyz * 0.25 + 0.5; o = texture(tex3, p.yz) * u + texture(tex3, p.zx) * w + texture(tex3, p.xy);");
    half("two conditions", "vec4 c = texture(tex3, uv); vec4 k = c.r > 0.5 && c.g < 0.5 ? u : w; o = c * k;");
    half("choice for each lane", "vec4 c = texture(tex3, uv); o = c * mix(u, w, lessThan(c, vec4(0.5)));");
    half("uniform chosen by a number", "vec4 c = texture(tex, uv); vec4 k = a.x < s ? u : w; o = vec4(c.rgb * k.rgb + v.rgb, k.a);");
    }
    group = "GLSL ES 1.00";
    {
    // The translated shader is what runs. Varyings get their places by name.
    auto es = [&](vsc::Stage stage, const std::string& name, const std::string& source, float tolerance = 2e-3f) {
        vsc::Options options;
        options.stage = stage;
        options.name = name;
        std::vector<std::string> messages;
        std::string text;
        try { text = vsc::spirv::translate_es100(source, options, messages); }
        catch (const vsc::Error& e) { for (const std::string& m : messages) text += m + "\n"; text += e.what(); } // no shader, so the test fails
        list.push_back({group, name, stage, text, tolerance, true});
    };
    const std::string head = "#ifdef GL_ES\nprecision mediump float;\n#endif\nvarying vec4 a, b; varying highp vec2 uv;\nuniform sampler2D texture; uniform samplerCube sky;\nuniform vec4 u; uniform mat4 m; uniform float s; uniform vec3 list[3];\n";
    auto pixel = [&](const std::string& name, const std::string& code) { es(vsc::Stage::Fragment, name, head + (code.find("void main") == std::string::npos ? "void main() { " + code + " }" : code)); };
    pixel("colour", "gl_FragColor = a * u + b;");
    pixel("first colour of a list", "gl_FragData[0] = m * a;");
    pixel("texture with a common name", "gl_FragColor = texture2D(texture, uv) * u;");
    pixel("bias and projection", "gl_FragColor = texture2D(texture, uv, 0.0) + texture2DProj(texture, vec3(uv, 1.5)) * 0.5 + texture2DProj(texture, vec4(uv, 0.0, 2.0));");
    pixel("cube", "gl_FragColor = textureCube(sky, a.xyz + vec3(0.0, 0.0, 2.0)) * 0.5;");
    es(vsc::Stage::Fragment, "extensions", "#extension GL_EXT_shader_texture_lod : require\n#extension GL_OES_standard_derivatives : enable\n" + head
        + "void main() { gl_FragColor = texture2DLodEXT(texture, uv, 1.0) + vec4(fwidth(uv.x), dFdx(uv.y), 0.0, 0.0); }");
    pixel("macros", "\n#define SCALE(x) ((x) * 0.5 + 0.25)\n#if __VERSION__ == 100\ngl_FragColor = SCALE(a);\n#else\ngl_FragColor = vec4(9.0);\n#endif\n");
    pixel("loop and list", "vec3 r = vec3(0.0); for (int i = 0; i < 3; i++) r += list[i] * a.xyz; gl_FragColor = vec4(r, 1.0);");
    pixel("names that became keywords", "mediump float sample = a.x; vec3 buffer = b.xyz * s; gl_FragColor = vec4(buffer + sample, 1.0);");
    pixel("names that became functions", "float round(float x) { return floor(x + 0.5) * 2.0; } highp mat3 transpose(highp mat3 x) { return x * 2.0; }\nvoid main() { gl_FragColor = vec4(transpose(mat3(m[0].xyz, m[1].xyz, m[2].xyz)) * a.xyz, round(b.x * 3.0)); }");
    pixel("texture as an argument", "vec4 get(sampler2D from, lowp vec2 at) { return texture2D(from, at); }\nvoid main() { gl_FragColor = get(texture, uv) + get(texture, uv.yx); }");
    pixel("discard and conditions", "if (a.x < 0.0 && b.y > 0.2) discard; bvec3 c = lessThan(a.xyz, b.xyz); gl_FragColor = any(c) ? vec4(a.xyz, 1.0) : u;");
    pixel("colour on both sides of a discard", "vec4 c = texture2D(texture, uv) * u; if (c.a < 0.1) discard; gl_FragColor = vec4(mix(c.rgb, b.rgb, a.x), s);");
    pixel("lights", "struct Light { vec3 at; float power; };\nvec3 shine(const in Light l, vec3 n) { return l.at * max(dot(n, normalize(l.at)), 0.0) * l.power; }\n"
                    "void main() { Light l; l.at = u.xyz; l.power = s; vec3 n = normalize(a.xyz + vec3(0.0, 0.0, 2.0)); gl_FragColor = vec4(shine(l, n) + pow(abs(b.x), 4.0), 1.0); }");
    const std::string vertex_es = "attribute vec4 a; attribute vec3 b; attribute vec2 uv;\nuniform mat4 m; uniform vec4 u; uniform mat3 n; uniform float s;\nvarying vec4 o; varying vec3 q; varying vec2 r[2], t;\n";
    es(vsc::Stage::Vertex, "vertex, position and varyings", vertex_es + "void main() { gl_Position = m * a; o = a * u; q = n * b; r[0] = uv; r[1] = uv.yx; t = uv * s; }", 1e-3f);
    es(vsc::Stage::Vertex, "vertex, invariant", "#pragma STDGL invariant(all)\ninvariant gl_Position;\n" + vertex_es + "void main() { gl_Position = a * s + u; o = gl_Position; q = normalize(b + vec3(0.0, 3.0, 0.0)); r[0] = r[1] = vec2(0.0); t = r[0] + uv; }", 1e-3f);
    }
    return list;
    }();
    return all;
}

} // namespace test
