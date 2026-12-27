// Registers of the USSE and their numbers inside of instructions.
#pragma once

#include <cstdint>

namespace vsc::usse {

enum class Bank : uint8_t {
    Temp,       // r: 32-bit registers of one instance
    Primary,    // pa: inputs, afterwards free
    Secondary,  // sa: uniforms and constants, shared; only the secondary program writes them
    Output,     // o: results of vertex programs
    Internal,   // i0 to i2: 128 bits, only valid between neighbouring instructions
    Constant,   // fixed values of the hardware
    Global,
    Immediate,
    Predicate   // p0 to p3
};

// A 32-bit register. In the constant bank: entry * 2 + word. For internal
// registers n counts whole registers.
struct Reg {
    Bank bank = Bank::Temp;
    int n = -1;
    bool valid() const { return n >= 0; }
    bool operator==(const Reg& o) const { return bank == o.bank && n == o.n; }
    bool operator!=(const Reg& o) const { return !(*this == o); }
};

constexpr int max_temp = 120, max_primary = 120, max_secondary = 128;

// Values of the constant bank, first and second word of an entry
struct ConstantPair { int entry; float value[2]; };
constexpr ConstantPair constant_bank[] = {{0, {0, 0}}, {1, {0, 1}}, {2, {1, 0}}, {12, {0.5f, 0.25f}}, {4, {2, 4}}, {5, {8, 16}}};

} // namespace vsc::usse
