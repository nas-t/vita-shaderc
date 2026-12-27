// Uniform buffers and textures as GXM sees them.
//
// The push constants (or, with relaxed rules, the plain uniforms) are the
// default uniform buffer. A uniform block with binding n is uniform buffer n,
// a sampler with binding n is texture unit n. Offsets stay as SPIR-V has them.
#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::gxm {

using spirv::Id;

enum class Scalar : uint8_t { Float, Half, Uint = 3, Int = 4 }; // numbers of the GXP format

constexpr int default_buffer = 14; // its number in the GXP format
constexpr int max_buffers = 14, max_textures = 16;

// Vectors with an equal distance: a scalar, a vector, a matrix or an array of these
struct Uniform {
    std::string name;
    Scalar type = Scalar::Float;
    int components = 1, elements = 1;
    int word = 0;
    int buffer = default_buffer;
};

struct Buffer { Id variable = 0; int number = 0; int words = 0; std::string name; };
struct Texture { Id variable = 0; int unit = 0; bool cube = false; std::string name; };

struct Uniforms {
    std::vector<Uniform> members;
    std::vector<Buffer> buffers;
    std::vector<Texture> textures;
    const Buffer* buffer(Id variable) const;
    const Texture* texture(Id variable) const;
};

Uniforms map_uniforms(const spirv::Module&);

} // namespace vsc::gxm
