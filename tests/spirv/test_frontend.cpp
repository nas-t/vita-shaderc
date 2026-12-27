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
