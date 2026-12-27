
#include <algorithm>

#include "vita_shaderc/backend/generator.hpp"

namespace vsc::backend {

using spirv::only_discards;

bool Generator::in_loop(int b) const {
    for (const spirv::Loop& l : loops) if (b >= l.header && b <= l.last) return true;
    return false;
}

int Generator::following() const {
    int k = block + 1;
    while (skipped.count(k)) ++k;
    return k;
}

// What the phi instructions of `to` take over from this block
std::vector<std::pair<Reg, Src>> Generator::moves(int from, int to) {
    std::vector<std::pair<Reg, Src>> r;
    for (const Instruction& i : f.blocks[size_t(to)].code) {
        if (i.op != spv::OpPhi) break;
        for (size_t k = 0; k < i.ops.size(); k += 2) {
            if (i.ops[k + 1] != f.blocks[size_t(from)].label) continue;
            for (int w : needed_lanes(i)) {
                const Word x = map.of(i.ops[k]).at(size_t(w));
                if (x.kind != Word::Undefined) r.push_back({places.at({i.id, w}), source(x, kind(i.type))});
            }
        }
    }
    return r;
}

// Whether word w of a result, calculated in block `home`, may have the register r
// while other values have it, too: none of them is needed where the new one lives.
bool Generator::may_share(Reg r, const Instruction& i, int w, int home) const {
    const bool phi = i.op == spv::OpPhi;
    int known = position + 1;
    for (const auto& [key, place] : places) {
        const auto [id, word] = key;
        if (place != r || (id == i.id && word == w)) continue;
        const Instruction* d = map.definition(id);
        if (!d || d->op == spv::OpVariable) return false;
        known = std::max(known, use.range(id, word).last);
        const int from = use.home(id);
        if (phi ? use.enters(home, id, word) || from == home : use.used_from(home, position, id, word) || (from == home && use.range(id, word).first >= position)) return false;
        for (int b = 0; b < int(f.blocks.size()); ++b)
            if (b != home && use.enters(b, i.id, w) && (use.enters(b, id, word) || from == b)) return false;
        if (phi && use.enters(home, i.id, w)) return false; // a loop
    }
    // Nobody else may hold it.
    return e.file.end_of(r) >= position && e.file.end_of(r) <= known;
}

// A result that goes on to a phi is calculated in its registers, if they are free here.
bool Generator::into_phi(const Instruction& i, const std::vector<int>& lanes, Regs& r) {
    if (!options.optimize || e.secondary || i.op == spv::OpPhi || !i.id) return false;
    Regs found;
    for (int w : lanes) {
        Reg x;
        for (const Instruction* o : use.users(i.id, w)) {
            if (o->op != spv::OpPhi || x.valid()) continue;
            for (int l : needed_lanes(*o))
                for (size_t k = 0; k < o->ops.size() && !x.valid(); k += 2) {
                    const auto p = places.find({o->id, l});
                    if (map.of(o->ops[k]).at(size_t(l)) == Word::value(i.id, w) && p != places.end()) x = p->second;
                }
        }
        if (!x.valid() || (x.bank != Bank::Temp && x.bank != Bank::Primary) || std::find(found.begin(), found.end(), x) != found.end()) return false;
        if (lanes.size() > 1 && ((x.n ^ w) & 1)) return false;
        if (!may_share(x, i, w, block)) return false;
        found.push_back(x);
    }
    for (size_t k = 0; k < lanes.size(); ++k) {
        places[{i.id, lanes[k]}] = found[k];
        e.file.extend(found[k], use.range(i.id, lanes[k]).last);
    }
    r = found;
    return !found.empty();
}

// Phi results get their registers at the end of the first block in front of
// them, if possible those of a value that ends there.
void Generator::allocate_phis() {
    for (int b : f.blocks[size_t(block)].next)
        for (const Instruction& i : f.blocks[size_t(b)].code) {
            if (i.op != spv::OpPhi) break;
            const std::vector<int> lanes = needed_lanes(i);
            if (lanes.empty() || places.count({i.id, lanes[0]})) continue;
            // A result that only goes on to a later phi uses its registers. Their
            // value starts there, and only the ways into that phi write them.
            if (options.optimize) {
                Regs later;
                for (int w : lanes) {
                    const auto& u = use.users(i.id, w);
                    if (u.size() != 1 || (*u.begin())->op != spv::OpPhi) break;
                    const Instruction& o = **u.begin();
                    int target = -1;
                    for (size_t t = size_t(b) + 1; t < f.blocks.size() && target < 0; ++t) for (const Instruction& q : f.blocks[t].code) if (&q == &o) target = int(t);
                    Reg x;
                    for (int l : needed_lanes(o))
                        for (size_t k = 0; k < o.ops.size(); k += 2) {
                            const Word& v = map.of(o.ops[k]).at(size_t(l));
                            const auto p = places.find({o.id, l});
                            if (v == Word::value(i.id, w) && p != places.end()) x = p->second;
                        }
                    if (target < 0 || in_loop(target) != in_loop(b) || !x.valid() || !may_share(x, i, w, b) || std::find(later.begin(), later.end(), x) != later.end()) break;
                    later.push_back(x);
                }
                if (later.size() == lanes.size()) {
                    for (size_t k = 0; k < lanes.size(); ++k) places[{i.id, lanes[k]}] = later[k];
                    continue;
                }
            }
            const Words* from = nullptr;
            for (size_t k = 0; k < i.ops.size(); k += 2) if (i.ops[k + 1] == f.blocks[size_t(block)].label) from = &map.of(i.ops[k]);
            bool take = from != nullptr;
            Regs r;
            for (int w : lanes) {
                if (!take) break;
                const Word& x = (*from)[size_t(w)];
                const auto p = x.kind == Word::Value && !x.neg && !x.abs ? places.find({x.id, x.index}) : places.end();
                take = p != places.end() && (p->second.bank == Bank::Temp || p->second.bank == Bank::Primary) && e.file.end_of(p->second) == position
                    && std::find(r.begin(), r.end(), p->second) == r.end();
                if (take) r.push_back(p->second);
            }
            // Or those of a value that is needed for longer, but not together with the result
            for (size_t o = 0; o < i.ops.size() && !take && options.optimize; o += 2) {
                r.clear();
                take = true;
                for (int w : lanes) {
                    const Word& x = map.of(i.ops[o])[size_t(w)];
                    const auto p = x.kind == Word::Value && !x.neg && !x.abs ? places.find({x.id, x.index}) : places.end();
                    take = take && p != places.end() && (p->second.bank == Bank::Temp || p->second.bank == Bank::Primary) && std::find(r.begin(), r.end(), p->second) == r.end() && may_share(p->second, i, w, b);
                    if (!take) break;
                    r.push_back(p->second);
                }
            }
            // The register must be free for as long as the phi result lives.
            if (!take) { allocate(i, lanes); continue; }
            for (size_t k = 0; k < lanes.size(); ++k) {
                places[{i.id, lanes[k]}] = r[k];
                // One position later, so that no other phi takes it as well
                e.file.extend(r[k], std::max(use.range(i.id, lanes[k]).last, position + 1));
            }
        }
}

void Generator::jump(int to) { e.branch(0, labels[size_t(to)]); }

// Goes to a block at the end of this one; `last`: nothing follows here.
void Generator::edge(int to, bool last) {
    e.parallel_move(moves(block, to));
    if (!last || to != following()) jump(to);
}

void Generator::discard() {
    Condition no;
    e.predicate(1, no);
}

void Generator::terminator(const Instruction& i) {
    auto target = [&](size_t k) { return f.index.at(i.ops[k]); };
    switch (i.op) {
    case spv::OpBranch:
        allocate_phis();
        edge(target(0), true);
        break;
    case spv::OpBranchConditional: {
        int yes = target(1), no = target(2);
        const Condition c = condition(map.of(i.ops[0]).at(0));
        if (yes == no) { allocate_phis(); edge(yes, true); break; }
        const bool kill_yes = only_discards(f.blocks[size_t(yes)]), kill_no = only_discards(f.blocks[size_t(no)]);
        if (kill_yes != kill_no) {
            // Discarded pixels go on: their neighbours may need them for derivatives.
            e.predicate(1, c, kill_yes, true);
            if (in_loop(block)) { e.branch(5 + 1, end_label); end_used = true; }
            skipped.insert(kill_yes ? yes : no);
            e.release_scratch();
            allocate_phis();
            edge(kill_yes ? no : yes, true);
            break;
        }
        if (c.kind == Condition::Fixed) { allocate_phis(); edge(c.value != c.inverted ? yes : no, true); break; }
        Condition p = c;
        p.inverted = c.inverted && c.kind != Condition::All; // lists have no opposite, the branch turns round
        e.predicate(0, p);
        if (p.inverted != c.inverted) std::swap(yes, no);
        e.release_scratch();
        allocate_phis();
        int when = 1, unless = 5; // p0 and not p0
        if (yes == following()) { std::swap(yes, no); std::swap(when, unless); }
        const auto taken = moves(block, yes);
        if (taken.empty()) e.branch(when, labels[size_t(yes)]);
        else {
            const int over = e.new_label();
            e.branch(unless, over);
            e.parallel_move(taken);
            jump(yes);
            e.label(over);
        }
        edge(no, true);
        break;
    }
    case spv::OpSwitch: {
        const Src s = source(i.ops[0], 0);
        allocate_phis();
        for (size_t k = 2; k + 1 < i.ops.size(); k += 2) {
            const int to = target(k + 1);
            if (to == target(1)) continue;
            Condition c;
            c.kind = Condition::Equal;
            c.a = s;
            c.b = Src::raw(i.ops[k]);
            if (s.constant) { c.kind = Condition::Fixed; c.value = s.bits == i.ops[k]; }
            e.predicate(0, c);
            const auto list = moves(block, to);
            if (list.empty()) { e.branch(1, labels[size_t(to)]); continue; }
            const int over = e.new_label();
            e.branch(5, over);
            e.parallel_move(list);
            jump(to);
            e.label(over);
        }
        edge(target(1), true);
        break;
    }
    case spv::OpReturn:
        write_outputs();
        if (following() < int(f.blocks.size())) { e.branch(0, end_label); end_used = true; }
        break;
    case spv::OpKill:
        discard();
        if (following() < int(f.blocks.size())) { e.branch(0, end_label); end_used = true; }
        break;
    case spv::OpUnreachable: break;
    default: throw Error(std::string("not supported: ") + spirv::op_name(i.op));
    }
}

} // namespace vsc::backend
