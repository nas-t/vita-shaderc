#include "vita_shaderc/compiler.hpp"

#include <algorithm>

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
    for (int algebra : {Factors, Simple, None}) {
        if (!o.optimize && algebra) continue;
        spirv::Module p = spirv::parse(r.optimized);
        for (spirv::Function& f : p.functions) spirv::analyze_control_flow(f);
        if (algebra) spirv::simplify_algebra(p, algebra == Factors);
        std::vector<uint32_t> text;
        auto add = [&](const spirv::Instruction& i) { text.insert(text.end(), {uint32_t(i.op), i.id, uint32_t(i.ops.size())}); text.insert(text.end(), i.ops.begin(), i.ops.end()); };
        for (const auto& c : p.constants) add(c.second);
        for (const spirv::Function& f : p.functions) for (const spirv::Block& b : f.blocks) for (const spirv::Instruction& i : b.code) add(i);
        if (std::find(known.begin(), known.end(), text) != known.end()) continue;
        known.push_back(std::move(text));
        bool folds = true; // there are constant words
        for (bool fold : {true, false}) {
            if (fold ? !o.optimize : o.optimize && !folds) continue;
            try {
                gxm::Metadata x = backend::translate(p, o, fold, fold ? &folds : nullptr);
                if (first || x.primary.size() < program.primary.size() || (x.primary.size() == program.primary.size() && x.secondary.size() < program.secondary.size())) program = std::move(x);
                first = false;
            } catch (const Error& e) { problem_of_first = e.what(); }
        }
    }
    if (first) throw Error(problem_of_first);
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
