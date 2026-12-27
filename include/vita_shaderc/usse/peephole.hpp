// Small improvements of finished code, before it is scheduled.
#pragma once

#include <functional>
#include <bitset>
#include <vector>

#include "vita_shaderc/usse/instruction.hpp"

namespace vsc::usse {

// What is live behind every instruction
using Live = std::bitset<2056>;
std::vector<Live> liveness(const std::vector<Instruction>&, const std::vector<Effects>&);

// Removes instructions without a use, and copies: an instruction writes
// straight to the place its result is moved to.
void simplify(std::vector<Instruction>&);
// Runs short branches without a jump, every instruction under the condition.
// Besides the time, this keeps the pixels of a quad together: an implicit
// texture read behind a branch that they left at different times can hang the GPU.
void remove_short_branches(std::vector<Instruction>&);
// Lets a texture write its 16-bit colour straight to the output of a pixel
// program, if the program only passes it on. Returns whether it did.
bool texture_to_output(std::vector<Instruction>&);
// Joins arithmetic with one and two numbers to instructions with up to four
// (widen.cpp). Runs behind the others and in front of the scheduler.
void widen(std::vector<Instruction>&);
// Reads all textures of a straight piece first, into registers of their own, so
// that they do not interrupt the arithmetic. Pays only together with widen().
// Reads textures with 16-bit numbers and adds them up like that, if the colour
// of the pixel is nothing but a sum of texels with factors up to 1. No error grows
// then: each step adds at most 1/4096 of the largest texel. half_constant gives
// a register whose word holds the number in both halves. early: the first of four
// registers with a texel at the start, or -1; early_half: it must have 16 bits now.
bool half_sums(std::vector<Instruction>&, const std::function<Reg(float)>& half_constant, const std::function<bool(Reg, float&)>& value, int early, bool& early_half);
// Closes gaps between the temporaries. The fewer a program has, the more threads run.
void close_gaps(std::vector<Instruction>&);
bool early_textures(std::vector<Instruction>&, int most_registers);

} // namespace vsc::usse
