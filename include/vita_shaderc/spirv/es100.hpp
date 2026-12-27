// GLSL ES 1.00 (OpenGL ES 2.0, WebGL 1) as GLSL 450.
#pragma once

#include "vita_shaderc/compiler.hpp"

namespace vsc::spirv {

// Checks the source with the rules of GLSL ES 1.00 and writes the same shader in GLSL 450.
// Lines keep their numbers. The result needs `relaxed`, and no macros are left in it.
std::string translate_es100(const std::string& source, const Options&, std::vector<std::string>& messages);

} // namespace vsc::spirv
