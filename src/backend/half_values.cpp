// Filters with 16-bit numbers. Texels that are only multiplied with constants of
// at most 1 and added need no 32 bits: each step adds at most 1/4096 of the
// largest texel. The hardware reads such texels faster, and one instruction
// calculates with all four components. Sony's compiler does the same with float code.
#include <algorithm>
#include <cmath>

#include "vita_shaderc/backend/generator.hpp"

namespace vsc::backend {

using usse::Bank;
using usse::Opcode;
using usse::Reg;

void Generator::find_half_values() {
    if (!fragment || !options.optimize || !options.half || !options.wide || !layout.half_values) return;
    // Also the components of products that became part of a sum
    auto present = [&](const Instruction& i) {
        std::vector<int> r;
        for (int l = 0, n = int(map.of(i.id).size()); l < n; ++l) if (use.needed(i.id, l) || use.fused(i.id, l)) r.push_back(l);
        return r;
    };
    // The value whose components are those of operand `id` in the same order, or 0
    auto whole = [&](const Instruction& i, Id id) {
        const Words& w = map.of(id);
        Id r = 0;
        for (int l : present(i)) {
            if (size_t(l) >= w.size()) return Id(0);
            const Word& x = w[size_t(l)];
            if (x.kind != Word::Value || x.neg || x.abs || x.index != l || (r && x.id != r)) return Id(0);
            r = x.id;
        }
        return halves.count(r) ? r : Id(0);
    };
    auto factor = [&](const Instruction& i, Id id, float& k) {
        const Words& w = map.of(id);
        bool first = true;
        for (int l : present(i)) {
            const Word& x = w[w.size() == 1 ? 0 : size_t(l)];
            if (x.kind != Word::Constant || (!first && as_float(x.bits) != k)) return false;
            k = as_float(x.bits);
            first = false;
        }
        return !first && std::fabs(k) <= 1 && std::fabs(k) > 1e-3f;
    };
    std::map<Id, const Instruction*> from;
    std::vector<Id> order;
    for (size_t b = 0; b < f.blocks.size(); ++b) {
        if (divergent[b]) continue;
        for (const Instruction& i : f.blocks[b].code) {
            const bool texel = i.op == spv::OpImageSampleImplicitLod || i.op == spv::OpImageSampleExplicitLod || i.op == spv::OpImageSampleProjImplicitLod || i.op == spv::OpImageSampleProjExplicitLod;
            if (!texel && i.op != spv::OpFAdd && i.op != spv::OpFMul && i.op != spv::OpVectorTimesScalar) continue;
            if (map.is_alias(i) || present(i).empty()) continue;
            HalfValue h;
            h.op = i.op;
            if (!texel && (m.type(i.type).kind != spirv::Type::Vector || m.has(i.id, spv::DecorationNoContraction))) continue;
            if (i.op == spv::OpFAdd) {
                const Id x = whole(i, i.ops[0]), y = whole(i, i.ops[1]);
                if (!x || !y) continue;
                auto product = [&](Id v) { return use.fused(v, present(i)[0]); };
                h.a = product(x) ? x : y;
                h.b = product(x) ? y : x;
                if (product(h.b)) continue;
                if (product(h.a)) { const HalfValue& p = halves.at(h.a); if (p.op == spv::OpFAdd) continue; h.k = p.k; h.a = p.a; }
            } else if (!texel) {
                for (int o = 0; o < (i.op == spv::OpFMul ? 2 : 1) && !h.a; ++o) if (factor(i, i.ops[size_t(1 - o)], h.k)) h.a = whole(i, i.ops[size_t(o)]);
                if (!h.a) continue;
                const std::vector<int> l = present(i);
                const bool all = use.fused(i.id, l[0]);
                if (std::any_of(l.begin(), l.end(), [&](int w) { return use.fused(i.id, w) != all; }) || use.fused(h.a, l[0])) continue;
            }
            halves[i.id] = h;
            from[i.id] = &i;
            order.push_back(i.id);
        }
    }
    auto users = [&](Id id) {
        std::set<const Instruction*> r;
        for (int l : present(*from.at(id))) for (const Instruction* u : use.users(id, l)) r.insert(u);
        return r;
    };
    // A sum that is the colour itself belongs to usse::half_sums, with all that only leads there.
    std::set<Id> colour;
    for (auto id = order.rbegin(); id != order.rend(); ++id) {
        const std::set<const Instruction*> u = users(*id);
        if (!u.empty() && std::all_of(u.begin(), u.end(), [&](const Instruction* x) { return colour.count(x->id) || x->op == spv::OpReturn || x->op == spv::OpStore; })) colour.insert(*id);
    }
    for (Id id : colour) halves.erase(id);
    order.erase(std::remove_if(order.begin(), order.end(), [&](Id id) { return colour.count(id) != 0; }), order.end());
    // Everything that does not fit goes, until all the rest does. Only one texture that
    // the hardware reads in advance can have 16 bits, the last one.
    auto reduce = [&](int early) {
        std::set<Id> fixed;
        for (size_t t = 0; t < early_textures.size(); ++t) if (int(t) != early) for (const Instruction* i : early_textures[t].users) fixed.insert(i->id);
        for (bool again = true; again;) {
            again = false;
            std::set<Id> added;
            for (const auto& h : halves) if (h.second.op == spv::OpFAdd) { added.insert(h.second.a); added.insert(h.second.b); }
            if (early >= 0) {
                const std::vector<const Instruction*>& u = early_textures[size_t(early)].users;
                if (std::any_of(u.begin(), u.end(), [&](const Instruction* i) { return use.needed(*i) && !halves.count(i->id); })) for (const Instruction* i : u) fixed.insert(i->id);
            }
            for (Id id : order) {
                const auto h = halves.find(id);
                if (h == halves.end()) continue;
                const HalfValue& v = h->second;
                bool ok = true;
                if (!v.a) { // a texel
                    ok = !fixed.count(id);
                    for (const Instruction* u : users(id)) ok = ok && halves.count(u->id);
                } else {
                    ok = halves.count(v.a) && (!v.b || halves.count(v.b));
                    bool other = false, outputs = true;
                    for (const Instruction* u : users(id)) if (!halves.count(u->id)) { other = true; outputs = outputs && (u->op == spv::OpReturn || u->op == spv::OpStore); }
                    // A product must belong to a sum, behind it or in front of it.
                    if (v.op != spv::OpFAdd) ok = ok && (added.count(id) || !other || halves.at(v.a).op == spv::OpFAdd);
                    if (other && outputs) ok = false; // see usse::half_sums
                }
                if (!ok) { halves.erase(h); again = true; }
            }
        }
        int texels = 0, sums = 0;
        for (const auto& h : halves) { texels += !h.second.a; sums += h.second.op == spv::OpFAdd; }
        return sums ? texels : 0;
    };
    const std::map<Id, HalfValue> all = halves;
    std::map<Id, HalfValue> best;
    int most = 1;
    for (int t = -1; t < int(early_textures.size()); ++t) {
        if (t >= 0 && early_textures[size_t(t)].cube) continue;
        halves = all;
        const int n = reduce(t);
        if (n > most) { most = n; best = halves; half_early = t; }
    }
    halves = best;
}

int Generator::last_use(Id id) const {
    int r = position;
    for (int l = 0, n = m.words(m.value_type.at(id)); l < n; ++l) if (use.needed(id, l)) r = std::max(r, use.range(id, l).last);
    return r;
}

// Returns false if the value has 32 bits.
bool Generator::half_operation(const Instruction& i) {
    const auto h = halves.find(i.id);
    if (h == halves.end()) return false;
    const HalfValue& v = h->second;
    const std::vector<int> lanes = needed_lanes(i);
    const Regs s = e.scratch(2);
    e.release_scratch();
    for (const Reg& r : s) { e.file.reserve(r.bank, r.n, 1); e.file.expire_at(r, last_use(i.id)); }
    half_places[i.id] = s[0];
    if (!v.a) { sample(i, s); return true; }
    const Reg a = half_places.at(v.a);
    if (!v.b) e.half_step(Opcode::Mul, s[0], a, v.k, {});
    else if (v.k == 0) e.half_step(Opcode::Add, s[0], a, 0, half_places.at(v.b));
    else e.half_step(Opcode::Mad, s[0], a, v.k, half_places.at(v.b));
    bool other = false;
    for (int l : lanes) for (const Instruction* u : use.users(i.id, l)) other = other || !halves.count(u->id);
    if (!other) return true;
    const Regs d = allocate(i, lanes);
    for (size_t k = 0; k < lanes.size(); ++k) {
        const int l = lanes[k];
        const Reg from{s[0].bank, s[0].n + l / 2};
        if (l % 2 == 0 && k + 1 < lanes.size() && lanes[k + 1] == l + 1 && !(d[k].n & 1) && d[k + 1] == Reg{d[k].bank, d[k].n + 1}) { e.unpack_pair(d[k], from); ++k; }
        else e.unpack(Src::reg(from), usse::Part::F16, l % 2, &d[k]);
    }
    return true;
}

} // namespace vsc::backend
