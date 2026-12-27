#include "scene.hpp"

#include <cmath>
#include <cstring>

#include "vita_shaderc/spirv/analyzer.hpp"
#include "vita_shaderc/spirv/parser.hpp"

namespace test {

using namespace vsc;

float as_float(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
uint32_t as_bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

namespace {
uint32_t mix(uint32_t a, uint32_t b) {
    uint32_t h = a * 0x9e3779b9u ^ b * 0x85ebca6bu;
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
    return h;
}
float real(uint32_t h) { return std::round((float(h % 4001) / 1000.0f - 2.0f) * 64) / 64 + 1 / 256.0f; }
uint32_t whole(uint32_t h, bool negative) { return negative ? uint32_t(int32_t(h % 17) - 8) : h % 9; }
} // namespace

Scene::Scene(const std::vector<uint32_t>& words, uint32_t s) : module(spirv::parse(words)), seed(s) {
    for (spirv::Function& f : module.functions) spirv::analyze_control_flow(f);
    uniforms = gxm::map_uniforms(module);
    interface = gxm::map_interface(module);
    vertex = 5 + seed;
    instance = 2 + seed;
    for (const gxm::Uniform& u : uniforms.members) {
        const int stride = u.elements > 1 ? (u.components >= 3 ? 4 : u.components) : 0;
        for (int e = 0; e < u.elements; ++e)
            for (int c = 0; c < u.components; ++c) {
                const int at = u.word + e * stride + c;
                const uint32_t h = mix(uint32_t(at + 1000 * u.buffer), seed + 77);
                memory[{u.buffer, at}] = u.type == gxm::Scalar::Float ? as_bits(real(h)) : whole(h, u.type == gxm::Scalar::Int);
            }
    }
}

// Pictures of 8 x 8 texels with three smaller ones, read without a filter;
// cubes have one colour per side.
std::array<float, 4> Scene::texel(int unit, const float* c, int dims, int mode, const float* lod) {
    auto color = [&](int a, int b, int level) {
        const uint32_t h = mix(uint32_t(a + 16 * b + 256 * level), uint32_t(unit + 40));
        return std::array<float, 4>{{float(h & 255) / 255, float(h >> 8 & 255) / 255, float(h >> 16 & 255) / 255, float(h >> 24) / 255}};
    };
    if (dims == 3) {
        int axis = 0;
        for (int k = 1; k < 3; ++k) if (std::fabs(c[k]) > std::fabs(c[axis])) axis = k;
        return color(axis * 2 + (c[axis] < 0), 0, 0);
    }
    float wanted = mode == 2 || mode >= 8 ? *lod : 0;
    if (mode == 3) wanted = std::log2(std::max(std::hypot(lod[0], lod[1]), std::hypot(lod[2], lod[3])) * 8 + 1e-9f);
    const int level = std::min(3, std::max(0, int(std::floor(wanted)))), size = 8 >> level;
    auto place = [&](float f) { return std::min(size - 1, int((f - std::floor(f)) * float(size))); };
    if (mode >= 8) {
        auto low = [&](float f) { return (int(std::floor(f * float(size) - 0.5f)) % size + size) % size; };
        const int a = low(c[0]), b = low(c[1]), a1 = (a + 1) % size, b1 = (b + 1) % size;
        const size_t k = size_t(mode - 8);
        return {{color(a, b1, level)[k], color(a1, b1, level)[k], color(a1, b, level)[k], color(a, b, level)[k]}};
    }
    return color(place(c[0]), place(c[1]), level);
}

float Scene::varying(int location, int c, float px, float py) const {
    return real(mix(uint32_t(location * 4 + c + 500), seed)) + spread * (0.01f * float(c + 1) * (px - 0.5f) + 0.02f * float(c + 1) * (py - 0.5f));
}
uint32_t Scene::attribute(int location, int c, bool integer, bool is_signed) const {
    const uint32_t h = mix(uint32_t(location * 4 + c + 500), seed);
    return integer ? whole(h, is_signed) : as_bits(real(h));
}

uint32_t Scene::input(const gxm::Input& i, int c, unsigned pixel) const {
    const float px = float(x + int(pixel & 1)) + 0.5f, py = float(y + int(pixel >> 1)) + 0.5f;
    switch (i.kind) {
    case gxm::Input::VertexIndex: return vertex;
    case gxm::Input::InstanceIndex: return instance;
    case gxm::Input::FrontFacing: return front;
    case gxm::Input::FragCoord: return as_bits(c == 0 ? px : c == 1 ? py : c == 2 ? 0.25f : 1.0f);
    case gxm::Input::PointCoord: return as_bits(0.25f + 0.1f * float(c) + 0.01f * float(pixel & 1));
    default: return module.stage == Stage::Fragment ? as_bits(varying(i.location, c, px, py)) : attribute(i.location, c, i.integer, i.is_signed);
    }
}

vm::SpirvResult Scene::run() const {
    vm::SpirvInputs a;
    a.input = [&](const spirv::Module& m, spirv::Id v, unsigned pixel) {
        vm::Words w(size_t(m.words(m.pointee(v))));
        for (const gxm::Input& i : interface.inputs) for (int c = 0; c < 4; ++c) if (i.variable[c] == v) w.at(size_t(i.word[c])) = input(i, c, pixel);
        return w;
    };
    a.uniform = [&](int buffer, int offset) {
        const auto it = memory.find({buffer, offset / 4});
        if (it == memory.end()) throw Error("the uniform at " + std::to_string(offset) + " has no name");
        return it->second;
    };
    a.sample = texel;
    return vm::run(module, a);
}

} // namespace test
