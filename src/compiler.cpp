#include "vita_shaderc/compiler.hpp"

#include <algorithm>
#include <functional>
#include <tuple>

#include <spirv-tools/libspirv.hpp>

#include "vita_shaderc/backend/translator.hpp"
#include "vita_shaderc/gxp/writer.hpp"
#include "vita_shaderc/spirv/algebra.hpp"
#include "vita_shaderc/spirv/analyzer.hpp"
#include "vita_shaderc/spirv/es100.hpp"
#include "vita_shaderc/spirv/frontend.hpp"
#include "vita_shaderc/spirv/parser.hpp"

namespace vsc {
namespace {
// The steps, each of which counts four times, and three more for every texel with 32-bit numbers. Measured: nine of them for each pixel took 11 ms longer than with 16 bits.
size_t cost(const gxm::Metadata& p) {
    size_t n = p.expense;
    for (const uint64_t w : p.primary) if (w >> 59 == 28 && (w >> 46 & 3) == 3) n += 12;
    for (const gxm::Iterator& i : p.iterators) if (i.unit >= 0 && !i.half) n += 12;
    return n;
}

void translate(Result& r, const Options& o, Target target) {
    spirv::validate(r.spirv);
    const spirv::Module m = spirv::parse(r.spirv);
    if (target == Target::Spirv) return;
    if (target == Target::Analysis) { r.report = spirv::report(m, o.name); return; }
    r.optimized = spirv::prepare(r.spirv, o.optimize, true);
    // What pays depends on the shader, so the shortest of some translations wins.
    gxm::Metadata program;
    bool first = true;
    std::string problem_of_first;
    enum { None, Simple, Factors };
    std::vector<std::vector<uint32_t>> known; // else a translation would come out the same again
    // Fewer iterators are worth nothing if the program becomes longer.
    auto better = [&](const gxm::Metadata& x) {
        if (first || cost(x) != cost(program)) return first || cost(x) < cost(program);
        return std::tuple(x.primary.size(), x.secondary.size(), x.iterators.size()) < std::tuple(program.primary.size(), program.secondary.size(), program.iterators.size());
    };
    std::function<void()> other_order; // the best one again with textures between the inputs, for fewer iterators
    for (int variant = 0; variant < 24; ++variant) {
        const int algebra = Factors - variant % 6 / 2;
        const bool filters = variant % 12 >= 6, limits = variant >= 12;
        const bool join = !(variant & 1);
        if ((!o.optimize && (algebra || join)) || (limits && !algebra)) continue;
        spirv::Module p = spirv::parse(r.optimized);
        if (filters && (!o.optimize || !o.mediump || !o.half || !o.wide || !spirv::relax_filters(p))) continue;
        if (o.optimize) spirv::join_conditions(p);
        for (spirv::Function& f : p.functions) spirv::analyze_control_flow(f);
        if (algebra) { spirv::join_waves(p, limits); spirv::join_extremes(p); }
        if (algebra) spirv::simplify_algebra(p, algebra == Factors);
        if (join && (!o.mediump || !spirv::join_alpha(p))) continue;
        if (o.optimize) { spirv::order_discards(p); spirv::order_color(p); }
        std::vector<uint32_t> text{filters};
        auto add = [&](const spirv::Instruction& i) { text.insert(text.end(), {uint32_t(i.op), i.id, uint32_t(i.ops.size())}); text.insert(text.end(), i.ops.begin(), i.ops.end()); };
        for (const auto& c : p.constants) add(c.second);
        for (const spirv::Function& f : p.functions) for (const spirv::Block& b : f.blocks) for (const spirv::Instruction& i : b.code) add(i);
        if (std::find(known.begin(), known.end(), text) != known.end()) continue;
        known.push_back(std::move(text));
        const bool marked = p.stage == Stage::Fragment && std::any_of(p.decorations.begin(), p.decorations.end(), [](const auto& d) { return d.second.count(spv::DecorationRelaxedPrecision) != 0; });
        bool folds = true; // there are constant words
        for (int way = 0; way < 4; ++way) {
            const bool fold = !(way & 1);
            if (fold ? !o.optimize : o.optimize && !folds) continue;
            Options with = o;
            with.mediump = o.mediump && way < 2;
            if (way > 1 && (!o.mediump || !marked || filters)) continue;
            bool partners = true; // some numbers were put side by side, which does not always pay
            for (int time = 0; time < (partners ? 2 : 1); ++time) {
                if (o.quick && !first) break;
                bool now = !time, spread = o.quick;
                const bool side = now;
                try {
                    gxm::Metadata x = backend::translate(p, with, fold, fold ? &folds : nullptr, &now, &spread);
                    if (better(x)) {
                        program = std::move(x);
                        other_order = nullptr;
                        if (spread && !o.quick) other_order = [&better, &program, p, with, fold, side] {
                            bool numbers = side, between = true;
                            try {
                                gxm::Metadata y = backend::translate(p, with, fold, nullptr, &numbers, &between);
                                if (better(y)) program = std::move(y);
                            } catch (const Error&) {} // the first one is there
                        };
                    }
                    first = false;
                } catch (const Error& e) { problem_of_first = e.what(); }
                if (!time) partners = now;
            }
        }
    }
    if (first) throw Error(problem_of_first);
    if (other_order) other_order();
    for (const std::string& w : program.warnings) r.messages.push_back("warning: " + o.name + ": " + w);
    r.gxp = gxp::write(program);
    const std::string problem = gxp::validate(r.gxp);
    if (!problem.empty()) throw Error("internal error: GXP: " + problem);
}
} // namespace

Result compile_glsl(const std::string& source, const Options& o, Target target) {
    Result r;
    try {
        if (o.es100) {
            Options plain = o; // the macros are expanded
            plain.defines.clear();
            plain.relaxed = true;
            r.spirv = spirv::compile(spirv::translate_es100(source, o, r.messages), plain, r.messages);
        } else r.spirv = spirv::compile(source, o, r.messages);
        translate(r, o, target);
        r.ok = true;
    } catch (const std::exception& e) {
        r.messages.push_back("error: " + o.name + ": " + e.what());
        if (!o.es100 && r.spirv.empty())
            for (const char* w : {"#version 100", "attribute ", "varying ", "gl_FragColor"})
                if (source.find(w) != std::string::npos) { r.messages.push_back("note: " + o.name + ": this looks like GLSL ES 1.00, which needs the option --es100"); break; }
    }
    return r;
}
Result compile_spirv(const std::vector<uint32_t>& words, const Options& o, Target target) {
    Result r;
    r.spirv = words;
    try {
        translate(r, o, target);
        r.ok = true;
    } catch (const std::exception& e) { r.messages.push_back("error: " + o.name + ": " + e.what()); }
    return r;
}
std::string disassemble_spirv(const std::vector<uint32_t>& words) {
    std::string s;
    spvtools::SpirvTools(SPV_ENV_VULKAN_1_0).Disassemble(words, &s, SPV_BINARY_TO_TEXT_OPTION_FRIENDLY_NAMES | SPV_BINARY_TO_TEXT_OPTION_INDENT | SPV_BINARY_TO_TEXT_OPTION_NO_HEADER);
    return s;
}
std::vector<std::string> check_pair(const std::vector<uint8_t>& vertex, const std::vector<uint8_t>& fragment) { return gxp::check_pair(vertex, fragment); }
} // namespace vsc
