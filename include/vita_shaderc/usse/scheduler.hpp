#pragma once

#include <string>

#include "vita_shaderc/usse/instruction.hpp"

namespace vsc::usse {

struct Dependency { int from, to, latency; };

// Dependencies between the instructions first..last-1 of a straight piece.
std::vector<Dependency> dependencies(const std::vector<Instruction>&, size_t first, size_t last);

// Lets helper pixels run everything that decides about a branch. They always
// run the branches themselves, and with a condition that an earlier program
// left behind they might never leave a loop.
void guide_helpers(std::vector<Instruction>&);

// Stops the helper pixels behind the last texture, derivative and branch. In a
// program that discards pixels they must not take part in the discard: with a
// texture read by the program in front of it this has stopped the GPU.
void release_helpers(std::vector<Instruction>&);

// Orders the instructions of every straight piece: reads of memory early,
// their users late, else the longest chain first.
void schedule(std::vector<Instruction>&);

// Inserts what the hardware asks for: waits in front of the first use of a
// result from memory, and marks that keep a thread running while an internal
// register is in use. Runs once, after schedule().
void finish(std::vector<Instruction>&);

// Checks the order; returns a description of the first problem or "".
std::string validate(const std::vector<Instruction>&);

} // namespace vsc::usse
