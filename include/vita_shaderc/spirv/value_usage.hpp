// Which words of the SSA values are needed, by whom, and from where to where.
#pragma once

#include <set>

#include "vita_shaderc/backend/value_mapping.hpp"
#include "vita_shaderc/spirv/analyzer.hpp"

namespace vsc::backend {

struct Range { int first = -1, last = -1; bool empty() const { return last < 0; } };

class Usage {
public:
    Usage(const Module&, ValueMap&);

    // Set before demand():
    Words finals;                                           // read by OpReturn
    std::set<std::pair<const Instruction*, int>> deferred;  // words of an OpStore that only finals need
    std::set<const Instruction*> early;                     // done by the hardware before the program starts

    std::set<const Instruction*> uniform;                   // the same for all pixels or vertices; only fuse() reads it

    std::set<const Instruction*> relaxed;                   // calculated with 16 bits; only fuse() reads it

    // Marks what is needed, starting at the outputs and branches.
    void demand();
    // Joins products with their only sum, and comparisons with the selects and
    // branches that use them. Such results never get a register.
    void fuse();
    void fuse_logic();
    void fuse_scaled_sums();
    // Live ranges in positions; instructions in `skip` do not count.
    void find_ranges(const std::set<const Instruction*>& skip);

    // Words that word `w` of the result depends on, looking through fused results.
    Words operands(const Instruction&, int w) const;
    bool needed(Id, int w) const;
    bool needed(const Instruction&) const;
    bool fused(Id, int w) const;
    Range range(Id, int w) const;
    bool leaves(int block, Id, int w) const;                // still needed behind this block
    bool enters(int block, Id, int w) const;                // still needed at its start, and there already
    bool used_from(int block, int position, Id, int w) const; // is read there or later in this block, or behind it
    int home(Id) const;                                     // the block that calculates it, -1: none
    const std::set<const Instruction*>& users(Id, int w) const;
    int block(const Instruction* i) const { const auto b = block_of.find(i); return b == block_of.end() ? -1 : b->second; }
    int begin(int block) const { return begins[size_t(block)]; }
    int end(int block) const { return begins[size_t(block)] + int(f.blocks[size_t(block)].code.size()) - 1; }
    // Words of a variable an access may touch, for word w of the accessed value
    Words touched(const Pointer&, int w) const;

private:
    const Module& m;
    const spirv::Function& f;
    ValueMap& map;
    std::map<Id, int> base;
    std::vector<char> need, joined;
    std::vector<std::set<const Instruction*>> used_by;
    std::vector<Range> ranges;
    std::vector<std::vector<char>> live_out, live_in;
    std::vector<std::vector<int>> reads;                    // positions
    std::vector<int> begins;
    std::map<const Instruction*, int> block_of;
    int slot(Id, int w) const;
    Words direct(const Instruction&, int w) const;
    int result_words(const Instruction&) const;
};

bool is_compare(spv::Op);

} // namespace vsc::backend
