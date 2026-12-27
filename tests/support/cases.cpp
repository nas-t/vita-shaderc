#include "cases.hpp"

#include <cstdlib>
#include <fstream>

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
    group = "vertex programs";
    {
    const std::string rest = " o = a; q = b; t = uv;";
    vertex("transform", "gl_Position = m * a;" + rest);
    vertex("transform with 1", "gl_Position = m * vec4(b, 1.0);" + rest);
    vertex("skinning", "gl_Position = bones[e.x & 3] * a * uv.x + bones[e.y & 3] * a * uv.y; o = color[e.z & 3]; q = mat3(bones[1]) * b; t = uv;");
    vertex("lighting", "gl_Position = m * a; vec3 l = normalize(n * b); o = u * max(dot(l, vec3(0.0, 0.6, 0.8)), 0.1); q = l; t = uv * 2.0 - 1.0;");
    vertex("built-in inputs", "gl_Position = vec4(gl_VertexIndex, gl_InstanceIndex, float(gl_VertexIndex) * 0.5, 1.0); o = a; q = b; t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);");
    vertex("point size and clip distance", "gl_Position = a; gl_PointSize = 4.0 * s; gl_ClipDistance[0] = dot(a, u); gl_ClipDistance[1] = b.x;" + rest);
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
    return list;
    }();
    return all;
}

} // namespace test
