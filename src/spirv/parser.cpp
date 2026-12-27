#define SPV_ENABLE_UTILITY_CODE
#include "vita_shaderc/spirv/parser.hpp"

#include <cstring>

namespace vsc::spirv {
namespace {

std::string text(const std::vector<uint32_t>& ops, size_t from, size_t* end = nullptr) {
    std::string s;
    for (size_t k = from; k < ops.size(); ++k)
        for (int b = 0; b < 4; ++b) {
            const char c = char(ops[k] >> (8 * b));
            if (!c) { if (end) *end = k + 1; return s; }
            s += c;
        }
    throw Error("SPIR-V: a text does not end");
}

bool terminates(spv::Op op) {
    switch (op) {
    case spv::OpBranch: case spv::OpBranchConditional: case spv::OpSwitch: case spv::OpReturn: case spv::OpReturnValue:
    case spv::OpKill: case spv::OpUnreachable: case spv::OpTerminateInvocation: return true;
    default: return false;
    }
}

struct Parser {
    Module m;
    Function* function = nullptr;
    Block* block = nullptr;

    static uint32_t at(const Instruction& i, size_t k) {
        if (k >= i.ops.size()) throw Error(std::string("SPIR-V: ") + op_name(i.op) + " has too few operands");
        return i.ops[k];
    }

    void declare_type(const Instruction& i) {
        Type t;
        switch (i.op) {
        case spv::OpTypeVoid: t.kind = Type::Void; break;
        case spv::OpTypeBool: t.kind = Type::Bool; break;
        case spv::OpTypeInt: t.kind = Type::Int; t.width = int(at(i, 0)); t.is_signed = at(i, 1) != 0; break;
        case spv::OpTypeFloat: t.kind = Type::Float; t.width = int(at(i, 0)); break;
        case spv::OpTypeVector: t.kind = Type::Vector; t.element = at(i, 0); t.count = int(at(i, 1)); break;
        case spv::OpTypeMatrix: t.kind = Type::Matrix; t.element = at(i, 0); t.count = int(at(i, 1)); break;
        case spv::OpTypeArray: t.kind = Type::Array; t.element = at(i, 0); t.count = int(m.constant_bits(at(i, 1))); break;
        case spv::OpTypeRuntimeArray: t.kind = Type::Array; t.element = at(i, 0); break;
        case spv::OpTypeStruct: t.kind = Type::Struct; t.members = i.ops; break;
        case spv::OpTypePointer: t.kind = Type::Pointer; t.storage = spv::StorageClass(at(i, 0)); t.element = at(i, 1); break;
        case spv::OpTypeSampledImage: t.kind = Type::SampledImage; t.element = at(i, 0); break;
        case spv::OpTypeSampler: t.kind = Type::Sampler; break;
        case spv::OpTypeFunction: t.kind = Type::Function; break;
        case spv::OpTypeImage:
            t.kind = Type::Image;
            t.element = at(i, 0);
            t.dimension = int(at(i, 1));
            t.shadow = at(i, 2) == 1;
            t.arrayed = at(i, 3) != 0;
            t.multisampled = at(i, 4) != 0;
            t.storage_image = at(i, 5) == 2;
            break;
        default: break;
        }
        m.types[i.id] = t;
    }

    void add(Instruction&& i) {
        const char* const op = op_name(i.op);
        if (i.type && i.id) m.value_type[i.id] = i.type;
        if (block) {
            if (i.op == spv::OpSelectionMerge || i.op == spv::OpLoopMerge) {
                block->merge = at(i, 0);
                if (i.op == spv::OpLoopMerge) block->continue_target = at(i, 1);
                return;
            }
            if (i.op == spv::OpLine || i.op == spv::OpNoLine || i.op == spv::OpNop) return;
            const bool end = terminates(i.op);
            block->code.push_back(std::move(i));
            if (end) block = nullptr;
            return;
        }
        if (function) {
            if (i.op == spv::OpLabel) {
                function->index[i.id] = int(function->blocks.size());
                function->blocks.push_back({});
                block = &function->blocks.back();
                block->label = i.id;
            } else if (i.op == spv::OpFunctionParameter) function->parameters.push_back(i.id);
            else if (i.op == spv::OpFunctionEnd) function = nullptr;
            return;
        }
        switch (i.op) {
        case spv::OpExtInstImport: if (text(i.ops, 0) == "GLSL.std.450") m.glsl = i.id; break;
        case spv::OpEntryPoint: {
            if (m.entry) throw Error("the module has more than one entry point");
            const uint32_t model = at(i, 0);
            m.stage = model == spv::ExecutionModelVertex ? Stage::Vertex : model == spv::ExecutionModelFragment ? Stage::Fragment : Stage::Unknown;
            if (m.stage == Stage::Unknown) throw Error("only vertex and fragment shaders are possible");
            m.entry = at(i, 1);
            size_t end = 2;
            m.entry_name = text(i.ops, 2, &end);
            m.interface.assign(i.ops.begin() + long(end), i.ops.end());
            break;
        }
        case spv::OpExecutionMode: if (at(i, 1) == spv::ExecutionModeEarlyFragmentTests) m.early_tests = true; break;
        case spv::OpName: m.names[at(i, 0)] = text(i.ops, 1); break;
        case spv::OpMemberName: m.member_names[{at(i, 0), at(i, 1)}] = text(i.ops, 2); break;
        case spv::OpDecorate: m.decorations[at(i, 0)][spv::Decoration(at(i, 1))] = {i.ops.begin() + 2, i.ops.end()}; break;
        case spv::OpMemberDecorate:
            at(i, 2);
            m.member_decorations[{i.ops[0], i.ops[1]}][spv::Decoration(i.ops[2])] = {i.ops.begin() + 3, i.ops.end()};
            break;
        case spv::OpFunction:
            m.functions.push_back({});
            function = &m.functions.back();
            function->id = i.id;
            function->result = i.type;
            break;
        case spv::OpVariable: m.variables.push_back(std::move(i)); break;
        case spv::OpUndef: m.constants[i.id] = std::move(i); break;
        default:
            if (std::strncmp(op, "OpType", 6) == 0) declare_type(i);
            else if (std::strncmp(op, "OpConstant", 10) == 0 || std::strncmp(op, "OpSpecConstant", 14) == 0) m.constants[i.id] = std::move(i);
            break;
        }
    }
};

} // namespace

Module parse(const std::vector<uint32_t>& w) {
    if (w.size() < 5) throw Error("SPIR-V: the file is too short");
    if (w[0] == 0x03022307) throw Error("SPIR-V: the bytes of the file are in the wrong order");
    if (w[0] != spv::MagicNumber) throw Error("SPIR-V: this is no SPIR-V file");
    Parser p;
    p.m.version = w[1];
    p.m.bound = w[3];
    if (w[1] != 0x00010000) throw Error("SPIR-V 1.0 is needed, this is version " + std::to_string(w[1] >> 16 & 255) + "." + std::to_string(w[1] >> 8 & 255));
    for (size_t k = 5; k < w.size();) {
        const size_t count = w[k] >> 16;
        if (!count || k + count > w.size()) throw Error("SPIR-V: an instruction has a wrong length");
        Instruction i;
        i.op = spv::Op(w[k] & 0xffff);
        bool result = false, type = false;
        spv::HasResultAndType(i.op, &result, &type);
        size_t from = k + 1;
        if (count < 1u + type + result) throw Error("SPIR-V: an instruction has a wrong length");
        if (type) i.type = w[from++];
        if (result) i.id = w[from++];
        i.ops.assign(w.begin() + long(from), w.begin() + long(k + count));
        p.add(std::move(i));
        k += count;
    }
    if (!p.m.entry) throw Error("the module has no entry point");
    if (p.function) throw Error("SPIR-V: a function does not end");
    return std::move(p.m);
}

void for_each_id(const Instruction& i, const std::function<void(Id, size_t)>& f) {
    auto range = [&](size_t from, size_t to) { for (size_t k = from; k < to && k < i.ops.size(); ++k) f(i.ops[k], k); };
    const size_t n = i.ops.size();
    switch (i.op) {
    case spv::OpCompositeExtract: range(0, 1); break;
    case spv::OpCompositeInsert: case spv::OpVectorShuffle: case spv::OpStore: range(0, 2); break;
    case spv::OpLoad: range(0, 1); break;
    case spv::OpVariable: range(1, 2); break;
    case spv::OpExtInst: range(2, n); break;
    case spv::OpBranchConditional: range(0, 3); break;
    case spv::OpSwitch: range(0, 2); for (size_t k = 3; k < n; k += 2) f(i.ops[k], k); break;
    case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod:
    case spv::OpImageFetch: range(0, 2); range(3, n); break;
    case spv::OpImageSampleDrefImplicitLod: case spv::OpImageSampleDrefExplicitLod: case spv::OpImageSampleProjDrefImplicitLod:
    case spv::OpImageSampleProjDrefExplicitLod: case spv::OpImageGather: case spv::OpImageDrefGather: range(0, 3); range(4, n); break;
    default: range(0, n); break;
    }
}

} // namespace vsc::spirv
