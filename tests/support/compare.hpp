// Compiles a shader and runs it twice: as SPIR-V and as GXP.
#pragma once

#include "scene.hpp"
#include "usse_vm.hpp"
#include "vita_shaderc/compiler.hpp"

namespace test {

struct Run {
    vsc::Options options;
    float tolerance = 2e-3f;
    unsigned seeds = 6;
};
// Runs a GXP program in the software model with the inputs of the scene.
// helpers: see vm::Inputs
vsc::vm::Result model(const vsc::vm::Program&, const Scene&, int helpers = 0);
// Empty if both give the same results, else what is different.
std::string compare(const std::string& glsl, vsc::Stage, const Run& = {});

} // namespace test
