// Shorter chains of dot products, as matrices need them:
// - a point (x, y, z, 1) takes its 1 from the instruction, not from a register,
// - numbers that the next product needs in an internal register are calculated there,
// - a result that is an output and an operand as well lies in the output only.
#include <algorithm>

#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"

namespace vsc::usse {
namespace {

bool touches(const std::vector<int>& a, int u) { return std::find(a.begin(), a.end(), u) != a.end(); }
bool inside(int u) { return u >= 1024 && u < 1036; }

struct Code {
    std::vector<Instruction>& c;
    std::vector<Effects> e;
    std::vector<Live> behind;
    explicit Code(std::vector<Instruction>& code) : c(code) { look(); }
    void look() {
        e.clear();
        for (const Instruction& i : c) e.push_back(effects(i));
        behind = liveness(c, e);
    }
    // The instruction of this block that wrote u for c[k], or -1
    int writer(size_t k, int u) const {
        for (size_t m = k; m-- > 0 && !ends_block(c[m].op);) if (touches(e[m].writes, u)) return int(m);
        return -1;
    }
};

// Word l of what a LoadInternal loads
Reg source(const Instruction& i, int l) { const Reg& p = i.s[i.sel[l] >> 1].r; return {p.bank, (p.n & ~1) + (i.sel[l] & 1)}; }
bool is_load(const Instruction& i) { return i.op == Opcode::LoadInternal && !i.half && !i.predicate && i.s[0].r.bank != Bank::Internal && i.s[1].r.bank != Bank::Internal; }
bool is_one(const Reg& r) {
    if (r.bank != Bank::Constant) return false;
    for (const ConstantPair& p : constant_bank) if (p.entry == r.n / 2) return p.value[r.n & 1] == 1.0f;
    return false;
}

bool ones(Code& x) {
    bool changed = false;
    for (size_t k = 0; k < x.c.size(); ++k) {
        Instruction& i = x.c[k];
        if (i.op != Opcode::Dot || i.dims != 4 || i.one) continue;
        const int m = x.writer(k, unit(i.s[1].r, 3));
        if (m < 0 || !is_load(x.c[size_t(m)]) || !is_one(source(x.c[size_t(m)], 3))) continue;
        i.one = true;
        changed = true;
    }
    if (!changed) return false;
    x.look();
    for (size_t k = x.c.size(); k-- > 0;) {
        Instruction& i = x.c[k];
        if (!is_load(i)) continue;
        for (int l = 0; l < 4; ++l) if ((i.mask >> l & 1) && !x.behind[k].test(size_t(unit(i.d, l)))) i.mask = uint8_t(i.mask & ~(1 << l));
        if (!i.mask) x.c.erase(x.c.begin() + long(k));
        else for (int l = 0; l < 4; ++l) if (!(i.mask >> l & 1)) for (int q = 0; q < 4; ++q) if (i.mask >> q & 1) i.sel[l] = i.sel[q];
        x.look();
    }
    return true;
}

// An operation whose single result can go to lane l of an internal register
bool to_lane(Instruction& i, int l) {
    if (i.predicate || i.wide || i.secondary) return false;
    if (i.op == Opcode::Dot) { i.mask = uint8_t(1 << l); return true; }
    if ((i.op != Opcode::Mad && i.op != Opcode::Mul && i.op != Opcode::Add && i.op != Opcode::Frc && i.op != Opcode::Min && i.op != Opcode::Max) || i.mask == 3) return false;
    const bool second = i.mask == 2;
    for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) {
        Operand& o = i.s[s];
        int pick[4] = {-1, -1, -1, -1};
        pick[l] = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && second) || (o.lanes == Lanes::YX && !second);
        if (!complete_picks(i.op, s, pick, l + 1)) return false;
        for (int q = 0; q < 4; ++q) o.pick[q] = uint8_t(pick[q]);
        o.r.n &= ~1;
    }
    i.wide = 1;
    i.mask = uint8_t(1 << l);
    for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) {
        Operand used = i.s[s]; // lanes in front of l do not count
        for (int q = 0; q < l; ++q) if (used.pick[q] > 1 && used.r.bank != Bank::Internal) return false;
    }
    return true;
}

// Who reads what c[k] loads? False if other parts of the register come from elsewhere.
bool web(const Code& x, size_t k, std::vector<size_t>& readers, size_t& last) {
    const Instruction& load = x.c[k];
    int open = load.mask;
    for (int l = 0; l < 4; ++l) if (!(load.mask >> l & 1) && x.behind[k].test(size_t(unit(load.d, l)))) return false;
    for (size_t j = k + 1; j < x.c.size() && open; ++j) {
        bool reads = false;
        int written = 0;
        for (int l = 0; l < 4; ++l) { if ((open >> l & 1) && touches(x.e[j].reads, unit(load.d, l))) reads = true; if (touches(x.e[j].writes, unit(load.d, l))) written |= 1 << l; }
        if (reads) { readers.push_back(j); last = j; }
        if (written && x.c[j].d == load.d && (open & ~written))
            for (int l = 0; l < 4; ++l) if (((open & ~written) >> l & 1) && x.behind[j].test(size_t(unit(load.d, l)))) return false; // only a part is new
        open &= ~written;
        for (int l = 0; l < 4; ++l) if ((open >> l & 1) && !x.behind[j].test(size_t(unit(load.d, l)))) open &= ~(1 << l);
    }
    return !open && !readers.empty();
}

// The same words loaded a second time
bool repeated(Code& x) {
    for (size_t k = 0; k < x.c.size(); ++k) {
        const Instruction load = x.c[k];
        if (!is_load(load)) continue;
        for (size_t m = k; m-- > 0 && !ends_block(x.c[m].op);) {
            bool changed = false; // what is loaded
            for (int u : x.e[k].reads) changed = changed || touches(x.e[m].writes, u);
            if (changed) break;
            const Instruction& old = x.c[m];
            if (!is_load(old) || old.mask != load.mask) continue;
            bool same = true;
            for (int l = 0; l < 4; ++l) if (load.mask >> l & 1) same = same && source(old, l) == source(load, l);
            if (!same) continue;
            std::vector<size_t> before, after;
            size_t end = m, last = k;
            if (!web(x, m, before, end) || !web(x, k, after, last)) break;
            for (int n = 0; n < 3; ++n) {
                bool free = true;
                for (size_t j = m; j <= last && free; ++j)
                    for (int l = 0; l < 4; ++l) {
                        const int u = 1024 + 4 * n + l;
                        if ((n == old.d.n && j <= end) || (n == load.d.n && j >= k)) { free = free && !(touches(x.e[j].writes, u) && j != m && j != k && j < last); continue; }
                        free = free && !(touches(x.e[j].reads, u) && j > m) && !(touches(x.e[j].writes, u) && j < last) && !(x.behind[j].test(size_t(u)) && j < last);
                    }
                if (!free) continue;
                for (size_t j : after) for (Operand& o : x.c[j].s) if (o.r == load.d) o.r.n = n;
                if (n != old.d.n) for (size_t j : before) if (j < k || !std::count(after.begin(), after.end(), j)) for (Operand& o : x.c[j].s) if (o.r == old.d) o.r.n = n;
                x.c[m].d.n = n;
                x.c.erase(x.c.begin() + long(k));
                x.look();
                return true;
            }
            break;
        }
    }
    return false;
}

// Loads whose words are calculated for them only
bool direct(Code& x) {
    for (size_t k = 0; k < x.c.size(); ++k) {
        const Instruction load = x.c[k];
        if (!is_load(load)) continue;
        struct Step { size_t at; int lane; Instruction now; };
        std::vector<Step> steps;
        int left = load.mask;
        for (int l = 0; l < 4; ++l) {
            if (!(load.mask >> l & 1)) continue;
            const Reg r = source(load, l);
            if (r.bank != Bank::Temp && r.bank != Bank::Primary) continue;
            const int u = unit(r), m = x.writer(k, u);
            bool twice = false;
            for (int q = 0; q < 4; ++q) twice = twice || (q != l && (load.mask >> q & 1) && source(load, q) == r);
            if (m < 0 || twice || x.behind[k].test(size_t(u)) || x.e[size_t(m)].writes.size() != 1) continue;
            bool only = true;
            for (size_t j = size_t(m) + 1; j < k; ++j) only = only && !touches(x.e[j].reads, u);
            Instruction now = x.c[size_t(m)];
            if (!only || !to_lane(now, l)) continue;
            steps.push_back({size_t(m), l, now});
            left &= ~(1 << l);
        }
        // One step less only if nothing is left to load.
        if (steps.empty() || left) continue;
        size_t first = k, last = k;
        for (const Step& s : steps) first = std::min(first, s.at);
        std::vector<size_t> readers;
        if (!web(x, k, readers, last)) continue;
        for (int n = 0; n < 3; ++n) {
            bool free = true;
            for (size_t j = first; j <= last && free; ++j)
                for (int l = 0; l < 4; ++l) {
                    const int u = 1024 + 4 * n + l;
                    const bool own = n == load.d.n && j >= k; // the register it has now
                    // What ends at the first step or begins at the last reader does not meet it.
                    if (!own) free = free && !(touches(x.e[j].reads, u) && j > first) && !(touches(x.e[j].writes, u) && j < last) && !(x.behind[j].test(size_t(u)) && j < last);
                    else free = free && !(touches(x.e[j].writes, u) && j > k && j < last);
                }
            if (!free) continue;
            for (size_t j : readers) for (int s = 0; s < 3; ++s) if (x.c[j].s[s].r == load.d) x.c[j].s[s].r.n = n;
            for (Step& s : steps) { x.c[s.at] = s.now; x.c[s.at].d = {Bank::Internal, n}; }
            x.c.erase(x.c.begin() + long(k));
            x.look();
            return true;
        }
    }
    return false;
}

// Copies to outputs: the output gets the value at once, and others read it there.
bool outputs(Code& x) {
    for (size_t k = 0; k < x.c.size(); ++k) {
        const Instruction& copy = x.c[k];
        if (copy.predicate || copy.half || copy.d.bank != Bank::Output || copy.s[0].neg || copy.s[0].abs || x.e[k].writes.size() != 1 || x.e[k].reads.size() != 1) continue;
        if (copy.op != Opcode::Mov && copy.op != Opcode::MovPair && !(copy.op == Opcode::Or && copy.s[1].r == Reg{Bank::Immediate, 0} && !copy.imm && !copy.inverted)) continue;
        const int from = x.e[k].reads[0], to = x.e[k].writes[0];
        const Reg source{from / 256 == int(Bank::Temp) ? Bank::Temp : Bank::Primary, from % 256}, target{Bank::Output, to % 256};
        if (from != unit(source) || inside(from)) continue;
        const int m = x.writer(k, from);
        if (m < 0 || x.e[size_t(m)].writes.size() != 1) continue;
        std::vector<Instruction> now(x.c.begin() + m, x.c.end());
        Instruction& w = now[0];
        if (w.predicate || w.wide) continue;
        if (w.op == Opcode::Dot || (w.op >= Opcode::Rcp && w.op <= Opcode::Unpack && w.op != Opcode::Unpack)) w.d = target;
        else if (w.op <= Opcode::Max && w.mask != 3) {
            if ((w.mask == 2) != (target.n & 1)) {
                const int old = w.mask == 2;
                for (Operand& o : w.s) o.lanes = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && old) || (o.lanes == Lanes::YX && !old) ? Lanes::YY : Lanes::XX;
                w.mask = uint8_t(3 - w.mask);
            }
            w.d = {Bank::Output, target.n & ~1};
        } else continue;
        bool ok = true, alive = true;
        for (size_t j = size_t(m) + 1; j < x.c.size() && ok && alive; ++j) {
            if (ends_block(x.c[j].op)) { ok = !x.behind[j].test(size_t(from)) && !touches(x.e[j].reads, from); break; }
            if (j != k && (touches(x.e[j].writes, to) || touches(x.e[j].reads, to))) { ok = false; break; }
            Instruction& i = now[j - size_t(m)];
            if (j != k && touches(x.e[j].reads, from)) {
                const Reg pair{source.bank, source.n & ~1}, new_pair{Bank::Output, target.n & ~1};
                if (i.predicate || i.wide || i.half) { ok = false; break; }
                if (i.op <= Opcode::Max) {
                    if (i.op == Opcode::Dsx || i.op == Opcode::Dsy) { ok = false; break; }
                    for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2) && ok; ++s) {
                        Operand& o = i.s[s];
                        if (o.r.bank != pair.bank || (o.r.n & ~1) != pair.n) continue;
                        bool all = true, any = false;
                        for (int l = 0; l < 2; ++l) if (i.mask >> l & 1) {
                            const int word = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && l) || (o.lanes == Lanes::YX && !l);
                            (word == (source.n & 1) ? any : all) = word == (source.n & 1);
                        }
                        if (!any) continue;
                        if (!all) { ok = false; break; }
                        o.r = new_pair;
                        o.lanes = target.n & 1 ? Lanes::YY : Lanes::XX;
                        if (i.op == Opcode::Mad && s == 0) { // this one must not be an output
                            std::swap(i.s[0], i.s[1]);
                            if (i.s[0].neg) { i.s[0].neg = false; i.s[1].neg = !i.s[1].neg; }
                            const Bank b = i.s[0].r.bank;
                            ok = b == Bank::Temp || b == Bank::Primary || b == Bank::Internal;
                            if (ok && i.s[0].lanes == Lanes::YX) ok = false;
                            break;
                        }
                    }
                } else if (i.op == Opcode::Rcp || i.op == Opcode::Rsq || i.op == Opcode::Log || i.op == Opcode::Exp) i.s[0].r = target;
                else if (is_load(i)) {
                    // Both words of the pair that it reads must come from there, or a pair must be free.
                    int which[2] = {};
                    for (int l = 0; l < 4; ++l) if (i.mask >> l & 1) which[i.sel[l] >> 1] |= 1 << (i.sel[l] & 1);
                    for (int s = 0; s < 2 && ok; ++s) {
                        if (!which[s] || i.s[s].r.bank != pair.bank || (i.s[s].r.n & ~1) != pair.n || !(which[s] >> (source.n & 1) & 1)) continue;
                        const int other = which[s] & ~(1 << (source.n & 1));
                        if (other && which[1 - s]) { ok = false; break; }
                        const int place = other ? 1 - s : s;
                        i.s[place].r = new_pair;
                        for (int l = 0; l < 4; ++l) if ((i.mask >> l & 1) && (i.sel[l] >> 1) == s && (i.sel[l] & 1) == (source.n & 1)) i.sel[l] = uint8_t(4 | place * 2 | (target.n & 1));
                        for (uint8_t& q : i.sel) q &= 3;
                        break;
                    }
                } else ok = false;
                if (ok && touches(effects(i).reads, from)) ok = false;
            }
            if (touches(x.e[j].writes, from)) alive = false;
            else alive = x.behind[j].test(size_t(from));
        }
        if (!ok) continue;
        now.erase(now.begin() + long(k - size_t(m)));
        x.c.resize(size_t(m));
        x.c.insert(x.c.end(), now.begin(), now.end());
        x.look();
        return true;
    }
    return false;
}

} // namespace

void shorten_transforms(std::vector<Instruction>& c) {
    Code x(c);
    while (outputs(x)) {}
    ones(x);
    while (direct(x) || repeated(x)) {}
}

} // namespace vsc::usse
