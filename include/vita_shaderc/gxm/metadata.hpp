// Everything a GXP file says about a program besides its code.
#pragma once

#include "vita_shaderc/gxm/interface.hpp"
#include "vita_shaderc/gxm/uniforms.hpp"

namespace vsc::gxm {

// What the hardware puts into the primary attributes before a fragment
// program starts: an interpolated input, a texture read with it, or both.
struct Iterator {
    int input = -1;        // index in Interface::inputs
    int components = 0;
    int unit = -1;         // texture unit
    int coordinates = -1;  // input
    bool cube = false;
    bool half = false;     // the texture gives four numbers with 16 bits, not 32
};

struct Metadata {
    Stage stage = Stage::Vertex;
    Interface interface;
    Uniforms uniforms;
    std::vector<uint64_t> primary, secondary;
    int primary_attributes = 0, secondary_attributes = 0, temporaries = 0;
    int phases = 1;
    size_t expense = 0;                              // of the steps, see usse::expense()

    int register_words = 0;                          // of the default buffer, from its start
    std::vector<int> buffers;                        // used from memory, the position is the word in the data
    int data_base = 0, data_words = 0;               // addresses, literals and samplers in secondary attributes
    std::vector<std::pair<int, uint32_t>> literals;  // word in the data and value
    std::vector<std::pair<int, int>> samplers;       // unit and word in the data

    std::vector<int> input_register;                 // per input or -1
    std::vector<int> input_components;               // that are read
    std::vector<Iterator> iterators;
    std::vector<int> output_register;                // per output of a vertex program or -1
    std::vector<char> output_used;
    int output_words = 0;
    std::vector<std::string> warnings;
    bool discards = false, writes_depth = false, branches = false;
};

} // namespace vsc::gxm
