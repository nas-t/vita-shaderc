#include <set>

#include "check.hpp"
#include "vita_shaderc/compiler.hpp"
#include "vita_shaderc/spirv/analyzer.hpp"
#include "vita_shaderc/spirv/frontend.hpp"
#include "vita_shaderc/spirv/parser.hpp"

using namespace vsc;

namespace {
Options stage(Stage s) { Options o; o.stage = s; return o; }
const char* const vertex = R"(#version 450
layout(location = 0) in vec3 position;
layout(location = 1) in vec2 texcoord;
layout(location = 0) out vec2 coord;
layout(push_constant) uniform P { mat4 mvp; float k[3]; };
void main() { gl_Position = mvp * vec4(position, 1); coord = texcoord * k[1]; })";
bool contains(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
bool message(const Result& r, const char* t) { for (const auto& m : r.messages) if (contains(m, t)) return true; return false; }
} // namespace

TEST(spirv, "a vertex shader becomes SPIR-V 1.0") {
    const Result r = compile_glsl(vertex, stage(Stage::Vertex), Target::Spirv);
    CHECK(r.ok);
    CHECK_EQUAL(r.spirv.at(0), 0x07230203u);
    CHECK_EQUAL(r.spirv.at(1), 0x00010000u);
}
TEST(spirv, "tables of a module") {
    const spirv::Module m = spirv::parse(compile_glsl(vertex, stage(Stage::Vertex), Target::Spirv).spirv);
    CHECK(m.stage == Stage::Vertex);
    CHECK_EQUAL(m.entry_name, "main");
    int inputs = 0;
    for (const auto& v : m.variables) {
        if (v.ops[0] == spv::StorageClassInput && m.name(v.id) == "position") { ++inputs; CHECK_EQUAL(m.decoration(v.id, spv::DecorationLocation, -1), 0); CHECK_EQUAL(m.describe(m.pointee(v.id)), "vec3"); }
        if (v.ops[0] != spv::StorageClassPushConstant) continue;
        const spirv::Id block = m.pointee(v.id);
        CHECK_EQUAL(m.words(block), 19);
        CHECK_EQUAL(m.member_word(block, 1), 16);
        CHECK_EQUAL(m.member_decoration(block, 1, spv::DecorationOffset, -1), 64);
    }
    CHECK_EQUAL(inputs, 1);
}
TEST(spirv, "the report names interfaces and operations") {
    const Result r = compile_glsl(vertex, stage(Stage::Vertex), Target::Analysis);
    CHECK(r.ok);
    for (const char* s : {"Stage: Vertex", "SPIR-V version: 1.0", "location 0: vec3 position", "location 1: vec2 texcoord", "offset 64: float[3] k", "OpMatrixTimesVector: 1", "Unsupported operations: 0"}) CHECK(contains(r.report, s));
}
TEST(spirv, "broken input is refused") {
    CHECK(!compile_spirv({}, {}).ok);
    CHECK(!compile_spirv({1, 2, 3, 4, 5, 6}, {}).ok);
    std::vector<uint32_t> w = compile_glsl(vertex, stage(Stage::Vertex), Target::Spirv).spirv;
    std::vector<uint32_t> newer = w, cut(w.begin(), w.end() - 7), zero = w;
    newer[1] = 0x00010500;
    CHECK(message(compile_spirv(newer, {}), "SPIR-V"));
    CHECK(!compile_spirv(cut, {}).ok);
    zero[5] = 0;
    CHECK(!compile_spirv(zero, {}).ok);
}
TEST(spirv, "messages of glslang are passed on") {
    const Result r = compile_glsl("#version 450\nvoid main() { x = 1; }", stage(Stage::Vertex));
    CHECK(!r.ok);
    CHECK(message(r, "undeclared identifier"));
    CHECK(message(r, "shader:2"));
}
TEST(spirv, "unsupported operations are named") {
    const Result r = compile_glsl("#version 450\nlayout(location=0) out vec4 c; layout(binding=0) uniform sampler3D t; void main() { c = texture(t, vec3(0)) + textureSize(t, 0).x; }", stage(Stage::Fragment), Target::Analysis);
    CHECK(r.ok);
    CHECK(contains(r.report, "neither 2D nor cube"));
    CHECK(contains(r.report, "OpImageQuerySizeLod"));
}
TEST(spirv, "macros and relaxed uniforms") {
    Options o = stage(Stage::Vertex);
    o.defines = {"N=3", "FLAG"};
    CHECK(compile_glsl("#version 450\n#if N == 3 && FLAG && VITA\nvoid main() { gl_Position = vec4(0); }\n#endif", o, Target::Spirv).ok);
    const char* loose = "#version 450\nuniform mat4 m; layout(location=0) in vec4 p; void main() { gl_Position = m * p; }";
    CHECK(!compile_glsl(loose, stage(Stage::Vertex), Target::Spirv).ok);
    o.relaxed = true;
    const Result r = compile_glsl(loose, o, Target::Analysis);
    CHECK(r.ok);
    CHECK(contains(r.report, "mat4 m"));
}
TEST(spirv, "control flow of loops and branches") {
    const Result r = compile_glsl(R"(#version 450
layout(location=0) in float x; layout(location=0) out vec4 c; layout(push_constant) uniform P { int n; };
void main() { float s = 0; for (int i = 0; i < n; ++i) { if (s > x) continue; if (s < -x) break; s += x; } c = vec4(s); })", stage(Stage::Fragment), Target::Spirv);
    CHECK(r.ok);
    spirv::Module m = spirv::parse(r.spirv);
    spirv::Function& f = m.functions.at(0);
    spirv::analyze_control_flow(f);
    const auto l = spirv::loops(f);
    CHECK_EQUAL(l.size(), size_t(1));
    for (size_t k = 1; k < f.blocks.size(); ++k) {
        CHECK(f.blocks[k].dominator < int(k));
        // Only the end of the loop leads back.
        for (int n : f.blocks[k].next) if (n <= int(k)) { CHECK_EQUAL(n, l[0].header); CHECK_EQUAL(int(k), l[0].last); }
    }
    CHECK_EQUAL(f.blocks[size_t(l[0].header)].merge, f.blocks[size_t(l[0].last) + 1].label);
}
TEST(spirv, "GLSL ES 1.00 only with its option") {
    const char* const f = "#version 100\nprecision mediump float;\nvarying vec2 v;\nvoid main() { gl_FragColor = vec4(v, 0.0, 1.0); }";
    CHECK(message(compile_glsl(f, stage(Stage::Fragment)), "--es100"));
    Options o = stage(Stage::Fragment);
    o.es100 = true;
    CHECK(compile_glsl(f, o).ok);
    CHECK(message(compile_glsl(f, o), "the varyings get their places by name"));
    CHECK(message(compile_glsl("#version 300 es\nprecision mediump float; out vec4 c; void main() { c = vec4(1.0); }", o), "only version 1.00"));
    CHECK(message(compile_glsl("#version 450\nvoid main() {}", o), "only version 1.00"));
    // The rules and line numbers of the old language
    CHECK(message(compile_glsl("precision mediump float;\n\nvoid main() { float x = 1; gl_FragColor = vec4(x); }", o), ":3:"));
    CHECK(!compile_glsl("precision mediump float;\nvoid main() { gl_FragData[1] = vec4(1.0); }", o).ok);
    CHECK(message(compile_glsl("precision mediump float;\nuniform float buffer; void main() { gl_FragColor = vec4(buffer); }", o), "keyword"));
    CHECK(message(compile_glsl("precision mediump float;\nvoid main() { gl_FragColor = gl_FragCoord; }", o), "from the top"));
    o.defines = {"SIZE=2.0"};
    CHECK(compile_glsl("precision mediump float;\nvoid main() { gl_FragColor = vec4(SIZE); }", o).ok);
}
TEST(spirv, "GLSL ES 1.00, both stages give varyings the same places") {
    // The fragment shader leaves one out, so its own order would not fit.
    const std::string v = "attribute vec4 p; varying vec2 a; varying mat3 b; varying vec4 c; void main() { gl_Position = p; a = p.xy; b = mat3(1.0); c = p; }";
    const std::string f = "precision mediump float; varying vec4 c; varying vec2 a; void main() { gl_FragColor = c + a.xyxy; }";
    Options x = stage(Stage::Vertex), y = stage(Stage::Fragment);
    x.es100 = y.es100 = true;
    x.es100_pair = f;
    y.es100_pair = v;
    const Result r = compile_glsl(v, x), t = compile_glsl(f, y);
    CHECK(r.ok && t.ok);
    CHECK(check_pair(r.gxp, t.gxp).empty());
    const spirv::Module m = spirv::parse(t.spirv);
    int found = 0;
    for (const auto& i : m.variables) {
        if (m.name(i.id) == "a") { ++found; CHECK_EQUAL(m.decoration(i.id, spv::DecorationLocation, -1), 0); }
        if (m.name(i.id) == "c") { ++found; CHECK_EQUAL(m.decoration(i.id, spv::DecorationLocation, -1), 4); }
    }
    CHECK_EQUAL(found, 2);
    y.es100_pair = "attribute vec4 p; varying vec3 a; void main() { gl_Position = p; a = p.xyz; }";
    CHECK(message(compile_glsl(f, y), "vec3 in the other shader"));
}
TEST(spirv, "GLSL ES 1.00, samplers in structures have units of their own") {
    Options o = stage(Stage::Fragment);
    o.es100 = true;
    const Result r = compile_glsl("precision mediump float; struct S { sampler2D t; float k; }; uniform S q[2]; uniform sampler2D a;\n"
                                  "void main() { gl_FragColor = texture2D(q[0].t, vec2(0.5)) * q[1].k + texture2D(q[1].t, vec2(0.5)) + texture2D(a, vec2(0.2)); }", o);
    CHECK(r.ok);
    std::set<int> units;
    const spirv::Module m = spirv::parse(r.spirv);
    for (const auto& i : m.variables) if (i.ops[0] == spv::StorageClassUniformConstant) units.insert(m.decoration(i.id, spv::DecorationBinding, -1));
    CHECK_EQUAL(units.size(), size_t(3));
    CHECK(std::string(r.gxp.begin(), r.gxp.end()).find("/*") == std::string::npos);
}
