#include "vita_shaderc/usse/peephole.hpp"

#include <algorithm>
#include <bitset>
#include <map>
#include <set>

namespace vsc::usse {
std::vector<Live> liveness(const std::vector<Instruction>& c, const std::vector<Effects>& e) {
    std::map<int, size_t> labels;
    for (size_t k = 0; k < c.size(); ++k) if (c[k].op == Opcode::Label) labels[c[k].imm] = k;
    Live end; // results of the program
    for (int n = 0; n < 2; ++n) end.set(size_t(unit({Bank::Primary, n})));
    for (int n = 0; n < 256; ++n) end.set(size_t(unit({Bank::Output, n})));
    std::vector<Live> before(c.size() + 1), behind(c.size());
    before[c.size()] = end;
    for (bool again = true; again;) {
        again = false;
        for (size_t k = c.size(); k-- > 0;) {
            Live l;
            if (c[k].op != Opcode::Branch || c[k].predicate) l = before[k + 1];
            if (c[k].op == Opcode::Branch) l |= before[labels.at(c[k].imm)];
            if (c[k].op == Opcode::Kill || c[k].op == Opcode::Depth) l.set(size_t(unit({Bank::Predicate, 1})));
            behind[k] = l;
            for (int u : e[k].writes) l.reset(size_t(u));
            for (int u : e[k].reads) l.set(size_t(u));
            if (c[k].op == Opcode::Kill || c[k].op == Opcode::Depth) l.set(size_t(unit({Bank::Predicate, 1})));
            if (l != before[k]) { before[k] = l; again = true; }
        }
    }
    return behind;
}

namespace {

bool in_pairs(Opcode o) { return o <= Opcode::Cmov; }
bool computes(const Instruction& i) { return (i.op <= Opcode::Unpack) && !i.predicate; }
bool is_copy(const Instruction& i) {
    if (i.predicate || i.half || (i.d.bank != Bank::Temp && i.d.bank != Bank::Primary)) return false;
    const Operand& s = i.s[0];
    if (s.neg || s.abs || (s.r.bank != Bank::Temp && s.r.bank != Bank::Primary)) return false;
    return i.op == Opcode::Mov || i.op == Opcode::MovPair || (i.op == Opcode::Or && i.s[1].r == Reg{Bank::Immediate, 0} && !i.inverted);
}
// Lets an instruction with a single number work in the other half of its pairs.
bool change_half(Instruction& i) {
    if (i.mask == 3 || i.op == Opcode::Cmov) return false; // the tested halves are fixed
    const int old = i.mask == 2;
    for (Operand& o : i.s) {
        const bool second = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && old) || (o.lanes == Lanes::YX && !old);
        o.lanes = second ? Lanes::YY : Lanes::XX;
    }
    i.mask = uint8_t(3 - i.mask);
    return true;
}
bool touches(const std::vector<int>& a, const std::vector<int>& b) {
    return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end();
}

// Lets the instruction that computes the source of copy m write its target.
bool join(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t m) {
    const std::vector<int>&from = e[m].reads, &to = e[m].writes;
    for (int u : from) if (behind[m].test(size_t(u)) || std::find(to.begin(), to.end(), u) != to.end()) return false;
    for (size_t k = m; k-- > 0;) {
        if (ends_block(c[k].op)) return false;
        if (touches(e[k].writes, from)) {
            std::vector<int> a = e[k].writes, b = from;
            std::sort(a.begin(), a.end());
            std::sort(b.begin(), b.end());
            b.erase(std::unique(b.begin(), b.end()), b.end());
            if (a != b || !computes(c[k])) return false;
            // The lanes must stay where they are.
            Reg d = c[m].d;
            if (in_pairs(c[k].op)) {
                if (c[k].mask == 3) { if (c[m].op != Opcode::MovPair || c[m].mask != 3 || c[m].s[0].lanes != Lanes::XY) return false; }
                else if (to.size() != 1 || (a[0] % 2 != to[0] % 2 && !change_half(c[k]))) return false;
                d.n &= ~1;
            } else if (to.size() != 1) return false;
            else d = {d.bank, to[0] % 256};
            c[k].d = d;
            return true;
        }
        if (touches(e[k].reads, from) || touches(e[k].reads, to) || touches(e[k].writes, to)) return false;
    }
    return false;
}

// Conditional moves behind copy m test the original, if it lies in the same
// halves. The copy may then be without a use.
bool test_original(std::vector<Instruction>& c, const std::vector<Effects>& e, size_t m) {
    if (c[m].op != Opcode::MovPair || (c[m].s[0].lanes != Lanes::XY && c[m].s[0].lanes != (c[m].mask == 2 ? Lanes::YY : Lanes::XX))) return false;
    if (c[m].mask == 3 && c[m].s[0].lanes != Lanes::XY) return false;
    const Reg from{c[m].s[0].r.bank, c[m].s[0].r.n & ~1}, to{c[m].d.bank, c[m].d.n & ~1};
    if (from == to) return false;
    for (size_t k = m + 1; k < c.size() && !ends_block(c[k].op); ++k) {
        if (c[k].op == Opcode::Cmov && c[k].s[0].r == to && (c[k].mask & ~c[m].mask) == 0) {
            c[k].s[0].r = from;
            return true;
        }
        if (touches(e[k].writes, e[m].reads) || touches(e[k].writes, e[m].writes)) return false;
    }
    return false;
}

// Lets everybody who reads the results of instruction m see them with the
// other sign. A sum of two such numbers passes the change on.
bool flip_readers(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t m, int depth = 0) {
    std::vector<int> open = e[m].writes;
    for (size_t k = m + 1; k < c.size() && !open.empty(); ++k) {
        if (touches(e[k].reads, open)) {
            Instruction& i = c[k];
            if (i.predicate) return false;
            const bool mad = i.op == Opcode::Mad;
            if (!mad && i.op != Opcode::Mul && i.op != Opcode::Add && i.op != Opcode::Min && i.op != Opcode::Max) return false;
            for (int s = 0; s < (mad ? 3 : 2); ++s) {
                Operand& o = i.s[s];
                bool any = false, all = true;
                for (int half = 0; half < 2; ++half) {
                    if (!(i.mask >> half & 1)) continue;
                    const int at = o.lanes == Lanes::XX ? 0 : o.lanes == Lanes::YY ? 1 : o.lanes == Lanes::YX ? 1 - half : half;
                    const bool changed = std::find(open.begin(), open.end(), unit({o.r.bank, (o.r.n & ~1) + at})) != open.end();
                    any |= changed;
                    all = all && changed;
                }
                if (!any || o.abs) continue;
                if (!all) return false;
                if (mad && s == 0) i.s[1].neg = !i.s[1].neg;
                else if (i.op == Opcode::Mul && s == 1) i.s[0].neg = !i.s[0].neg;
                else o.neg = !o.neg;
            }
            if (i.op == Opcode::Add && i.s[0].neg && i.s[1].neg) {
                i.s[0].neg = i.s[1].neg = false;
                if (depth > 2 || !flip_readers(c, e, behind, k, depth + 1)) return false;
            }
            if (!mad && i.s[1].neg) std::swap(i.s[0], i.s[1]);
            if (!mad && (i.s[1].neg || i.s[1].lanes == Lanes::YX)) return false;
        }
        open.erase(std::remove_if(open.begin(), open.end(), [&](int u) { return std::count(e[k].writes.begin(), e[k].writes.end(), u) != 0; }), open.end());
        if (ends_block(c[k].op)) return false;
        bool live = false;
        for (int u : open) live = live || behind[k].test(size_t(u));
        if (!live) return true;
    }
    return open.empty();
}

// Turns instruction m, which only changes a sign, into a copy.
bool move_sign(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t m) {
    const Instruction n = c[m];
    if (n.op != Opcode::Mul || n.predicate || !n.s[0].neg || n.s[0].abs || n.s[0].lanes == Lanes::YX) return false;
    if (n.s[1].r != Reg{Bank::Constant, 2} || n.s[1].lanes != Lanes::YY || n.s[1].neg || n.s[1].abs) return false; // 1
    if (n.d.bank != Bank::Temp && n.d.bank != Bank::Primary) return false;
    std::vector<Instruction> r = c;
    if (!flip_readers(r, e, behind, m)) return false;
    c = std::move(r);
    c[m].op = Opcode::MovPair;
    c[m].s[0].neg = false;
    c[m].s[1] = {};
    return true;
}

// Lets the instructions behind copy m read the original, if it stays. The copy
// may then be without a use.
bool read_original(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t m) {
    const Instruction n = c[m];
    if (!is_copy(n) || touches(e[m].writes, e[m].reads)) return false;
    const bool pair = n.op == Opcode::MovPair;
    auto source = [&](int half) {
        const Lanes l = n.s[0].lanes;
        return !pair ? n.s[0].r.n & 1 : l == Lanes::XX ? 0 : l == Lanes::YY ? 1 : l == Lanes::XY ? half : 1 - half;
    };
    const Reg from{n.s[0].r.bank, n.s[0].r.n & ~1}, to{n.d.bank, n.d.n & ~1};
    std::vector<int> open = e[m].writes;
    std::vector<std::pair<size_t, Instruction>> changed;
    bool moved = false;
    for (size_t k = m + 1; k < c.size() && !open.empty(); ++k) {
        if (touches(e[k].reads, open)) {
            if (moved || (c[k].predicate && touches(e[k].writes, open))) return false; // else the old value would stay
            Instruction i = c[k];
            if (i.op > Opcode::MovPair || i.op == Opcode::Cmov) return false;
            for (int s = 0; s < (i.op == Opcode::Mad ? 3 : i.op == Opcode::MovPair ? 1 : 2); ++s) {
                Operand& o = i.s[s];
                if (o.r.bank != to.bank || (o.r.n & ~1) != to.n) continue;
                int at[2] = {-1, -1};
                bool any = false, all = true;
                for (int half = 0; half < 2; ++half) {
                    if (!(i.mask >> half & 1)) continue;
                    const int old = o.lanes == Lanes::XX ? 0 : o.lanes == Lanes::YY ? 1 : o.lanes == Lanes::YX ? 1 - half : half;
                    const bool copied = std::find(open.begin(), open.end(), unit({to.bank, to.n + old})) != open.end();
                    any |= copied;
                    all = all && copied;
                    at[half] = source(old);
                }
                if (!any) continue;
                if (!all) return false;
                for (int half = 0; half < 2; ++half) if (at[half] < 0) at[half] = at[1 - half];
                o.r = from;
                o.lanes = at[0] == at[1] ? (at[0] ? Lanes::YY : Lanes::XX) : at[0] ? Lanes::YX : Lanes::XY;
                if (o.lanes == Lanes::YX && (i.op == Opcode::Mad || i.op == Opcode::MovPair || s)) return false;
            }
            changed.push_back({k, i});
        }
        if (touches(e[k].writes, e[m].reads)) moved = true;
        open.erase(std::remove_if(open.begin(), open.end(), [&](int u) { return std::count(e[k].writes.begin(), e[k].writes.end(), u) != 0; }), open.end());
        if (ends_block(c[k].op)) return false;
        bool live = false;
        for (int u : open) live = live || behind[k].test(size_t(u));
        if (!live) break;
        if (k + 1 == c.size()) return false;
    }
    if (changed.empty()) return false;
    for (const auto& [k, i] : changed) c[k] = i;
    return true;
}

// 2^n * exp2(x * y) = exp2(x * y + n): the product with a power of two at m
// goes into the instruction that makes the exponent.
bool scale_exponent(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t m) {
    const Instruction n = c[m];
    if (n.op != Opcode::Mul || n.predicate || (n.mask != 1 && n.mask != 2)) return false;
    const int h = n.mask == 2;
    auto word = [](const Operand& o, int half) { return Reg{o.r.bank, (o.r.n & ~1) + (o.lanes == Lanes::YY || (o.lanes == Lanes::XY && half) || (o.lanes == Lanes::YX && !half))}; };
    // The instruction that wrote r, if nobody but `reader` uses the result
    auto only_source = [&](const Reg& r, size_t reader) {
        if ((r.bank != Bank::Temp && r.bank != Bank::Primary) || (behind[reader].test(size_t(unit(r))) && !std::count(e[reader].writes.begin(), e[reader].writes.end(), unit(r)))) return c.size();
        for (size_t k = reader; k-- > 0;) {
            if (std::count(e[k].writes.begin(), e[k].writes.end(), unit(r))) return k;
            if (std::count(e[k].reads.begin(), e[k].reads.end(), unit(r)) || ends_block(c[k].op)) break;
        }
        return c.size();
    };
    for (int s = 0; s < 2; ++s) {
        const Operand &value = n.s[s], &factor = n.s[1 - s];
        if (factor.r.bank != Bank::Constant || factor.neg || value.neg || value.abs) continue;
        const Reg f = word(factor, h);
        int power = 0;
        for (const ConstantPair& p : constant_bank) if (p.entry == f.n / 2) { const float v = p.value[f.n & 1]; power = v == 0.5f ? -1 : v == 0.25f ? -2 : v == 2 ? 1 : v == 4 ? 2 : 0; }
        if (!power) continue;
        const size_t x = only_source(word(value, h), m);
        if (x == c.size() || c[x].op != Opcode::Exp || c[x].predicate || c[x].s[0].neg || c[x].s[0].abs || c[x].helpers != n.helpers) continue;
        const size_t y = only_source(c[x].s[0].r, x);
        if (y == c.size() || c[y].op != Opcode::Mul || c[y].predicate || (c[y].mask != 1 && c[y].mask != 2)) continue;
        Instruction mad = c[y];
        for (int swap = 0; swap < 2; ++swap, std::swap(mad.s[0], mad.s[1])) {
            const Operand& a = mad.s[0];
            if (a.neg || a.lanes == Lanes::YX || mad.s[1].lanes == Lanes::YX || (a.r.bank != Bank::Temp && a.r.bank != Bank::Primary)) continue;
            mad.op = Opcode::Mad;
            mad.s[2] = {};
            mad.s[2].r = {Bank::Constant, std::abs(power) == 1 ? 2 : 8}; // 1 and 2
            mad.s[2].lanes = std::abs(power) == 1 ? Lanes::YY : Lanes::XX;
            mad.s[2].neg = power < 0;
            c[y] = mad;
            c[m].s[0] = value;
            c[m].s[1] = {};
            c[m].op = Opcode::MovPair;
            return true;
        }
    }
    return false;
}

// The two halves of copy m may come from different instructions.
bool join_halves(std::vector<Instruction>& c, size_t m) {
    if (c[m].op != Opcode::MovPair || c[m].mask != 3 || !is_copy(c[m]) || c[m].half) return false;
    std::vector<Instruction> r = c;
    const Lanes l = c[m].s[0].lanes;
    r[m].mask = 1;
    r[m].s[0].lanes = l == Lanes::YY || l == Lanes::YX ? Lanes::YY : Lanes::XX;
    Instruction second = c[m];
    second.mask = 2;
    second.s[0].lanes = l == Lanes::YY || l == Lanes::XY ? Lanes::YY : Lanes::XX;
    r.insert(r.begin() + long(m) + 1, second);
    if (touches(effects(r[m]).writes, effects(second).reads)) return false;
    for (int half = 1; half >= 0; --half) {
        std::vector<Effects> e;
        for (const Instruction& i : r) e.push_back(effects(i));
        if (!join(r, e, liveness(r, e), m + size_t(half))) return false;
        r.erase(r.begin() + long(m) + half);
    }
    c = std::move(r);
    return true;
}

bool is_test(Opcode o) { return o == Opcode::Test || o == Opcode::TestBits || o == Opcode::TestLess || o == Opcode::TestFace; }

// A test that only runs if p is true needs no condition where p was just set to true.
bool always_runs(const std::vector<Instruction>& c, const std::vector<Effects>& e, size_t m) {
    if (!is_test(c[m].op) || !c[m].predicate || c[m].predicate != c[m].d.n + 1) return false;
    for (size_t k = m; k-- > 0 && !ends_block(c[k].op);) {
        if (!touches(e[k].writes, {unit(c[m].d)})) continue;
        const Instruction& i = c[k];
        const Reg zero{Bank::Immediate, 0};
        return i.op == Opcode::TestBits && !i.predicate && i.s[0].r == zero && i.s[1].r == zero && i.test == Test::Eq && !i.inverted;
    }
    return false;
}

bool adds_zero(const Instruction& i) {
    const Operand& z = i.s[1];
    return i.op == Opcode::Add && z.r.bank == Bank::Constant && (z.r.n == 0 || z.r.n == 1) && !z.neg;
}

// x + 0 only turns -0 into +0. Where x is such a sum itself, a copy is enough.
bool is_needless_sum(const std::vector<Instruction>& c, const std::vector<Effects>& e, size_t m) {
    if (!adds_zero(c[m]) || c[m].predicate || c[m].s[0].neg || c[m].s[0].abs || c[m].s[0].lanes == Lanes::YX) return false;
    std::vector<int> open = e[m].reads;
    for (size_t k = m; k-- > 0 && !ends_block(c[k].op);) {
        if (!touches(e[k].writes, open)) continue;
        if (!adds_zero(c[k]) || c[k].predicate) return false;
        open.erase(std::remove_if(open.begin(), open.end(), [&](int u) { return std::count(e[k].writes.begin(), e[k].writes.end(), u) != 0; }), open.end());
        if (open.empty()) return true;
    }
    return false;
}

} // namespace

void simplify(std::vector<Instruction>& c) {
    for (bool again = true; again;) {
        again = false;
        std::vector<Effects> e;
        for (const Instruction& i : c) e.push_back(effects(i));
        const std::vector<Live> behind = liveness(c, e);
        for (size_t k = 0; k < c.size() && !again; ++k) {
            bool gone = false;
            if (always_runs(c, e, k)) { c[k].predicate = 0; again = true; break; }
            if (c[k].op < Opcode::Wait || is_test(c[k].op)) {
                gone = true;
                for (int u : e[k].writes) gone = gone && !behind[k].test(size_t(u));
            }
            if (!gone && is_needless_sum(c, e, k)) {
                c[k].op = Opcode::MovPair;
                c[k].s[1] = {};
                e[k] = effects(c[k]);
            }
            if (!gone && (move_sign(c, e, behind, k) || scale_exponent(c, e, behind, k))) { again = true; break; }
            if (!gone && is_copy(c[k])) {
                gone = join(c, e, behind, k);
                if (!gone && (read_original(c, e, behind, k) || test_original(c, e, k) || join_halves(c, k))) { again = true; break; }
            }
            if (gone) { c.erase(c.begin() + long(k)); again = true; }
        }
    }
}

bool texture_to_output(std::vector<Instruction>& c) {
    size_t straight = c.size();
    while (straight > 0 && c[straight - 1].op != Opcode::Branch && c[straight - 1].op != Opcode::Label) --straight;
    const Reg out{Bank::Primary, 0}, high{Bank::Primary, 1};
    // Where does the word that instruction k reads come from? Follows copies.
    auto origin = [&](Reg r, size_t k, std::set<size_t>& copies, size_t& at) {
        while (k-- > straight) {
            const Effects e = effects(c[k]);
            if (std::find(e.writes.begin(), e.writes.end(), unit(r)) == e.writes.end()) continue;
            const Instruction& i = c[k];
            at = k;
            if (i.op == Opcode::Sample) return r;
            const bool pair = i.op == Opcode::MovPair, same = i.op == Opcode::Or && i.s[1].r == Reg{Bank::Immediate, 0} && !i.inverted;
            if (i.predicate || i.s[0].neg || i.s[0].abs || (!pair && !same && i.op != Opcode::Mov)) return Reg{};
            copies.insert(k);
            if (!pair) { r = i.s[0].r; continue; }
            const Lanes l = i.s[0].lanes;
            const int lane = r.n & 1;
            r = {i.s[0].r.bank, (i.s[0].r.n & ~1) + (l == Lanes::XX ? 0 : l == Lanes::YY ? 1 : l == Lanes::XY ? lane : 1 - lane)};
        }
        return Reg{};
    };
    std::vector<size_t> packs;
    for (size_t k = straight; k < c.size(); ++k) if (c[k].op == Opcode::PackHalf && c[k].d == out && !c[k].predicate) packs.push_back(k);
    std::vector<Instruction> r = c;
    std::set<size_t> copies;
    size_t texture = c.size();
    int lanes = 0;
    for (size_t k : packs)
        for (int l = 0; l < 4; ++l) {
            if (!(c[k].mask >> l & 1)) continue;
            const Reg& pair = c[k].s[c[k].sel[l] >> 1].r;
            if (pair.bank != Bank::Temp && pair.bank != Bank::Primary) continue;
            std::set<size_t> passed;
            size_t at = c.size();
            const Reg from = origin({pair.bank, (pair.n & ~1) + (c[k].sel[l] & 1)}, k, passed, at);
            if (!from.valid() || c[at].predicate || c[at].gather || c[at].half || (texture < c.size() && at != texture)) continue;
            if (from != Reg{c[at].d.bank, c[at].d.n + l}) continue;
            texture = at;
            copies.insert(passed.begin(), passed.end());
            r[k].mask = uint8_t(r[k].mask & ~(1 << l));
            ++lanes;
        }
    if (!lanes) return false;
    std::vector<char> gone(c.size());
    for (size_t k : packs) gone[k] = !r[k].mask;
    auto reads = [&](size_t k) {
        // What a part of the output keeps comes from the texture now.
        std::vector<int> u = effects(r[k]).reads;
        if (r[k].op == Opcode::PackHalf && r[k].d == out) {
            u.clear();
            for (int l = 0; l < 4; ++l) if (r[k].mask >> l & 1) { const Reg& p = r[k].s[r[k].sel[l] >> 1].r; u.push_back(unit({p.bank, (p.n & ~1) + (r[k].sel[l] & 1)})); }
        }
        return u;
    };
    auto read_later = [&](int u, size_t from) {
        for (size_t k = from + 1; k < r.size(); ++k) {
            if (gone[k]) continue;
            const std::vector<int> x = reads(k), w = effects(r[k]).writes;
            if (std::count(x.begin(), x.end(), u)) return true;
            if (std::count(w.begin(), w.end(), u) && !r[k].predicate) return false;
        }
        return false;
    };
    for (auto k = copies.rbegin(); k != copies.rend(); ++k) {
        gone[*k] = 1;
        for (int u : effects(c[*k]).writes) if (read_later(u, *k)) return false;
    }
    for (int u : effects(c[texture]).writes) if (u < 1024 && read_later(u, texture)) return false;
    for (size_t k = texture + 1; k < r.size(); ++k) {
        if (gone[k]) continue;
        const std::vector<int> x = reads(k), w = effects(r[k]).writes;
        for (const Reg& o : {out, high}) {
            if (std::count(x.begin(), x.end(), unit(o))) return false;
            if (std::count(w.begin(), w.end(), unit(o)) && !(r[k].op == Opcode::PackHalf && r[k].d == out && !r[k].predicate)) return false;
        }
    }
    if (!std::count(gone.begin(), gone.end(), 1)) return false;
    r[texture].half = true;
    r[texture].d = out;
    c.clear();
    for (size_t k = 0; k < r.size(); ++k) if (!gone[k]) c.push_back(r[k]);
    return true;
}

void remove_short_branches(std::vector<Instruction>& c) {
    constexpr size_t longest = 12;
    auto opposite = [](int p) { return p < 5 ? p + 4 : p - 4; };
    // The end of instructions that can all run under a condition. Internal
    // registers stay out: they need their instructions side by side.
    auto body = [&](size_t k) {
        while (k < c.size() && c[k].op < Opcode::Sample && c[k].op != Opcode::LoadInternal && c[k].op != Opcode::Dot && !c[k].predicate) ++k;
        return k;
    };
    auto possible = [&](size_t from, size_t to, int p) {
        for (size_t k = from; k < to; ++k) if (p == 5 && (c[k].op == Opcode::Mad || c[k].op == Opcode::Imad16)) return false; // measured: they do not know "not p0"
        return true;
    };
    auto condition = [&](size_t from, size_t to, int p) { for (size_t k = from; k < to; ++k) c[k].predicate = p; };
    for (bool again = true; again;) {
        again = false;
        std::map<int, int> used;
        for (const Instruction& i : c) if (i.op == Opcode::Branch) ++used[i.imm];
        for (size_t k = 0; k < c.size() && !again; ++k) {
            const int p = c[k].predicate, target = c[k].imm;
            if (c[k].op != Opcode::Branch || (p != 1 && p != 5)) continue;
            const size_t end = body(k + 1);
            if (end >= c.size() || end - k > longest) continue;
            if (c[end].op == Opcode::Label && c[end].imm == target) {
                // if (!p) { ... }
                if (!possible(k + 1, end, opposite(p))) continue;
                condition(k + 1, end, opposite(p));
                if (used[target] == 1) c.erase(c.begin() + long(end));
                c.erase(c.begin() + long(k));
                again = true;
            } else if (c[end].op == Opcode::Branch && !c[end].predicate && end + 1 < c.size() && c[end + 1].op == Opcode::Label && c[end + 1].imm == target && used[target] == 1) {
                // if (!p) { ... } else { ... }
                const int behind = c[end].imm;
                const size_t last = body(end + 2);
                if (last >= c.size() || last - k > longest || c[last].op != Opcode::Label || c[last].imm != behind) continue;
                if (!possible(k + 1, end, opposite(p)) || !possible(end + 2, last, p)) continue;
                condition(k + 1, end, opposite(p));
                condition(end + 2, last, p);
                if (used[behind] == 1) c.erase(c.begin() + long(last));
                c.erase(c.begin() + long(end), c.begin() + long(end) + 2);
                c.erase(c.begin() + long(k));
                again = true;
            }
        }
    }
}

} // namespace vsc::usse
