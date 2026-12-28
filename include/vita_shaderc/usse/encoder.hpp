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

// Fills the lanes with -1 so that operand s of a wide instruction (not of form 2) can read them all.
bool complete_picks(Opcode, int s, int (&pick)[4], int lanes);

// One instruction that does the work of both. extra: words of internal registers
// that lose their content as well, one bit for each. Returns false if they do not fit.
bool may_pair(const Instruction&, const Instruction&); // quick test
bool encode_dual(const Instruction&, const Instruction&, uint64_t& word, int& extra);

} // namespace vsc::usse
