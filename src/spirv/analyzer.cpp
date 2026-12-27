#include "vita_shaderc/spirv/analyzer.hpp"

#include <algorithm>
#include <functional>
#include <set>
#include <sstream>

#include "vita_shaderc/spirv/parser.hpp"

namespace vsc::spirv {
namespace {

std::vector<Id> targets(const Block& b) {
    std::vector<Id> r;
    if (b.code.empty()) return r;
    const Instruction& i = b.code.back();
    switch (i.op) {
    case spv::OpBranch: r = {i.ops.at(0)}; break;
    case spv::OpBranchConditional: r = {i.ops.at(1), i.ops.at(2)}; break;
    case spv::OpSwitch:
        r = {i.ops.at(1)};
        for (size_t k = 3; k < i.ops.size(); k += 2) r.push_back(i.ops[k]);
        break;
    default: break;
    }
    std::vector<Id> unique;
    for (Id t : r) if (std::find(unique.begin(), unique.end(), t) == unique.end()) unique.push_back(t);
    return unique;
}

void connect(Function& f) {
    f.index.clear();
    for (size_t k = 0; k < f.blocks.size(); ++k) f.index[f.blocks[k].label] = int(k);
    for (Block& b : f.blocks) { b.next.clear(); b.previous.clear(); b.dominator = -1; b.reachable = false; }
    for (Block& b : f.blocks)
        for (Id t : targets(b)) {
            const auto it = f.index.find(t);
            if (it == f.index.end()) throw Error("SPIR-V: a branch leads nowhere");
            b.next.push_back(it->second);
        }
    std::vector<int> work{0};
    f.blocks[0].reachable = true;
    while (!work.empty()) {
        const int k = work.back();
        work.pop_back();
        for (int n : f.blocks[size_t(k)].next)
            if (!f.blocks[size_t(n)].reachable) { f.blocks[size_t(n)].reachable = true; work.push_back(n); }
    }
    for (size_t k = 0; k < f.blocks.size(); ++k)
        if (f.blocks[k].reachable) for (int n : f.blocks[k].next) f.blocks[size_t(n)].previous.push_back(int(k));
}

} // namespace

void analyze_control_flow(Function& f) {
    if (f.blocks.empty()) throw Error("SPIR-V: a function has no blocks");
    connect(f);
    // Reverse post-order; what follows a construct is visited first and so
    // ends up behind it.
    std::vector<int> order;
    std::vector<char> seen(f.blocks.size());
    std::vector<std::pair<int, size_t>> stack;
    auto successors = [&](int k) {
        const Block& b = f.blocks[size_t(k)];
        std::vector<int> s;
        for (Id t : {b.merge, b.continue_target}) if (t) s.push_back(f.index.at(t));
        for (size_t n = b.next.size(); n-- > 0;) s.push_back(b.next[n]);
        s.erase(std::remove_if(s.begin(), s.end(), [&](int n) { return !f.blocks[size_t(n)].reachable; }), s.end());
        return s;
    };
    stack.push_back({0, 0});
    seen[0] = 1;
    while (!stack.empty()) {
        const int k = stack.back().first;
        const std::vector<int> s = successors(k);
        if (stack.back().second < s.size()) {
            const int n = s[stack.back().second++];
            if (!seen[size_t(n)]) { seen[size_t(n)] = 1; stack.push_back({n, 0}); }
            continue;
        }
        order.push_back(k);
        stack.pop_back();
    }
    std::vector<Block> sorted;
    for (size_t k = order.size(); k-- > 0;) sorted.push_back(std::move(f.blocks[size_t(order[k])]));
    f.blocks = std::move(sorted);
    // Targets that nothing reaches are gone; forget them as merge blocks too.
    std::set<Id> labels;
    for (const Block& b : f.blocks) labels.insert(b.label);
    for (Block& b : f.blocks) {
        if (!labels.count(b.merge)) b.merge = 0;
        if (!labels.count(b.continue_target)) b.continue_target = 0;
    }
    connect(f);

    // Dominators, iteratively; the order of the blocks is a reverse post-order.
    f.blocks[0].dominator = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t k = 1; k < f.blocks.size(); ++k) {
            int d = -1;
            for (int p : f.blocks[k].previous) {
                if (f.blocks[size_t(p)].dominator < 0) continue;
                if (d < 0) { d = p; continue; }
                int x = p, y = d;
                while (x != y) {
                    while (x > y) x = f.blocks[size_t(x)].dominator;
                    while (y > x) y = f.blocks[size_t(y)].dominator;
                }
                d = x;
            }
            if (d != f.blocks[k].dominator) { f.blocks[k].dominator = d; changed = true; }
        }
    }
}

bool dominates(const Function& f, int a, int b) {
    while (b > a) b = f.blocks[size_t(b)].dominator;
    return a == b;
}

std::vector<Loop> loops(const Function& f) {
    std::vector<Loop> r;
    for (size_t k = 0; k < f.blocks.size(); ++k) {
        int last = -1;
        for (int p : f.blocks[k].previous) if (p >= int(k)) last = std::max(last, p);
        if (last >= 0) r.push_back({int(k), last});
    }
    return r;
}

bool only_discards(const Block& b) { return b.code.size() == 1 && b.code[0].op == spv::OpKill && b.previous.size() == 1; }

std::vector<char> divergent_blocks(const Module& m, const Function& f) {
    const size_t n = f.blocks.size(), words = n + 1;
    std::vector<char> in_loop(n), result(n);
    for (const Loop& l : loops(f)) for (int k = l.header; k <= l.last; ++k) in_loop[size_t(k)] = 1;
    // Outside of loops the pixels run on behind a condition that only discards.
    auto next = [&](size_t b) {
        std::vector<int> r = f.blocks[b].next;
        if (r.size() == 2 && !in_loop[b] && only_discards(f.blocks[size_t(r[0])]) != only_discards(f.blocks[size_t(r[1])]))
            r.erase(r.begin() + (only_discards(f.blocks[size_t(r[1])]) ? 1 : 0));
        return r;
    };
    // Blocks that every way to the end passes; the last entry is the end.
    std::vector<std::vector<char>> behind(n, std::vector<char>(words, 1));
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = n; b-- > 0;) {
            const std::vector<int> to = next(b);
            std::vector<char> s(words, to.empty() ? 0 : 1);
            if (to.empty()) s[n] = 1;
            for (int t : to) for (size_t k = 0; k < words; ++k) s[k] = s[k] && behind[size_t(t)][k];
            s[b] = 1;
            if (s != behind[b]) { behind[b] = s; changed = true; }
        }
    }
    std::set<Id> differ; // values that are not the same for all pixels
    std::set<Id> same;   // pointers into memory that all pixels share
    for (const Instruction& v : m.variables) {
        const auto s = spv::StorageClass(v.ops[0]);
        if (s == spv::StorageClassPushConstant || s == spv::StorageClassUniform || s == spv::StorageClassStorageBuffer || s == spv::StorageClassUniformConstant) same.insert(v.id);
        else differ.insert(v.id);
    }
    for (Id p : f.parameters) differ.insert(p);
    std::vector<char> joins(n); // pixels come here on different ways
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = 0; b < n; ++b)
            for (const Instruction& i : f.blocks[b].code) {
                if (i.id && !differ.count(i.id)) {
                    bool d = result[b] || (i.op == spv::OpPhi && joins[b]) || i.op == spv::OpVariable || i.op == spv::OpFunctionCall;
                    switch (i.op) {
                    case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: case spv::OpImageGather:
                    case spv::OpDPdx: case spv::OpDPdy: case spv::OpFwidth: d = true; break;
                    default: break;
                    }
                    // Literal numbers among the operands may look like an id: that only errs to the safe side.
                    for (uint32_t o : i.ops) d = d || differ.count(o);
                    if (d) { differ.insert(i.id); changed = true; }
                }
                if ((i.op != spv::OpBranchConditional && i.op != spv::OpSwitch) || !(result[b] || differ.count(i.ops[0]))) continue;
                const std::vector<int> to = next(b);
                if (to.size() < 2) continue;
                std::vector<char> seen(n);
                std::vector<int> work = to;
                while (!work.empty()) {
                    const size_t k = size_t(work.back());
                    work.pop_back();
                    if (seen[k]) continue;
                    seen[k] = 1;
                    if (behind[b][k] && k != b) { if (!joins[k]) { joins[k] = 1; changed = true; } continue; } // together again
                    if (!result[k]) { result[k] = 1; changed = true; }
                    for (int t : next(k)) work.push_back(t);
                }
            }
    }
    return result;
}

bool supported(const Module& m, const Instruction& i, std::string& reason) {
    auto wide = [&](Id type) {
        const auto it = m.types.find(type);
        if (it == m.types.end()) return false;
        const Type* t = &it->second;
        while (t->kind == Type::Vector || t->kind == Type::Matrix || t->kind == Type::Array) t = &m.type(t->element);
        return (t->kind == Type::Int || t->kind == Type::Float) && t->width != 32;
    };
    if (i.type && wide(i.type)) { reason = "the type " + m.describe(i.type) + " (only 32 bits are possible)"; return false; }
    switch (i.op) {
    case spv::OpVariable: case spv::OpLoad: case spv::OpStore: case spv::OpAccessChain: case spv::OpInBoundsAccessChain:
    case spv::OpVectorExtractDynamic: case spv::OpVectorInsertDynamic: case spv::OpVectorShuffle: case spv::OpCompositeConstruct:
    case spv::OpCompositeExtract: case spv::OpCompositeInsert: case spv::OpCopyObject: case spv::OpTranspose: case spv::OpSampledImage:
    case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: case spv::OpImageGather:
    case spv::OpConvertFToU: case spv::OpConvertFToS: case spv::OpConvertSToF: case spv::OpConvertUToF: case spv::OpBitcast:
    case spv::OpSNegate: case spv::OpFNegate: case spv::OpIAdd: case spv::OpFAdd: case spv::OpISub: case spv::OpFSub: case spv::OpIMul:
    case spv::OpFMul: case spv::OpUDiv: case spv::OpSDiv: case spv::OpFDiv: case spv::OpUMod: case spv::OpSRem: case spv::OpSMod: case spv::OpFRem:
    case spv::OpFMod: case spv::OpVectorTimesScalar: case spv::OpMatrixTimesScalar: case spv::OpVectorTimesMatrix: case spv::OpMatrixTimesVector:
    case spv::OpMatrixTimesMatrix: case spv::OpOuterProduct: case spv::OpDot: case spv::OpAny: case spv::OpAll: case spv::OpIsNan: case spv::OpIsInf:
    case spv::OpLogicalEqual: case spv::OpLogicalNotEqual: case spv::OpLogicalOr: case spv::OpLogicalAnd: case spv::OpLogicalNot: case spv::OpSelect:
    case spv::OpIEqual: case spv::OpINotEqual: case spv::OpUGreaterThan: case spv::OpSGreaterThan: case spv::OpUGreaterThanEqual:
    case spv::OpSGreaterThanEqual: case spv::OpULessThan: case spv::OpSLessThan: case spv::OpULessThanEqual: case spv::OpSLessThanEqual:
    case spv::OpFOrdEqual: case spv::OpFUnordEqual: case spv::OpFOrdNotEqual: case spv::OpFUnordNotEqual: case spv::OpFOrdLessThan:
    case spv::OpFUnordLessThan: case spv::OpFOrdGreaterThan: case spv::OpFUnordGreaterThan: case spv::OpFOrdLessThanEqual:
    case spv::OpFUnordLessThanEqual: case spv::OpFOrdGreaterThanEqual: case spv::OpFUnordGreaterThanEqual: case spv::OpShiftRightLogical:
    case spv::OpShiftRightArithmetic: case spv::OpShiftLeftLogical: case spv::OpBitwiseOr: case spv::OpBitwiseXor: case spv::OpBitwiseAnd: case spv::OpNot:
    case spv::OpDPdx: case spv::OpDPdy: case spv::OpFwidth: case spv::OpPhi: case spv::OpBranch: case spv::OpBranchConditional: case spv::OpSwitch:
    case spv::OpKill: case spv::OpReturn: case spv::OpUnreachable: case spv::OpUndef: case spv::OpBitFieldInsert: case spv::OpBitFieldSExtract:
    case spv::OpBitFieldUExtract:
        return true;
    case spv::OpFunctionCall: case spv::OpReturnValue: case spv::OpFunctionParameter: // inlined before the translation
        return true;
    case spv::OpExtInst: {
        if (i.ops.at(0) != m.glsl) { reason = "an instruction of an unknown extension"; return false; }
        const uint32_t k = i.ops.at(1);
        if (k >= GLSLstd450Round && k <= GLSLstd450UnpackUnorm4x8 && k != GLSLstd450Modf && k != GLSLstd450ModfStruct && k != GLSLstd450IMix
            && k != GLSLstd450Frexp && k != GLSLstd450FrexpStruct && k != GLSLstd450PackDouble2x32) return true;
        if ((k >= GLSLstd450Length && k <= GLSLstd450Refract) || (k >= GLSLstd450NMin && k <= GLSLstd450NClamp)) return true;
        reason = "function " + std::to_string(k) + " of GLSL.std.450";
        return false;
    }
    default:
        reason = op_name(i.op);
        return false;
    }
}

std::vector<std::string> unsupported(const Module& m) {
    std::vector<std::string> r;
    std::set<std::string> known;
    auto add = [&](const std::string& s) { if (known.insert(s).second) r.push_back(s); };
    for (const Function& f : m.functions)
        for (const Block& b : f.blocks)
            for (const Instruction& i : b.code) {
                std::string reason;
                if (!supported(m, i, reason)) add("not supported: " + reason);
            }
    for (const auto& [id, t] : m.types) {
        if (t.kind != Type::Image) continue;
        if (t.storage_image) add("not supported: storage images");
        else if (t.dimension != spv::Dim2D && t.dimension != spv::DimCube) add("not supported: textures that are neither 2D nor cube maps");
        else if (t.arrayed) add("not supported: texture arrays");
        else if (t.multisampled) add("not supported: multisampled textures");
        else if (t.shadow) add("not supported: shadow samplers");
        else if (m.type(t.element).kind != Type::Float) add("not supported: integer textures");
    }
    return r;
}

std::string report(const Module& m, const std::string& name) {
    std::ostringstream o;
    o << "Shader: " << name << "\nStage: " << (m.stage == Stage::Vertex ? "Vertex" : "Fragment")
      << "\nSPIR-V version: " << (m.version >> 16 & 255) << "." << (m.version >> 8 & 255) << "\nEntry point: " << m.entry_name << "\n";
    auto builtin = [&](Id var) -> std::string {
        const int b = m.decoration(var, spv::DecorationBuiltIn, -1);
        if (b >= 0) return "built-in " + std::to_string(b) + ": ";
        const int l = m.decoration(var, spv::DecorationLocation, -1);
        return l >= 0 ? "location " + std::to_string(l) + ": " : "";
    };
    auto section = [&](const char* title, spv::StorageClass s) {
        bool any = false;
        for (const Instruction& v : m.variables) {
            if (spv::StorageClass(v.ops.at(0)) != s) continue;
            if (!any) o << "\n" << title << ":\n";
            any = true;
            const Id type = m.pointee(v.id);
            const Type& t = m.type(type);
            if (s == spv::StorageClassInput || s == spv::StorageClassOutput) {
                if (t.kind == Type::Struct) {
                    for (size_t k = 0; k < t.members.size(); ++k) {
                        const auto n = m.member_names.find({type, uint32_t(k)});
                        o << "  " << m.describe(t.members[k]) << " " << (n == m.member_names.end() ? "?" : n->second) << "\n";
                    }
                } else o << "  " << builtin(v.id) << m.describe(type) << " " << m.name(v.id) << "\n";
                continue;
            }
            o << "  ";
            if (s != spv::StorageClassPushConstant) o << "set " << m.decoration(v.id, spv::DecorationDescriptorSet, 0) << ", binding " << m.decoration(v.id, spv::DecorationBinding, 0) << ": ";
            o << m.describe(type) << " " << m.name(v.id) << "\n";
            if (t.kind != Type::Struct) continue;
            for (size_t k = 0; k < t.members.size(); ++k) {
                const auto n = m.member_names.find({type, uint32_t(k)});
                o << "    offset " << m.member_decoration(type, uint32_t(k), spv::DecorationOffset, 0) << ": " << m.describe(t.members[k]) << " "
                  << (n == m.member_names.end() ? "?" : n->second) << "\n";
            }
        }
    };
    section("Inputs", spv::StorageClassInput);
    section("Outputs", spv::StorageClassOutput);
    section("Push constants (default uniform buffer)", spv::StorageClassPushConstant);
    section("Uniform buffers", spv::StorageClassUniform);
    section("Textures", spv::StorageClassUniformConstant);
    std::map<std::string, int> count;
    size_t blocks = 0, loop_count = 0;
    for (const Function& f : m.functions) {
        blocks += f.blocks.size();
        for (const Block& b : f.blocks) {
            loop_count += b.continue_target != 0;
            for (const Instruction& i : b.code) ++count[op_name(i.op)];
        }
    }
    o << "\nFunctions: " << m.functions.size() << ", blocks: " << blocks << ", loops: " << loop_count << "\n\nOperations:\n";
    for (const auto& [op, n] : count) o << "  " << op << ": " << n << "\n";
    const std::vector<std::string> bad = unsupported(m);
    o << "\nUnsupported operations: " << bad.size() << "\n";
    for (const std::string& s : bad) o << "  " << s << "\n";
    return o.str();
}

} // namespace vsc::spirv
