#pragma once

#include "vita_shaderc/gxm/metadata.hpp"

namespace vsc::gxp {

std::vector<uint8_t> write(const gxm::Metadata&);

// Checks counts and offsets of a file; returns the first problem or "".
std::string validate(const std::vector<uint8_t>&);

// Inputs of the fragment program that the vertex program does not write
std::vector<std::string> check_pair(const std::vector<uint8_t>& vertex, const std::vector<uint8_t>& fragment);

} // namespace vsc::gxp
