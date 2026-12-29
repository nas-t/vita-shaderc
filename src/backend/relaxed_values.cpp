// Arithmetic of `mediump` values with 16-bit numbers. A pair of registers holds
// four of them, and one instruction calculates with all four, so colours take
// about half the instructions. Values that others need with 32 bits are unpacked
// where they are calculated, and 32-bit values are packed where they are first read.
#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>

#include "vita_shaderc/backend/generator.hpp"
#include "vita_shaderc/usse/encoder.hpp"

namespace vsc::backend {

using usse::Bank;
using usse::Opcode;
using usse::Reg;

namespace {
Word negated(Word w) {
    if (w.kind == Word::Constant) w.bits ^= 0x80000000u;
    else if (w.kind == Word::Value) w.neg = !w.neg;
    return w;
}
bool is_texel(spv::Op op) {
    return op == spv::OpImageSampleImplicitLod || op == spv::OpImageSampleExplicitLod || op == spv::OpImageSampleProjImplicitLod || op == spv::OpImageSampleProjExplicitLod;
}
int whole_words(int mask) { return (mask & 3 ? 3 : 0) | (mask & 12 ? 12 : 0); }
bool all_equal(const Words& w, uint32_t bits) {
    return std::all_of(w.begin(), w.end(), [&](const Word& x) { return x.kind == Word::Undefined || (x.kind == Word::Constant && x.bits == bits); });
}
} // namespace

// ---- which values ----

bool Generator::is_uniform(const Word& w) const {
    if (w.kind == Word::Constant) return true;
    if (w.kind != Word::Value) return false;
    if (map.default_buffer && w.id == map.default_buffer) return true;
    const Instruction* d = map.definition(w.id);
    return d && (constant_code.count(d) || use.uniform.count(d));
}

int Generator::color_lane(Id id, int w) const {
    int lane = -1;
    for (const Final& x : finals) {
        if (x.value.kind != Word::Value || x.value.id != id || x.value.index != w) continue;
        if (out.interface.outputs[x.output].kind != gxm::Output::Color) return -1;
        lane = x.component;
    }
    return lane;
}

// Can this user of a word read 16 bits?
bool Generator::reads_half(const Instruction* u, Id id, int w) {
    if (u->op == spv::OpSelect) {
        const auto t = half_tests.find(u);
        if (t != half_tests.end() && t->second == id) return true;
        if (!relaxed.count(u)) return false;
        for (size_t o = 1; o < 3; ++o) for (const Word& x : map.of(u->ops[o])) if (x.kind == Word::Value && x.id == id) return true;
        return false;
    }
    if (half_test(u)) return true;
    return relaxed.count(u) || (u->op == spv::OpReturn && color_lane(id, w) >= 0);
}

bool Generator::uniform_choice(const Instruction& i) {
    for (size_t o = 1; o < 3; ++o) for (const Word& x : map.of(i.ops[o])) if (!is_uniform(x)) return false;
    return true;
}

bool Generator::half_test(const Instruction* c) {
    if (c->op != spv::OpFOrdLessThanEqual && c->op != spv::OpFOrdEqual) return false;
    const Words& x = map.of(c->ops[0]);
    const Words& zero = map.of(c->ops[1]);
    if (x.size() != 1 || x[0].kind != Word::Value || is_uniform(x[0]) || x[0].neg || x[0].abs || zero[0].kind != Word::Constant || (zero[0].bits & 0x7fffffffu)) return false;
    const auto& users = use.users(c->id, 0);
    return users.size() == 1 && (*users.begin())->op == spv::OpSelect && relaxed.count(*users.begin()) && use.block(*users.begin()) == use.block(c);
}
// Such a number fills all lanes, since each lane of the choice tests its own.
bool Generator::only_tested(const Instruction& i) {
    if (m.words(i.type) != 1) return false;
    const auto& users = use.users(i.id, 0);
    return !users.empty() && std::all_of(users.begin(), users.end(), [&](const Instruction* u) { return half_test(u); });
}

void Generator::find_relaxed_values() {
    if (!fragment || !options.optimize || !options.half || !options.wide || !options.mediump || !layout.half_values) return;
    std::vector<const Instruction*> texels;
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if (!i.id || !i.type || !use.needed(i)) continue;
            if (is_texel(i.op)) { texels.push_back(&i); continue; }
            const Type& t = m.type(i.type);
            const Type& number = t.kind == Type::Vector ? m.type(t.element) : t;
            // One condition chooses between uniforms or constants for others with 16 bits, or between mediump values.
            if (i.op == spv::OpSelect && number.kind == Type::Float && !use.uniform.count(&i) && !map.is_alias(i)) {
                const Words& c = map.of(i.ops[0]);
                bool ok = std::all_of(c.begin(), c.end(), [&](const Word& x) { return x == c[0]; });
                if (ok && (uniform_choice(i) || (m.has(i.id, spv::DecorationRelaxedPrecision) && !m.has(i.id, spv::DecorationNoContraction)))) relaxed.insert(&i);
                continue;
            }
            if (number.kind != Type::Float || !m.has(i.id, spv::DecorationRelaxedPrecision) || m.has(i.id, spv::DecorationNoContraction)) continue;
            if (use.uniform.count(&i) || map.is_alias(i)) continue;
            switch (i.op) {
            case spv::OpFAdd: case spv::OpFSub: case spv::OpFMul: case spv::OpVectorTimesScalar: break;
            case spv::OpExtInst:
                switch (i.ops[1]) {
                case GLSLstd450FMix: case GLSLstd450FClamp: case GLSLstd450NClamp: case GLSLstd450FMin: case GLSLstd450NMin: case GLSLstd450FMax: case GLSLstd450NMax: case GLSLstd450Fma: break;
                default: continue;
                }
                break;
            default: continue;
            }
            relaxed.insert(&i);
        }
    // A number between others with 32 bits stays one of them.
    for (bool again = true; again;) {
        again = false;
        relaxed_texels.clear();
        for (const Instruction* t : texels) {
            // The texture unit gives 16 bits faster, so a mediump sampler always does.
            bool ok = true;
            if (!m.has(t->id, spv::DecorationRelaxedPrecision)) for (int w = 0; w < 4; ++w) for (const Instruction* u : use.users(t->id, w)) ok = ok && reads_half(u, t->id, w);
            if (ok) relaxed_texels.insert(t->id);
        }
        for (const EarlyTexture& t : early_textures) {
            const bool all = std::all_of(t.users.begin(), t.users.end(), [&](const Instruction* i) { return !use.needed(*i) || relaxed_texels.count(i->id); });
            if (!all) for (const Instruction* i : t.users) relaxed_texels.erase(i->id);
        }
        // They must have to do with a texel, the colour or a vector, directly or through each other.
        std::set<const Instruction*> kept;
        for (bool more = true; more;) {
            more = false;
            for (const Instruction* r : relaxed) {
                if (kept.count(r)) continue;
                const std::vector<int> lanes = needed_lanes(*r);
                bool near = lanes.size() > 2, all = true;
                for (int w : lanes) {
                    for (const Instruction* u : use.users(r->id, w)) { near = near || kept.count(u) || half_test(u) || (u->op == spv::OpReturn && reads_half(u, r->id, w)); all = all && relaxed.count(u); }
                    for (const Word& x : use.operands(*r, w)) {
                        const Instruction* d = x.kind == Word::Value ? map.definition(x.id) : nullptr;
                        near = near || (d && (kept.count(d) || relaxed_texels.count(x.id)));
                    }
                }
                if (near && (r->op != spv::OpSelect || all || !uniform_choice(*r))) { kept.insert(r); more = true; }
            }
        }
        again = kept.size() != relaxed.size();
        relaxed = std::move(kept);
    }
    if (relaxed.empty() && std::none_of(texels.begin(), texels.end(), [&](const Instruction* t) { return relaxed_texels.count(t->id) && m.has(t->id, spv::DecorationRelaxedPrecision); })) relaxed_texels.clear();
    use.relaxed = relaxed;
    // The comparisons soon become part of the choices.
    for (const Instruction* r : relaxed) if (use.needed(*r) && only_tested(*r)) tested.insert(r);
    std::map<const Instruction*, Id> tests;
    for (const Instruction* r : relaxed) {
        if (r->op != spv::OpSelect) continue;
        const Word c = map.of(r->ops[0]).at(0);
        const Instruction* t = c.kind == Word::Value ? map.definition(c.id) : nullptr;
        if (t && half_test(t)) tests[r] = map.of(t->ops[0]).at(0).id;
    }
    half_tests = std::move(tests);
}

// Everything that needs the result of Usage::fuse()
void Generator::plan_relaxed_values() {
    if (relaxed.empty() && relaxed_texels.empty()) return;
    // The parts of the colour are calculated in one place, if they do not overlap.
    // A Mad overwrites whole words, so it must come first.
    int taken = 0;
    std::vector<std::pair<const Instruction*, const Final*>> parts;
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code)
            for (const Final& x : finals) if (relaxed.count(&i) && x.value.kind == Word::Value && x.value.id == i.id) { parts.push_back({&i, &x}); break; }
    for (const auto& [d, final] : parts) {
        const Final& x = *final;
        const Word& w = x.value;
        if (w.neg || w.abs || color_parts.count(w.id) || out.interface.outputs[x.output].kind != gxm::Output::Color) continue;
        const bool single = m.words(d->type) == 1;
        int mask = 0;
        bool ok = true;
        if (single) mask = 1 << x.component;
        else for (int l : needed_lanes(*d)) { mask |= 1 << l; const int c = color_lane(w.id, l); ok = ok && (c < 0 || c == l); }
        if (!ok || ((ends_with_mad(*d) ? whole_words(mask) : mask) & taken)) continue;
        taken |= mask;
        color_parts.insert(w.id);
        if (single) half_lane[w.id] = x.component;
    }
    // Until where is the 16-bit copy of other values needed?
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        int at = use.begin(int(b));
        for (const Instruction& i : f.blocks[b].code) {
            const int here = at++;
            std::vector<Words> all;
            if (relaxed.count(&i) && !needed_lanes(i).empty()) all = half_operands(i);
            else if (i.op == spv::OpReturn) all.push_back(color_words());
            for (const Words& w : all)
                for (const Word& x : w) {
                    if (x.kind != Word::Value || is_uniform(x) || is_half(x.id)) continue;
                    Copy& c = copies[{int(b), x.id, x.index / 4}];
                    c.lanes |= 1 << (x.index & 3);
                    c.last = here;
                }
        }
    }
}

// Is the last instruction of this calculation a Mad?
bool Generator::ends_with_mad(const Instruction& i) {
    if (i.op == spv::OpFAdd || i.op == spv::OpFSub) {
        for (int l : needed_lanes(i)) for (size_t o = 0; o < 2; ++o) { const Words& w = map.of(i.ops[o]); const Word& x = w.at(w.size() == 1 ? 0 : size_t(l)); if (x.kind == Word::Value && use.fused(x.id, x.index)) return true; }
        return false;
    }
    return i.op == spv::OpExtInst && (i.ops[1] == GLSLstd450Fma || i.ops[1] == GLSLstd450FMix);
}

Words Generator::color_words() const {
    Words w(4, Word::constant(0.0f));
    w[3] = Word::constant(1.0f);
    for (const Final& x : finals)
        if (x.value.kind != Word::Undefined && out.interface.outputs[x.output].kind == gxm::Output::Color) w[size_t(x.component)] = x.value;
    return w;
}

// The operands of a calculation, each with the words for four lanes. A product
// that became part of a sum gives three of them.
std::vector<Words> Generator::half_operands(const Instruction& i) {
    const bool single = m.words(i.type) == 1;
    const int shift = single ? lane_of(i.id) : 0;
    std::vector<Words> r;
    const auto word = [&](Id id, int l) { const Words& w = map.of(id); return w.at(w.size() == 1 ? 0 : size_t(l)); };
    const std::vector<int> lanes = needed_lanes(i);
    if (i.op == spv::OpExtInst) {
        for (size_t k = 2; k < i.ops.size(); ++k) {
            r.push_back(Words(4));
            for (int l : lanes) r.back()[size_t(l + shift)] = word(i.ops[k], l);
        }
        return r;
    }
    if (i.op == spv::OpSelect) {
        r.assign(2, Words(4));
        for (int l : lanes) for (size_t o = 0; o < 2; ++o) r[o][size_t(l + shift)] = word(i.ops[o + 1], l);
        return r;
    }
    const bool sum = i.op == spv::OpFAdd || i.op == spv::OpFSub;
    bool products = false;
    for (int l : lanes) for (size_t o = 0; o < 2 && sum; ++o) { const Word x = word(i.ops[o], l); products = products || (x.kind == Word::Value && use.fused(x.id, x.index)); }
    r.assign(products ? 3 : 2, Words(4));
    for (int l : lanes) {
        const size_t to = size_t(l + shift);
        Word x = word(i.ops[0], l), y = word(i.ops[1], l);
        if (i.op == spv::OpFSub) y = negated(y);
        if (!products) { r[0][to] = x; r[1][to] = y; continue; }
        if (!(x.kind == Word::Value && use.fused(x.id, x.index))) std::swap(x, y);
        r[2][to] = y;
        if (!(x.kind == Word::Value && use.fused(x.id, x.index))) { r[0][to] = x; r[1][to] = Word::constant(1.0f); continue; }
        const Instruction& p = *map.definition(x.id);
        r[0][to] = word(p.ops[0], x.index);
        r[1][to] = word(p.ops[1], x.index);
        if (x.neg) r[0][to] = negated(r[0][to]);
    }
    return r;
}

// ---- operands ----

// Uniforms and constants: the secondary program packs them.
Generator::Half Generator::uniform_half(const Words& in, const Words* minus) {
    Half h;
    if (!minus) {
        const Word* first = nullptr;
        bool same = true, row = true;
        for (const Word& x : in) {
            if (x.kind == Word::Undefined) continue;
            if (!first) first = &x;
            same = same && x == *first;
            row = row && x.kind == Word::Value && x.id == map.default_buffer && map.default_buffer && !x.abs && x.neg == first->neg && x.index / 4 == first->index / 4;
        }
        if (!first || (same && first->kind == Word::Constant)) {
            const uint32_t b = first ? half_bits(as_float(first->bits)) : 0;
            const Reg r = b ? e.literal(b | b << 16) : Reg{Bank::Constant, 0};
            h.r = {r.bank, r.n & ~1};
            for (int& p : h.pick) p = 2 * (r.n & 1);
            return h;
        }
        if (row && (first->index | 3) < out.register_words) {
            // The whole vector, for all who read a part of it
            Words all;
            for (int k = 0; k < 4; ++k) all.push_back(Word::value(first->id, (first->index & ~3) + k));
            for (size_t l = 0; l < 4; ++l) h.pick[l] = in[l].kind == Word::Undefined ? -1 : in[l].index & 3;
            h.neg = first->neg;
            h.r = packed_uniforms(all, nullptr);
            return h;
        }
    }
    Words list, other;
    for (size_t l = 0; l < 4; ++l) {
        if (in[l].kind == Word::Undefined) continue;
        size_t k = 0;
        while (k < list.size() && !(list[k] == in[l] && (!minus || other[k] == (*minus)[l]))) ++k;
        if (k == list.size()) { list.push_back(in[l]); if (minus) other.push_back((*minus)[l]); }
        h.pick[l] = int(k);
    }
    h.r = packed_uniforms(list, minus ? &other : nullptr);
    return h;
}

Reg Generator::packed_uniforms(const Words& w, const Words* minus) {
    std::vector<uint64_t> key;
    for (const Words* l : {&w, minus}) {
        if (!l) continue;
        for (const Word& x : *l) { key.push_back(uint64_t(x.kind) << 40 | uint64_t(x.neg) << 33 | uint64_t(x.abs) << 32 | (x.kind == Word::Constant ? x.bits : x.id)); key.push_back(uint64_t(x.index)); }
        key.push_back(~uint64_t(0));
    }
    const auto known = uniform_halves.find(key);
    if (known != uniform_halves.end()) return known->second;
    auto values = [&](const Words& l) { Vec v; for (const Word& x : l) v.push_back(source(x, Kind::Float)); return v; };
    auto pack = [&](Reg d) { e.pack_half(d, minus ? e.sub(values(w), values(*minus)) : values(w)); };
    if (!e.uniform_code) { const Reg d = e.scratch(2)[0]; pack(d); return d; }
    return uniform_halves[key] = e.in_secondary(2, pack);
}

Generator::Half Generator::half_source(const Words& w) {
    const Word* first = nullptr;
    bool uniform = true, one = true;
    for (const Word& x : w) {
        if (x.kind == Word::Undefined) continue;
        if (!first) first = &x;
        uniform = uniform && is_uniform(x);
        one = one && x.kind == Word::Value && !is_uniform(x) && x.id == first->id && x.neg == first->neg && x.abs == first->abs && x.index / 4 == first->index / 4;
    }
    if (!first || uniform) return uniform_half(w);
    if (!one) {
        Half h;
        h.r = e.scratch(2)[0];
        for (int l = 0; l < 4; ++l) h.pick[l] = w[size_t(l)].kind == Word::Undefined ? -1 : l;
        assemble(h.r, w, 0);
        return h;
    }
    Half h;
    h.neg = first->neg;
    h.abs = first->abs;
    int shift = 0;
    if (is_half(first->id)) { h.r = half_places.at(first->id); shift = lane_of(first->id); }
    else {
        Copy& c = copies.at({block, first->id, first->index / 4});
        if (!c.r.valid()) {
            Vec v(4);
            int any = 0;
            while (!(c.lanes >> any & 1)) ++any;
            for (int l = 0; l < 4; ++l) v[size_t(l)] = source(Word::value(first->id, (first->index & ~3) + (c.lanes >> l & 1 ? l : any)), Kind::Float);
            c.r = free_pair();
            for (int k = 0; k < 2; ++k) e.file.expire_at({c.r.bank, c.r.n + k}, std::max(c.last, position));
            e.pack_half(c.r, v);
        }
        h.r = c.r;
    }
    for (size_t l = 0; l < 4; ++l) h.pick[l] = w[l].kind == Word::Undefined ? -1 : (w[l].index & 3) + shift;
    return h;
}

// Puts words from different places together. written: lanes of d that must stay
void Generator::assemble(Reg d, const Words& w, int written) {
    struct Piece { Half h; int mask; };
    std::vector<Piece> pieces;
    int done = 0;
    for (int l = 0; l < 4; ++l) {
        if (w[size_t(l)].kind == Word::Undefined || (done >> l & 1)) continue;
        const Word& x = w[size_t(l)];
        Words part(4);
        int mask = 0;
        for (int k = l; k < 4; ++k) {
            const Word& y = w[size_t(k)];
            if (y.kind == Word::Undefined || (done >> k & 1)) continue;
            const bool same = is_uniform(x) ? is_uniform(y) : !is_uniform(y) && y.id == x.id && y.neg == x.neg && y.abs == x.abs && y.index / 4 == x.index / 4;
            if (same) { part[size_t(k)] = y; mask |= 1 << k; }
        }
        done |= mask;
        pieces.push_back({half_source(part), mask});
    }
    // What lies in d itself comes first.
    std::stable_partition(pieces.begin(), pieces.end(), [&](const Piece& p) { return p.h.r == d; });
    for (const Piece& p : pieces) { half_copy(d, p.mask, p.h, written != 0); written |= p.mask; }
}

void Generator::half_copy(Reg d, int mask, const Half& h, bool keep) {
    usse::Instruction i;
    i.op = Opcode::Add;
    i.wide = 1;
    i.half = true;
    i.mask = uint8_t(mask);
    i.keep = keep;
    i.d = d;
    i.s[0].r = h.r;
    i.s[0].neg = h.neg;
    i.s[0].abs = h.abs;
    for (size_t l = 0; l < 4; ++l) { i.s[0].pick[l] = uint8_t(std::max(h.pick[l], 0)); i.s[1].pick[l] = 0; }
    i.s[1].r = {Bank::Constant, 0};
    e.emit(i);
}

void Generator::half_emit(Opcode op, Reg d, int mask, bool keep, std::vector<Half> s) {
    const bool mad = op == Opcode::Mad;
    if (mad) { s[1].neg = s[1].neg != s[0].neg; s[0].neg = false; }
    if (op == Opcode::Mul) { s[0].neg = s[0].neg != s[1].neg; s[1].neg = false; }
    const int write = mad ? whole_words(mask) : mask;
    const int lanes = mask >= 8 ? 4 : mask >= 4 ? 3 : mask >= 2 ? 2 : 1;
    auto fits = [&](Half& h, int slot) {
        if (mad && slot == 0 && (h.neg || h.abs || (h.r.bank != Bank::Temp && h.r.bank != Bank::Primary))) return false;
        if (!mad && slot == 1 && h.neg) return false;
        for (int l = 0; l < 4; ++l) if (!(mask >> l & 1)) h.pick[l] = -1;
        return usse::complete_picks(op, slot, h.pick, lanes);
    };
    std::vector<Half> best;
    int most = -1;
    for (int swap = 0; swap < 2; ++swap) {
        std::vector<Half> t = s;
        if (swap) {
            std::swap(t[0], t[1]);
            if (mad) { t[1].neg = t[1].neg != t[0].neg; t[0].neg = false; }
        }
        int n = 0;
        for (size_t k = 0; k < t.size(); ++k) { Half x = t[k]; n += fits(x, int(k)); }
        if (n > most) { most = n; best = t; }
    }
    usse::Instruction i;
    i.op = op;
    i.wide = 1;
    i.half = true;
    i.mask = uint8_t(write);
    i.keep = keep;
    i.d = d;
    for (size_t k = 0; k < best.size(); ++k) {
        Half h = best[k];
        if (!fits(h, int(k))) {
            h = best[k];
            const Reg t = e.scratch(2)[0];
            half_copy(t, mask, h, false);
            h = {};
            h.r = t;
            for (int l = 0; l < 4; ++l) h.pick[l] = l;
            if (!fits(h, int(k))) throw Error("internal error: operand with 16 bits");
        }
        i.s[k].r = h.r;
        i.s[k].neg = h.neg;
        i.s[k].abs = h.abs;
        for (size_t l = 0; l < 4; ++l) i.s[k].pick[l] = uint8_t(std::max(h.pick[l], 0));
    }
    e.emit(i);
}

// ---- operations ----

// The first two primary attributes stay free for the colour, if possible.
Reg Generator::free_pair() {
    const Reg x{Bank::Primary, 0}, y{Bank::Primary, 1};
    const bool both = !e.file.used(x) && !e.file.used(y);
    if (both) e.file.reserve(Bank::Primary, 0, 2);
    Reg r = e.file.take(Bank::Primary, 2, 0, e.file.top(Bank::Primary));
    if (!r.valid()) r = e.file.take(Bank::Temp, 2, 0);
    if (both) { e.file.release(x); e.file.release(y); }
    if (!r.valid()) throw usse::OutOfRegisters{"temporary registers"};
    return r;
}

// The registers of a result. The last instruction for it may read what lay there before.
Reg Generator::half_target(const Instruction& i, bool& keep) {
    keep = false;
    if (color_parts.count(i.id)) {
        if (color_pair.valid()) { keep = true; return color_pair; }
        const int end = 1 << 29;
        const Reg x{Bank::Primary, 0}, y{Bank::Primary, 1};
        auto free = [&](Reg r) { return !e.file.used(r) || e.file.end_of(r) == position; };
        if (out.phases == 1 && free(x) && free(y)) {
            for (const Reg& r : {x, y}) if (e.file.used(r)) e.file.extend(r, end); else { e.file.reserve(r.bank, r.n, 1); e.file.expire_at(r, end); }
            return color_pair = x;
        }
        if (out.phases == 1) {
            color_pair = free_pair();
            for (int k = 0; k < 2; ++k) e.file.expire_at({color_pair.bank, color_pair.n + k}, end);
        } else {
            // Temporary registers do not survive the change of the phase.
            const bool first = !e.file.used(x) && !e.file.used(y);
            if (first) e.file.reserve(Bank::Primary, 0, 2);
            color_pair = e.file.take(Bank::Primary, 2, 0);
            if (first) { e.file.release(x); e.file.release(y); }
            if (!color_pair.valid()) throw usse::OutOfRegisters{"registers"};
            for (int k = 0; k < 2; ++k) e.file.expire_at({Bank::Primary, color_pair.n + k}, end);
        }
        return color_pair;
    }
    const Reg r = free_pair();
    for (int k = 0; k < 2; ++k) e.file.expire_at({r.bank, r.n + k}, last_use(i.id));
    return r;
}

bool Generator::relaxed_operation(const Instruction& i) {
    if (relaxed_texels.count(i.id)) {
        const Reg r = free_pair();
        for (int k = 0; k < 2; ++k) e.file.expire_at({r.bank, r.n + k}, last_use(i.id));
        half_places[i.id] = r;
        sample(i, {r, {r.bank, r.n + 1}});
        unpack_for_others(i);
        return true;
    }
    if (!relaxed.count(&i)) return false;
    const std::vector<int> lanes = needed_lanes(i);
    std::vector<Words> w = half_operands(i);
    const int shift = lane_of(i.id);
    int mask = 0;
    for (int l : lanes) mask |= 1 << (l + shift);
    if (tested.count(&i)) {
        for (Words& x : w) x = Words(4, x[size_t(shift)]);
        mask = 15;
    }
    bool keep;
    const Reg d = half_target(i, keep);
    half_places[i.id] = d;
    auto between = [&]() { return e.scratch(2)[0]; };
    auto place = [&](Reg r) { Half h; h.r = r; for (int l = 0; l < 4; ++l) h.pick[l] = l; return h; };
    auto uniform = [&](const Words& x) { return std::all_of(x.begin(), x.end(), [&](const Word& y) { return y.kind == Word::Undefined || is_uniform(y); }); };
    auto opposite = [](Half h) { h.neg = !h.neg; return h; };
    switch (i.op) {
    case spv::OpFMul: case spv::OpVectorTimesScalar: half_emit(Opcode::Mul, d, mask, keep, {half_source(w[0]), half_source(w[1])}); break;
    case spv::OpFAdd: case spv::OpFSub: {
        std::vector<Half> s;
        for (const Words& x : w) s.push_back(half_source(x));
        half_emit(s.size() == 3 ? Opcode::Mad : Opcode::Add, d, mask, keep, s);
        break;
    }
    case spv::OpSelect: {
        const Word c = map.of(i.ops[0]).at(0);
        Reg from[2];
        for (size_t o = 0; o < 2; ++o) {
            Words all = w[o];
            for (int l = 0; l < 4; ++l) if (!(mask >> l & 1)) all[size_t(l)] = w[o][size_t(lanes[0] + shift)];
            if (uniform(w[o])) { from[o] = packed_uniforms(all, nullptr); continue; }
            const Half h = half_source(w[o]);
            bool plain = !h.neg && !h.abs;
            for (int l = 0; l < 4; ++l) plain = plain && (!(mask >> l & 1) || h.pick[l] == l);
            from[o] = plain ? h.r : e.scratch(2)[0];
            if (!plain) half_copy(from[o], mask, h, false);
        }
        const Reg to = keep ? e.scratch(2)[0] : d; // whole words are written
        const Instruction* test = c.kind == Word::Value && use.fused(c.id, c.index) ? map.definition(c.id) : nullptr;
        if (test && half_tests.count(&i)) {
            const Word x = map.of(test->ops[0]).at(0);
            Reg r;
            if (tested.count(map.definition(x.id))) r = half_places.at(x.id);
            else {
                // One lane of something with others
                Half h = half_source(Words(4, x));
                r = e.scratch(2)[0];
                half_copy(r, 15, h, false);
            }
            usse::Instruction x2;
            x2.op = Opcode::Cmov;
            x2.half = true;
            x2.mask = 3;
            x2.test = test->op == spv::OpFOrdEqual ? usse::Test::Eq : usse::Test::Le;
            x2.d = to;
            x2.s[0].r = r;
            for (size_t o = 0; o < 2; ++o) { x2.s[o + 1].r = from[c.neg ? 1 - o : o]; x2.s[o + 1].lanes = usse::Lanes::XY; }
            e.emit(x2);
            if (keep) half_copy(d, mask, place(to), true);
            break;
        }
        Condition wanted = condition(c);
        if (wanted.kind == Condition::All && wanted.inverted) { wanted.inverted = false; std::swap(from[0], from[1]); } // the opposite takes less
        e.predicate(0, wanted);
        // The register of the result may be the one of a value that ends here.
        const bool first = from[0] == to;
        for (size_t k = 0; k < 2; ++k) {
            const size_t o = first ? k : 1 - k;
            if (from[o] == to) continue;
            usse::Instruction x;
            x.op = Opcode::MovPair;
            x.half = true;
            x.mask = 3;
            x.d = to;
            x.s[0].r = from[o];
            x.s[0].lanes = usse::Lanes::XY;
            x.predicate = !k ? 0 : first ? 5 : 1;
            e.emit(x);
        }
        if (keep) half_copy(d, mask, place(to), true);
        break;
    }
    default:
        switch (i.ops[1]) {
        case GLSLstd450Fma: half_emit(Opcode::Mad, d, mask, keep, {half_source(w[0]), half_source(w[1]), half_source(w[2])}); break;
        case GLSLstd450FMin: case GLSLstd450NMin: half_emit(Opcode::Min, d, mask, keep, {half_source(w[0]), half_source(w[1])}); break;
        case GLSLstd450FMax: case GLSLstd450NMax: half_emit(Opcode::Max, d, mask, keep, {half_source(w[0]), half_source(w[1])}); break;
        case GLSLstd450FClamp: case GLSLstd450NClamp: {
            const Half x = half_source(w[0]), low = half_source(w[1]), high = half_source(w[2]);
            const Reg t = between();
            half_emit(Opcode::Max, t, mask, false, {x, low});
            half_emit(Opcode::Min, d, mask, keep, {place(t), high});
            break;
        }
        default: { // mix(x, y, s) = (y - x) * s + x
            const Half s = half_source(w[2]);
            if (all_equal(w[0], 0)) { half_emit(Opcode::Mul, d, mask, keep, {half_source(w[1]), s}); break; }
            const Half x = half_source(w[0]);
            if (all_equal(w[1], 0)) { half_emit(Opcode::Mad, d, mask, keep, {x, opposite(s), x}); break; }
            if (uniform(w[0]) && uniform(w[1])) { half_emit(Opcode::Mad, d, mask, keep, {s, uniform_half(w[1], &w[0]), x}); break; }
            const Half y = half_source(w[1]);
            const Reg t = between();
            half_emit(Opcode::Add, t, mask, false, {y, opposite(x)});
            half_emit(Opcode::Mad, d, mask, keep, {place(t), s, x});
        }
        }
    }
    unpack_for_others(i);
    return true;
}

// Some lanes are needed with 32 bits as well.
void Generator::unpack_for_others(const Instruction& i) {
    const int shift = lane_of(i.id);
    const Reg d = half_places.at(i.id);
    std::vector<int> more;
    for (int l : needed_lanes(i)) for (const Instruction* u : use.users(i.id, l)) if (!reads_half(u, i.id, l)) { more.push_back(l); break; }
    if (more.empty()) return;
    e.release_scratch();
    const Regs to = allocate(i, more);
    for (size_t k = 0; k < more.size(); ++k) {
        const int l = more[k] + shift;
        const Reg from{d.bank, d.n + l / 2};
        if (l % 2 == 0 && k + 1 < more.size() && more[k + 1] + shift == l + 1 && !(to[k].n & 1) && to[k + 1] == Reg{to[k].bank, to[k].n + 1}) { e.unpack_pair(to[k], from); ++k; }
        else e.unpack(Src::reg(from), usse::Part::F16, l % 2, &to[k]);
    }
}

// Returns false if the colour has no 16-bit parts yet.
bool Generator::write_half_color() {
    Words w = color_words();
    if (options.optimize && options.half && e.uniform_code && out.phases == 1 && std::all_of(w.begin(), w.end(), [&](const Word& x) { return is_uniform(x) || x.kind == Word::Undefined; })) {
        // The same colour everywhere: one instruction packs words from two pairs, more are packed once.
        std::set<std::tuple<int, Id, int>> places;
        for (const Word& x : w) if (x.kind != Word::Undefined) places.insert(x.kind == Word::Constant ? std::tuple(0, Id(x.bits), 0) : std::tuple(1, x.id, x.index / 2));
        const bool numbers = std::all_of(places.begin(), places.end(), [](const auto& x) { return !std::get<0>(x); });
        if (places.size() > 2 && !numbers) { finish_half_color(packed_uniforms(w, nullptr)); return true; }
    }
    if (std::none_of(w.begin(), w.end(), [&](const Word& x) { return x.kind == Word::Value && is_half(x.id); })) return false;
    const Reg first{Bank::Primary, 0};
    int written = 0;
    for (size_t l = 0; l < 4; ++l) if (w[l].kind == Word::Value && color_parts.count(w[l].id)) { w[l] = {}; written |= 1 << l; }
    Reg d = color_pair;
    if (!d.valid()) {
        if (out.phases == 1) { assemble(first, w, 0); return true; }
        d = e.file.take(Bank::Primary, 2, 0);
        if (!d.valid()) throw usse::OutOfRegisters{"registers"};
    }
    assemble(d, w, written);
    if (out.phases == 2) { color_half = d; return true; }
    if (d != first) finish_half_color(d);
    return true;
}
void Generator::finish_half_color(Reg from) {
    usse::Instruction i;
    i.op = Opcode::MovPair;
    i.half = true;
    i.mask = 3;
    i.d = {Bank::Primary, 0};
    i.s[0].r = from;
    i.s[0].lanes = usse::Lanes::XY;
    e.emit(i);
}

} // namespace vsc::backend
