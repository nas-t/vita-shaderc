#include <cstring>

#include "check.hpp"
#include "usse_vm.hpp"
#include "vita_shaderc/compiler.hpp"
#include "vita_shaderc/gxp/header.hpp"
#include "vita_shaderc/gxp/writer.hpp"

using namespace vsc;

namespace {

Result build(const std::string& body, Stage s) {
    Options o;
    o.stage = s;
    return compile_glsl("#version 450\n" + body, o);
}
uint32_t word(const std::vector<uint8_t>& f, size_t at) { uint32_t v; std::memcpy(&v, &f[at], 4); return v; }

const char* const vertex = "layout(location=0) in vec4 a; layout(location=1) in vec2 uv; layout(location=0) out vec2 t; layout(location=2) out vec3 c;"
                           "layout(push_constant) uniform P { mat4 m; float s[3]; }; void main() { gl_Position = m * a; t = uv * s[1]; c = a.xyz; }";

} // namespace

TEST(gxp, "header and parameters") {
    const Result r = build(vertex, Stage::Vertex);
    CHECK(r.ok);
    CHECK_EQUAL(word(r.gxp, gxp::Magic), gxp::magic);
    CHECK_EQUAL((size_t(word(r.gxp, gxp::Size)) + 3) & ~size_t(3), r.gxp.size()); // the file is padded
    vm::Program p;
    std::string e;
    CHECK(vm::parse(r.gxp.data(), r.gxp.size(), p, e));
    int found = 0;
    for (const vm::Param& q : p.params) {
        if (q.name == "m") { ++found; CHECK_EQUAL(q.array_size, 4u); CHECK_EQUAL(q.components, 4u); CHECK_EQUAL(q.resource, 0); }
        if (q.name == "s") { ++found; CHECK_EQUAL(q.array_size, 3u); CHECK_EQUAL(q.resource, 16); }
        if (q.name == "a" || q.name == "uv") { ++found; CHECK_EQUAL(q.category, 0u); }
    }
    CHECK_EQUAL(found, 4);
}

TEST(gxp, "the first phase says if pixels run apart") {
    const std::string head = "layout(location=0) in vec4 a; layout(location=0) out vec4 o; layout(push_constant) uniform P { int n; }; void main() { o = a; for (int k = 0; k < ";
    for (bool apart : {false, true}) {
        const Result r = build(head + (apart ? "int(a.x)" : "n") + "; ++k) o.x += a.y * o.x; if (o.x < 0.0) discard; }", Stage::Fragment);
        CHECK(r.ok);
        CHECK_EQUAL(bool(word(r.gxp, gxp::Flags) & gxp::Branches), apart);
        const size_t code = gxp::PrimaryCode + word(r.gxp, gxp::PrimaryCode);
        CHECK_EQUAL(word(r.gxp, code + 4), apart ? 0xfa442100u : 0xfa440100u);
    }
}

TEST(gxp, "damaged files are found") {
    const Result r = build(vertex, Stage::Vertex);
    CHECK_EQUAL(gxp::validate(r.gxp), std::string());
    for (size_t field : {size_t(gxp::Magic), size_t(gxp::Size), size_t(gxp::PrimaryCount), size_t(gxp::PrimaryCode), size_t(gxp::Parameters)}) {
        auto f = r.gxp;
        f[field + 2] ^= 0x7f;
        if (gxp::validate(f).empty()) test::fail("gxp", int(field), "the damage is not found");
    }
    // No length may lead to a read outside of the file.
    for (size_t n = 0; n < word(r.gxp, gxp::Size); n += 3) CHECK(!gxp::validate({r.gxp.begin(), r.gxp.begin() + long(n)}).empty());
}

TEST(gxp, "vertex and fragment programs that fit together") {
    const Result v = build(vertex, Stage::Vertex);
    const Result good = build("layout(location=0) in vec2 t; layout(location=2) in vec3 c; layout(location=0) out vec4 o; void main() { o = vec4(c, t.x); }", Stage::Fragment);
    const Result missing = build("layout(location=1) in vec2 t; layout(location=0) out vec4 o; void main() { o = t.xyxy; }", Stage::Fragment);
    const Result wider = build("layout(location=0) in vec4 t; layout(location=0) out vec4 o; void main() { o = t; }", Stage::Fragment);
    CHECK(check_pair(v.gxp, good.gxp).empty());
    CHECK(!check_pair(v.gxp, missing.gxp).empty());
    CHECK(!check_pair(v.gxp, wider.gxp).empty());
}

// What the compiler cannot do ends with a message, never with a wrong program.
TEST(gxp, "messages for what is not supported") {
    const struct { const char* name; Stage stage; const char* source; const char* message; } list[] = {
        {"cube grad", Stage::Fragment, "layout(binding=0) uniform samplerCube s; layout(location=0) in vec3 t; layout(location=0) out vec4 o; void main() { o = textureGrad(s, t, t, t); }", "not supported: textureGrad with a cube"},
        {"cube gather", Stage::Fragment, "layout(binding=0) uniform samplerCube s; layout(location=0) in vec3 t; layout(location=0) out vec4 o; void main() { o = textureGather(s, t); }", "not supported: textureGather with a cube"},
        {"offset", Stage::Fragment, "layout(binding=0) uniform sampler2D s; layout(location=0) in vec2 t; layout(location=0) out vec4 o; void main() { o = textureOffset(s, t, ivec2(1)); }", "not supported: textureOffset"},
        {"gather offset", Stage::Fragment, "layout(binding=0) uniform sampler2D s; layout(location=0) in vec2 t; layout(location=0) out vec4 o; void main() { o = textureGatherOffset(s, t, ivec2(1)); }", "not supported: textureGatherOffset"},
        {"cull", Stage::Vertex, "out float gl_CullDistance[1]; void main() { gl_Position = vec4(1); gl_CullDistance[0] = 1.0; }", "gl_CullDistance"},
        {"int input", Stage::Fragment, "layout(location=0) flat in int i; layout(location=0) out vec4 o; void main() { o = vec4(i); }", "not supported"},
        {"double", Stage::Fragment, "layout(location=0) in vec2 t; layout(location=0) out vec4 o; void main() { double d = t.x; o = vec4(float(d * d)); }", ""},
        {"image", Stage::Fragment, "layout(binding=0, rgba8) uniform image2D s; layout(location=0) out vec4 o; void main() { o = imageLoad(s, ivec2(0)); }", ""},
        {"3d", Stage::Fragment, "layout(binding=0) uniform sampler3D s; layout(location=0) in vec3 t; layout(location=0) out vec4 o; void main() { o = texture(s, t); }", ""},
        {"location", Stage::Fragment, "layout(location=12) in vec2 t; layout(location=0) out vec4 o; void main() { o = t.xyxy; }", ""},
        {"two colours", Stage::Fragment, "layout(location=0) out vec4 o; layout(location=1) out vec4 p; void main() { o = vec4(1); p = vec4(0); }", ""},
        {"syntax", Stage::Fragment, "void main() { x = 1; }", "undeclared"},
    };
    for (const auto& t : list) {
        const Result r = build(t.source, t.stage);
        std::string all;
        for (const std::string& m : r.messages) all += m + "\n";
        if (r.ok || !r.gxp.empty()) test::fail(t.name, 0, "is accepted");
        else if (all.empty() || all.find(t.message) == std::string::npos || all.find("internal error") != std::string::npos) test::fail(t.name, 0, "message: " + all);
    }
}
