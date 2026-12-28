#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

// Rewrites arithmetic to fewer steps. Results may differ in the last bits.
// factors: also takes out common factors and multiplies single numbers first, which
// is less work, but may keep more values at a time. Returns whether anything changed.
bool simplify_algebra(Module&, bool factors);

// a && b and a || b without a branch, if b only compares. Before analyze_control_flow().
void join_conditions(Module&);

// Where rgb and alpha take the same step with values that lie together, one step does both.
bool join_alpha(Module&);

// In a block that ends with the choice to discard the pixel, calculates first what this
// choice needs. The rest, above all textures, can then move behind the discard.
void order_discards(Module&);

// Calculates single numbers that are only a part of the colour behind the rest of it.
void order_color(Module&);

} // namespace vsc::spirv
