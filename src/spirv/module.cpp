#define SPV_ENABLE_UTILITY_CODE
#include "vita_shaderc/spirv/module.hpp"

namespace vsc::spirv {

const char* op_name(spv::Op op) { return spv::OpToString(op); }

const Type& Module::type(Id id) const {
    const auto it = types.find(id);
    if (it == types.end()) throw Error("SPIR-V: %" + std::to_string(id) + " is no type");
    return it->second;
}
const Type& Module::type_of(Id value) const {
    const auto it = value_type.find(value);
    if (it == value_type.end()) throw Error("SPIR-V: %" + std::to_string(value) + " has no type");
    return type(it->second);
}
Id Module::pointee(Id value) const {
    const Type& t = type_of(value);
    if (t.kind != Type::Pointer) throw Error("SPIR-V: %" + std::to_string(value) + " is no pointer");
    return t.element;
}

int Module::words(Id id) const {
    const Type& t = type(id);
    switch (t.kind) {
    case Type::Bool: case Type::Int: case Type::Float: return 1;
    case Type::Vector: case Type::Matrix: case Type::Array: return t.count * words(t.element);
    case Type::Struct: {
        int n = 0;
        for (Id m : t.members) n += words(m);
        return n;
    }
    case Type::Image: case Type::SampledImage: case Type::Sampler: return 0;
    default: throw Error("values of the type " + describe(id) + " are not supported");
    }
}
int Module::member_word(Id id, int member) const {
    const Type& t = type(id);
    if (t.kind != Type::Struct) return member * words(t.element);
    int n = 0;
    for (int k = 0; k < member; ++k) n += words(t.members.at(size_t(k)));
    return n;
}

std::string Module::name(Id id) const {
    const auto it = names.find(id);
    return it != names.end() && !it->second.empty() ? it->second : "%" + std::to_string(id);
}

std::string Module::describe(Id id) const {
    const auto it = types.find(id);
    if (it == types.end()) return "%" + std::to_string(id);
    const Type& t = it->second;
    auto prefix = [&](const Type& e) { return e.kind == Type::Bool ? "b" : e.kind == Type::Int ? (e.is_signed ? "i" : "u") : ""; };
    switch (t.kind) {
    case Type::Void: return "void";
    case Type::Bool: return "bool";
    case Type::Int: return std::string(t.is_signed ? "int" : "uint") + (t.width == 32 ? "" : std::to_string(t.width));
    case Type::Float: return t.width == 32 ? "float" : "float" + std::to_string(t.width);
    case Type::Vector: return prefix(type(t.element)) + ("vec" + std::to_string(t.count));
    case Type::Matrix: {
        const int rows = type(t.element).count;
        return "mat" + std::to_string(t.count) + (rows == t.count ? "" : "x" + std::to_string(rows));
    }
    case Type::Array: return describe(t.element) + "[" + (t.count ? std::to_string(t.count) : "") + "]";
    case Type::Struct: return "struct " + name(id);
    case Type::Pointer: return describe(t.element) + "*";
    case Type::SampledImage: {
        const Type& i = type(t.element);
        static const char* const dims[] = {"1D", "2D", "3D", "Cube", "2DRect", "Buffer", "SubpassData"};
        return std::string("sampler") + (i.dimension < 7 ? dims[i.dimension] : "?") + (i.multisampled ? "MS" : "") + (i.arrayed ? "Array" : "") + (i.shadow ? "Shadow" : "");
    }
    case Type::Image: return "texture";
    case Type::Sampler: return "sampler";
    default: return "%" + std::to_string(id);
    }
}

bool Module::has(Id id, spv::Decoration d) const {
    const auto it = decorations.find(id);
    return it != decorations.end() && it->second.count(d);
}
int Module::decoration(Id id, spv::Decoration d, int otherwise) const {
    const auto it = decorations.find(id);
    if (it == decorations.end()) return otherwise;
    const auto k = it->second.find(d);
    return k == it->second.end() || k->second.empty() ? otherwise : int(k->second[0]);
}
int Module::member_decoration(Id id, uint32_t member, spv::Decoration d, int otherwise) const {
    const auto it = member_decorations.find({id, member});
    if (it == member_decorations.end()) return otherwise;
    const auto k = it->second.find(d);
    if (k == it->second.end()) return otherwise;
    return k->second.empty() ? 1 : int(k->second[0]);
}

uint32_t Module::constant_bits(Id id) const {
    const auto it = constants.find(id);
    if (it == constants.end()) throw Error("SPIR-V: %" + std::to_string(id) + " is no constant");
    const Instruction& i = it->second;
    switch (i.op) {
    case spv::OpConstant: case spv::OpSpecConstant: return i.ops.at(0);
    case spv::OpConstantTrue: case spv::OpSpecConstantTrue: return 1;
    case spv::OpConstantFalse: case spv::OpSpecConstantFalse: case spv::OpConstantNull: case spv::OpUndef: return 0;
    default: throw Error("SPIR-V: %" + std::to_string(id) + " is no scalar constant");
    }
}

const Function& Module::main() const {
    for (const Function& f : functions) if (f.id == entry) return f;
    throw Error("SPIR-V: the entry point has no function");
}

} // namespace vsc::spirv
