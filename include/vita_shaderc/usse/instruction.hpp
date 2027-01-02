// Native instructions with allocated registers, before their encoding.
#pragma once

#include <vector>

#include "vita_shaderc/usse/register.hpp"

namespace vsc::usse {

enum class Opcode : uint8_t {
    // one or two lanes of a register pair
    Mad, Mul, Add, Frc, Dsx, Dsy, Min, Max, // Frc: a - floor(b)
    MovPair, Cmov,                          // Cmov: (a test 0) ? b : c
    // one register
    Rcp, Rsq, Log, Exp, // pick[0] of an internal operand is its word
    Mov,
    And, Or, Xor, Shl, Shr, Asr,
    Imad,       // a * (low half of b) + c; imm = 1: a * (high half of b, in place) + c
    Imad16,     // low halves of a and b, c has 32 bits
    Unpack,     // one part of a word to float
    Pack,       // float to one part of a word, the others stay; mask = 3: a and b to both halves
    // four lanes
    LoadInternal, // up to four words from two pairs to an internal register
    Dot,          // a: four words, b: internal register; mask: lane of an internal result
    PackHalf,     // two pairs to four half precision numbers in two words
    Dual,         // the two instructions in `both` at the same time
    // memory
    Sample, Fetch, Wait,
    // predicates and control
    Test, TestBits, TestLess, TestFace,
    Branch, Label, Kill, Depth, PhaseFirst, PhaseLast, Nop, NopEnd, Emit
};

enum class Test : uint8_t { Eq, Ne, Lt, Le, Ge }; // Ge: only the sign counts, for whole numbers
enum class Part : uint8_t { U8, S8, U16, S16, F16 };

// Lanes of an operand: which half of the pair goes to the first and second lane
enum class Lanes : uint8_t { XX, YY, XY, YX };

struct Operand {
    Reg r;                 // for pairs the even register
    Lanes lanes = Lanes::XX;
    bool neg = false, abs = false;
    uint8_t pick[4] = {0, 1, 2, 3}; // wide instructions: the word for each lane. In the first operand of all but Mad
                                    // also a number: 4 = 0, 5 = 1, 6 = 2, 7 = 0.5. In the second one 4 stands for
                                    // the third and fourth word of a register that is not internal: they read as 0
};

struct Instruction {
    Opcode op = Opcode::Nop;
    Reg d;                 // for pairs the even register
    uint8_t mask = 1;      // lanes of a pair or parts that are written
    Operand s[3];
    uint8_t sel[4] = {0, 0, 0, 0}; // LoadInternal, PackHalf: word of pair 0 or 1; Dot: word of a
    Test test = Test::Ne;
    Part part = Part::U16;
    int wide = 0;          // Mad to Max with up to four lanes; more than two only to an internal register. 2: the form of
                           // Mad where b is anywhere and the others in internal registers
    int predicate = 0;     // 0 always, 1 to 3: p0 to p2, 5 and 6: not p0 and not p1
    int imm = 0;           // Unpack, Pack: part; bit operations: value of b if it is immediate; Label, Branch: label; Fetch: words; Dual: words of internal
                           // registers that are lost, four bits each
    int dims = 0;          // Sample: coordinates; Dot: components
    int lod = 0;           // Sample: 0 implicit, 1 bias, 2 explicit, 3 gradients (x and y of both in four words)
    bool reversed = false; // Test with two operands: tests b - a in place of a - b
    bool half = false;     // Sample, MovPair, wide Mad, Mul and Add: four 16-bit numbers in two words
    bool keep = false;     // wide with 16-bit numbers: the lanes that are not written hold something
    bool one = false;      // Dot with four lanes: the fourth word of b is 1, whatever the register holds
    int clip = 0;          // Dot: 1 + number of the clip plane whose distance the result is. The hardware clips with
                           // what such an instruction calculates, a value written to the output in another way does nothing
    bool gather = false;   // Sample: the four texels a filter would mix, one behind the other
    bool is_signed = false, inverted = false;
    bool helpers = true;   // also for pixels that only help with derivatives
    int group = 0;          // instructions that came from the same operation with vectors, 0: unknown
    bool secondary = false; // part of the secondary program
    bool apart = false;     // Branch: the pixels of a quad may take different ways
    bool no_switch = false; // no change of the thread behind the next instruction
    Reg larger;             // Test: tests the larger one of both operands and also writes it here; the other word of the pair gets the larger one of its words
    std::vector<Instruction> both;
};

// Registers an instruction reads and writes, as unique numbers. Constants and
// shared registers that a primary program cannot write are left out.
struct Effects {
    std::vector<int> reads, writes;
};
Effects effects(const Instruction&);
int unit(Reg, int component = 0);

bool is_memory(Opcode);       // finishes later, needs a Wait before its result is used
bool ends_block(Opcode);      // nothing moves across it
size_t work(const std::vector<Instruction>&);  // instructions that take time: empty ones and waits do not (measured)
// For comparing versions of a program: without branches back, the longest way counts three times and
// the whole program once, otherwise the whole counts four times.
size_t expense(const std::vector<Instruction>&);
bool can_forbid_switch(Opcode);

} // namespace vsc::usse
