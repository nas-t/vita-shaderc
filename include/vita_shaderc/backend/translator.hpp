// SPIR-V to USSE, without a representation in between: every SPIR-V
// instruction becomes USSE instructions at once.
#pragma once

#include "vita_shaderc/gxm/metadata.hpp"

namespace vsc::backend {

// The module has one function with SSA values (spirv::prepare).
gxm::Metadata translate(const spirv::Module&, const Options&);

} // namespace vsc::backend
