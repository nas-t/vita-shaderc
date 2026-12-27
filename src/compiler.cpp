#include "vita_shaderc/compiler.hpp"

#include <spirv-tools/libspirv.hpp>

#include "vita_shaderc/backend/translator.hpp"
#include "vita_shaderc/gxp/writer.hpp"
#include "vita_shaderc/spirv/analyzer.hpp"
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
    spirv::Module p = spirv::parse(r.optimized);
    for (spirv::Function& f : p.functions) spirv::analyze_control_flow(f);
    const gxm::Metadata program = backend::translate(p, o);
    for (const std::string& w : program.warnings) r.messages.push_back("warning: " + o.name + ": " + w);
    r.gxp = gxp::write(program);
    const std::string problem = gxp::validate(r.gxp);
    if (!problem.empty()) throw Error("internal error: GXP: " + problem);
}
} // namespace

Result compile_glsl(const std::string& source, const Options& o, Target target) {
    Result r;
    try {
        r.spirv = spirv::compile(source, o, r.messages);
        translate(r, o, target);
        r.ok = true;
    } catch (const std::exception& e) { r.messages.push_back("error: " + o.name + ": " + e.what()); }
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
