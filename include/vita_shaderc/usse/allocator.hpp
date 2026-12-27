// Free and used registers of every bank.
//
// Values are placed in the order of the program (linear scan): a value takes
// registers at its first position and gives them back behind its last one.
#pragma once

#include <vector>

#include "vita_shaderc/usse/register.hpp"

namespace vsc::usse {

struct OutOfRegisters { const char* what; };

class RegisterFile {
public:
    RegisterFile();
    // Registers that inputs or constants take from the start
    void reserve(Bank, int first, int count);
    void reset(Bank);
    // `count` neighbours; more than one start at an even number, else
    // parity 0 or 1 asks for that half of a pair. Not valid if all are used.
    Reg take(Bank, int count, int parity = -1, int limit = 1000);
    void release(Reg);
    bool used(Reg) const;
    // Frees the register behind this position.
    void expire_at(Reg, int position);
    void extend(Reg, int position);
    void expire(int position);
    int end_of(Reg) const;   // position that was given to expire_at, or -1
    void forget_ends() { ends.clear(); }
    // One more than the highest register that was ever taken
    int top(Bank) const;

private:
    struct Pool { std::vector<char> used; int top = 0; };
    Pool pools[3];
    std::vector<std::pair<Reg, int>> ends;
    Pool& pool(Bank);
    const Pool& pool(Bank) const;
};

} // namespace vsc::usse
