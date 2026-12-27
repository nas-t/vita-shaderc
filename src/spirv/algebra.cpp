// Shorter arithmetic with nearly the same result: common squares and roots are
// calculated once, sums are ordered so that every product becomes part of an
// instruction with it, and factors that are the same for all pixels go together.
// Works on SPIR-V instructions and leaves everything marked `precise` alone.
#include "vita_shaderc/spirv/algebra.hpp"

#include <algorithm>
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
        for (const Block& b : f.blocks) for (const Instruction& i : b.code) if (i.op == spv::OpDot) ++dots[unsigned_pair(i.ops[0], i.ops[1])]; else if (i.op == spv::OpExtInst && i.ops[0] == m.glsl && i.ops[1] == GLSLstd450Reflect) ++dots[unsigned_pair(i.ops[2], i.ops[3])];
        each([&](const Instruction& i) { roots(i); });
        share();
        each([&](const Instruction& i) { product(i); });
        each([&](const Instruction& i) { sum(i); });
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
            for (const Instruction& i : code) g(i);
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
        defined[i.id] = i;
        block[i.id] = here;
        out.push_back(i);
        return i.id;
    }
    Id one(Id type) {
        for (const auto& c : m.constants) if (c.second.op == spv::OpConstant && c.second.type == type && c.second.ops[0] == 0x3f800000u) return c.first;
        Instruction i;
        i.op = spv::OpConstant;
        i.type = type;
        i.id = m.bound++;
        i.ops = {0x3f800000u};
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
        if (i.op == spv::OpFDiv && !precise(i.id)) {
            // a / sqrt(x) needs one step less with the reciprocal root.
            const Instruction* d = definition(i.ops[1]);
            if (d && d->op == spv::OpExtInst && d->ops[0] == m.glsl && d->ops[1] == GLSLstd450Sqrt && !precise(i.ops[1])) {
                const Id one_id = m.type_of(i.ops[0]).kind == Type::Vector ? 0 : one(i.type), x = d->ops[2];
                if (i.ops[0] == one_id) emit(spv::OpExtInst, i.type, {m.glsl, uint32_t(GLSLstd450InverseSqrt), x}, i.id);
                else emit(spv::OpFMul, i.type, {i.ops[0], emit(spv::OpExtInst, i.type, {m.glsl, uint32_t(GLSLstd450InverseSqrt), x})}, i.id);
                return;
            }
        }
        const uint32_t k = i.op == spv::OpExtInst && i.ops[0] == m.glsl ? i.ops[1] : 0;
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
        while (factors && factor_out(terms)) changed = true;
        const int products = int(std::count_if(terms.begin(), terms.end(), [](const Term& t) { return t.product; })), others = int(terms.size()) - products;
        if (!changed && (others ? others - 1 : 0) + products >= adds + products - fused) { out.push_back(i); return; }
        if (changed && terms.size() == 1) {
            // The last step gets the name of the whole.
            if (terms[0].minus) emit(spv::OpFNegate, i.type, {terms[0].id}, i.id);
            else { Instruction last = out.back(); last.id = i.id; out.back() = last; defined[i.id] = last; }
            return;
        }
        std::stable_sort(terms.begin(), terms.end(), [](const Term& a, const Term& b) { return std::tuple(a.product, a.minus) < std::tuple(b.product, b.minus); });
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

} // namespace vsc::spirv
