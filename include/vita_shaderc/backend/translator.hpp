// SPIR-V to USSE, without a representation in between: every SPIR-V
// instruction becomes USSE instructions at once.
#pragma once

#include "vita_shaderc/gxm/metadata.hpp"

namespace vsc::backend {

// The module has one function with SSA values (spirv::prepare).
// fold: words of vectors that are constant are calculated here. Usually shorter, but
// the rest of the vector may no longer fit into one instruction.
// folds: whether there were such words.
// `spread` allows early textures between the inputs and says afterwards if that matters.
gxm::Metadata translate(const spirv::Module&, const Options&, bool fold, bool* folds = nullptr, bool* partners = nullptr, bool* spread = nullptr);

} // namespace vsc::backend
