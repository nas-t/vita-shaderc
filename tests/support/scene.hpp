// Inputs of the test shaders, the same for the interpreter, the software model
// and the Vita.
#pragma once

#include <array>
#include <map>

#include "spirv_vm.hpp"
#include "vita_shaderc/gxm/interface.hpp"
#include "vita_shaderc/gxm/uniforms.hpp"

namespace test {

float as_float(uint32_t);
uint32_t as_bits(float);

struct Scene {
    Scene(const std::vector<uint32_t>& spirv, uint32_t seed);

    vsc::spirv::Module module;
    vsc::gxm::Uniforms uniforms;
    vsc::gxm::Interface interface;
    uint32_t seed;
    int x = 0, y = 0;                                  // position of the quad
    std::map<std::pair<int, int>, uint32_t> memory;    // buffer and word
    unsigned vertex = 5, instance = 2;
    bool front = true;
    float spread = 1;                                  // difference between neighbours

    uint32_t input(const vsc::gxm::Input&, int component, unsigned pixel) const;
    float varying(int location, int component, float pixel_x, float pixel_y) const;
    uint32_t attribute(int location, int component, bool integer, bool is_signed) const;
    vsc::vm::SpirvResult run() const;
    // mode: 0 implicit, 1 bias, 2 level, 3 gradients, 8 + n component n of four texels
    static std::array<float, 4> texel(int unit, const float* c, int dims, int mode, const float* lod);
};

} // namespace test
