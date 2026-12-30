// Writes USSE instructions for operations on small vectors.
//
// Arithmetic works on register pairs, so two components share an instruction
// if their operands lie next to each other as well.
#pragma once

#include <array>
#include <functional>
#include <map>

#include "vita_shaderc/usse/allocator.hpp"
#include "vita_shaderc/usse/instruction.hpp"

namespace vsc::backend {

using usse::Bank;
using usse::Opcode;
using usse::Reg;
using usse::Test;
using usse::Part;

// One 32-bit operand: a register or a constant that gets its place later.
struct Src {
    Reg r;
    bool neg = false, abs = false;
    bool constant = false;
    uint32_t bits = 0;
    static Src reg(Reg x) { Src s; s.r = x; return s; }
    static Src number(float);
    static Src raw(uint32_t);
    bool plain() const { return !neg && !abs; }
    bool operator==(const Src& o) const { return r == o.r && neg == o.neg && abs == o.abs && constant == o.constant && bits == o.bits; }
};
using Vec = std::vector<Src>;
using Regs = std::vector<Reg>;

Vec negate(Vec);
Vec magnitude(Vec);
Vec registers(const Regs&);

// The value of a condition, tested where it is used
struct Condition {
    // Float: (a test 0) or (a test b), Equal: a == b, Less: a < b for integers, All: all conditions of the list
    enum Kind : uint8_t { Fixed, Float, Equal, Less, All } kind = Fixed;
    bool value = false;              // Fixed
    bool inverted = false;
    Test test = Test::Ne;
    Src a, b;
    bool is_signed = false;
    bool two = false;                // Float: there is a b
    std::vector<Condition> list;     // All: none of them is of this kind
    bool operator==(const Condition& o) const {
        return kind == o.kind && inverted == o.inverted && test == o.test && a == o.a && b == o.b && value == o.value && is_signed == o.is_signed && two == o.two && list == o.list;
    }
};

uint32_t half_bits(float); // the nearest number with 16 bits

class Emitter {
public:
    // Constants, buffer addresses and samplers in the secondary attributes
    struct Data {
        int base = 0, used = 0, reserved = 0;
        std::map<uint32_t, int> single;
        std::map<std::pair<uint32_t, uint32_t>, int> pairs;
        std::vector<std::pair<int, uint32_t>> literals; // word and value
        std::vector<std::pair<int, int>> samplers;      // unit and word
        std::vector<int> gaps;
    };
    Data data;
    usse::RegisterFile file;
    std::vector<usse::Instruction>* code = nullptr;
    bool secondary = false;   // write the secondary program
    std::vector<usse::Instruction>* uniform_code = nullptr; // where uniform_pair may add something
    bool helpers = false;     // derivatives are needed

    void emit(usse::Instruction);
    int new_label() { return labels++; }
    void label(int);
    void branch(int predicate, int label);
    int group = 0;      // number of the current operation with vectors
    bool apart = false; // the pixels of a quad may take different ways behind this block

    // Registers until release_scratch(); more than one start at an even number.
    Regs scratch(int count, int parity = -1);
    Regs row(int count, int parity = -1); // the same, but all of them are neighbours
    void release_scratch();
    void forget_internal() { held.clear(); } // at the start of another program
    // Scratch registers with the same halves of pairs as d
    Regs like(const Regs& d);

    Vec splat(float v, size_t n) const { return Vec(n, Src::number(v)); }

    // Results go to d if it is given, else to scratch registers.
    Vec alu(Opcode, const Vec& a, const Vec& b, const Regs* d = nullptr);
    Vec add(const Vec& a, const Vec& b, const Regs* d = nullptr) { return alu(Opcode::Add, a, b, d); }
    Vec sub(const Vec& a, const Vec& b, const Regs* d = nullptr) { return alu(Opcode::Add, a, negate(b), d); }
    Vec mul(const Vec& a, const Vec& b, const Regs* d = nullptr) { return alu(Opcode::Mul, a, b, d); }
    Vec mad(const Vec& a, const Vec& b, const Vec& c, const Regs* d = nullptr);
    Vec floor(const Vec& a) { return negate(alu(Opcode::Frc, splat(0, a.size()), a)); } // may give -0
    Vec scalar(Opcode, const Vec& a, const Regs* d = nullptr); // Rcp, Rsq, Log, Exp
    Vec sqrt(const Vec& a, const Regs* d = nullptr) { return scalar(Opcode::Rcp, scalar(Opcode::Rsq, a), d); }
    Src dot(const Vec& a, const Vec& b, const Reg* d = nullptr, int clip = 0); // clip: see usse::Instruction, not with two lanes
    // (t test 0) ? x : y
    Vec select(Test, const Vec& t, const Vec& x, const Vec& y, const Regs* d = nullptr);
    Vec select(const std::vector<Condition>&, const Vec& x, const Vec& y, const Regs* d = nullptr);

    void move(const Regs& d, const Vec& s, int predicate = 0);   // not in parallel
    void parallel_move(std::vector<std::pair<Reg, Src>> moves);
    Vec plain(const Vec&);                                       // without signs
    Src placed(const Src&, int parity = -1);                     // in a register that every instruction can read

    // Integers and bits
    Src bits(Opcode, const Src& a, const Src& b, const Reg* d = nullptr);
    Src integer_mad(const Src& a, const Src& b, const Src& c, bool negate_b = false, bool negate_c = false, const Reg* d = nullptr);
    Src integer_add(const Src& a, const Src& b, const Reg* d = nullptr);
    Src integer_sub(const Src& a, const Src& b, const Reg* d = nullptr);
    Src to_float(const Src&, bool is_signed, const Reg* d = nullptr);
    Src to_integer(const Src&, const Reg* d = nullptr);          // of a number without a fraction
    Src unpack(const Src&, Part, int part, const Reg* d = nullptr);
    void unpack_pair(Reg d, Reg s);                               // two 16-bit floats
    void half_step(usse::Opcode, Reg d, Reg a, float k, Reg b);   // d = a * k + b, four 16-bit floats
    void pack(Reg d, const Src&, Part, int part);

    // Sets a predicate (0 to 3) to a condition; with `only_if` it stays false where it is false.
    void predicate(int p, const Condition&, bool inverted = false, bool only_if = false);

    void load_internal(int i, const Regs&);
    void pack_half(Reg d, const Vec&);
    Reg literal(uint32_t bits);
    Reg sampler(int unit);
    int data_word(int count, int align);
    // Two operands in one pair of registers, if that is possible
    struct Pair { Reg r; usse::Lanes lanes = usse::Lanes::XX; bool neg = false, abs = false; };
    bool pair(const Src* s, int count, Pair&, bool signs);
    bool uniform_pair(const Src*, Pair&);
    std::map<std::array<uint64_t, 2>, Reg> uniform_pairs;
    // The secondary program calculates `count` words for everyone; needs uniform_code.
    Reg in_secondary(int count, const std::function<void(Reg)>&);

private:
    int labels = 0;
    Regs taken;
    Regs held;               // words in internal register 0
    Src place(const Src&, int parity, bool signs);
    bool readable_first(const Reg& r) const;
    template <class F> void lanes(const Regs& d, F f);
    usse::Instruction make(Opcode) const;
    Regs target(const Regs* d, size_t n) { return d ? *d : scratch(int(n)); }
};

} // namespace vsc::backend
