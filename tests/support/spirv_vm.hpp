// Executes SPIR-V directly. It shares nothing with the backend but the parser,
// and runs the module as it comes from the front end, so it is the reference
// for the generated code.
#pragma once

#include <array>
#include <functional>
#include <map>

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::vm {

using Words = std::vector<uint32_t>;

struct SpirvInputs {
    // Value of an input variable for a pixel of the quad
    std::function<Words(const spirv::Module&, spirv::Id variable, unsigned pixel)> input;
    // Word at a byte offset of a uniform buffer; push constants are number 14.
    std::function<uint32_t(int buffer, int offset)> uniform;
    // mode: 0 implicit, 1 bias, 2 lod
    std::function<std::array<float, 4>(int unit, const float* coord, int dims, int mode, const float* lod)> sample;
};
struct SpirvResult {
    std::string error;
    bool killed = false;
    std::map<spirv::Id, Words> outputs; // of pixel 0
};

SpirvResult run(const spirv::Module&, const SpirvInputs&);

} // namespace vsc::vm
