// Shaders whose results are checked, on the PC and on the Vita.
#pragma once

#include "vita_shaderc/compiler.hpp"

namespace test {

struct Shader { std::string group, name; vsc::Stage stage; std::string source; float tolerance; bool relaxed = false; };
const std::vector<Shader>& shaders();

} // namespace test
