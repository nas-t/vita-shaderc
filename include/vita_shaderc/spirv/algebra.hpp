#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

// Rewrites arithmetic to fewer steps. Results may differ in the last bits.
// factors: also takes out common factors and multiplies single numbers first, which
// is less work, but may keep more values at a time. Returns whether anything changed.
bool simplify_algebra(Module&, bool factors);

} // namespace vsc::spirv
