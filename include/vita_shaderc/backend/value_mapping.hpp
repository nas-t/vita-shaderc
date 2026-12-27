// Where the words of SPIR-V values come from.
//
// Many SPIR-V instructions only rearrange words (OpCompositeExtract,
// OpVectorShuffle, OpBitcast, OpFNegate ...). They need no USSE instruction:
// their results name words of other values, with a sign if needed.
#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::backend {

using spirv::Id;
using spirv::Instruction;
using spirv::Module;
using spirv::Type;

// One 32-bit word of a value. Booleans are 1.0 and 0.0; their `neg` is "not".
struct Word {
    enum Kind : uint8_t { Undefined, Constant, Value } kind = Undefined;
    uint32_t bits = 0;              // Constant
    Id id = 0;                      // Value: an instruction or a variable
    int index = 0;                  // and the word inside of it
    bool neg = false, abs = false;
    bool operator==(const Word& o) const { return kind == o.kind && bits == o.bits && id == o.id && index == o.index && neg == o.neg && abs == o.abs; }
    bool operator!=(const Word& o) const { return !(*this == o); }
    static Word constant(uint32_t b) { Word w; w.kind = Constant; w.bits = b; return w; }
    static Word constant(float f);
    static Word value(Id id, int index) { Word w; w.kind = Value; w.id = id; w.index = index; return w; }
};
using Words = std::vector<Word>;

struct Index { Word value; int stride; int count; }; // stride in words or bytes, count of elements

// A pointer: variable, position and the indices that are only known at run
// time. In buffers offsets are bytes, elsewhere words.
struct Pointer {
    Id variable = 0;
    Id type = 0;                    // what it points to
    int offset = 0;
    std::vector<Index> dynamic;
    int matrix_stride = 0;
    bool row_major = false;
    bool row_element = false;       // points into a column of a row-major matrix
};

bool in_buffer(spv::StorageClass);
float as_float(uint32_t);
uint32_t as_bits(float);

class ValueMap {
public:
    // folded: single words of vectors that are constant need no instruction
    explicit ValueMap(const Module&, bool folded = false);
    bool folds = false; // there were such words

    // The variable is read once and never changes, so loads need no copy.
    // Set by the translator before the first use.
    std::map<Id, bool> stable;
    int register_bytes = 0;            // start of the default uniform buffer that is in registers
    Id default_buffer = 0;             // its variable

    const Words& of(Id value);
    Pointer pointer(Id value);
    // Byte offset of every word of a type in a buffer
    std::vector<int> layout(const Pointer&) const;
    const Instruction* definition(Id) const;
    spv::StorageClass storage(Id variable) const;
    // The instruction only renames words of other values.
    bool is_alias(const Instruction&);

private:
    const Module& m;
    bool folded;
    std::map<Id, const Instruction*> definitions;
    std::map<Id, Words> known;
    std::map<Id, Pointer> pointers;
    Words compute(const Instruction&);
    void fold(const Instruction&, Words&);
    Words constant(Id);
    void layout(Id type, int offset, int stride, bool row_major, std::vector<int>&) const;
};

} // namespace vsc::backend
