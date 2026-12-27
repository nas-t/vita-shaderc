#pragma once

#include "vita_shaderc/usse/instruction.hpp"

namespace vsc::usse {

constexpr uint64_t phase_last_word = 0xfa44070000000000ull;

// 64-bit word of an instruction. `offset` is the distance of a branch.
uint64_t encode(const Instruction&, int offset = 0);

// Encodes a program: resolves the labels, whose instructions disappear.
std::vector<uint64_t> encode(const std::vector<Instruction>&);

// Can operand s of a wide instruction read these lanes?
bool wide_operand(Opcode, int form, int s, const Operand&, int lanes);

} // namespace vsc::usse
