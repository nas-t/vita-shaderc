#include "compare.hpp"

#include <cmath>
#include <sstream>

#include "scene.hpp"
#include "usse_vm.hpp"

namespace test {
using namespace vsc;

namespace {
uint32_t memory_word(const Scene& s, int buffer, int word) {
    const auto it = s.memory.find({buffer, word});
    return it == s.memory.end() ? 0 : it->second;
}
} // namespace

vm::Result model(const vm::Program& p, const Scene& scene, int helpers) {
    vm::Inputs b;
    b.helpers = helpers;
    b.value = [&](const vm::Param& q, unsigned e, unsigned c) -> float {
        if (q.category == 0) {
            for (const gxm::Input& i : scene.interface.inputs) if (i.name == q.name) return as_float(scene.input(i, int(c), 0));
            return 0;
        }
        const unsigned stride = q.components >= 3 ? 4 : q.components;
        const uint32_t w = memory_word(scene, int(q.container), q.resource + int(e * stride + c));
        return q.type == 0 ? as_float(w) : q.type == 4 ? float(int32_t(w)) : float(w);
    };
    b.iterator = [&](unsigned it, unsigned pixel) {
        vm::Vec4 v{};
        for (const gxm::Input& i : scene.interface.inputs) {
            const unsigned n = i.kind == gxm::Input::FragCoord ? 13 : i.kind == gxm::Input::PointCoord ? 16 : i.kind == gxm::Input::Location ? unsigned(i.location) : 99;
            if (n == it) for (int c = 0; c < 4; ++c) v.v[c] = as_float(scene.input(i, c, pixel));
        }
        return v;
    };
    b.sample = [&](unsigned unit, const float* c, int dims, int mode, const float* lod) { const float zero = 0; const auto t = Scene::texel(int(unit), c, dims, mode, lod ? lod : &zero); return vm::Vec4{{t[0], t[1], t[2], t[3]}}; };
    b.index = scene.vertex;
    b.instance = scene.instance;
    b.back_face = !scene.front;
    return vm::run(p, b);
}

std::string compare(const std::string& glsl, Stage stage, const Run& run) {
    Options o = run.options;
    o.stage = stage;
    const Result r = compile_glsl(glsl, o);
    std::string messages;
    for (const std::string& m : r.messages) messages += m + "\n";
    if (!r.ok) return messages;
    vm::Program p;
    std::string error;
    if (!vm::parse(r.gxp.data(), r.gxp.size(), p, error)) return "GXP: " + error;
    // Scenes that discard the pixel say nothing about its colour, so there are more of them then.
    for (uint32_t seed = 0, seen = 0; seen < run.seeds && seed < 40 * run.seeds; ++seed) {
        Scene scene(r.spirv, seed);
        scene.front = seed & 1;
        if (seed >= 3) scene.spread = 40; // the pixels of a quad take different ways
        const gxm::Interface& interface = scene.interface;
        const vm::SpirvResult x = scene.run();
        if (!x.error.empty()) return x.error;

        const vm::Result y = model(p, scene);
        std::ostringstream s;
        s << "seed " << seed << ": ";
        if (!y.error.empty()) return s.str() + y.error;
        if (x.killed != y.killed) return s.str() + (x.killed ? "the pixel should be discarded" : "the pixel should not be discarded");
        // At the edge of a triangle the result must be the same.
        for (int helpers = 1; stage == Stage::Fragment && helpers < 3; ++helpers) {
            const vm::Result z = model(p, scene, helpers);
            if (!z.error.empty()) return s.str() + "at the edge of a triangle: " + z.error;
            bool same = z.killed == y.killed && z.values.size() == y.values.size();
            for (const auto& [name, v] : y.values) {
                const auto it = z.values.find(name);
                same = same && it != z.values.end() && (y.killed || std::equal(v.begin(), v.end(), it->second.begin(), it->second.end(), [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); }));
            }
            if (!same) return s.str() + "at the edge of a triangle the result is different";
        }
        if (x.killed) continue;
        ++seen;
        if (y.unset) return s.str() + "the program reads a register that nothing has written";
        for (const gxm::Output& q : interface.outputs) {
            std::vector<float> have;
            if (q.kind == gxm::Output::Depth) have = {y.depth};
            else {
                const std::string name = q.kind == gxm::Output::Position ? "position" : q.kind == gxm::Output::Color ? "color" : q.kind == gxm::Output::PointSize ? "psize"
                                         : (q.kind == gxm::Output::Clip ? "clip" : "texcoord") + std::to_string(q.location);
                const auto it = y.values.find(name);
                if (it == y.values.end()) {
                    if (q.kind == gxm::Output::PointSize || q.kind == gxm::Output::Clip) continue; // not written
                    return s.str() + "there is no " + name;
                }
                have = it->second;
            }
            for (int c = 0; c < q.components; ++c) {
                if (!q.variable[c]) continue;
                const float want = as_float(x.outputs.at(q.variable[c]).at(size_t(q.word[c]))), is = have.at(size_t(c));
                if (std::isnan(want) && std::isnan(is)) continue;
                if (want == is || std::fabs(want - is) <= run.tolerance * std::fmax(1.0f, std::fabs(want))) continue;
                s << (q.name.empty() ? "output" : q.name) << "[" << c << "] is " << is << " and should be " << want;
                return s.str();
            }
        }
    }
    return "";
}

} // namespace test
