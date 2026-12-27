// A SPIR-V module as tables. The instructions stay SPIR-V instructions; this
// is the lookup structure for the backend and no representation of its own.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.hpp>

#include "vita_shaderc/compiler.hpp"

namespace vsc::spirv {

using Id = uint32_t;

struct Instruction {
    spv::Op op = spv::OpNop;
    Id type = 0, id = 0;
    std::vector<uint32_t> ops; // operands behind type and result
};

struct Type {
    enum Kind : uint8_t { Other, Void, Bool, Int, Float, Vector, Matrix, Array, Struct, Pointer, Image, SampledImage, Sampler, Function } kind = Other;
    int width = 0;
    bool is_signed = false;
    Id element = 0;            // of vectors, matrices (a column), arrays, pointers, sampled images
    int count = 0;             // components, columns or elements; 0 for arrays without a size
    std::vector<Id> members;
    spv::StorageClass storage = spv::StorageClassMax;
    int dimension = 0;         // spv::Dim of images
    bool shadow = false, arrayed = false, multisampled = false, storage_image = false;
};

using Decorations = std::map<spv::Decoration, std::vector<uint32_t>>;

struct Block {
    Id label = 0;
    std::vector<Instruction> code;      // from behind the label to the terminator
    Id merge = 0, continue_target = 0;  // of a header
    std::vector<int> next, previous;    // indices of blocks
    int dominator = -1;
    bool reachable = false;
};

struct Function {
    Id id = 0, result = 0;
    std::vector<Id> parameters;
    std::vector<Block> blocks;
    std::map<Id, int> index;            // label to block
};

struct Module {
    uint32_t version = 0, bound = 0;
    Stage stage = Stage::Unknown;
    Id entry = 0;
    std::string entry_name;
    std::vector<Id> interface;
    std::map<Id, std::string> names;
    std::map<std::pair<Id, uint32_t>, std::string> member_names;
    std::map<Id, Decorations> decorations;
    std::map<std::pair<Id, uint32_t>, Decorations> member_decorations;
    std::map<Id, Type> types;
    std::map<Id, Instruction> constants;  // all constant instructions and OpUndef
    std::vector<Instruction> variables;   // outside of functions
    std::map<Id, uint32_t> value_type;    // type of every result
    std::vector<Function> functions;
    Id glsl = 0;                          // import of GLSL.std.450
    bool early_tests = false;

    const Type& type(Id) const;
    const Type& type_of(Id value) const;
    Id pointee(Id value) const;           // type behind a pointer value
    int words(Id type) const;             // 32-bit words of a value of this type
    int member_word(Id type, int member) const; // first word of a member or element
    std::string name(Id) const;
    std::string describe(Id type) const;  // as in GLSL
    bool has(Id, spv::Decoration) const;
    int decoration(Id, spv::Decoration, int otherwise) const;
    int member_decoration(Id, uint32_t member, spv::Decoration, int otherwise) const;
    uint32_t constant_bits(Id) const;     // of a scalar constant
    bool is_constant(Id id) const { return constants.count(id) != 0; }
    const Function& main() const;
};

const char* op_name(spv::Op);

} // namespace vsc::spirv
