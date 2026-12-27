#pragma once

#include <functional>

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

// Builds the tables of a valid module. Throws Error for binaries that are
// broken or that no Vita program can come from.
Module parse(const std::vector<uint32_t>& words);

// Calls f(id, operand index) for every operand that is an id of a value or
// label. Literals are left out.
void for_each_id(const Instruction&, const std::function<void(Id, size_t)>& f);

} // namespace vsc::spirv
