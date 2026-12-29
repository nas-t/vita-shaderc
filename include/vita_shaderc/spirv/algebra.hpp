#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

// Rewrites arithmetic to fewer steps. Results may differ in the last bits.
// factors: also takes out common factors and multiplies single numbers first, which
// is less work, but may keep more values at a time. Returns whether anything changed.
bool simplify_algebra(Module&, bool factors);

// a && b and a || b without a branch, if b only compares. Before analyze_control_flow().
void join_conditions(Module&);

// Marks sums of texels, whose factors are constants of at most 1, and choices between
// them as mediump, and texels that only lead there. Each step then adds at most
// 1/4096 of the largest texel. Returns whether anything is new.
bool relax_filters(Module&);

// The least and the largest of four or more numbers: two pairs at a time.
void join_extremes(Module&);

// Sines and cosines that do not need each other are calculated in one vector, smoothstep
// with limits that are the same for all pixels as well. The scale and the offset of its
// first step are uniforms then. limits: also pairs of max, min and clamp with constants.
void join_waves(Module&, bool limits);

// Where rgb and alpha take the same step with values that lie together, one step does both.
bool join_alpha(Module&);

// In a block that ends with the choice to discard the pixel, calculates first what this
// choice needs. The rest, above all textures, can then move behind the discard.
void order_discards(Module&);

// Calculates single numbers that are only a part of the colour behind the rest of it.
void order_color(Module&);

} // namespace vsc::spirv
