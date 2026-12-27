// GLSL to validated SPIR-V 1.0 (glslang) and the passes of SPIRV-Tools.
#pragma once

#include "vita_shaderc/compiler.hpp"

namespace vsc::spirv {

// Follows the conventions of Vulkan 1.0. Messages of glslang go to `messages`.
std::vector<uint32_t> compile(const std::string& source, const Options&, std::vector<std::string>& messages);

// For everything that uses glslang
std::string macros(const Options&);
void split_messages(const std::string& log, std::vector<std::string>& out);

void validate(const std::vector<uint32_t>&);

// Brings a module into the form that the backend translates: one function,
// local variables as SSA values, constants folded. `unroll` also removes loops
// whose length is known.
std::vector<uint32_t> prepare(const std::vector<uint32_t>&, bool optimize, bool unroll);

} // namespace vsc::spirv
