#include "vita_shaderc/backend/value_mapping.hpp"

#include <cstring>

namespace vsc::backend {

float as_float(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
uint32_t as_bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
Word Word::constant(float f) { return constant(as_bits(f)); }

bool in_buffer(spv::StorageClass s) { return s == spv::StorageClassUniform || s == spv::StorageClassPushConstant; }

ValueMap::ValueMap(const Module& module, bool fold_words) : m(module), folded(fold_words) {
    for (const Instruction& v : m.variables) definitions[v.id] = &v;
    for (const spirv::Block& b : m.main().blocks) for (const Instruction& i : b.code) if (i.id) definitions[i.id] = &i;
}

const Instruction* ValueMap::definition(Id id) const {
    const auto it = definitions.find(id);
    return it == definitions.end() ? nullptr : it->second;
}
spv::StorageClass ValueMap::storage(Id variable) const {
    const Instruction* v = definition(variable);
    if (!v || v->op != spv::OpVariable) throw Error("a pointer that does not come from a variable is not supported");
    return spv::StorageClass(v->ops.at(0));
}

Words ValueMap::constant(Id id) {
    const Instruction& i = m.constants.at(id);
    const int n = m.words(i.type);
    switch (i.op) {
    case spv::OpUndef: return Words(size_t(n));
    case spv::OpConstantNull: return Words(size_t(n), Word::constant(0u));
    case spv::OpConstantTrue: case spv::OpSpecConstantTrue: return {Word::constant(1.0f)};
    case spv::OpConstantFalse: case spv::OpSpecConstantFalse: return {Word::constant(0u)};
    case spv::OpConstant: case spv::OpSpecConstant: return {Word::constant(i.ops.at(0))};
    case spv::OpConstantComposite: case spv::OpSpecConstantComposite: {
        Words r;
        for (Id c : i.ops) { const Words& w = of(c); r.insert(r.end(), w.begin(), w.end()); }
        return r;
    }
    default: throw Error(std::string("not supported: ") + spirv::op_name(i.op));
    }
}

bool ValueMap::is_alias(const Instruction& i) {
    switch (i.op) {
    case spv::OpCompositeExtract: case spv::OpCompositeConstruct: case spv::OpCompositeInsert: case spv::OpVectorShuffle: case spv::OpCopyObject:
    case spv::OpBitcast: case spv::OpFNegate: case spv::OpLogicalNot: case spv::OpTranspose: case spv::OpUndef: return true;
    case spv::OpExtInst: return i.ops[0] == m.glsl && i.ops[1] == GLSLstd450FAbs;
    case spv::OpVectorExtractDynamic: return m.is_constant(i.ops[1]);
    case spv::OpLoad: {
        const Type& t = m.type(i.type);
        if (t.kind == Type::SampledImage || t.kind == Type::Image || t.kind == Type::Sampler) return true;
        const Pointer p = pointer(i.ops[0]);
        if (!p.dynamic.empty()) return false;
        if (!in_buffer(storage(p.variable))) return stable[p.variable];
        if (p.variable != default_buffer) return false;
        for (int o : layout(p)) if (o >= register_bytes) return false;
        return true;
    }
    default: return false;
    }
}

const Words& ValueMap::of(Id id) {
    const auto it = known.find(id);
    if (it != known.end()) return it->second;
    Words r;
    if (m.is_constant(id)) r = constant(id);
    else {
        const Instruction* i = definition(id);
        if (!i) throw Error("SPIR-V: %" + std::to_string(id) + " has no value");
        if (is_alias(*i)) r = compute(*i);
        else { for (int k = 0, n = m.words(i->type); k < n; ++k) r.push_back(Word::value(id, k)); if (folded) fold(*i, r); }
    }
    return known[id] = std::move(r);
}

// Single words of sums and products that are constant, or the same as an operand
void ValueMap::fold(const Instruction& i, Words& r) {
    if (i.op != spv::OpFAdd && i.op != spv::OpFSub && i.op != spv::OpFMul && i.op != spv::OpVectorTimesScalar) return;
    const Words x = of(i.ops[0]), y = of(i.ops[1]);
    for (size_t k = 0; k < r.size(); ++k) {
        Word a = x[k], b = y[i.op == spv::OpVectorTimesScalar ? 0 : k];
        const bool sum = i.op == spv::OpFAdd || i.op == spv::OpFSub;
        if (i.op == spv::OpFSub) { if (b.kind == Word::Constant) b.bits ^= 0x80000000u; else b.neg = !b.neg; }
        if (a.kind == Word::Constant) std::swap(a, b);
        if (b.kind != Word::Constant) continue;
        if (a.kind == Word::Constant) {
            const float f = sum ? as_float(a.bits) + as_float(b.bits) : as_float(a.bits) * as_float(b.bits);
            if (f == f) { r[k] = Word::constant(f); folds = true; } // the hardware decides about infinity minus infinity
        } else if (a.kind == Word::Value && (sum ? as_float(b.bits) == 0 : as_float(b.bits) == 1)) { r[k] = a; folds = true; }
    }
}

Words ValueMap::compute(const Instruction& i) {
    // First word and type of a part of a composite value
    auto part = [&](Id type, size_t from) {
        int at = 0;
        for (size_t k = from; k < i.ops.size(); ++k) {
            at += m.member_word(type, int(i.ops[k]));
            const Type& t = m.type(type);
            type = t.kind == Type::Struct ? t.members.at(i.ops[k]) : t.element;
        }
        return std::make_pair(at, m.words(type));
    };
    switch (i.op) {
    case spv::OpUndef: return Words(size_t(m.words(i.type)));
    case spv::OpCopyObject: case spv::OpBitcast: return of(i.ops[0]);
    case spv::OpCompositeExtract: {
        const auto [at, n] = part(m.value_type.at(i.ops[0]), 1);
        const Words& w = of(i.ops[0]);
        return {w.begin() + at, w.begin() + at + n};
    }
    case spv::OpCompositeInsert: {
        const auto [at, n] = part(i.type, 2);
        Words r = of(i.ops[1]);
        const Words& w = of(i.ops[0]);
        std::copy(w.begin(), w.begin() + n, r.begin() + at);
        return r;
    }
    case spv::OpCompositeConstruct: {
        Words r;
        for (Id c : i.ops) { const Words& w = of(c); r.insert(r.end(), w.begin(), w.end()); }
        return r;
    }
    case spv::OpVectorShuffle: {
        Words both = of(i.ops[0]);
        const Words& second = of(i.ops[1]);
        both.insert(both.end(), second.begin(), second.end());
        Words r;
        for (size_t k = 2; k < i.ops.size(); ++k) r.push_back(i.ops[k] == 0xffffffffu ? Word() : both.at(i.ops[k]));
        return r;
    }
    case spv::OpVectorExtractDynamic: {
        const uint32_t k = m.constant_bits(i.ops[1]);
        const Words& w = of(i.ops[0]);
        return {k < w.size() ? w[k] : Word()};
    }
    case spv::OpTranspose: {
        const Words& w = of(i.ops[0]);
        const Type& t = m.type(i.type);
        const int rows = m.type(t.element).count;
        Words r;
        for (int c = 0; c < t.count; ++c) for (int k = 0; k < rows; ++k) r.push_back(w[size_t(k * t.count + c)]);
        return r;
    }
    case spv::OpFNegate: case spv::OpLogicalNot: case spv::OpExtInst: {
        Words r = of(i.op == spv::OpExtInst ? i.ops[2] : i.ops[0]);
        for (Word& w : r) {
            if (w.kind == Word::Constant) {
                if (i.op == spv::OpFNegate) w.bits ^= 0x80000000u;
                else if (i.op == spv::OpLogicalNot) w.bits ^= 0x3f800000u;
                else w.bits &= 0x7fffffffu;
            } else if (w.kind == Word::Value) {
                if (i.op == spv::OpExtInst) { w.neg = false; w.abs = true; }
                else w.neg = !w.neg;
            }
        }
        return r;
    }
    case spv::OpLoad: {
        const Type& t = m.type(i.type);
        if (t.kind == Type::SampledImage || t.kind == Type::Image || t.kind == Type::Sampler) return {};
        const Pointer p = pointer(i.ops[0]);
        Words r;
        if (in_buffer(storage(p.variable))) for (int o : layout(p)) r.push_back(Word::value(p.variable, o / 4));
        else for (int k = 0, n = m.words(i.type); k < n; ++k) r.push_back(Word::value(p.variable, p.offset + k));
        return r;
    }
    default: throw Error("internal error: no alias");
    }
}

Pointer ValueMap::pointer(Id id) {
    const auto it = pointers.find(id);
    if (it != pointers.end()) return it->second;
    const Instruction* i = definition(id);
    if (!i) throw Error("SPIR-V: %" + std::to_string(id) + " is no pointer");
    Pointer p;
    if (i->op == spv::OpVariable) {
        p.variable = id;
        p.type = m.type(i->type).element;
    } else if (i->op == spv::OpCopyObject) p = pointer(i->ops[0]);
    else if (i->op == spv::OpAccessChain || i->op == spv::OpInBoundsAccessChain) {
        p = pointer(i->ops[0]);
        const bool buffer = in_buffer(storage(p.variable));
        for (size_t k = 1; k < i->ops.size(); ++k) {
            const Type& t = m.type(p.type);
            const Id index = i->ops[k];
            if (t.kind == Type::Struct) {
                const uint32_t member = m.constant_bits(index);
                if (buffer) {
                    p.offset += m.member_decoration(p.type, member, spv::DecorationOffset, 0);
                    p.matrix_stride = m.member_decoration(p.type, member, spv::DecorationMatrixStride, 0);
                    p.row_major = m.member_decoration(p.type, member, spv::DecorationRowMajor, 0) != 0;
                } else p.offset += m.member_word(p.type, int(member));
                p.type = t.members.at(member);
                continue;
            }
            int stride = m.words(t.element);
            if (buffer) {
                if (t.kind == Type::Array) stride = m.decoration(p.type, spv::DecorationArrayStride, 0);
                else if (t.kind == Type::Matrix) { stride = p.row_major ? 4 : p.matrix_stride; p.row_element = p.row_major; }
                else stride = p.row_element ? p.matrix_stride : 4;
            }
            if (m.is_constant(index)) {
                const int at = int(m.constant_bits(index));
                if (at < 0 || (t.count && at >= t.count)) throw Error("the index " + std::to_string(at) + " is outside of an array with " + std::to_string(t.count) + " elements");
                p.offset += at * stride;
            } else {
                Word w = of(index).at(0);
                // Constant parts of the index become part of the offset, factors part of the stride.
                while (buffer && w.kind == Word::Value && !w.neg && !w.abs) {
                    const Instruction* d = definition(w.id);
                    if (!d || (d->op != spv::OpIAdd && d->op != spv::OpIMul)) break;
                    Word a = of(d->ops[0]).at(size_t(w.index)), b = of(d->ops[1]).at(size_t(w.index));
                    if (a.kind == Word::Constant) std::swap(a, b);
                    if (b.kind != Word::Constant || a.kind != Word::Value || !b.bits || b.bits > 0xffff) break;
                    const int64_t bytes = int64_t(b.bits) * stride;
                    if (bytes > 0xffff || (d->op == spv::OpIAdd && p.offset + bytes > 0xffff)) break;
                    if (d->op == spv::OpIAdd) p.offset += int(bytes); else stride = int(bytes);
                    w = a;
                }
                p.dynamic.push_back({w, stride, t.count});
            }
            p.type = t.element;
        }
    } else throw Error(std::string("a pointer from ") + spirv::op_name(i->op) + " is not supported");
    return pointers[id] = p;
}

void ValueMap::layout(Id type, int offset, int stride, bool row_major, std::vector<int>& r) const {
    const Type& t = m.type(type);
    switch (t.kind) {
    case Type::Struct:
        for (size_t k = 0; k < t.members.size(); ++k)
            layout(t.members[k], offset + m.member_decoration(type, uint32_t(k), spv::DecorationOffset, 0), m.member_decoration(type, uint32_t(k), spv::DecorationMatrixStride, 0),
                   m.member_decoration(type, uint32_t(k), spv::DecorationRowMajor, 0) != 0, r);
        break;
    case Type::Array:
        if (!t.count) throw Error("an array without a size cannot be copied");
        for (int k = 0; k < t.count; ++k) layout(t.element, offset + k * m.decoration(type, spv::DecorationArrayStride, 0), stride, row_major, r);
        break;
    case Type::Matrix:
        for (int c = 0; c < t.count; ++c)
            for (int k = 0; k < m.type(t.element).count; ++k) r.push_back(offset + (row_major ? k * stride + 4 * c : c * stride + 4 * k));
        break;
    case Type::Vector: for (int k = 0; k < t.count; ++k) r.push_back(offset + 4 * k); break;
    default: r.push_back(offset); break;
    }
}
std::vector<int> ValueMap::layout(const Pointer& p) const {
    std::vector<int> r;
    if (p.row_element && m.type(p.type).kind == Type::Vector) for (int k = 0; k < m.type(p.type).count; ++k) r.push_back(p.offset + k * p.matrix_stride);
    else layout(p.type, p.offset, p.matrix_stride, p.row_major, r);
    return r;
}

} // namespace vsc::backend
