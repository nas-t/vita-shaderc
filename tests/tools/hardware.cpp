// Prepares the test shaders for the test app on the Vita and checks the pixels
// that come back.
//   vsc-hardware jobs FILE [PART OF A NAME ...]
//   vsc-hardware triangle FILE VERTEX.vert FRAGMENT.frag
//   vsc-hardware show RESULTS     prints one pixel of each
//   vsc-hardware check RESULTS [the same parts]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "../support/cases.hpp"
#include "../support/compare.hpp"
#include "../support/scene.hpp"

using namespace vsc;
using namespace test;

namespace {

const int texture_units[] = {0, 3, 1, 5}; // the console gets pictures for these

constexpr int size = 32;

const char* const pass_vertex = R"(#version 450
layout(location = 0) in vec4 in0;
layout(location = 1) in vec4 in1;
layout(location = 2) in vec2 in2;
layout(location = 3) in vec2 corner;
layout(location = 0) out vec4 out0;
layout(location = 1) out vec4 out1;
layout(location = 2) out vec2 out2;
void main() { gl_Position = vec4(corner, 0.25, 1.0); out0 = in0; out1 = in1; out2 = in2; })";
const char* const show_varyings = R"(#version 450
layout(location = 0) in vec4 o;
layout(location = 1) in vec3 q;
layout(location = 4) in vec2 t;
layout(location = 5) in vec4 p;
layout(location = 0) out vec4 color;
void main() { int k = int(gl_FragCoord.x) & 3; color = k == 0 ? p : k == 1 ? o : k == 2 ? vec4(q, 0.0) : vec4(t, 0.0, 0.0); })";
const char* const clear_vertex = "#version 450\nlayout(location = 0) in vec2 corner; void main() { gl_Position = vec4(corner, 0.5, 1.0); }";
const char* const clear_fragment = "#version 450\nlayout(location = 0) out vec4 o; void main() { o = vec4(-5.0); }";

struct Job { const Shader* shader; uint32_t seed; Result original, vertex, fragment; };

Result compile(const std::string& source, Stage s, const std::string& name, bool relaxed = false) {
    Options o;
    o.relaxed = relaxed;
    o.stage = s;
    o.name = name;
    Result r = compile_glsl(source, o);
    if (!r.ok) { for (const std::string& m : r.messages) std::fprintf(stderr, "%s\n", m.c_str()); std::exit(1); }
    return r;
}

struct Writer {
    std::vector<uint8_t> d;
    void bytes(const void* p, size_t n) { const uint8_t* b = static_cast<const uint8_t*>(p); d.insert(d.end(), b, b + n); while (d.size() % 4) d.push_back(0); }
    void u32(uint32_t v) { bytes(&v, 4); }
    void name(const std::string& s) { char t[64] = {}; std::strncpy(t, s.c_str(), 63); bytes(t, 64); }
    void gxp(const Result& r) { bytes(r.gxp.data(), r.gxp.size()); }
};

void uniforms(Writer& w, uint32_t& count, const Scene& s, uint32_t stage) {
    for (const gxm::Uniform& u : s.uniforms.members) {
        ++count;
        w.name(u.name);
        w.u32(stage);
        w.u32(uint32_t(u.elements * u.components));
        const int stride = u.elements > 1 ? (u.components >= 3 ? 4 : u.components) : 0;
        for (int e = 0; e < u.elements; ++e)
            for (int c = 0; c < u.components; ++c) {
                const uint32_t v = s.memory.at({u.buffer, u.word + e * stride + c});
                w.u32(u.type == gxm::Scalar::Float ? v : as_bits(u.type == gxm::Scalar::Int ? float(int32_t(v)) : float(v)));
            }
    }
}

struct Attribute { std::string name; int components; bool integer; std::vector<uint32_t> value[3]; };
const float corners[3][2] = {{-1, 1}, {3, 1}, {-1, -3}}, places[3][2] = {{0, 0}, {2 * size, 0}, {0, 2 * size}};

std::vector<Attribute> attributes(const Job& j, const Scene& s) {
    std::vector<Attribute> r;
    if (j.shader->stage == Stage::Fragment)
        for (int l = 0; l < 3; ++l) {
            Attribute a{"in" + std::to_string(l), l == 2 ? 2 : 4, false, {}};
            for (int v = 0; v < 3; ++v) for (int c = 0; c < a.components; ++c) a.value[v].push_back(as_bits(s.varying(l, c, places[v][0], places[v][1])));
            r.push_back(a);
        }
    else
        for (const gxm::Input& i : s.interface.inputs) {
            if (i.kind != gxm::Input::Location) continue;
            Attribute a{i.name, i.components, i.integer, {}};
            for (auto& v : a.value) for (int c = 0; c < i.components; ++c) v.push_back(s.attribute(i.location, c, i.integer, i.is_signed));
            r.push_back(a);
        }
    Attribute c{"corner", 2, false, {}};
    for (int v = 0; v < 3; ++v) c.value[v] = {as_bits(corners[v][0]), as_bits(corners[v][1])};
    r.push_back(c);
    return r;
}

float half(uint16_t h) {
    const int e = h >> 10 & 31, f = h & 1023;
    const float v = e == 0 ? std::ldexp(float(f), -24) : e == 31 ? (f ? NAN : INFINITY) : std::ldexp(float(f + 1024), e - 25);
    return h & 0x8000 ? -v : v;
}

void clear_programs(Writer& w) {
    const Result v = compile(clear_vertex, Stage::Vertex, "clear"), f = compile(clear_fragment, Stage::Fragment, "clear");
    w.u32(uint32_t(v.gxp.size()));
    w.u32(uint32_t(f.gxp.size()));
    w.gxp(v);
    w.gxp(f);
}

std::string text(const char* path) {
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

// One triangle in three colours on the screen
int triangle(const char* path, const char* vertex, const char* fragment) {
    const Result v = compile(text(vertex), Stage::Vertex, vertex), f = compile(text(fragment), Stage::Fragment, fragment);
    Writer w;
    w.bytes("VSCJ", 4);
    w.u32(1);
    w.u32(0);
    clear_programs(w);
    w.name("triangle");
    for (uint32_t n : {1u, uint32_t(v.gxp.size()), uint32_t(f.gxp.size()), 2u, 0u, 28u}) w.u32(n);
    w.gxp(v);
    w.gxp(f);
    w.name("aPosition"); for (uint32_t n : {0u, 3u, 0u}) w.u32(n);
    w.name("aColor"); for (uint32_t n : {12u, 4u, 0u}) w.u32(n);
    const float data[3][7] = {{0, 0.8f, 0.5f, 1, 0, 0, 1}, {0.7f, -0.8f, 0.5f, 0, 1, 0, 1}, {-0.7f, -0.8f, 0.5f, 0, 0, 1, 1}};
    w.bytes(data, sizeof data);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(w.d.data()), long(w.d.size()));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 5 && !std::strcmp(argv[1], "triangle")) return triangle(argv[2], argv[3], argv[4]);
    if (argc < 3) { std::fprintf(stderr, "usage: vsc-hardware jobs|check FILE [PART OF A NAME ...]\n"); return 2; }
    std::vector<Job> jobs;
    const std::string mode = argv[1];
    for (const Shader& s : shaders()) {
        const std::string name = s.group + "/" + s.name;
        bool wanted = argc == 3;
        for (int k = 3; k < argc; ++k) wanted |= name.find(argv[k]) != std::string::npos;
        // Points need other geometry.
        for (const char* t : {"gl_PointCoord", "gl_PointSize"}) wanted &= s.source.find(t) == std::string::npos;
        if (!wanted) continue;
        const Result original = compile(s.source, s.stage, name, s.relaxed);
        Result v, f;
        if (s.stage == Stage::Fragment) { static const Result pass = compile(pass_vertex, Stage::Vertex, "pass"); v = pass; f = original; }
        else {
            static const Result show = compile(show_varyings, Stage::Fragment, "show");
            std::string t = s.source;
            t.replace(t.find("void main"), 9, "void test_main");
            t.insert(t.find("void test_main"), "layout(location = 5) in vec2 corner;\nlayout(location = 5) out vec4 test_position;\n");
            t += "void main() { test_main(); test_position = gl_Position; gl_Position = vec4(corner, 0.25, 1.0); }\n";
            v = compile(t, Stage::Vertex, name, s.relaxed);
            f = show;
        }
        const auto problems = check_pair(v.gxp, f.gxp);
        for (const std::string& p : problems) std::fprintf(stderr, "%s: %s\n", name.c_str(), p.c_str());
        for (uint32_t seed = 0; seed < 2; ++seed) jobs.push_back({&s, seed, original, v, f});
    }
    if (mode == "jobs") {
        // A program that hangs the GPU takes the whole console down, so every
        // pixel runs in the software model first.
        for (const Job& j : jobs) {
            vm::Program p;
            std::string error;
            if (!vm::parse(j.original.gxp.data(), j.original.gxp.size(), p, error)) { std::fprintf(stderr, "%s: %s\n", j.shader->name.c_str(), error.c_str()); return 1; }
            Scene s(j.original.spirv, j.seed);
            for (const gxm::Texture& t : s.uniforms.textures)
                if (std::find(std::begin(texture_units), std::end(texture_units), t.unit) == std::end(texture_units)) { std::fprintf(stderr, "%s: no picture for texture unit %d\n", j.shader->name.c_str(), t.unit); return 1; }
            const int n = j.shader->stage == Stage::Fragment ? size : 2;
            for (s.y = 0; s.y < n; s.y += 2)
                for (s.x = 0; s.x < n; s.x += 2) {
                    const vm::Result r = model(p, s);
                    if (!r.error.empty()) { std::fprintf(stderr, "%s at (%d, %d): %s\n", j.shader->name.c_str(), s.x, s.y, r.error.c_str()); return 1; }
                }
        }
        Writer w;
        w.bytes("VSCJ", 4);
        w.u32(uint32_t(jobs.size()));
        w.u32(uint32_t(std::size(texture_units)));
        for (int unit : texture_units) {
            const bool cube = unit == 1;
            w.u32(uint32_t(unit));
            w.u32(cube);
            std::vector<uint8_t> t;
            if (cube) {
                for (int side = 0; side < 6; ++side) {
                    float c[3] = {0, 0, 0};
                    c[side / 2] = side & 1 ? -1.0f : 1.0f;
                    const auto x = Scene::texel(unit, c, 3, 0, 0);
                    for (int k = 0; k < 85; ++k) for (float v : x) // measured: every side has room for its smaller pictures
                        t.push_back(uint8_t(std::lround(v * 255)));
                }
            } else
                for (int level = 0; level < 4; ++level) {
                    const int n = 8 >> level;
                    for (int y = 0; y < n; ++y)
                        for (int x = 0; x < 8; ++x) { // lines have at least eight texels
                            const float c[2] = {(float(x % n) + 0.5f) / float(n), (float(y) + 0.5f) / float(n)};
                            const float lod = float(level);
                            for (float v : Scene::texel(unit, c, 2, 2, &lod)) t.push_back(uint8_t(std::lround(v * 255)));
                        }
                }
            w.u32(uint32_t(t.size()));
            w.bytes(t.data(), t.size());
        }
        clear_programs(w);
        for (const Job& j : jobs) {
            const Scene s(j.original.spirv, j.seed);
            Writer u;
            uint32_t count = 0;
            uniforms(u, count, s, j.shader->stage == Stage::Fragment);
            const std::vector<Attribute> list = attributes(j, s);
            uint32_t stride = 0;
            for (const Attribute& a : list) stride += uint32_t(a.components) * 4;
            w.name(j.shader->name + " #" + std::to_string(j.seed));
            w.u32(0);
            w.u32(uint32_t(j.vertex.gxp.size()));
            w.u32(uint32_t(j.fragment.gxp.size()));
            w.u32(uint32_t(list.size()));
            w.u32(count);
            w.u32(stride);
            w.gxp(j.vertex);
            w.gxp(j.fragment);
            uint32_t offset = 0;
            for (const Attribute& a : list) { w.name(a.name); w.u32(offset); w.u32(uint32_t(a.components)); w.u32(a.integer); offset += uint32_t(a.components) * 4; }
            for (int v = 0; v < 3; ++v) for (const Attribute& a : list) w.bytes(a.value[v].data(), a.value[v].size() * 4);
            w.bytes(u.d.data(), u.d.size());
        }
        std::ofstream(argv[2], std::ios::binary).write(reinterpret_cast<const char*>(w.d.data()), long(w.d.size()));
        std::printf("%zu jobs, %zu bytes\n", jobs.size(), w.d.size());
        return 0;
    }

    std::ifstream file(argv[2], std::ios::binary);
    const std::vector<char> d((std::istreambuf_iterator<char>(file)), {});
    const size_t each = 4 + size * size * 12;
    uint32_t count = 0;
    if (d.size() >= 8) std::memcpy(&count, &d[4], 4);
    if (count != jobs.size() || (d.size() - 8) % each) { std::fprintf(stderr, "%s belongs to other jobs\n", argv[2]); return 1; }
    if (d.size() != 8 + each * jobs.size()) {
        jobs.resize((d.size() - 8) / each);
        std::printf("only %zu of %u jobs have results\n", jobs.size(), unsigned(count));
    }
    int bad = 0;
    for (size_t k = 0; k < jobs.size(); ++k) {
        const Job& j = jobs[k];
        const char* p = &d[8 + each * k];
        int32_t status;
        std::memcpy(&status, p, 4);
        const std::string name = j.shader->group + "/" + j.shader->name + " #" + std::to_string(j.seed);
        if (status < 0) { std::printf("FAIL %s: error %08x\n", name.c_str(), unsigned(status)); ++bad; continue; }
        auto pixel = [&](int x, int y, int c) { uint16_t h; std::memcpy(&h, p + 4 + (y * size + x) * 8 + c * 2, 2); return half(h); };
        auto depth = [&](int x, int y) { float f; std::memcpy(&f, p + 4 + size * size * 8 + (y * size + x) * 4, 4); return f; };
        if (mode == "show") {
            Scene s(j.original.spirv, j.seed);
            const vm::SpirvResult r = s.run();
            std::printf("%s #%u\n    is       ", j.shader->name.c_str(), j.seed);
            for (int c = 0; c < 4; ++c) std::printf(" %-12g", double(pixel(0, 0, c)));
            std::printf(" depth %g\n    should be", double(depth(0, 0)));
            for (const gxm::Output& o : s.interface.outputs)
                for (int c = 0; c < o.components; ++c) if (o.variable[c]) std::printf(" %-12g", double(as_float(r.outputs.at(o.variable[c]).at(size_t(o.word[c])))));
            std::printf("%s\n", r.killed ? " discarded" : "");
            continue;
        }
        const float tolerance = std::fmax(j.shader->tolerance, 4e-3f);
        int wrong = 0, checked = 0;
        std::string first;
        auto compare = [&](int x, int y, int c, float want, float is, const char* what) {
            ++checked;
            if ((std::isnan(want) && std::isnan(is)) || want == is || std::fabs(want - is) <= tolerance * std::fmax(1.0f, std::fabs(want))) return;
            if (!wrong++) { char t[200]; std::snprintf(t, sizeof t, "%s[%d] at (%d, %d) is %g and should be %g", what, c, x, y, double(is), double(want)); first = t; }
        };
        Scene s(j.original.spirv, j.seed);
        if (j.shader->stage == Stage::Fragment) {
            for (const auto& q : {std::pair<int, int>{0, 0}, {6, 4}, {14, 10}, {22, 2}, {4, 24}, {26, 26}}) {
                s.x = q.first;
                s.y = q.second;
                const vm::SpirvResult r = s.run();
                if (!r.error.empty()) { std::printf("%s: %s\n", name.c_str(), r.error.c_str()); return 1; }
                for (const gxm::Output& o : s.interface.outputs)
                    for (int c = 0; c < o.components; ++c) {
                        if (!o.variable[c]) continue;
                        const float want = as_float(r.outputs.at(o.variable[c]).at(size_t(o.word[c])));
                        if (o.kind == gxm::Output::Depth) { if (!r.killed) compare(s.x, s.y, 0, want, depth(s.x, s.y), "depth"); }
                        else compare(s.x, s.y, c, r.killed ? -5 : want, pixel(s.x, s.y, c), "color");
                    }
            }
        } else {
            vm::SpirvResult r[3];
            for (unsigned v = 0; v < 3; ++v) { s.vertex = v; s.instance = 0; r[v] = s.run(); if (!r[v].error.empty()) { std::printf("%s: %s\n", name.c_str(), r[v].error.c_str()); return 1; } }
            for (const auto& q : {std::pair<int, int>{0, 0}, {8, 5}, {20, 20}, {28, 3}})
                for (const gxm::Output& o : s.interface.outputs) {
                    const int column = o.kind == gxm::Output::Position ? 0 : o.kind == gxm::Output::Location ? (o.location == 0 ? 1 : o.location == 1 ? 2 : o.location == 4 ? 3 : -1) : -1; // what show_varyings reads
                    if (column < 0) continue;
                    const int x = q.first + column, y = q.second;
                    const float w1 = (float(x) + 0.5f) / (2 * size), w2 = (float(y) + 0.5f) / (2 * size);
                    auto between = [&](const gxm::Output& a, int c) {
                        float v[3];
                        for (int t = 0; t < 3; ++t) v[t] = as_float(r[t].outputs.at(a.variable[c]).at(size_t(a.word[c])));
                        return v[0] * (1 - w1 - w2) + v[1] * w1 + v[2] * w2;
                    };
                    bool clipped = false; // the pixel keeps the colour of the empty picture
                    for (const gxm::Output& a : s.interface.outputs) clipped |= a.kind == gxm::Output::Clip && between(a, 0) < 0;
                    for (int c = 0; c < o.components; ++c) compare(x, y, c, clipped ? -5 : between(o, c), pixel(x, y, c), column ? "varying" : "position");
                }
        }
        if (wrong) { ++bad; std::printf("FAIL %s: %d of %d values, %s\n", name.c_str(), wrong, checked, first.c_str()); }
    }
    std::printf("%zu jobs, %d failed\n", jobs.size(), bad);
    return bad != 0;
}
