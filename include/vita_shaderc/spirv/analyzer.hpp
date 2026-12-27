// Control flow, use of values and the report about a module.
#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

// Fills in the edges between the blocks and their dominators, and sorts the
// blocks: a block comes after its dominator, the blocks of a loop are
// neighbours and a merge block follows its construct.
void analyze_control_flow(Function&);
bool dominates(const Function&, int a, int b);

struct Loop { int header = 0, last = 0; }; // indices of blocks, both inclusive
std::vector<Loop> loops(const Function&);

// Blocks that not all four pixels of a quad may run together, because a
// condition differs from pixel to pixel. Derivatives and textures with an
// automatic level need the whole quad there: GLSL leaves their result open,
// and the GPU of the Vita would wait forever for the other pixels.
std::vector<char> divergent_blocks(const Module&, const Function&);
// A block that does nothing but discard, right behind a condition
bool only_discards(const Block&);

// Can the backend translate this operation?
bool supported(const Module&, const Instruction&, std::string& reason);

// Problems of the whole module, empty if there are none.
std::vector<std::string> unsupported(const Module&);

std::string report(const Module&, const std::string& name);

} // namespace vsc::spirv
