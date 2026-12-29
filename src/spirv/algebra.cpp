// Shorter arithmetic with nearly the same result: common squares and roots are
// calculated once, sums are ordered so that every product becomes part of an
// instruction with it, and factors that are the same for all pixels go together.
// Works on SPIR-V instructions and leaves everything marked `precise` alone.
#include "vita_shaderc/spirv/algebra.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

#include "vita_shaderc/spirv/analyzer.hpp"
#include "vita_shaderc/spirv/parser.hpp"

namespace vsc::spirv {
namespace {

class Algebra {
public:
    Algebra(Module& module, Function& function, bool take_out) : m(module), f(function), factors(take_out) {}
    void run() {
        index();
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) if (i.op == spv::OpDot) ++dots[unsigned_pair(i.ops[0], i.ops[1])]; else if (i.op == spv::OpExtInst && i.ops[0] == m.glsl && (i.ops[1] == GLSLstd450Reflect || i.ops[1] == GLSLstd450Refract)) ++dots[unsigned_pair(i.ops[2], i.ops[3])];
        each([&](const Instruction& i) { choice(i); });
        drop_unused();
        each([&](const Instruction& i) { test(i); });
        drop_unused();
        each([&](const Instruction& i) { roots(i); });
        each([&](const Instruction& i) { alike(i); });
        share();
        each([&](const Instruction& i) { product(i); });
        each([&](const Instruction& i) { sum(i); });
        if (factors) while (accumulate()) index();
        share();
    }

private:
    Module& m;
    Function& f;
    bool factors;
    struct Term { Id id; bool minus, product; };
    std::map<Id, Instruction> defined; // copies: the blocks change
    std::map<Id, int> block, uses;
    std::map<Id, bool> steady;         // the same for all pixels or vertices
    std::map<std::pair<Id, Id>, int> dots; // how often two vectors are multiplied, whatever their signs
    std::set<Id> factor_of;            // used by products
    std::vector<Instruction> out;      // the block that is being rewritten
    int here = 0;
    bool relaxed = false;              // the instruction that is being replaced

    void index() {
        defined.clear();
        block.clear();
        uses.clear();
        steady.clear();
        factor_of.clear();
        for (size_t b = 0; b < f.blocks.size(); ++b)
            for (const Instruction& i : f.blocks[b].code) {
                if (i.id) { defined[i.id] = i; block[i.id] = int(b); }
                for_each_id(i, [&](Id id, size_t) { ++uses[id]; if (is_product(i.op) && !precise(i.id)) factor_of.insert(id); });
            }
    }
    // Calls g for every instruction, which writes it or something else to `out`.
    template <class G> void each(G g) {
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            here = int(b);
            out.clear();
            const std::vector<Instruction> code = f.blocks[b].code;
            for (const Instruction& i : code) { relaxed = i.id && m.has(i.id, spv::DecorationRelaxedPrecision); g(i); }
            relaxed = false;
            f.blocks[b].code = out;
        }
        index();
    }
    bool precise(Id id) const { return m.has(id, spv::DecorationNoContraction); }
    const Instruction* definition(Id id) const { const auto d = defined.find(id); return d == defined.end() ? nullptr : &d->second; }
    Id emit(spv::Op op, Id type, std::vector<uint32_t> ops, Id id = 0) {
        Instruction i;
        i.op = op;
        i.type = type;
        i.id = id ? id : m.bound++;
        i.ops = std::move(ops);
        m.value_type[i.id] = type;
        if (relaxed && !id) m.decorations[i.id][spv::DecorationRelaxedPrecision];
        defined[i.id] = i;
        block[i.id] = here;
        out.push_back(i);
        return i.id;
    }
    Id one(Id type) { return number(type, 0x3f800000u); }
    Id zero(Id type) { return number(type, 0); }
    Id number(Id type, uint32_t bits) {
        for (const auto& c : m.constants) if (c.second.op == spv::OpConstant && c.second.type == type && c.second.ops[0] == bits) return c.first;
        Instruction i;
        i.op = spv::OpConstant;
        i.type = type;
        i.id = m.bound++;
        i.ops = {bits};
        m.value_type[i.id] = type;
        m.constants[i.id] = i;
        return i.id;
    }
    bool is_steady(Id id) {
        if (m.is_constant(id)) return true;
        const auto known = steady.find(id);
        if (known != steady.end()) return known->second;
        steady[id] = false; // for circles
        const Instruction* d = definition(id);
        bool r = false;
        if (d && d->op == spv::OpLoad) {
            const Instruction* p = definition(d->ops[0]);
            r = m.type_of(d->ops[0]).storage == spv::StorageClassPushConstant || m.type_of(d->ops[0]).storage == spv::StorageClassUniform;
            if (r && p) for (size_t k = 1; k < p->ops.size(); ++k) r = r && m.is_constant(p->ops[k]);
        } else if (d && d->op != spv::OpPhi && d->op != spv::OpVariable && d->op != spv::OpUndef && (d->op == spv::OpExtInst || (d->op >= spv::OpVectorShuffle && d->op <= spv::OpTranspose) || (d->op >= spv::OpSNegate && d->op <= spv::OpDot))) {
            r = true;
            for_each_id(*d, [&](Id x, size_t) { r = r && (x == m.glsl || is_steady(x)); });
        }
        return steady[id] = r;
    }

    std::pair<Id, Id> unsigned_pair(Id a, Id b) const {
        for (Id* x : {&a, &b}) { const Instruction* d = definition(*x); if (d && d->op == spv::OpFNegate) *x = d->ops[0]; }
        return std::minmax({a, b});
    }
    // The product without a sign that all of an operand has
    Id dot(Id a, Id b) {
        const auto p = unsigned_pair(a, b);
        return emit(spv::OpDot, m.type_of(a).element, {p.first, p.second});
    }
    // The constant behind a vector whose lanes are all alike
    Id repeated(Id id) const {
        const Instruction* d = definition(id);
        if (d && d->op == spv::OpCompositeConstruct && std::all_of(d->ops.begin(), d->ops.end(), [&](Id x) { return x == d->ops[0]; })) return d->ops[0];
        const auto c = m.constants.find(id);
        if (c != m.constants.end() && c->second.op == spv::OpConstantComposite && std::all_of(c->second.ops.begin(), c->second.ops.end(), [&](Id x) { return x == c->second.ops[0]; })) return c->second.ops[0];
        return id;
    }
    // What follows a choice between two values that are the same for all pixels is
    // calculated for both of them, once: (c ? a : b) + d is c ? a + d : b + d.
    void choice(const Instruction& i) {
        const uint32_t k = i.op == spv::OpExtInst && i.ops[0] == m.glsl ? i.ops[1] : 0;
        const bool plain = i.op == spv::OpFAdd || i.op == spv::OpFSub || i.op == spv::OpFMul || i.op == spv::OpVectorTimesScalar || i.op == spv::OpFNegate;
        const bool other = k == GLSLstd450FClamp || k == GLSLstd450NClamp || k == GLSLstd450FMin || k == GLSLstd450NMin || k == GLSLstd450FMax || k == GLSLstd450NMax || k == GLSLstd450FAbs;
        const size_t from = other ? 2 : 0;
        const Instruction* chosen = nullptr;
        size_t at = 0;
        bool ok = (plain || other) && !precise(i.id);
        for (size_t o = from; ok && o < i.ops.size(); ++o) {
            if (is_steady(i.ops[o])) continue;
            const Instruction* d = inner(i.ops[o]);
            if (chosen || !d || d->op != spv::OpSelect || !is_steady(d->ops[1]) || !is_steady(d->ops[2])) ok = false;
            else { chosen = d; at = o; }
        }
        if (!ok || !chosen) { out.push_back(i); return; }
        const Instruction c = *chosen;
        Id x[2];
        for (size_t s = 0; s < 2; ++s) {
            std::vector<uint32_t> ops = i.ops;
            ops[at] = c.ops[s + 1];
            x[s] = emit(i.op, i.type, ops);
        }
        // A vector times a chosen number has more lanes than the condition.
        Id condition = c.ops[0];
        const int lanes = m.words(i.type), had = m.words(m.value_type.at(condition));
        if (lanes != had) {
            Id type = 0;
            for (const auto& t : m.types) if (t.second.kind == Type::Vector && t.second.count == lanes && m.type(t.second.element).kind == Type::Bool) type = t.first;
            if (had != 1 || !type) { out.push_back(i); return; }
            condition = emit(spv::OpCompositeConstruct, type, std::vector<uint32_t>(size_t(lanes), condition));
        }
        emit(spv::OpSelect, i.type, {condition, x[0], x[1]}, i.id);
        steady.erase(i.id);
    }
    // a < b ? x : y with mediump numbers and values that are the same for all pixels
    // is b - a <= 0 ? y : x, which the hardware does in one instruction with 16 bits.
    void test(const Instruction& i) {
        if (i.op != spv::OpSelect) { out.push_back(i); return; }
        const Type& t = m.type(i.type);
        if (m.stage != Stage::Fragment || (t.kind != Type::Float && (t.kind != Type::Vector || m.type(t.element).kind != Type::Float)) || !is_steady(i.ops[1]) || !is_steady(i.ops[2])) { out.push_back(i); return; }
        const Id one_condition = repeated(i.ops[0]);
        const Instruction* c = definition(one_condition);
        auto medium = [&](Id x) { return m.is_constant(x) || m.has(x, spv::DecorationRelaxedPrecision); };
        if (!c || m.words(m.value_type.at(one_condition)) != 1 || c->ops.size() != 2 || !medium(c->ops[0]) || !medium(c->ops[1]) || is_steady(one_condition)) { out.push_back(i); return; }
        Id a = c->ops[0], b = c->ops[1];
        bool swap = false; // the values
        spv::Op op = spv::OpFOrdLessThanEqual;
        switch (c->op) {
        case spv::OpFOrdLessThan: case spv::OpFUnordLessThan: std::swap(a, b); swap = true; break;
        case spv::OpFOrdGreaterThan: case spv::OpFUnordGreaterThan: swap = true; break;
        case spv::OpFOrdLessThanEqual: case spv::OpFUnordLessThanEqual: break;
        case spv::OpFOrdGreaterThanEqual: case spv::OpFUnordGreaterThanEqual: std::swap(a, b); break;
        case spv::OpFOrdEqual: case spv::OpFUnordEqual: op = spv::OpFOrdEqual; break;
        case spv::OpFOrdNotEqual: case spv::OpFUnordNotEqual: op = spv::OpFOrdEqual; swap = true; break;
        default: out.push_back(i); return;
        }
        const Id number = m.value_type.at(a), truth = c->type;
        const bool before = relaxed;
        relaxed = true;
        const Id difference = constant(b) == 0 ? a : emit(spv::OpFSub, number, {a, b});
        relaxed = before;
        Id condition = emit(op, truth, {difference, zero(number)});
        const int lanes = m.words(i.type);
        if (lanes > 1) condition = emit(spv::OpCompositeConstruct, m.value_type.at(i.ops[0]), std::vector<uint32_t>(size_t(lanes), condition));
        emit(spv::OpSelect, i.type, {condition, i.ops[swap ? 2 : 1], i.ops[swap ? 1 : 2]}, i.id);
    }
    // The bits of a constant without its sign, -1: none
    int64_t constant(Id id) const {
        const auto c = m.constants.find(id);
        return c != m.constants.end() && c->second.op == spv::OpConstant ? int64_t(c->second.ops[0] & 0x7fffffffu) : -1;
    }
    // The value of a constant whole number up to 64, the same in all lanes, or -1
    int whole(Id id) const {
        const auto c = m.constants.find(id);
        if (c == m.constants.end()) return -1;
        if (c->second.op == spv::OpConstantComposite) return std::all_of(c->second.ops.begin(), c->second.ops.end(), [&](Id x) { return x == c->second.ops[0]; }) ? whole(c->second.ops[0]) : -1;
        if (c->second.op != spv::OpConstant || m.type(c->second.type).kind != Type::Float) return -1;
        float v;
        std::memcpy(&v, &c->second.ops[0], 4);
        return v >= 0 && v <= 64 && v == float(int(v)) ? int(v) : -1;
    }
    void drop_unused() {
        for (bool again = true; again;) {
            again = false;
            for (Block& b : f.blocks) for (size_t k = b.code.size(); k-- > 0;) {
                const Instruction& i = b.code[k];
                const bool pure = i.op == spv::OpSelect || (i.op >= spv::OpVectorShuffle && i.op <= spv::OpCompositeInsert) || (i.op >= spv::OpSNegate && i.op <= spv::OpDot) || (i.op >= spv::OpLogicalEqual && i.op <= spv::OpFUnordGreaterThanEqual);
                if (!pure || uses.count(i.id)) continue;
                b.code.erase(b.code.begin() + long(k));
                again = true;
            }
            if (again) index();
        }
    }
    // normalize, length and distance with separate steps, which others may share
    void roots(const Instruction& i) {
        if (i.op == spv::OpDot && !precise(i.id)) {
            const Instruction *a = definition(i.ops[0]), *b = definition(i.ops[1]);
            if (a && b && a->op == spv::OpFNegate && b->op == spv::OpFNegate) { emit(i.op, i.type, {a->ops[0], b->ops[0]}, i.id); return; }
            // One sign goes to the result, so that dot(-a, b) and dot(a, b) are calculated once.
            if (((a && a->op == spv::OpFNegate) || (b && b->op == spv::OpFNegate)) && dots[unsigned_pair(i.ops[0], i.ops[1])] > 1) { emit(spv::OpFNegate, i.type, {dot(i.ops[0], i.ops[1])}, i.id); return; }
        }
        if (i.op == spv::OpExtInst && i.ops[0] == m.glsl && i.ops[1] == GLSLstd450Reflect && !precise(i.id) && m.type(i.type).kind == Type::Vector) {
            // a - 2 * dot(n, a) * n, where others may need the same product
            const Id a = i.ops[2], number = m.type(i.type).element;
            const Instruction *d = definition(a), *t = definition(i.ops[3]);
            const Id n = t && t->op == spv::OpFNegate ? t->ops[0] : i.ops[3]; // the sign of n does not matter
            const bool minus = d && d->op == spv::OpFNegate;
            const Id p = dot(n, a);
            const Id v = emit(spv::OpVectorTimesScalar, i.type, {n, emit(spv::OpFAdd, number, {p, p})});
            emit(minus ? spv::OpFAdd : spv::OpFSub, i.type, minus ? std::vector<uint32_t>{v, a} : std::vector<uint32_t>{a, v}, i.id);
            return;
        }
        if (i.op == spv::OpExtInst && i.ops[0] == m.glsl && i.ops[1] == GLSLstd450Refract && !precise(i.id) && m.type(i.type).kind == Type::Vector) {
            // k = 1 - eta * eta * (1 - p * p); eta * v - (eta * p + sqrt(k)) * n, or 0 unless k is above 0
            const Id v = i.ops[2], n = i.ops[3], eta = i.ops[4], number = m.type(i.type).element;
            // dot() leaves the signs out.
            const Instruction *a = definition(v), *b = definition(n);
            const bool minus = (a && a->op == spv::OpFNegate) != (b && b->op == spv::OpFNegate);
            const Id p = dot(n, v), square = emit(spv::OpFMul, number, {eta, eta});
            const Id k = emit(spv::OpFAdd, number, {emit(spv::OpFMul, number, {emit(spv::OpFMul, number, {p, p}), square}), emit(spv::OpFSub, number, {one(number), square})});
            const Id root = emit(spv::OpFDiv, number, {one(number), emit(spv::OpExtInst, number, {m.glsl, uint32_t(GLSLstd450InverseSqrt), emit(spv::OpExtInst, number, {m.glsl, uint32_t(GLSLstd450FAbs), k})})});
            const Id t = minus ? emit(spv::OpFSub, number, {root, emit(spv::OpFMul, number, {eta, p})}) : emit(spv::OpFAdd, number, {emit(spv::OpFMul, number, {eta, p}), root});
            const Id r = emit(spv::OpFSub, i.type, {emit(spv::OpVectorTimesScalar, i.type, {v, eta}), emit(spv::OpVectorTimesScalar, i.type, {n, t})});
            emit(spv::OpVectorTimesScalar, i.type, {r, emit(spv::OpExtInst, number, {m.glsl, uint32_t(GLSLstd450Step), this->number(number, 1), k})}, i.id);
            return;
        }
        if (i.op == spv::OpFDiv && !precise(i.id)) {
            // a / sqrt(x) needs one step less with the reciprocal root.
            const Instruction* d = definition(i.ops[1]);
            // A vector by a number
            if (d && d->op == spv::OpCompositeConstruct && m.type(i.type).kind == Type::Vector && int(d->ops.size()) == m.type(i.type).count && std::all_of(d->ops.begin(), d->ops.end(), [&](Id x) { return x == d->ops[0]; })) {
                const Instruction* root = definition(d->ops[0]);
                if (root && root->op == spv::OpExtInst && root->ops[0] == m.glsl && root->ops[1] == GLSLstd450Sqrt && !precise(d->ops[0])) {
                    const Id x = root->ops[2], number = m.type(i.type).element;
                    emit(spv::OpVectorTimesScalar, i.type, {i.ops[0], emit(spv::OpExtInst, number, {m.glsl, uint32_t(GLSLstd450InverseSqrt), x})}, i.id);
                    return;
                }
            }
            if (d && d->op == spv::OpExtInst && d->ops[0] == m.glsl && d->ops[1] == GLSLstd450Sqrt && !precise(i.ops[1])) {
                const Id one_id = m.type_of(i.ops[0]).kind == Type::Vector ? 0 : one(i.type), x = d->ops[2];
                if (i.ops[0] == one_id) emit(spv::OpExtInst, i.type, {m.glsl, uint32_t(GLSLstd450InverseSqrt), x}, i.id);
                else emit(spv::OpFMul, i.type, {i.ops[0], emit(spv::OpExtInst, i.type, {m.glsl, uint32_t(GLSLstd450InverseSqrt), x})}, i.id);
                return;
            }
        }
        const uint32_t k = i.op == spv::OpExtInst && i.ops[0] == m.glsl ? i.ops[1] : 0;
        if (k == GLSLstd450Pow && !precise(i.id)) {
            // Small whole exponents: products, which also take several lanes at once
            const int n = whole(i.ops[3]), lanes = m.type(i.type).kind == Type::Vector ? m.type(i.type).count : 1;
            int steps = -2;
            for (int b = n; b > 0; b >>= 1) steps += 1 + (b & 1);
            if (n >= 2 && steps < (lanes > 1 ? 2 * lanes + 1 : 3)) {
                Id square = i.ops[2], r = 0;
                if (n & 1) square = emit(spv::OpExtInst, i.type, {m.glsl, uint32_t(GLSLstd450FAbs), square});
                for (int b = n;;) {
                    if (b & 1) r = r ? emit(spv::OpFMul, i.type, {r, square}, b == 1 ? i.id : 0) : square;
                    if (!(b >>= 1)) break;
                    square = emit(spv::OpFMul, i.type, {square, square}, b == 1 && !r ? i.id : 0);
                }
                return;
            }
        }
        if (k == GLSLstd450FMix && !precise(i.id) && is_steady(i.ops[2]) && !is_steady(i.id)) {
            // a + t * (b - a), where a can join others that are the same for all pixels
            const Id d = emit(spv::OpFSub, i.type, {i.ops[3], i.ops[2]});
            emit(spv::OpFAdd, i.type, {i.ops[2], emit(spv::OpFMul, i.type, {d, i.ops[4]})}, i.id);
            return;
        }
        if ((k != GLSLstd450Normalize && k != GLSLstd450Length && k != GLSLstd450Distance) || precise(i.id) || m.type_of(i.ops[2]).kind != Type::Vector) { out.push_back(i); return; }
        Id v = i.ops[2];
        const Id vector = m.value_type[v], number = m.type(vector).element;
        if (k == GLSLstd450Distance) v = emit(spv::OpFSub, vector, {v, i.ops[3]});
        const Instruction* d = definition(v);
        const Id square = d && d->op == spv::OpFNegate ? d->ops[0] : v;
        const Id s = emit(spv::OpDot, number, {square, square});
        const Id r = emit(spv::OpExtInst, number, {m.glsl, uint32_t(GLSLstd450InverseSqrt), s});
        if (k == GLSLstd450Normalize) emit(spv::OpVectorTimesScalar, i.type, {v, r}, i.id);
        else emit(spv::OpFDiv, number, {one(number), r}, i.id); // also right for 0
    }

    // A step with vectors whose lanes are all alike needs only one lane.
    void alike(const Instruction& i) {
        const uint32_t k = i.op == spv::OpExtInst && i.ops[0] == m.glsl ? i.ops[1] : 0;
        const bool other = k == GLSLstd450FMin || k == GLSLstd450FMax || k == GLSLstd450FClamp || k == GLSLstd450FMix || k == GLSLstd450Pow || k == GLSLstd450FAbs;
        const bool plain = i.op == spv::OpFAdd || i.op == spv::OpFSub || i.op == spv::OpFMul || i.op == spv::OpFDiv || i.op == spv::OpVectorTimesScalar || i.op == spv::OpFNegate;
        if ((!plain && !other) || precise(i.id) || is_steady(i.id) || m.type(i.type).kind != Type::Vector) { out.push_back(i); return; }
        std::vector<uint32_t> ops = i.ops;
        for (size_t o = other ? 2 : 0; o < ops.size(); ++o) {
            ops[o] = repeated(ops[o]);
            if (m.type_of(ops[o]).kind == Type::Vector) { out.push_back(i); return; }
        }
        const Id x = emit(i.op == spv::OpVectorTimesScalar ? spv::OpFMul : i.op, m.type(i.type).element, ops);
        emit(spv::OpCompositeConstruct, i.type, std::vector<uint32_t>(size_t(m.type(i.type).count), x), i.id);
    }

    // The same calculation twice becomes one.
    void share() {
        std::map<std::tuple<spv::Op, Id, std::vector<uint32_t>>, std::vector<Id>> seen;
        std::map<Id, Id> same;
        for (size_t b = 0; b < f.blocks.size(); ++b) {
            std::vector<Instruction> code;
            for (Instruction i : f.blocks[b].code) {
                for_each_id(i, [&](Id id, size_t k) { const auto s = same.find(id); if (s != same.end()) i.ops[k] = s->second; });
                const bool pure = (i.op == spv::OpExtInst && i.ops[0] == m.glsl && i.ops[1] == GLSLstd450InverseSqrt) || i.op == spv::OpDot || i.op == spv::OpFSub || i.op == spv::OpFAdd || i.op == spv::OpFMul
                    || i.op == spv::OpFDiv || i.op == spv::OpFNegate || i.op == spv::OpVectorTimesScalar || i.op == spv::OpCompositeExtract || i.op == spv::OpVectorShuffle;
                if (pure && !precise(i.id)) {
                    std::vector<uint32_t> key = i.ops;
                    if ((i.op == spv::OpDot || i.op == spv::OpFAdd || i.op == spv::OpFMul) && key[0] > key[1]) std::swap(key[0], key[1]);
                    std::vector<Id>& list = seen[{i.op, i.type, key}];
                    const auto old = std::find_if(list.begin(), list.end(), [&](Id id) { return block.count(id) && dominates(f, block[id], int(b)); });
                    if (old != list.end()) { same[i.id] = *old; continue; }
                    list.push_back(i.id);
                }
                code.push_back(i);
            }
            f.blocks[b].code = code;
        }
        // Phis may name later values.
        for (Block& b : f.blocks) for (Instruction& i : b.code) for_each_id(i, [&](Id id, size_t k) { const auto s = same.find(id); if (s != same.end()) i.ops[k] = s->second; });
        index();
    }

    static bool is_product(spv::Op op) { return op == spv::OpFMul || op == spv::OpVectorTimesScalar; }
    static bool is_sum(spv::Op op) { return op == spv::OpFAdd || op == spv::OpFSub; }
    // A value only this expression needs, from the same block
    const Instruction* inner(Id id) const {
        const Instruction* d = definition(id);
        const auto u = uses.find(id);
        return d && u != uses.end() && u->second == 1 && block.at(id) == here && !precise(id) ? d : nullptr;
    }

    Id times(Id a, Id b, Id id) {
        auto vector = [&](Id x) { return m.type_of(x).kind == Type::Vector; };
        if (!a) return b;
        if (!b) return a;
        if (!vector(a)) std::swap(a, b);
        return emit(vector(a) && !vector(b) ? spv::OpVectorTimesScalar : spv::OpFMul, m.value_type[a], {a, b}, id);
    }
    Id join(std::vector<Id> l) {
        std::stable_partition(l.begin(), l.end(), [&](Id x) { return m.type_of(x).kind != Type::Vector; });
        Id r = 0;
        for (Id x : l) r = times(r, x, 0);
        return r;
    }

    // a * f + b * f * g is f * (a + b * g).
    bool factor_out(std::vector<Term>& terms) {
        std::vector<std::vector<Id>> parts(terms.size());
        for (size_t t = 0; t < terms.size(); ++t) {
            std::vector<Id> work{terms[t].id};
            while (terms[t].product && !work.empty()) {
                const Id id = work.back();
                work.pop_back();
                const Instruction* d = inner(id);
                if (d && is_product(d->op) && !is_steady(id)) { work.push_back(d->ops[1]); work.push_back(d->ops[0]); }
                else parts[t].push_back(id);
            }
        }
        std::vector<Id> tried;
        for (size_t first = 0; first < terms.size(); ++first) for (Id f : parts[first]) {
            if (is_steady(f) || std::count(tried.begin(), tried.end(), f)) continue;
            tried.push_back(f);
            std::vector<size_t> with;
            int plain = 0, steady_ones = 0; // what is left of a term needs no multiplication
            Id type = 0;
            bool same = true;
            std::vector<std::vector<Id>> rest;
            for (size_t t = first; t < terms.size(); ++t) {
                std::vector<Id> l = parts[t];
                const auto at = std::find(l.begin(), l.end(), f);
                if (at == l.end()) continue;
                l.erase(at);
                if (l.empty()) { same = false; break; }
                Id wide = l[0];
                for (Id x : l) if (m.type_of(x).kind == Type::Vector) wide = x;
                same = same && (!type || type == m.value_type[wide]);
                type = m.value_type[wide];
                if (std::all_of(l.begin(), l.end(), [&](Id x) { return is_steady(x); })) ++steady_ones; else plain += l.size() == 1;
                with.push_back(t);
                rest.push_back(l);
            }
            if (!same || int(with.size()) - 1 - std::max(plain + (steady_ones > 0) - 1, 0) <= 0) continue;
            // Something positive must be in front, else the whole gets the sign.
            std::vector<size_t> order(with.size());
            for (size_t k = 0; k < order.size(); ++k) order[k] = k;
            const bool minus = std::all_of(with.begin(), with.end(), [&](size_t t) { return terms[t].minus; });
            auto rank = [&](size_t k) { return std::tuple(terms[with[k]].minus != minus, !std::all_of(rest[k].begin(), rest[k].end(), [&](Id x) { return is_steady(x); }), rest[k].size() > 1); };
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return rank(a) < rank(b); });
            Id sum = 0;
            for (size_t k : order) {
                std::vector<Id> all, own;
                for (Id x : rest[k]) (is_steady(x) ? all : own).push_back(x);
                const Id a = times(join(own), join(all), 0);
                sum = !sum ? a : emit(terms[with[k]].minus != minus ? spv::OpFSub : spv::OpFAdd, type, {sum, a});
            }
            const Id whole = times(f, sum, 0);
            for (size_t k = with.size(); k-- > 0;) terms.erase(terms.begin() + long(with[k]));
            terms.push_back({whole, minus, true});
            return true;
        }
        return false;
    }

    // color * a + color * b, where the color is the same for all pixels and a and b are
    // single numbers, is color * (a + b).
    bool color_out(std::vector<Term>& terms) {
        auto vector = [&](Id x) { return m.type_of(x).kind == Type::Vector; };
        std::vector<std::vector<Id>> parts(terms.size());
        for (size_t t = 0; t < terms.size(); ++t) {
            if (!terms[t].product || !vector(terms[t].id) || m.type_of(terms[t].id).count < 3) continue;
            std::vector<Id> work{terms[t].id};
            while (!work.empty()) {
                const Id id = work.back();
                work.pop_back();
                const Instruction* d = is_steady(id) && !precise(id) ? definition(id) : inner(id);
                if (d && is_product(d->op)) { work.push_back(d->ops[1]); work.push_back(d->ops[0]); }
                else parts[t].push_back(repeated(id));
            }
        }
        for (size_t first = 0; first < terms.size(); ++first) for (Id c : parts[first]) {
            if (!vector(c) || !is_steady(c)) continue;
            std::vector<size_t> with;
            std::vector<std::vector<Id>> rest;
            for (size_t t = first; t < terms.size(); ++t) {
                std::vector<Id> l = parts[t];
                const auto at = std::find(l.begin(), l.end(), c);
                if (at == l.end()) continue;
                l.erase(at);
                if (l.empty() || std::any_of(l.begin(), l.end(), vector)) continue;
                with.push_back(t);
                rest.push_back(l);
            }
            if (with.size() < 2) continue;
            std::vector<Id> outside; // numbers in all of them
            for (Id x : std::vector<Id>(rest[0])) {
                if (is_steady(x) || !std::all_of(rest.begin(), rest.end(), [&](const std::vector<Id>& l) { return l.size() > 1 && std::count(l.begin(), l.end(), x); })) continue;
                for (std::vector<Id>& l : rest) l.erase(std::find(l.begin(), l.end(), x));
                outside.push_back(x);
            }
            const bool minus = std::all_of(with.begin(), with.end(), [&](size_t t) { return terms[t].minus; });
            std::vector<size_t> order(with.size());
            for (size_t k = 0; k < order.size(); ++k) order[k] = k;
            // Something positive must be in front, and products behind what is none.
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return std::pair(terms[with[a]].minus != minus, rest[a].size() > 1) < std::pair(terms[with[b]].minus != minus, rest[b].size() > 1); });
            Id sum = 0;
            for (size_t k : order) {
                std::vector<Id> all, own;
                for (Id x : rest[k]) (is_steady(x) ? all : own).push_back(x);
                const Id a = times(join(own), join(all), 0);
                sum = !sum ? a : emit(terms[with[k]].minus != minus ? spv::OpFSub : spv::OpFAdd, m.value_type[a], {sum, a});
            }
            outside.push_back(sum);
            const Id whole = times(c, join(outside), 0);
            for (size_t k = with.size(); k-- > 0;) terms.erase(terms.begin() + long(with[k]));
            terms.push_back({whole, minus, true});
            return true;
        }
        return false;
    }

    Id scale(Id x, Id by) {
        const Instruction* d = is_steady(x) ? nullptr : inner(x);
        if (d && is_product(d->op) && is_steady(d->ops[0]) != is_steady(d->ops[1])) {
            const Id fixed = d->ops[is_steady(d->ops[0]) ? 0 : 1], other = d->ops[is_steady(d->ops[0]) ? 1 : 0];
            return times(other, times(fixed, by, 0), 0);
        }
        return times(x, by, 0);
    }
    // (x - a) * b is x * b - a * b, one step if a and b are the same for all pixels.
    bool spread(const Instruction& i, const std::vector<Id>& all, const std::vector<Id>& own) {
        if (all.empty() || (inner(i.id) && factor_of.count(i.id))) return false; // the whole product comes later
        for (size_t k = 0; k < own.size(); ++k) {
            const Instruction* d = inner(own[k]);
            if (!d || !is_sum(d->op) || is_steady(d->ops[0]) == is_steady(d->ops[1])) continue;
            const Instruction sum = *d;
            const Id b = join(all);
            // A vector times a number stays short only if the sum is a vector as well.
            if (m.type_of(b).kind == Type::Vector && m.type_of(sum.id).kind != Type::Vector) return false;
            std::vector<Id> rest = own;
            rest.erase(rest.begin() + long(k));
            const Id x = scale(sum.ops[0], b), y = scale(sum.ops[1], b);
            const Id r = emit(sum.op, sum.type, {x, y}, rest.empty() ? i.id : 0);
            if (!rest.empty()) times(join(rest), r, i.id);
            steady.erase(i.id);
            return true;
        }
        return false;
    }

    // Factors that are the same for all pixels are multiplied first, once for all.
    // Then come single numbers, because a vector takes more instructions.
    void product(const Instruction& i) {
        if (!is_product(i.op) || precise(i.id) || is_steady(i.id)) { out.push_back(i); return; }
        std::vector<Id> parts;
        auto vector = [&](Id x) { return m.type_of(x).kind == Type::Vector; };
        auto price = [&](Id x) { return factors && vector(x) && m.type_of(x).count > 2 ? 2 : 1; };
        int steps = 0; // instructions with two lanes
        std::vector<Id> work{i.id};
        while (!work.empty()) {
            const Id id = work.back();
            work.pop_back();
            const Instruction* d = id == i.id ? &i : inner(id);
            if (!d || !is_product(d->op) || is_steady(id)) { parts.push_back(id); continue; }
            steps += price(id);
            work.push_back(d->ops[1]);
            work.push_back(d->ops[0]);
        }
        std::vector<Id> all, own; // steady ones and others
        for (Id x : parts) (is_steady(x) ? all : own).push_back(x);
        if (factors && spread(i, all, own)) return;
        const int vectors = int(std::count_if(own.begin(), own.end(), vector)), numbers = int(own.size()) - vectors;
        const bool mixed = vectors && numbers, steady_vector = std::any_of(all.begin(), all.end(), vector);
        int now = std::max(numbers - 1, 0) + (std::max(vectors - 1, 0) + mixed) * price(i.id);
        if (!all.empty()) now += vectors || steady_vector ? price(i.id) : 1;
        if (own.empty() || now >= steps) { out.push_back(i); return; }
        const Id a = join(all), b = join(own);
        // The last step has the type of the whole.
        times(b, a, i.id);
        steady.erase(i.id);
    }

    int collect(const Instruction& i, bool minus, std::vector<Term>& terms, int& fused) {
        int adds = 1;
        bool has_product = false;
        for (size_t k = 0; k < 2; ++k) {
            const bool sign = minus != (i.op == spv::OpFSub && k == 1);
            const Instruction* d = inner(i.ops[k]);
            if (d && is_sum(d->op)) { adds += collect(*d, sign, terms, fused); continue; }
            const bool p = d && is_product(d->op) && !is_steady(i.ops[k]);
            has_product |= p;
            terms.push_back({i.ops[k], sign, p});
        }
        fused += has_product;
        return adds;
    }
    // x + (a * b + c * d) needs three instructions, (x + a * b) + c * d two.
    void sum(const Instruction& i) {
        const Instruction* d = is_sum(i.op) && !precise(i.id) && !is_steady(i.id) ? &i : nullptr;
        if (!d) { out.push_back(i); return; }
        std::vector<Term> terms;
        int fused = 0;
        const int adds = collect(i, false, terms, fused);
        bool changed = false;
        while (factors && color_out(terms)) changed = true;
        while (factors && factor_out(terms)) changed = true;
        const int products = int(std::count_if(terms.begin(), terms.end(), [](const Term& t) { return t.product; })), fixed = int(std::count_if(terms.begin(), terms.end(), [&](const Term& t) { return is_steady(t.id); })), others = int(terms.size()) - products - std::max(fixed - 1, 0);
        if (!changed && (others ? others - 1 : 0) + products >= adds + products - fused) { out.push_back(i); return; }
        if (changed && terms.size() == 1) {
            // The last step gets the name of the whole.
            if (terms[0].minus) emit(spv::OpFNegate, i.type, {terms[0].id}, i.id);
            else { Instruction last = out.back(); last.id = i.id; out.back() = last; defined[i.id] = last; }
            return;
        }
        std::stable_sort(terms.begin(), terms.end(), [&](const Term& a, const Term& b) { return std::tuple(a.product, !is_steady(a.id), a.minus) < std::tuple(b.product, !is_steady(b.id), b.minus); });
        if (terms[0].minus) {
            // Something positive must be in front.
            const auto p = std::find_if(terms.begin(), terms.end(), [](const Term& t) { return !t.minus; });
            if (!changed && (p == terms.end() || others > 1)) { out.push_back(i); return; }
            if (p == terms.end()) {
                terms[0] = {emit(spv::OpFNegate, i.type, {terms[0].id}), false, false};
            } else
            std::rotate(terms.begin(), p, p + 1);
        }
        Id r = terms[0].id;
        for (size_t k = 1; k < terms.size(); ++k) r = emit(terms[k].minus ? spv::OpFSub : spv::OpFAdd, i.type, {r, terms[k].id}, k + 1 == terms.size() ? i.id : 0);
    }

    // ---- sums that several ways through the program collect ----

    struct Collected {
        std::map<std::vector<Id>, Id> known;
        std::set<Id> old;  // phis and sums that are not needed afterwards
        Id type = 0;
        bool relaxed = false;
    };
    Id put(int b, bool front, spv::Op op, const Collected& c, std::vector<uint32_t> ops) {
        Instruction i;
        i.op = op;
        i.type = c.type;
        i.id = m.bound++;
        i.ops = std::move(ops);
        m.value_type[i.id] = i.type;
        if (c.relaxed) m.decorations[i.id][spv::DecorationRelaxedPrecision];
        std::vector<Instruction>& code = f.blocks[size_t(b)].code;
        code.insert(front ? code.begin() : code.end() - 1, i);
        return i.id;
    }
    bool is_zero(Id id) const {
        const auto c = m.constants.find(id);
        if (c == m.constants.end()) return false;
        if (c->second.op == spv::OpConstantNull) return true;
        if (c->second.op == spv::OpConstantComposite) return std::all_of(c->second.ops.begin(), c->second.ops.end(), [&](Id x) { return is_zero(x); });
        return c->second.op == spv::OpConstant && !(c->second.ops[0] & 0x7fffffffu);
    }
    // The sum of these values at the end of the block where the last of them is known, 0: does not work
    Id together(std::vector<Id> list, Collected& c, int depth) {
        if (depth > 40) return 0;
        list.erase(std::remove_if(list.begin(), list.end(), [&](Id x) { return is_zero(x); }), list.end());
        std::vector<Id> fixed;
        for (bool again = true; again;) {
            // They all come before the same place, so one block is behind the others.
            again = false;
            int last = -1;
            for (Id x : list) if (block.count(x) && (last < 0 || dominates(f, last, block[x]))) last = block[x];
            for (size_t k = 0; k < list.size() && !again; ++k) {
                const Instruction* d = definition(list[k]);
                if (!d || block[list[k]] != last || d->op != spv::OpFAdd || precise(d->id)) continue;
                c.old.insert(d->id);
                const Id a = d->ops[0], b = d->ops[1];
                list.erase(list.begin() + long(k));
                for (Id x : {a, b}) if (!is_zero(x)) list.push_back(x);
                again = true;
            }
        }
        if (list.empty()) return 0;
        std::sort(list.begin(), list.end());
        if (list.size() == 1) return list[0];
        const auto k = c.known.find(list);
        if (k != c.known.end()) return k->second;
        int last = -1;
        for (Id x : list) {
            if (!block.count(x)) return 0; // a constant
            if (last < 0 || dominates(f, last, block[x])) last = block[x];
        }
        std::vector<Id> phis, plain, before;
        for (Id x : list) (block[x] != last ? before : definition(x)->op == spv::OpPhi ? phis : plain).push_back(x);
        if (!plain.empty()) {
            std::vector<Id> rest = before;
            rest.insert(rest.end(), phis.begin(), phis.end());
            Id r = 0;
            if (!rest.empty() && !(r = together(rest, c, depth + 1))) return 0;
            for (Id x : plain) r = r ? put(last, false, spv::OpFAdd, c, {r, x}) : x;
            return c.known[list] = r;
        }
        const Block& at = f.blocks[size_t(last)];
        for (int p : at.previous) if (p >= last) return 0; // a loop
        const Instruction first = *definition(phis[0]);
        std::vector<uint32_t> ops;
        for (size_t q = 0; q < first.ops.size(); q += 2) {
            std::vector<Id> way = before;
            for (Id x : phis) {
                const Instruction& d = *definition(x);
                size_t s = 0;
                while (s < d.ops.size() && d.ops[s + 1] != first.ops[q + 1]) s += 2;
                if (s >= d.ops.size()) return 0;
                way.push_back(d.ops[s]);
            }
            Id r;
            if (std::all_of(way.begin(), way.end(), [&](Id x) { return is_zero(x); })) r = way[0];
            else r = together(way, c, depth + 1);
            if (!r) return 0;
            ops.push_back(r);
            ops.push_back(first.ops[q + 1]);
        }
        c.old.insert(phis.begin(), phis.end());
        return c.known[list] = put(last, true, spv::OpPhi, c, ops);
    }
    // a + b + c, where different ways through the program added something to a, b and c:
    // they add it to one sum. Returns whether it changed something.
    bool accumulate() {
        std::map<Id, std::vector<Id>> users;
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) for_each_id(i, [&](Id id, size_t) { users[id].push_back(i.id); });
        for (size_t b = 0; b < f.blocks.size(); ++b) for (size_t k = 0; k < f.blocks[b].code.size(); ++k) {
            const Instruction root = f.blocks[b].code[k];
            here = int(b);
            if (root.op != spv::OpFAdd || precise(root.id) || m.type(root.type).kind != Type::Vector || m.type(root.type).count < 3) continue;
            const std::vector<Id>& u = users[root.id];
            if (u.size() == 1 && definition(u[0]) && is_sum(definition(u[0])->op) && inner(root.id)) continue; // a part of a larger one
            std::vector<Term> terms;
            int fused = 0;
            collect(root, false, terms, fused);
            // Leaves that are phis or their first lanes
            std::vector<Id> phis;
            std::vector<uint32_t> lanes;
            std::vector<Term> rest;
            for (const Term& t : terms) {
                const Instruction* d = t.minus ? nullptr : definition(t.id);
                std::vector<uint32_t> own;
                bool ok = d && users[t.id].size() == 1;
                if (ok && d->op == spv::OpVectorShuffle && d->ops[0] == d->ops[1]) { own.assign(d->ops.begin() + 2, d->ops.end()); d = definition(d->ops[0]); }
                ok = ok && d && d->op == spv::OpPhi && !precise(d->id) && (phis.empty() || (lanes == own && m.value_type[phis[0]] == d->type));
                if (!ok) { rest.push_back(t); continue; }
                lanes = own;
                phis.push_back(d->id);
            }
            if (phis.size() < 2) continue;
            const Function before = f;
            Collected c;
            c.type = m.value_type[phis[0]];
            c.relaxed = std::all_of(phis.begin(), phis.end(), [&](Id x) { return m.has(x, spv::DecorationRelaxedPrecision); });
            std::set<Id> ends;
            for (const Term& t : terms) ends.insert(t.id);
            Id r = together(phis, c, 0);
            // Nobody else may need the old sums, else both would be calculated.
            for (Id x : c.old) for (Id y : users[x]) if (!c.old.count(y) && !ends.count(y) && !(lanes.empty() && std::count(phis.begin(), phis.end(), x))) r = 0;
            if (!r) { f = before; continue; }
            out.clear();
            relaxed = m.has(root.id, spv::DecorationRelaxedPrecision);
            if (!lanes.empty()) {
                std::vector<uint32_t> ops{r, r};
                ops.insert(ops.end(), lanes.begin(), lanes.end());
                r = emit(spv::OpVectorShuffle, root.type, ops);
            }
            rest.insert(rest.begin(), {r, false, false});
            std::stable_sort(rest.begin(), rest.end(), [&](const Term& x, const Term& y) { return std::tuple(x.minus, x.product, !is_steady(x.id)) < std::tuple(y.minus, y.product, !is_steady(y.id)); });
            Id sum = rest[0].id;
            for (size_t q = 1; q < rest.size(); ++q) sum = emit(rest[q].minus ? spv::OpFSub : spv::OpFAdd, root.type, {sum, rest[q].id}, q + 1 == rest.size() ? root.id : 0);
            std::vector<Instruction>& code = f.blocks[b].code;
            const size_t at = size_t(std::find_if(code.begin(), code.end(), [&](const Instruction& i) { return i.id == root.id; }) - code.begin());
            if (rest.size() == 1) for (Block& w : f.blocks) for (Instruction& i : w.code) for_each_id(i, [&](Id id, size_t q) { if (id == root.id) i.ops[q] = sum; });
            code.erase(code.begin() + long(at));
            code.insert(code.begin() + long(at), out.begin(), out.end());
            relaxed = false;
            return true;
        }
        return false;
    }
};

} // namespace

bool simplify_algebra(Module& m, bool factors) {
    bool changed = false;
    for (Function& f : m.functions) {
        if (f.id != m.entry) continue;
        const std::vector<Block> before = f.blocks;
        Algebra(m, f, factors).run();
        for (size_t b = 0; b < before.size() && !changed; ++b)
            changed = !std::equal(before[b].code.begin(), before[b].code.end(), f.blocks[b].code.begin(), f.blocks[b].code.end(), [](const Instruction& x, const Instruction& y) { return x.op == y.op && x.id == y.id && x.ops == y.ops; });
    }
    return changed;
}

void order_discards(Module& m) {
    for (Function& f : m.functions) {
        if (f.id != m.entry) continue;
        for (Block& b : f.blocks) {
            if (b.code.empty() || b.code.back().op != spv::OpBranchConditional) continue;
            const Instruction& end = b.code.back();
            const auto discards = [&](size_t k) { const auto t = f.index.find(end.ops[k]); return t != f.index.end() && only_discards(f.blocks[size_t(t->second)]); };
            if (discards(1) == discards(2)) continue;
            // Without writes to memory the order of the others is free.
            const auto stays = [](const Instruction& i) { return i.op == spv::OpPhi || i.op == spv::OpVariable; };
            if (std::any_of(b.code.begin(), b.code.end() - 1, [](const Instruction& i) { return !i.id || i.op == spv::OpFunctionCall; })) continue;
            std::set<Id> wanted{end.ops[0]};
            std::vector<char> first(b.code.size());
            for (size_t k = b.code.size() - 1; k-- > 0;) {
                const Instruction& i = b.code[k];
                if (!wanted.count(i.id) && !stays(i)) continue;
                first[k] = 1;
                if (!stays(i)) wanted.insert(i.ops.begin(), i.ops.end()); // numbers among them only take too much along
            }
            std::vector<Instruction> code;
            for (const char now : {1, 0}) for (size_t k = 0; k < b.code.size(); ++k) if (first[k] == now) code.push_back(b.code[k]);
            b.code = std::move(code);
        }
    }
}

void order_color(Module& m) {
    if (m.stage != Stage::Fragment) return;
    for (Function& f : m.functions) {
        std::map<Id, std::vector<Instruction>> users;
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) for_each_id(i, [&](Id id, size_t) { if (users[id].empty() || users[id].back().id != i.id || !i.id) users[id].push_back(i); });
        // Do these lanes of a value only go to outputs, through instructions that just rearrange them?
        auto only_stored = [&](auto& self, Id id, unsigned lanes, int depth) -> bool {
            if (!lanes) return true;
            if (depth > 12) return false;
            const int width = m.words(m.value_type.at(id));
            for (const Instruction& u : users[id]) {
                unsigned to = 0;
                switch (u.op) {
                case spv::OpStore: if (u.ops[1] != id || m.type_of(u.ops[0]).storage != spv::StorageClassOutput) return false; continue;
                case spv::OpCompositeConstruct: {
                    if (m.type(u.type).kind != Type::Vector) return false;
                    int at = 0;
                    for (const uint32_t x : u.ops) { if (x == id) to |= lanes << at; at += m.words(m.value_type.at(x)); }
                    break;
                }
                case spv::OpVectorShuffle: {
                    const uint32_t first = uint32_t(m.words(m.value_type.at(u.ops[0])));
                    for (size_t k = 2; k < u.ops.size(); ++k) {
                        const uint32_t l = u.ops[k];
                        if (l == 0xffffffffu) continue;
                        const Id from = l < first ? u.ops[0] : u.ops[1];
                        if (from == id && (lanes >> (l < first ? l : l - first) & 1)) to |= 1u << (k - 2);
                    }
                    break;
                }
                case spv::OpCompositeExtract: if (width == 1 || u.ops.size() != 2) return false; to = lanes >> u.ops[1] & 1; break;
                case spv::OpCompositeInsert:
                    if (u.ops.size() != 3 || m.type(u.type).kind != Type::Vector) return false;
                    if (u.ops[0] == id) to |= 1u << u.ops[2];
                    if (u.ops[1] == id) to |= lanes & ~(1u << u.ops[2]);
                    break;
                default: return false;
                }
                if (!self(self, u.id, to, depth + 1)) return false;
            }
            return true;
        };
        for (Block& b : f.blocks) {
            if (b.code.empty() || b.code.back().op != spv::OpReturn) continue;
            std::vector<Instruction> code, late;
            for (const Instruction& i : b.code) {
                const bool calculates = i.op == spv::OpFAdd || i.op == spv::OpFSub || i.op == spv::OpFMul || i.op == spv::OpExtInst;
                if (calculates && m.type(i.type).kind == Type::Float && m.has(i.id, spv::DecorationRelaxedPrecision) && only_stored(only_stored, i.id, 1, 0)) late.push_back(i);
                else code.push_back(i);
            }
            // The backend does not mind that those who rearrange them stand in front.
            size_t at = code.size() - 1;
            while (at > 0 && code[at - 1].op == spv::OpStore) --at;
            code.insert(code.begin() + long(at), late.begin(), late.end());
            b.code = std::move(code);
        }
    }
}

// ---- a && b and a || b ----

namespace {
bool cheap(const Instruction& i) {
    return (i.op >= spv::OpLogicalEqual && i.op <= spv::OpFUnordGreaterThanEqual) || i.op == spv::OpCompositeExtract || i.op == spv::OpAccessChain || i.op == spv::OpLoad;
}
bool join_condition(Function& f) {
    std::map<Id, const Instruction*> defined;
    std::map<Id, int> entries, merges, at;
    for (size_t k = 0; k < f.blocks.size(); ++k) {
        const Block& b = f.blocks[k];
        at[b.label] = int(k);
        for (const Instruction& i : b.code) if (i.id) defined[i.id] = &i;
        const Instruction& end = b.code.back();
        if (end.op == spv::OpBranch) ++entries[end.ops[0]];
        else if (end.op == spv::OpBranchConditional) { ++entries[end.ops[1]]; ++entries[end.ops[2]]; }
        else if (end.op == spv::OpSwitch) return false;
        for (Id x : {b.merge, b.continue_target}) if (x) ++merges[x];
    }
    for (size_t h = 0; h < f.blocks.size(); ++h) {
        Block& head = f.blocks[h];
        const Instruction end = head.code.back();
        // A block that only follows this one belongs to it.
        if (end.op == spv::OpBranch && !head.merge && !head.continue_target && at.count(end.ops[0]) && entries[end.ops[0]] == 1 && !merges[end.ops[0]]) {
            const Id behind = end.ops[0];
            Block& next = f.blocks[size_t(at[behind])];
            if (behind != head.label && next.code[0].op != spv::OpPhi) {
                head.code.pop_back();
                head.code.insert(head.code.end(), next.code.begin(), next.code.end());
                head.merge = next.merge;
                head.continue_target = next.continue_target;
                const Id label = head.label;
                for (Block& b : f.blocks) for (Instruction& i : b.code) if (i.op == spv::OpPhi) for (size_t q = 1; q < i.ops.size(); q += 2) if (i.ops[q] == behind) i.ops[q] = label;
                f.blocks.erase(f.blocks.begin() + at[behind]);
                return true;
            }
        }
        if (end.op != spv::OpBranchConditional || !head.merge || head.continue_target) continue;
        const Id behind = head.merge;
        const bool first = end.ops[2] == behind;
        const Id inner = end.ops[first ? 1 : 2];
        if ((!first && end.ops[1] != behind) || inner == behind || !at.count(inner) || !at.count(behind)) continue;
        Block& way = f.blocks[size_t(at[inner])];
        Block& next = f.blocks[size_t(at[behind])];
        if (entries[inner] != 1 || entries[behind] != 2 || merges[inner] || merges[behind] != 1 || way.merge) continue;
        if (way.code.size() > 6 || way.code.back().op != spv::OpBranch || way.code.back().ops[0] != behind) continue;
        if (!std::all_of(way.code.begin(), way.code.end() - 1, cheap)) continue;
        // The way through `inner` is taken if `base` has the value `sense`.
        Id base = end.ops[0];
        bool sense = first;
        while (defined.count(base) && defined[base]->op == spv::OpLogicalNot) { base = defined[base]->ops[0]; sense = !sense; }
        std::vector<Instruction> joined;
        bool ok = true;
        for (const Instruction& i : next.code) {
            if (i.op != spv::OpPhi) break;
            const size_t mine = i.ops[1] == head.label ? 0 : 2;
            if (i.ops.size() != 4 || i.ops[mine] != base || i.ops[mine + 1] != head.label || i.ops[3 - mine] != inner) { ok = false; break; }
            Instruction j;
            j.op = sense ? spv::OpLogicalAnd : spv::OpLogicalOr;
            j.type = i.type;
            j.id = i.id;
            j.ops = {base, i.ops[2 - mine]};
            joined.push_back(j);
        }
        if (!ok || joined.empty()) continue;
        head.code.pop_back();
        head.code.insert(head.code.end(), way.code.begin(), way.code.end() - 1);
        head.code.insert(head.code.end(), joined.begin(), joined.end());
        head.code.insert(head.code.end(), next.code.begin() + long(joined.size()), next.code.end());
        head.merge = next.merge;
        head.continue_target = next.continue_target;
        const Id label = head.label;
        for (Block& b : f.blocks) for (Instruction& i : b.code) if (i.op == spv::OpPhi) for (size_t q = 1; q < i.ops.size(); q += 2) if (i.ops[q] == behind) i.ops[q] = label;
        std::vector<Block> rest;
        for (Block& b : f.blocks) if (b.label != inner && b.label != behind) rest.push_back(std::move(b));
        f.blocks = std::move(rest);
        return true;
    }
    return false;
}
} // namespace

void join_conditions(Module& m) {
    for (Function& f : m.functions) while (join_condition(f)) {}
}

// ---- the same steps for the colour and for alpha ----

namespace {
struct AlphaJoiner {
    Module& m;
    std::vector<Instruction>& code;
    Id four = 0;
    std::map<Id, size_t> at;

    struct Origin { Id id = 0; int lane = 0; bool uniform = false; };
    const Instruction* definition(Id id) const { const auto d = at.find(id); return d == at.end() ? nullptr : &code[d->second]; }
    // The same for all pixels: uniforms and what is calculated from them
    bool steady(Id id) const {
        if (m.is_constant(id)) return true;
        const Instruction* d = definition(id);
        if (!d) return false;
        if (d->op == spv::OpLoad) return m.type_of(d->ops[0]).storage == spv::StorageClassPushConstant;
        if (d->op != spv::OpVectorShuffle && d->op != spv::OpCompositeConstruct && d->op != spv::OpCompositeExtract && !(d->op >= spv::OpSNegate && d->op <= spv::OpDot)) return false;
        bool r = true;
        for_each_id(*d, [&](Id x, size_t) { r = r && steady(x); });
        return r;
    }
    Origin origin(Id id, int l) const {
        for (int depth = 0; depth < 40; ++depth) {
            if (m.is_constant(id)) return {id, l, true};
            const Instruction* d = definition(id);
            if (!d) return {id, l, false};
            if (d->op == spv::OpVectorShuffle) {
                const int first = m.words(m.value_type.at(d->ops[0]));
                const int x = int(d->ops[size_t(l) + 2]);
                if (x < 0) return {};
                id = d->ops[x < first ? 0 : 1];
                l = x < first ? x : x - first;
            } else if (d->op == spv::OpCompositeExtract && d->ops.size() == 2) { id = d->ops[0]; l = int(d->ops[1]); }
            else if (d->op == spv::OpCompositeConstruct) {
                size_t part = 0;
                while (l >= m.words(m.value_type.at(d->ops[part]))) l -= m.words(m.value_type.at(d->ops[part++]));
                id = d->ops[part];
            } else if (d->op == spv::OpCompositeInsert && d->ops.size() == 3) {
                if (int(d->ops[2]) == l) { id = d->ops[0]; l = 0; } else id = d->ops[1];
            } else return {id, l, steady(id)};
        }
        return {};
    }
    // Do three lanes of x and the number y lie together?
    bool together(Id x, Id y) const {
        const Origin w = origin(y, 0);
        const bool single = m.words(m.value_type.at(x)) == 1;
        for (int l = 0; l < 3; ++l) {
            const Origin o = origin(x, single ? 0 : l);
            if (!o.id || !w.id || o.uniform != w.uniform || (!o.uniform && o.id != w.id)) return false;
        }
        return true;
    }
    bool depends(Id on, const Instruction& i, std::set<Id>& seen) const {
        bool r = false;
        for_each_id(i, [&](Id x, size_t) {
            if (r || x == on) { r = true; return; }
            if (!seen.insert(x).second) return;
            const Instruction* d = definition(x);
            r = d && depends(on, *d, seen);
        });
        return r;
    }
    void sort() {
        std::vector<Instruction> sorted;
        std::set<Id> done;
        auto put = [&](auto& self, const Instruction& i) -> void {
            if (i.id && !done.insert(i.id).second) return;
            for_each_id(i, [&](Id x, size_t) { const Instruction* d = definition(x); if (d && !done.count(x)) self(self, *d); });
            sorted.push_back(i);
        };
        for (const Instruction& i : code) put(put, i);
        code = std::move(sorted);
        index();
    }
    void index() { at.clear(); for (size_t k = 0; k < code.size(); ++k) if (code[k].id) at[code[k].id] = k; }
    bool uniform(Id x) const {
        const int n = m.words(m.value_type.at(x));
        for (int l = 0; l < n; ++l) if (!origin(x, l).uniform) return false;
        return true;
    }
    // Four uniform numbers, straight from where they come from: the vectors on the way
    // may have other parts, which depend on the instruction that is being made.
    Id gather(std::vector<Instruction>& more, Id x, Id last) {
        const Id number = m.type(four).element;
        Instruction all;
        all.op = spv::OpCompositeConstruct;
        all.type = four;
        for (int l = 0; l < 4; ++l) {
            const Origin o = l < 3 ? origin(x, m.words(m.value_type.at(x)) == 1 ? 0 : l) : origin(last, 0);
            if (m.words(m.value_type.at(o.id)) == 1) { all.ops.push_back(o.id); continue; }
            Instruction part;
            part.op = spv::OpCompositeExtract;
            part.type = number;
            part.id = m.bound++;
            part.ops = {o.id, uint32_t(o.lane)};
            m.value_type[part.id] = number;
            all.ops.push_back(part.id);
            more.push_back(part);
        }
        all.id = m.bound++;
        m.value_type[all.id] = four;
        m.decorations[all.id][spv::DecorationRelaxedPrecision];
        more.push_back(all);
        return all.id;
    }
    // colour = product.rgb + uniform, alpha = product.a: alpha takes the same step with + 0.
    bool pad() {
        for (size_t v = 0; v < code.size(); ++v) {
            const Instruction x = code[v];
            if (x.op != spv::OpFAdd || !m.has(x.id, spv::DecorationRelaxedPrecision) || m.words(x.type) != 3 || m.has(x.id, spv::DecorationNoContraction)) continue;
            for (int s = 0; s < 2; ++s) {
                const Id fixed = x.ops[size_t(s)], other = x.ops[size_t(1 - s)];
                const Instruction* shuffle = definition(other);
                if (!shuffle || shuffle->op != spv::OpVectorShuffle || m.words(m.value_type.at(shuffle->ops[0])) != 4 || shuffle->ops[2] != 0 || shuffle->ops[3] != 1 || shuffle->ops[4] != 2) continue;
                const Id whole = shuffle->ops[0];
                const Instruction* product = definition(whole);
                if (!uniform(fixed) || !product || product->op != spv::OpFMul) continue;
                // All other uses of the product take its last lane.
                std::vector<Id> alphas;
                bool ok = true;
                for (const Instruction& i : code) for_each_id(i, [&](Id id, size_t) {
                    if (id == whole && i.id != other) { if (i.op == spv::OpCompositeExtract && i.ops[1] == 3) alphas.push_back(i.id); else ok = false; }
                    if (id == other && i.id != x.id) ok = false;
                });
                if (!ok || alphas.empty()) continue;
                const Id number = m.type(four).element;
                Id zero = 0;
                for (const auto& c : m.constants) if (c.second.op == spv::OpConstant && c.second.type == number && c.second.ops[0] == 0) zero = c.first;
                if (!zero) {
                    Instruction c;
                    c.op = spv::OpConstant; c.type = number; c.id = zero = m.bound++; c.ops = {0};
                    m.value_type[zero] = number;
                    m.constants[zero] = c;
                }
                std::vector<Instruction> more;
                const Id wide = gather(more, fixed, zero);
                Instruction sum, part;
                sum.op = spv::OpFAdd; sum.type = four; sum.id = m.bound++; sum.ops = {wide, whole};
                part.op = spv::OpVectorShuffle; part.type = x.type; part.id = x.id; part.ops = {sum.id, sum.id, 0, 1, 2};
                m.value_type[sum.id] = four;
                m.decorations[sum.id][spv::DecorationRelaxedPrecision];
                more.push_back(sum);
                for (Instruction& i : code) if (std::count(alphas.begin(), alphas.end(), i.id)) i.ops[0] = sum.id;
                code[v] = part;
                code.insert(code.begin() + long(v), more.begin(), more.end());
                index();
                sort();
                return true;
            }
        }
        return false;
    }
    bool step() {
        for (size_t v = 0; v < code.size(); ++v) {
            const Instruction x = code[v];
            const bool extended = x.op == spv::OpExtInst;
            if (!x.id || (x.op != spv::OpFMul && x.op != spv::OpFAdd && x.op != spv::OpFSub && x.op != spv::OpVectorTimesScalar && !extended)) continue;
            if (extended && x.ops[1] != GLSLstd450FMix && x.ops[1] != GLSLstd450FClamp && x.ops[1] != GLSLstd450FMin && x.ops[1] != GLSLstd450FMax && x.ops[1] != GLSLstd450Fma) continue;
            if (!m.has(x.id, spv::DecorationRelaxedPrecision) || m.words(x.type) != 3 || m.has(x.id, spv::DecorationNoContraction)) continue;
            const spv::Op same = x.op == spv::OpVectorTimesScalar ? spv::OpFMul : x.op;
            for (size_t a = 0; a < code.size(); ++a) {
                const Instruction y = code[a];
                if (y.op != same || !m.has(y.id, spv::DecorationRelaxedPrecision) || m.words(y.type) != 1 || m.has(y.id, spv::DecorationNoContraction) || (extended && y.ops[1] != x.ops[1])) continue;
                const size_t from = extended ? 2 : 0, n = x.ops.size();
                std::vector<Id> other(y.ops.begin(), y.ops.end());
                bool ok = false;
                for (int swap = 0; swap < (same == spv::OpFMul || same == spv::OpFAdd ? 2 : 1) && !ok; ++swap) {
                    if (swap) std::swap(other[0], other[1]);
                    ok = true;
                    for (size_t k = from; k < n; ++k) ok = ok && together(x.ops[k], other[k]);
                }
                std::set<Id> seen, back;
                Instruction only_x = x, only_y = y; // without uniforms, which are put together again
                for (size_t k = n; ok && k-- > from;) if (uniform(x.ops[k]) && uniform(other[k])) {
                    only_x.ops.erase(only_x.ops.begin() + long(k));
                    only_y.ops.erase(std::find(only_y.ops.begin() + long(from), only_y.ops.end(), other[k]));
                }
                if (!ok || depends(y.id, only_x, seen) || depends(x.id, only_y, back)) continue;
                std::vector<Instruction> more;
                auto add = [&](spv::Op op, Id type, std::vector<uint32_t> ops, Id id) {
                    Instruction i;
                    i.op = op;
                    i.type = type;
                    i.id = id ? id : m.bound++;
                    i.ops = std::move(ops);
                    if (!id) { m.value_type[i.id] = type; m.decorations[i.id][spv::DecorationRelaxedPrecision]; }
                    more.push_back(i);
                    return i.id;
                };
                std::vector<uint32_t> ops(x.ops.begin(), x.ops.begin() + long(from));
                for (size_t k = from; k < n; ++k)
                    ops.push_back(uniform(x.ops[k]) && uniform(other[k]) ? gather(more, x.ops[k], other[k]) : m.words(m.value_type.at(x.ops[k])) == 1 ? add(spv::OpCompositeConstruct, four, {x.ops[k], x.ops[k], x.ops[k], other[k]}, 0) : add(spv::OpCompositeConstruct, four, {x.ops[k], other[k]}, 0));
                const Id both = add(same, four, ops, 0);
                add(spv::OpVectorShuffle, x.type, {both, both, 0, 1, 2}, x.id);
                add(spv::OpCompositeExtract, y.type, {both, 3}, y.id);
                code.erase(code.begin() + long(std::max(v, a)));
                code.erase(code.begin() + long(std::min(v, a)));
                code.insert(code.begin() + long(std::min(v, a)), more.begin(), more.end());
                index();
                sort();
                return true;
            }
        }
        return false;
    }
};
} // namespace

// ---- filters ----

bool relax_filters(Module& m) {
    if (m.stage != Stage::Fragment) return false;
    bool changed = false;
    for (Function& f : m.functions) {
        if (f.id != m.entry) continue;
        std::vector<const Instruction*> order;
        std::map<Id, std::vector<const Instruction*>> users;
        std::set<Id> good, raw; // raw: texels that nothing was added to yet
        auto number = [&](Id id, auto& self) -> bool { // at most 1
            const auto c = m.constants.find(id);
            if (c == m.constants.end()) return false;
            if (c->second.op == spv::OpConstantComposite) return std::all_of(c->second.ops.begin(), c->second.ops.end(), [&](Id x) { return self(x, self); });
            float v;
            if (c->second.op != spv::OpConstant || m.type(c->second.type).kind != Type::Float) return false;
            std::memcpy(&v, &c->second.ops[0], 4);
            return v >= -1 && v <= 1 && (v == 0 || v > 1e-3f || v < -1e-3f);
        };
        auto fits = [&](Id id) { return good.count(id) || number(id, number); };
        for (const Block& b : f.blocks)
            for (const Instruction& i : b.code) {
                for_each_id(i, [&](Id id, size_t) { users[id].push_back(&i); });
                if (!i.id) continue;
                bool ok = false, texel = false;
                const Type::Kind kind = i.type ? m.type(i.type).kind : Type::Void;
                const bool numbers = kind == Type::Float || (kind == Type::Vector && m.type(m.type(i.type).element).kind == Type::Float);
                if (numbers && !m.has(i.id, spv::DecorationNoContraction)) switch (i.op) {
                case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: ok = texel = true; break;
                case spv::OpFAdd: ok = good.count(i.ops[0]) && good.count(i.ops[1]); break;
                case spv::OpFMul: case spv::OpVectorTimesScalar: ok = (good.count(i.ops[0]) && number(i.ops[1], number)) || (good.count(i.ops[1]) && number(i.ops[0], number)); break;
                case spv::OpVectorShuffle: ok = fits(i.ops[0]) && fits(i.ops[1]); texel = raw.count(i.ops[0]) || raw.count(i.ops[1]); break;
                case spv::OpCompositeExtract: ok = good.count(i.ops[0]) != 0; texel = raw.count(i.ops[0]) != 0; break;
                case spv::OpCompositeConstruct:
                    ok = std::any_of(i.ops.begin(), i.ops.end(), [&](Id x) { return good.count(x) != 0; }) && std::all_of(i.ops.begin(), i.ops.end(), fits);
                    texel = std::any_of(i.ops.begin(), i.ops.end(), [&](Id x) { return raw.count(x) != 0; });
                    break;
                case spv::OpSelect: ok = fits(i.ops[1]) && fits(i.ops[2]) && (good.count(i.ops[1]) || good.count(i.ops[2])); texel = raw.count(i.ops[1]) || raw.count(i.ops[2]); break;
                case spv::OpPhi: // not in loops: what comes from another round is not known yet
                    ok = true;
                    for (size_t k = 0; k < i.ops.size(); k += 2) { ok = ok && good.count(i.ops[k]); texel = texel || raw.count(i.ops[k]); }
                    break;
                default: break;
                }
                if (!ok) continue;
                good.insert(i.id);
                if (texel) raw.insert(i.id);
                order.push_back(&i);
            }
        // Texels that something else needs, too, keep 32 bits, with all that comes from them.
        for (bool again = true; again;) {
            again = false;
            for (const Instruction* i : order) {
                if (!good.count(i->id)) continue;
                bool ok = !raw.count(i->id) || std::all_of(users[i->id].begin(), users[i->id].end(), [&](const Instruction* u) { return good.count(u->id) || u->op == spv::OpStore; });
                if (i->op != spv::OpImageSampleImplicitLod && i->op != spv::OpImageSampleExplicitLod && i->op != spv::OpImageSampleProjImplicitLod && i->op != spv::OpImageSampleProjExplicitLod)
                    for_each_id(*i, [&](Id x, size_t) { if (i->op != spv::OpPhi && !(i->op == spv::OpSelect && x == i->ops[0])) ok = ok && fits(x); else if (i->op == spv::OpPhi && m.value_type.count(x)) ok = ok && good.count(x); });
                if (!ok) { good.erase(i->id); again = true; }
            }
        }
        if (std::none_of(order.begin(), order.end(), [&](const Instruction* i) { return i->op == spv::OpFAdd && good.count(i->id); })) continue;
        for (Id id : good) if (!m.has(id, spv::DecorationRelaxedPrecision)) { m.decorations[id][spv::DecorationRelaxedPrecision]; changed = true; }
    }
    return changed;
}

// ---- sines and cosines together, and smoothstep ----

namespace {
struct WaveJoiner {
    Module& m;
    std::vector<Instruction>& code;
    std::map<Id, size_t> at;
    std::vector<Instruction> more;
    const std::map<Id, Instruction>* everywhere = nullptr; // what all blocks define

    void index() { at.clear(); for (size_t k = 0; k < code.size(); ++k) if (code[k].id) at[code[k].id] = k; }
    const Instruction* definition(Id id) const { const auto d = at.find(id); return d == at.end() ? nullptr : &code[d->second]; }
    // The same for all pixels: uniforms and what is calculated from them
    bool steady(Id id, int depth = 0) const {
        if (m.is_constant(id)) return true;
        const auto known = everywhere->find(id);
        if (known == everywhere->end() || depth > 20) return false;
        const Instruction& d = known->second;
        if (d.op == spv::OpLoad) {
            const auto p = everywhere->find(d.ops[0]);
            const spv::StorageClass c = m.type_of(d.ops[0]).storage;
            return (c == spv::StorageClassPushConstant || c == spv::StorageClassUniform) && (p == everywhere->end() || (p->second.op == spv::OpAccessChain && std::all_of(p->second.ops.begin() + 1, p->second.ops.end(), [&](Id x) { return m.is_constant(x); })));
        }
        if (d.op != spv::OpVectorShuffle && d.op != spv::OpCompositeConstruct && d.op != spv::OpCompositeExtract && !(d.op >= spv::OpSNegate && d.op <= spv::OpDot)) return false;
        bool r = true;
        for_each_id(d, [&](Id x, size_t) { r = r && steady(x, depth + 1); });
        return r;
    }
    int width(Id id) const { return m.words(m.value_type.at(id)); }
    static bool is_wave(const Module& m, const Instruction& i) {
        return i.op == spv::OpExtInst && i.ops[0] == m.glsl && (i.ops[1] == GLSLstd450Sin || i.ops[1] == GLSLstd450Cos) && !m.has(i.id, spv::DecorationNoContraction);
    }
    // Its limits are the same for all pixels, so that x * scale + offset is one step.
    bool is_smooth(const Instruction& i) const {
        return i.op == spv::OpExtInst && i.ops[0] == m.glsl && i.ops[1] == GLSLstd450SmoothStep && !m.has(i.id, spv::DecorationNoContraction) && !m.has(i.id, spv::DecorationRelaxedPrecision) && steady(i.ops[2]) && steady(i.ops[3]) && !steady(i.ops[4]);
    }
    // One number held above, below or between constants
    bool is_limit(const Instruction& i) const {
        return i.op == spv::OpExtInst && i.ops[0] == m.glsl && (i.ops[1] == GLSLstd450FMax || i.ops[1] == GLSLstd450FMin || i.ops[1] == GLSLstd450FClamp) && m.type(i.type).kind == Type::Float && !m.has(i.id, spv::DecorationNoContraction)
            && !m.has(i.id, spv::DecorationRelaxedPrecision) && !steady(i.ops[2]) && std::all_of(i.ops.begin() + 3, i.ops.end(), [&](Id x) { return m.is_constant(x); });
    }
    enum Kind { Wave, Smooth, Limit };
    bool is(Kind k, const Instruction& i) const { return k == Wave ? is_wave(m, i) : k == Smooth ? is_smooth(i) : is_limit(i); }
    bool depends(const Instruction& i, const std::set<Id>& on, std::set<Id>& seen) const {
        if (i.op == spv::OpPhi) return false; // what comes from another round
        bool r = false;
        for_each_id(i, [&](Id x, size_t) {
            if (r || on.count(x)) { r = true; return; }
            if (!seen.insert(x).second) return;
            const Instruction* d = definition(x);
            r = d && depends(*d, on, seen);
        });
        return r;
    }
    Id vector(Id number, int n) {
        for (const auto& t : m.types) if (t.second.kind == Type::Vector && t.second.count == n && t.second.element == number) return t.first;
        Type t;
        t.kind = Type::Vector;
        t.count = n;
        t.element = number;
        const Id id = m.bound++;
        m.types[id] = t;
        return id;
    }
    Id constant(Id number, float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (const auto& c : m.constants) if (c.second.op == spv::OpConstant && c.second.type == number && c.second.ops[0] == bits) return c.first;
        return keep(spv::OpConstant, number, {bits});
    }
    Id keep(spv::Op op, Id type, std::vector<uint32_t> ops) {
        for (const auto& c : m.constants) if (c.second.op == op && c.second.type == type && c.second.ops == ops) return c.first;
        Instruction i;
        i.op = op;
        i.type = type;
        i.id = m.bound++;
        i.ops = std::move(ops);
        m.value_type[i.id] = type;
        m.constants[i.id] = i;
        return i.id;
    }
    Id add(spv::Op op, Id type, std::vector<uint32_t> ops, Id id = 0) {
        Instruction i;
        i.op = op;
        i.type = type;
        i.id = id ? id : m.bound++;
        i.ops = std::move(ops);
        m.value_type[i.id] = type;
        more.push_back(i);
        return i.id;
    }
    // x = y * constant: returns y
    Id without_factor(Id x, float& factor) const {
        const Instruction* d = definition(x);
        if (!d || d->op != spv::OpFMul || width(x) != 1 || m.has(x, spv::DecorationNoContraction) || m.has(x, spv::DecorationRelaxedPrecision)) return x;
        for (size_t k = 0; k < 2; ++k) {
            const auto c = m.constants.find(d->ops[k]);
            if (c == m.constants.end() || c->second.op != spv::OpConstant || m.is_constant(d->ops[1 - k])) continue;
            float v;
            std::memcpy(&v, &c->second.ops[0], 4);
            factor *= v;
            return d->ops[1 - k];
        }
        return x;
    }
    Id repeat(Id number, Id type, int lanes, float v) { return lanes == 1 ? constant(number, v) : keep(spv::OpConstantComposite, type, std::vector<uint32_t>(size_t(lanes), constant(number, v))); }
    Id waves(const std::vector<Instruction>& group, Id number, Id type, int lanes) {
        std::vector<uint32_t> angles, factors, offsets;
        for (const Instruction& g : group) {
            float factor = 0.15915494309f;
            angles.push_back(without_factor(g.ops[2], factor));
            for (int l = 0; l < width(g.id); ++l) {
                factors.push_back(constant(number, factor));
                offsets.push_back(constant(number, g.ops[1] == GLSLstd450Sin ? 0.25f : 0.5f));
            }
        }
        auto all = [&](float v) { return repeat(number, type, lanes, v); };
        // cos(2 pi t) as in Generator::cos_turns, but half a turn is added at once
        const Id x = angles.size() == 1 ? angles[0] : add(spv::OpCompositeConstruct, type, angles);
        const Id turns = add(spv::OpFAdd, type, {add(spv::OpFMul, type, {x, keep(spv::OpConstantComposite, type, factors)}), keep(spv::OpConstantComposite, type, offsets)});
        const Id part = add(spv::OpFSub, type, {add(spv::OpExtInst, type, {m.glsl, GLSLstd450Fract, turns}), all(0.5f)});
        const Id z = add(spv::OpFSub, type, {all(0.25f), add(spv::OpExtInst, type, {m.glsl, GLSLstd450FAbs, part})});
        const Id square = add(spv::OpFMul, type, {z, z});
        Id r = all(-15.0946426f);
        for (const float c : {42.0586939f, -76.7058597f, 81.6052493f, -41.3417022f, 6.28318531f}) r = add(spv::OpFAdd, type, {add(spv::OpFMul, type, {r, square}), all(c)});
        r = add(spv::OpFMul, type, {r, z});
        return r;
    }
    // t = x * scale + offset between 0 and 1, then t * t * (3 - 2 * t)
    Id smooth(const std::vector<Instruction>& group, Id number, Id type, int lanes) {
        std::vector<uint32_t> values, scales, offsets;
        for (const Instruction& g : group) {
            const int n = width(g.id);
            Id x = g.ops[4], low = g.ops[2];
            Id scale = add(spv::OpFDiv, g.type, {repeat(number, g.type, n, 1), add(spv::OpFSub, g.type, {g.ops[3], low})});
            // x = y * a + b with steady a and b goes into the same step.
            const Instruction* d = n == 1 ? definition(x) : nullptr;
            if (d && (d->op == spv::OpFAdd || d->op == spv::OpFSub) && !m.has(x, spv::DecorationNoContraction) && steady(d->ops[1])) {
                low = add(d->op == spv::OpFAdd ? spv::OpFSub : spv::OpFAdd, g.type, {low, d->ops[1]});
                x = d->ops[0];
                d = definition(x);
            } else if (d && d->op == spv::OpFAdd && !m.has(x, spv::DecorationNoContraction) && steady(d->ops[0])) {
                low = add(spv::OpFSub, g.type, {low, d->ops[0]});
                x = d->ops[1];
                d = definition(x);
            }
            offsets.push_back(add(spv::OpFNegate, g.type, {add(spv::OpFMul, g.type, {low, scale})}));
            if (d && d->op == spv::OpFMul && !m.has(x, spv::DecorationNoContraction) && steady(d->ops[0]) != steady(d->ops[1])) {
                const size_t k = steady(d->ops[0]) ? 0 : 1;
                scale = add(spv::OpFMul, g.type, {scale, d->ops[k]});
                x = d->ops[1 - k];
            }
            values.push_back(x);
            scales.push_back(scale);
        }
        auto all = [&](std::vector<uint32_t>& l) { return l.size() == 1 ? l[0] : add(spv::OpCompositeConstruct, type, l); };
        const Id t = add(spv::OpExtInst, type, {m.glsl, GLSLstd450FClamp, add(spv::OpFAdd, type, {add(spv::OpFMul, type, {all(values), all(scales)}), all(offsets)}), repeat(number, type, lanes, 0), repeat(number, type, lanes, 1)});
        const Id square = add(spv::OpFMul, type, {t, t});
        return add(spv::OpFMul, type, {square, add(spv::OpFAdd, type, {add(spv::OpFMul, type, {t, repeat(number, type, lanes, -2)}), repeat(number, type, lanes, 3)})});
    }
    Id limits(const std::vector<Instruction>& group, Id type) {
        std::vector<uint32_t> ops{m.glsl, group[0].ops[1]};
        for (size_t o = 2; o < group[0].ops.size(); ++o) {
            std::vector<uint32_t> l;
            for (const Instruction& g : group) l.push_back(g.ops[o]);
            ops.push_back(o == 2 ? add(spv::OpCompositeConstruct, type, l) : keep(spv::OpConstantComposite, type, l));
        }
        return add(spv::OpExtInst, type, ops);
    }
    bool step(Kind kind) {
        const int most = kind == Limit ? 2 : 4;
        for (size_t first = 0; first < code.size(); ++first) {
            if (!is(kind, code[first])) continue;
            std::vector<Instruction> group{code[first]};
            std::set<Id> ids{code[first].id};
            int lanes = width(code[first].id);
            for (size_t k = first + 1; k < code.size(); ++k) {
                if (!is(kind, code[k]) || lanes + width(code[k].id) > most || (kind == Limit && code[k].ops[1] != code[first].ops[1])) continue;
                std::set<Id> seen, back;
                bool ok = !depends(code[k], ids, seen);
                for (const Instruction& g : group) ok = ok && !depends(g, {code[k].id}, back);
                if (!ok) continue;
                group.push_back(code[k]);
                ids.insert(code[k].id);
                lanes += width(code[k].id);
            }
            if (group.size() == 1 && (kind == Limit || (kind == Wave && lanes < 3))) continue;
            const Type& t = m.type(group[0].type);
            const Id number = t.kind == Type::Vector ? t.element : group[0].type, type = lanes == 1 ? number : vector(number, lanes);
            more.clear();
            const Id r = kind == Wave ? waves(group, number, type, lanes) : kind == Smooth ? smooth(group, number, type, lanes) : limits(group, type);
            uint32_t l = 0;
            for (const Instruction& g : group) {
                const uint32_t n = uint32_t(width(g.id));
                if (n == uint32_t(lanes)) more.back().id = g.id; // the last step gets the name
                else if (n == 1) add(spv::OpCompositeExtract, g.type, {r, l}, g.id);
                else {
                    std::vector<uint32_t> ops{r, r};
                    for (uint32_t k = 0; k < n; ++k) ops.push_back(l + k);
                    add(spv::OpVectorShuffle, g.type, ops, g.id);
                }
                l += n;
            }
            // Everything stays where it is, only what the group needs moves in front of it.
            std::vector<Instruction> old;
            for (size_t k = 0; k < code.size(); ++k) {
                if (k == first) old.insert(old.end(), more.begin(), more.end());
                if (!ids.count(code[k].id) || !code[k].id) old.push_back(code[k]);
            }
            code = std::move(old);
            index();
            std::vector<Instruction> sorted;
            std::set<Id> done;
            auto put = [&](auto& self, const Instruction& i) -> void {
                if (i.id && !done.insert(i.id).second) return;
                if (i.op != spv::OpPhi) for_each_id(i, [&](Id q, size_t) { const Instruction* d = definition(q); if (d && !done.count(q)) self(self, *d); });
                sorted.push_back(i);
            };
            for (const Instruction& i : code) put(put, i);
            code = std::move(sorted);
            index();
            return true;
        }
        return false;
    }
};
} // namespace

void join_waves(Module& m, bool limits) {
    for (Function& f : m.functions) {
        std::map<Id, Instruction> defined;
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) if (i.id) defined[i.id] = i;
        for (Block& b : f.blocks) {
            // Without writes to memory the order is free. Outputs may be written, if nothing reads them.
            auto output = [&](const Instruction& i) { return m.type_of(i.ops[0]).storage == spv::StorageClassOutput; };
            if (std::any_of(b.code.begin(), b.code.end(), [&](const Instruction& i) {
                    return i.op == spv::OpFunctionCall || i.op == spv::OpCopyMemory || (i.op == spv::OpStore && !output(i)) || (i.op == spv::OpLoad && output(i)); })) continue;
            WaveJoiner j{m, b.code, {}, {}, &defined};
            j.index();
            while (j.step(WaveJoiner::Wave) || j.step(WaveJoiner::Smooth) || (limits && j.step(WaveJoiner::Limit))) {}
        }
    }
}

void join_extremes(Module& m) {
    for (Function& f : m.functions) {
        std::map<Id, int> uses;
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) for_each_id(i, [&](Id id, size_t) { ++uses[id]; });
        for (Block& b : f.blocks) {
            WaveJoiner j{m, b.code, {}, {}, nullptr};
            j.index();
            std::map<std::pair<Id, Id>, Id> pairs; // the largest and the least of the same numbers share them
            auto extreme = [&](const Instruction& i) {
                return i.op == spv::OpExtInst && i.ops[0] == m.glsl && (i.ops[1] == GLSLstd450FMin || i.ops[1] == GLSLstd450FMax) && m.type(i.type).kind == Type::Float && !m.has(i.id, spv::DecorationNoContraction);
            };
            std::set<Id> inner;
            const std::vector<Instruction> code = b.code;
            std::vector<Instruction> r;
            std::map<Id, std::vector<Id>> leaves;
            for (const Instruction& i : code) {
                if (!extreme(i)) continue;
                std::vector<Id>& l = leaves[i.id];
                for (size_t k = 2; k < 4; ++k) {
                    const Instruction* d = j.definition(i.ops[k]);
                    if (d && extreme(*d) && d->ops[1] == i.ops[1] && uses[d->id] == 1) { inner.insert(d->id); const std::vector<Id> more = leaves[d->id]; l.insert(l.end(), more.begin(), more.end()); }
                    else l.push_back(i.ops[k]);
                }
            }
            bool any = false;
            for (const Instruction& i : code) {
                if (!extreme(i)) { r.push_back(i); continue; }
                std::vector<Id> l = leaves[i.id], fixed;
                std::sort(l.begin(), l.end());
                l.erase(std::unique(l.begin(), l.end()), l.end());
                for (size_t k = 0; k < l.size();) if (m.is_constant(l[k])) { fixed.push_back(l[k]); l.erase(l.begin() + long(k)); } else ++k;
                if (inner.count(i.id) || l.size() < 4) { r.push_back(i); continue; } // what is not needed any more goes later
                any = true;
                j.more.clear();
                const Id type = j.vector(i.type, 2);
                std::vector<Id> two;
                size_t k = 0;
                for (; k + 1 < l.size(); k += 2) {
                    Id& p = pairs[{l[k], l[k + 1]}];
                    if (!p) p = j.add(spv::OpCompositeConstruct, type, {l[k], l[k + 1]});
                    two.push_back(p);
                }
                Id v = two[0];
                for (size_t q = 1; q < two.size(); ++q) v = j.add(spv::OpExtInst, type, {m.glsl, i.ops[1], v, two[q]});
                std::vector<Id> rest(l.begin() + long(k), l.end());
                rest.insert(rest.end(), fixed.begin(), fixed.end());
                const Id x = j.add(spv::OpCompositeExtract, i.type, {v, 0}), y = j.add(spv::OpCompositeExtract, i.type, {v, 1});
                Id s = j.add(spv::OpExtInst, i.type, {m.glsl, i.ops[1], x, y}, rest.empty() ? i.id : 0);
                for (size_t q = 0; q < rest.size(); ++q) s = j.add(spv::OpExtInst, i.type, {m.glsl, i.ops[1], s, rest[q]}, q + 1 == rest.size() ? i.id : 0);
                r.insert(r.end(), j.more.begin(), j.more.end());
            }
            if (!any) continue;
            // Unused steps of the old chains
            std::map<Id, int> now;
            for (const Instruction& i : r) for_each_id(i, [&](Id id, size_t) { ++now[id]; });
            for (size_t k = r.size(); k-- > 0;) if (inner.count(r[k].id) && !now[r[k].id]) { for_each_id(r[k], [&](Id id, size_t) { --now[id]; }); r.erase(r.begin() + long(k)); }
            b.code = std::move(r);
        }
    }
}

bool join_alpha(Module& m) {
    if (m.stage != Stage::Fragment) return false;
    Id four = 0;
    for (const auto& t : m.types) if (t.second.kind == Type::Vector && t.second.count == 4 && m.type(t.second.element).kind == Type::Float) four = t.first;
    bool changed = false;
    for (Function& f : m.functions)
        for (Block& b : f.blocks) {
            // Without writes to memory the order is free.
            if (!four || std::any_of(b.code.begin(), b.code.end(), [&](const Instruction& i) { return i.op == spv::OpPhi || i.op == spv::OpVariable || i.op == spv::OpFunctionCall || (i.op == spv::OpStore && m.type_of(i.ops[0]).storage != spv::StorageClassOutput); })) continue;
            AlphaJoiner j{m, b.code, four, {}};
            j.index();
            while (j.step()) changed = true;
            while (j.pad()) changed = true;
        }
    return changed;
}

} // namespace vsc::spirv
