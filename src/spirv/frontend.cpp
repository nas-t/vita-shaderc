#include "vita_shaderc/spirv/frontend.hpp"

#include <algorithm>

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <spirv-tools/libspirv.hpp>
#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/spirv.hpp>

namespace vsc::spirv {
namespace {

struct Messages {
    std::string errors;
    spvtools::MessageConsumer consumer() {
        return [this](spv_message_level_t level, const char*, const spv_position_t& at, const char* text) {
            if (level <= SPV_MSG_ERROR) errors += (errors.empty() ? "" : "\n") + std::string(text) + (at.index ? " (word " + std::to_string(at.index) + ")" : "");
        };
    }
};

} // namespace

void split_messages(const std::string& log, std::vector<std::string>& out) {
    size_t at = 0;
    while (at < log.size()) {
        size_t end = log.find('\n', at);
        if (end == std::string::npos) end = log.size();
        std::string line = log.substr(at, end - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) out.push_back(line);
        at = end + 1;
    }
}

std::string macros(const Options& o) {
    static const bool ready = glslang::InitializeProcess(); // std::call_once needs threads, which not every platform links
    (void)ready;
    std::string r = "#define VITA 1\n";
    for (const std::string& d : o.defines) {
        const size_t eq = d.find('=');
        r += "#define " + d.substr(0, eq) + " " + (eq == std::string::npos ? "1" : d.substr(eq + 1)) + "\n";
    }
    return r;
}

std::vector<uint32_t> compile(const std::string& source, const Options& o, std::vector<std::string>& messages) {
    if (o.stage == Stage::Unknown) throw Error("the shader stage is not known");
    const EShLanguage stage = o.stage == Stage::Vertex ? EShLangVertex : EShLangFragment;
    glslang::TShader shader(stage);
    const char* text = source.c_str();
    const int length = int(source.size());
    const char* name = o.name.c_str();
    shader.setStringsWithLengthsAndNames(&text, &length, &name, 1);
    const std::string preamble = macros(o);
    shader.setPreamble(preamble.c_str());
    shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    if (o.relaxed) {
        shader.setEnvInputVulkanRulesRelaxed();
        shader.setAutoMapLocations(true);
        shader.setAutoMapBindings(true);
        shader.setGlobalUniformBlockName("defaultUniforms");
        shader.setGlobalUniformSet(0);
        shader.setGlobalUniformBinding(14);
    }
    const EShMessages rules = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
    const bool parsed = shader.parse(GetDefaultResources(), 450, false, rules);
    split_messages(shader.getInfoLog(), messages);
    if (!parsed) throw Error("GLSL: the shader has errors");
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(rules) || (o.relaxed && !program.mapIO())) {
        split_messages(program.getInfoLog(), messages);
        throw Error("GLSL: the shader has errors");
    }
    std::vector<uint32_t> words;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    options.validate = false;
    glslang::GlslangToSpv(*program.getIntermediate(stage), words, &options);
    return words;
}

void validate(const std::vector<uint32_t>& words) {
    Messages m;
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_0);
    tools.SetMessageConsumer(m.consumer());
    if (!tools.Validate(words)) throw Error("SPIR-V is not valid: " + m.errors);
}

std::vector<uint32_t> prepare(const std::vector<uint32_t>& input, bool optimize, bool unroll) {
    std::vector<uint32_t> words = input;
    Messages m;
    auto run = [&](const std::vector<spvtools::Optimizer::PassToken (*)()>& passes, auto more) {
        spvtools::Optimizer opt(SPV_ENV_VULKAN_1_0);
        opt.SetMessageConsumer(m.consumer());
        for (auto p : passes) opt.RegisterPass(p());
        more(opt);
        spvtools::OptimizerOptions options;
        options.set_run_validator(false);
        std::vector<uint32_t> out;
        if (!opt.Run(words.data(), words.size(), &out, options)) throw Error("SPIRV-Tools cannot prepare the shader: " + m.errors);
        words = std::move(out);
    };
    using namespace spvtools;
    // One function and SSA values are required by the backend.
    run({CreateFreezeSpecConstantValuePass, CreateFoldSpecConstantOpAndCompositePass, CreateMergeReturnPass, CreateInlineExhaustivePass,
         CreateEliminateDeadFunctionsPass, CreatePrivateToLocalPass}, [](Optimizer& o) {
        o.RegisterPass(CreateScalarReplacementPass(0));
        o.RegisterPass(CreateLocalAccessChainConvertPass());
        o.RegisterPass(CreateLocalSingleBlockLoadStoreElimPass());
        o.RegisterPass(CreateLocalSingleStoreElimPass());
        o.RegisterPass(CreateSSARewritePass());
        o.RegisterPass(CreateCCPPass());
        o.RegisterPass(CreateDeadBranchElimPass());
        o.RegisterPass(CreateAggressiveDCEPass(true));
    });
    if (unroll) {
        // The pass only touches loops that ask for it.
        for (size_t k = 5; k < words.size() && words[k] >> 16; k += words[k] >> 16)
            if ((words[k] & 0xffff) == uint32_t(spv::OpLoopMerge) && !(words[k + 3] & spv::LoopControlDontUnrollMask)) words[k + 3] = spv::LoopControlUnrollMask;
        run({}, [](Optimizer& o) {
            o.RegisterPass(CreateLoopUnrollPass(true));
            o.RegisterPass(CreateCCPPass());
            o.RegisterPass(CreateDeadBranchElimPass());
            // Arrays may only have constant indices now.
            o.RegisterPass(CreateSimplificationPass());
            o.RegisterPass(CreateScalarReplacementPass(0));
            o.RegisterPass(CreateLocalAccessChainConvertPass());
            o.RegisterPass(CreateSSARewritePass());
            o.RegisterPass(CreateAggressiveDCEPass(true));
        });
    }
    if (optimize)
        run({CreateCopyPropagateArraysPass, CreateSimplificationPass, CreateDeadBranchElimPass, CreateBlockMergePass, CreateIfConversionPass,
             CreateSimplificationPass, CreateLocalRedundancyEliminationPass, CreateRedundancyEliminationPass, CreateVectorDCEPass,
             CreateDeadInsertElimPass, CreateSimplificationPass, CreateLoopInvariantCodeMotionPass, CreateCFGCleanupPass},
            [](Optimizer& o) { o.RegisterPass(CreateAggressiveDCEPass(true)); });
    validate(words);
    return words;
}

} // namespace vsc::spirv
