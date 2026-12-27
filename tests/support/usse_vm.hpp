// Software model of the USSE instructions used by GXP programs.
//
// This is a test tool: it disassembles programs and executes them on given
// inputs, so that the output of the compiler can be checked numerically
// without a console. It is not part of the compiler library.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace vsc::vm {

struct Param {
    std::string name;
    unsigned category = 0, type = 0, components = 0, container = 0;
    unsigned semantic = 0, semantic_index = 0, array_size = 0;
    int resource = 0;
};

struct Program {
    std::vector<uint8_t> bytes;
    unsigned major = 0, minor = 0;
    uint32_t flags = 0, buffer_flags = 0, tex_flags[2]{};
    unsigned pa_count = 0, sa_count = 0, temp_count = 0, phase_count = 0;
    std::vector<uint64_t> primary, secondary;
    std::vector<Param> params;
    struct Literal { uint32_t reg; uint32_t bits; };
    std::vector<Literal> literals;
    struct Container { unsigned index, unknown, base_sa, size; };
    std::vector<Container> containers;
    struct Pair { unsigned resource, sa; };
    std::vector<Pair> dependent_samplers;
    struct UniformBuffer { unsigned reside, base_offset, base_value; };
    std::vector<UniformBuffer> uniform_buffers;
    std::vector<uint8_t> literal_buffer;
    struct Descriptor { uint32_t attribute, resource, size, component; };
    std::vector<Descriptor> descriptors;
    uint8_t varyings[32]{};
    uint64_t attrib_mask = 0;
    uint32_t vertex_outputs1 = 0, vertex_outputs2 = 0;
    int index_offset = 0, instance_offset = 0;
    unsigned output_start = 0, output_type = 0, output_components = 0;
    bool fragment() const { return flags & 1; }
};

bool parse(const uint8_t* data, size_t size, Program& out, std::string& error);
std::string disassemble(uint64_t word, bool secondary);
std::string dump(const Program&);

struct Vec4 { float v[4]; };

// Returns a texel for unit/coordinate. mode: 0 plain, 1 bias, 2 lod, 3 grad.
using Sampler = std::function<Vec4(unsigned unit, const float* coord, int dims, int mode, const float* lod)>;

struct Inputs {
    // Value of component c of element i of a parameter.
    std::function<float(const Param&, unsigned element, unsigned component)> value;
    // Interpolated value for a fragment iterator (0-9 TEXCOORD, 10 COLOR0,
    // 11 COLOR1, 12 FOG, 13 WPOS, 16 SPRITECOORD) in quad pixel p.
    std::function<Vec4(unsigned iterator, unsigned pixel)> iterator;
    Sampler sample;
    bool back_face = false;
    unsigned index = 0, instance = 0;
    // Fragment programs: the other three pixels lie outside of the triangle and only help. They
    // start with what the program before left behind: 1 all predicates false, 2 all true.
    int helpers = 0;
};

struct Result {
    std::string error;
    bool killed = false;
    bool has_depth = false;
    float depth = 0;
    std::map<std::string, std::vector<float>> values;
    unsigned executed = 0;
    bool special = false; // a result was not a number
    bool unset = false;   // read a register before it was written
};

Result run(const Program&, const Inputs&);

} // namespace vsc::vm
