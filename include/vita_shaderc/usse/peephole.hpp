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
// Copies of a register to itself, which are left when the registers have their places, and branches around a branch
void drop_needless(std::vector<Instruction>&);
// Runs short branches without a jump, every instruction under the condition.
// Besides the time, this keeps the pixels of a quad together: an implicit
// texture read behind a branch that they left at different times can hang the GPU.
void remove_short_branches(std::vector<Instruction>&);
// Lets a texture write its 16-bit colour straight to the output of a pixel
// program, if the program only passes it on. Returns whether it did.
bool texture_to_output(std::vector<Instruction>&);
// Joins arithmetic with one and two numbers to instructions with up to four
// (widen.cpp). Runs behind the others and in front of the scheduler.
// steps: how long a straight piece is in the end. Then it tries more versions, also some that are longer at first.
// effort: how many versions it tries at most.
void widen(std::vector<Instruction>&, const std::function<size_t(const std::vector<Instruction>&)>& steps = {}, size_t effort = 400);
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
// Gives the temporaries new places in a finished program, so that it needs fewer.
// They may also use the first `primary` primary attributes after the last use of those.
int share_places(std::vector<Instruction>&, int primary);
// Joins two independent operations to one instruction (dual.cpp). Runs behind the scheduler.
void pair_up(std::vector<Instruction>&);
// schedule() and pair_up(), and then up to `effort` other orders for every piece (ordering.cpp)
void arrange(std::vector<Instruction>&, int effort);
// The opposite: arithmetic that needs no texel of its piece comes first, so that nothing interrupts it.
bool late_textures(std::vector<Instruction>&);
bool early_textures(std::vector<Instruction>&, int most_registers);

// Moves work that only the colour needs behind the end of discarded pixels.
void discard_early(std::vector<Instruction>&);

// Joins max(x, 0) with a test of the result.
void join_tests(std::vector<Instruction>&);

// Lets the last step write the colour with 16 bits itself. A texel that only this step
// needs is read with 16 bits, too. early: register of the texel that is there at the start,
// or -1; early_half tells that this one must come with 16 bits. May change the code even if it returns false.
bool output_steps(std::vector<Instruction>&, int early, bool& early_half);
// Writes the colour at the end of each way through the program, if that is short. The ways
// then meet at `label`, which must be new, and each can calculate its colour with 16 bits.
bool split_end(std::vector<Instruction>&, int label);

// Values between arithmetic with 16 and 32 bits go through internal registers, which
// saves the conversion (through_internal.cpp).
void through_internal(std::vector<Instruction>&);
// Operand s of c[at], which has several lanes, is one number that nobody else reads: it is
// calculated in an internal register, if one is free. Returns whether it did.
bool number_inside(std::vector<Instruction>& c, size_t at, int s);
// Loads operand s of c[at], a uniform vector, into an internal register first.
bool uniform_inside(std::vector<Instruction>& c, size_t at, int s);

// A dot product takes 16-bit numbers directly from their registers (transforms.cpp).
void half_dots(std::vector<Instruction>&);
// The square of a vector takes both operands from the internal register, if they are the same words (transforms.cpp).
void square_inside(std::vector<Instruction>&);
// Dot products that feed others or an output (transforms.cpp)
void shorten_transforms(std::vector<Instruction>&);
// Two copies of single words for one pair become one instruction. For the end: single copies fit into others.
void join_copies(std::vector<Instruction>&);
// The alpha 0 or 1 of a colour is written by the last step of the other lanes. value: of a uniform, if known
void join_alpha(std::vector<Instruction>&, const std::function<bool(Reg, float&)>& value);

// Joins the unpacking of 16-bit numbers with the load of an internal register.
void fold_unpacks(std::vector<Instruction>&);

} // namespace vsc::usse
