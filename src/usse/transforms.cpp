// Shorter chains of dot products, as matrices need them:
// - a point (x, y, z, 1) takes its 1 from the instruction, not from a register,
// - numbers that the next product needs in an internal register are calculated there,
// - a result that is an output and an operand as well lies in the output only,
// - the square of a vector reads it from the internal register only, so that the
//   instruction has its other operand free for a second operation.
// Also the alpha of an opaque colour, which the last step of the colour can write.
#include <algorithm>
#include <cstring>
#include <functional>
#include <set>

#include "vita_shaderc/compiler.hpp"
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

// ---- alpha of an opaque colour ----

using Value = std::function<bool(Reg, float&)>;

bool number(const Reg& r, const Value& value, float& v) {
    if (r.bank == Bank::Constant) { for (const ConstantPair& p : constant_bank) if (p.entry == r.n / 2) { v = p.value[r.n & 1]; return true; } return false; }
    return value(r, v);
}
bool straight(const Operand& o) { return o.pick[0] == 0 && o.pick[1] == 1 && o.pick[2] == 2; }

// Lets c[k], which writes three lanes, write 0 or 1 to the fourth one as well.
bool fourth(Code& x, size_t k, int v, const Value& value, int depth = 0);

// The same for what operand o of c[k] reads as its fourth lane
bool fourth(Code& x, size_t k, Operand& o, int v, const Value& value, int depth) {
    if (depth > 6 || o.r.bank != Bank::Internal || !straight(o) || o.neg) return false;
    const int w = unit(o.r, 3), m = x.writer(k, unit(o.r, 0));
    if (m < 0 || x.writer(k, unit(o.r, 1)) != m || x.writer(k, unit(o.r, 2)) != m || x.behind[size_t(m)].test(size_t(w))) return false;
    for (size_t j = size_t(m) + 1; j < k; ++j) if (touches(x.e[j].writes, w)) return false;
    if (x.c[size_t(m)].d != o.r || !fourth(x, size_t(m), v, value, depth + 1)) return false;
    o.pick[3] = 3;
    return true;
}
bool fourth(Code& x, size_t k, int v, const Value& value, int depth) {
    Instruction i = x.c[k];
    if (!i.wide || i.mask != 7 || i.predicate || i.secondary || (!i.half && i.d.bank != Bank::Internal)) return false;
    auto done = [&]() { i.mask = 15; i.keep = false; x.c[k] = i; return true; };
    Operand &a = i.s[0], &b = i.s[1];
    // The first operand has numbers for every lane, the second one 1 behind x, y and z.
    auto one = [&](Operand& o) { if (!straight(o) || o.neg || (!i.half && o.r.bank != Bank::Internal)) return false; o.pick[3] = 5; return true; };
    auto any = [&](int s) {
        // Only a lane that is read anyway: another one may hold anything, and 0 * infinity is no number.
        for (int l = 0; l < 3; ++l) {
            int pick[4] = {i.s[s].pick[0], i.s[s].pick[1], i.s[s].pick[2], i.s[s].pick[l]};
            if (!complete_picks(i.op, s, pick, 4)) continue;
            i.s[s].pick[3] = uint8_t(pick[3]);
            return true;
        }
        return false;
    };
    switch (i.op) {
    case Opcode::Mul: case Opcode::Add:
        if (v) {
            if (!straight(b) || (!i.half && b.r.bank != Bank::Internal)) std::swap(a, b);
            if (!one(b) || (i.op == Opcode::Mul && a.neg)) return false;
            a.pick[3] = i.op == Opcode::Mul ? 5 : 4;
            return done();
        }
        if (i.op != Opcode::Mul) return false;
        if (!straight(b) || (!i.half && b.r.bank != Bank::Internal)) std::swap(a, b);
        if (b.neg) { b.neg = false; a.neg = !a.neg; }
        if (!one(b) && !any(1)) return false;
        a.pick[3] = 4;
        return done();
    case Opcode::Min: case Opcode::Max: {
        if (a.neg) return false;
        a.pick[3] = v ? 5 : 4;
        if (v && one(b)) return done();
        float limit = 0;
        if (b.r.bank == Bank::Internal || i.half || b.pick[0] > 1 || b.pick[1] != b.pick[0] || b.pick[2] != b.pick[0] || b.neg || b.abs) return false;
        if (!number({b.r.bank, (b.r.n & ~1) + b.pick[0]}, value, limit) || (i.op == Opcode::Min ? limit < float(v) : limit > float(v))) return false;
        b.pick[3] = b.pick[0];
        return done();
    }
    case Opcode::Mad: {
        if (i.wide != 1) return false;
        for (int s = 0; s < 2; ++s) {
            const std::vector<Instruction> before = x.c;
            i = before[k];
            // 0 * something + v
            if (i.s[s].r == i.s[2].r || i.s[s].r == i.s[1 - s].r) continue;
            if (any(1 - s) && fourth(x, k, i.s[2], v, value, depth) && fourth(x, k, i.s[s], 0, value, depth)) return done();
            x.c = before;
        }
        return false;
    }
    default: return false;
    }
}

bool alpha(Code& x, const Value& value) {
    for (size_t q = 0; q < x.c.size(); ++q) {
        const Instruction& last = x.c[q];
        float v = 0;
        if (last.mask != 8 || last.predicate || last.secondary) continue;
        if (last.op == Opcode::PackHalf) { if (!number(source(last, 3), value, v)) continue; }
        else if (last.op == Opcode::Add && last.wide && last.half) {
            // A number with 16 bits + 0
            float zero = 1;
            const Operand &a = last.s[0], &b = last.s[1];
            if (last.d.bank == Bank::Internal || a.neg || a.abs || a.r.bank == Bank::Internal || b.r != Reg{Bank::Constant, 0} || b.pick[3] > 1 || !number({Bank::Constant, 0}, value, zero) || zero != 0) continue;
            if (a.r == b.r) v = 0;
            else if (a.r.bank == Bank::Constant || a.pick[3] > 3 || !value({a.r.bank, (a.r.n & ~1) + a.pick[3] / 2}, v)) continue;
            else {
                uint32_t bits;
                std::memcpy(&bits, &v, 4);
                bits = bits >> 16 * (a.pick[3] & 1) & 0xffff;
                v = bits == 0x3c00 ? 1.0f : bits ? 2.0f : 0.0f;
            }
        } else continue;
        if (v != 0 && v != 1) continue;
        const Reg d = last.d;
        // The other three lanes, in front of it or behind it
        for (int way = 0; way < 2; ++way) {
            size_t p = q;
            bool found = false;
            while (way ? p + 1 < x.c.size() : p > 0) {
                p = way ? p + 1 : p - 1;
                if (ends_block(x.c[p].op)) break;
                if (touches(x.e[p].writes, unit(d) + 1)) { found = true; break; }
                if (touches(x.e[p].reads, unit(d) + 1)) break;
            }
            if (!found) continue;
            const std::vector<Instruction> before = x.c;
            Instruction i = x.c[p];
            bool ok = false;
            if (i.op == Opcode::PackHalf && i.mask == 7 && i.d == d && !i.predicate && !i.secondary && i.s[0].r.bank == Bank::Internal && i.sel[0] == 0 && i.sel[1] == 1 && i.sel[2] == 2) {
                Operand o;
                o.r = i.s[0].r;
                for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(l);
                ok = fourth(x, p, o, int(v), value, 0);
                i.mask = 15;
                i.sel[3] = 3;
                if (ok) x.c[p] = i;
            } else if (i.wide && i.half && i.d == d) ok = fourth(x, p, int(v), value);
            if (!ok) { x.c = before; continue; }
            x.c.erase(x.c.begin() + long(q));
            x.look();
            return true;
        }
    }
    return false;
}

} // namespace

void join_alpha(std::vector<Instruction>& c, const std::function<bool(Reg, float&)>& value) {
    Code x(c);
    while (alpha(x, value)) {}
}

namespace {
// The same operation for both registers of a pair, with operands from the same pairs
bool both_lanes(const Instruction& a, const Instruction& b, Instruction& r) {
    const auto single = [](const Instruction& i) {
        return !i.wide && !i.half && !i.predicate && !i.secondary && (i.mask == 1 || i.mask == 2) && i.d.bank != Bank::Internal
            && (i.op == Opcode::Mad || i.op == Opcode::Mul || i.op == Opcode::Add || i.op == Opcode::Min || i.op == Opcode::Max);
    };
    if (!single(a) || !single(b) || a.op != b.op || a.mask == b.mask || a.d.bank != b.d.bank || (a.d.n & ~1) != (b.d.n & ~1)) return false;
    const Instruction &x = a.mask == 1 ? a : b, &y = a.mask == 1 ? b : a;
    const int count = a.op == Opcode::Mad ? 3 : 2;
    for (int swap = 0; swap < 2; ++swap) {
        r = x;
        r.mask = 3;
        r.d.n &= ~1;
        r.helpers = a.helpers || b.helpers;
        bool ok = true;
        for (int s = 0; s < count && ok; ++s) {
            const Operand &p = x.s[s], &q = y.s[swap && s < 2 ? 1 - s : s];
            const int first = p.lanes == Lanes::YY || p.lanes == Lanes::YX, second = q.lanes == Lanes::YY || q.lanes == Lanes::XY;
            ok = p.r.bank != Bank::Internal && p.r.bank == q.r.bank && (p.r.n & ~1) == (q.r.n & ~1) && p.neg == q.neg && p.abs == q.abs && !(first && !second);
            r.s[s].lanes = first ? Lanes::YY : second ? Lanes::XY : Lanes::XX;
        }
        if (ok) return true;
    }
    return false;
}
} // namespace

// Two copies of single words into the two registers of a pair are one instruction,
// wherever the words come from. So are two equal operations with operands side by side.
void join_copies(std::vector<Instruction>& c) {
    struct Copy { Reg from, to; };
    auto copy = [](const Instruction& i, Copy& r) {
        const Operand& s = i.s[0];
        if (i.predicate || i.secondary || i.half || s.neg || s.abs) return false;
        if (i.op == Opcode::MovPair) {
            if (i.mask != 1 && i.mask != 2) return false;
            const int second = i.mask == 2, word = s.lanes == Lanes::YY || (s.lanes == Lanes::XY && second) || (s.lanes == Lanes::YX && !second);
            r = {{s.r.bank, (s.r.n & ~1) + word}, {i.d.bank, (i.d.n & ~1) + second}};
        } else if (i.op == Opcode::Mov || (i.op == Opcode::Or && i.s[1].r == Reg{Bank::Immediate, 0} && !i.inverted)) r = {s.r, i.d};
        else return false;
        const auto fits = [](Bank b) { return b == Bank::Temp || b == Bank::Primary || b == Bank::Output; };
        return fits(r.to.bank) && (fits(r.from.bank) || r.from.bank == Bank::Secondary || r.from.bank == Bank::Constant);
    };
    Code x(c);
    for (size_t k = 0; k < c.size(); ++k) {
        for (size_t j = k + 1; j < c.size() && !ends_block(c[j].op); ++j) {
            Instruction i;
            if (!both_lanes(c[k], c[j], i)) continue;
            const auto meet = [&](const std::vector<int>& p, const std::vector<int>& q) { return std::any_of(p.begin(), p.end(), [&](int u) { return touches(q, u); }); };
            const auto apart = [&](size_t p, size_t q) { return !meet(x.e[p].writes, x.e[q].reads) && !meet(x.e[p].reads, x.e[q].writes) && !meet(x.e[p].writes, x.e[q].writes); };
            bool up = !meet(x.e[k].writes, x.e[j].reads), down = up;
            for (size_t q = k + 1; q < j; ++q) { up = up && apart(q, j); down = down && apart(q, k); }
            if (!up && !down) continue;
            c[up ? k : j] = i;
            c.erase(c.begin() + long(up ? j : k));
            x.look();
            break;
        }
    }
    for (size_t k = 0; k < c.size(); ++k) {
        Copy a, b;
        if (!copy(c[k], a)) continue;
        const int first = unit(a.from), to = unit(a.to);
        bool early = true, late = true; // the second one may go up, the first one down
        std::vector<size_t> between;
        for (size_t j = k + 1; j < c.size() && !ends_block(c[j].op) && (early || late); ++j) {
            if (copy(c[j], b) && b.to == Reg{a.to.bank, a.to.n ^ 1}) {
                const int second = unit(b.from), end = unit(b.to);
                bool up = early && b.from != a.to, down = late && b.from != a.to;
                for (size_t q : between) up = up && !touches(x.e[q].writes, second) && !touches(x.e[q].writes, end) && !touches(x.e[q].reads, end);
                // Both words are read before one is written.
                if (up || down) {
                    Instruction i;
                    i.op = Opcode::LoadInternal;
                    i.mask = 3;
                    i.d = {a.to.bank, a.to.n & ~1};
                    const Copy l[2] = {a.to.n & 1 ? b : a, a.to.n & 1 ? a : b};
                    for (int s = 0; s < 2; ++s) {
                        i.s[s].r = {l[s].from.bank, l[s].from.n & ~1};
                        i.sel[s] = uint8_t(2 * s + (l[s].from.n & 1));
                    }
                    i.sel[2] = i.sel[3] = i.sel[1];
                    i.helpers = c[k].helpers || c[j].helpers;
                    c[up ? k : j] = i;
                    c.erase(c.begin() + long(up ? j : k));
                    x.look();
                    --k;
                }
                break;
            }
            between.push_back(j);
            late = late && !touches(x.e[j].reads, to) && !touches(x.e[j].writes, to) && !touches(x.e[j].writes, first);
        }
    }
}

namespace {

// Both operands of a dot product are the same words, one of them through a load.
void squares(Code& x) {
    bool changed = false;
    for (size_t k = 0; k < x.c.size(); ++k) {
        Instruction& i = x.c[k];
        if (i.op != Opcode::Dot || i.one || i.predicate || i.s[0].neg || i.s[0].abs || i.s[0].r.bank == Bank::Internal || i.s[1].r.bank != Bank::Internal) continue;
        bool same = true;
        for (int l = 0; l < i.dims && same; ++l) {
            const int m = x.writer(k, unit(i.s[1].r, l));
            const Reg& a = i.s[0].r;
            same = m >= 0 && is_load(x.c[size_t(m)]) && source(x.c[size_t(m)], l) == Reg{a.bank, (a.n & ~1) + i.sel[l]};
            for (size_t q = size_t(std::max(m, 0)); q < k && same; ++q) same = !touches(x.e[q].writes, unit(source(x.c[size_t(m)], l)));
        }
        if (!same) continue;
        i.s[0] = i.s[1];
        for (int l = 0; l < 4; ++l) i.sel[l] = uint8_t(l);
        changed = true;
    }
    if (changed) x.look();
}

} // namespace

// dot(unpacked numbers, loaded words): the internal register can take the 16-bit
// numbers as they are, and the words come from their usual place.
void half_dots(std::vector<Instruction>& c) {
    Code x(c);
    for (size_t k = 0; k < c.size(); ++k) {
        const Instruction dot = c[k];
        if (dot.op != Opcode::Dot || dot.one || dot.predicate || dot.s[0].abs || dot.s[0].r.bank == Bank::Internal || dot.s[1].r.bank != Bank::Internal) continue;
        Reg words, texel; // pairs
        std::set<int> old;
        int low = 1 << 20;
        bool ok = true;
        auto unchanged = [&](size_t from, int u) { for (size_t q = from + 1; q < k; ++q) if (touches(x.e[q].writes, u)) return false; return true; };
        Reg source_of[4];
        for (int l = 0; l < dot.dims && ok; ++l) {
            const int m = x.writer(k, unit(dot.s[1].r, l)), w = x.writer(k, unit({dot.s[0].r.bank, (dot.s[0].r.n & ~1) + dot.sel[l]}));
            ok = m >= 0 && w >= 0 && is_load(c[size_t(m)]) && c[size_t(w)].op == Opcode::Unpack && c[size_t(w)].part == Part::F16 && !c[size_t(w)].predicate && c[size_t(w)].s[0].r.bank != Bank::Internal;
            if (!ok) break;
            source_of[l] = source(c[size_t(m)], l);
            ok = source_of[l].bank != Bank::Constant && source_of[l].bank != Bank::Internal && unchanged(size_t(m), unit(source_of[l])) && (!l || source_of[l].bank == source_of[0].bank);
            low = std::min(low, source_of[l].n & ~1);
            const Instruction& p = c[size_t(w)];
            const int second = p.mask == 3 ? (dot.s[0].r.n & ~1) + dot.sel[l] - p.d.n : p.imm;
            const Reg from = p.s[0].r, pair{from.bank, from.n & ~1};
            ok = ok && (from.n & 1) * 2 + second == l && (!texel.valid() || texel == pair) && unchanged(size_t(w), unit(from));
            texel = pair;
            old.insert({m, w});
        }
        for (int l = 0; l < dot.dims && ok; ++l) ok = source_of[l].n - low < 4;
        if (!ok) continue;
        int n = -1;
        for (int r = 0; r < 3 && n < 0; ++r) {
            bool free = r == dot.s[1].r.n || k > 0;
            for (int l = 0; l < 4; ++l) free = free && !(r == dot.s[1].r.n ? x.behind[k] : x.behind[k - 1]).test(size_t(1024 + 4 * r + l));
            if (free) n = r;
        }
        if (n < 0) continue;
        std::vector<Instruction> r = c;
        r[k].s[0].r = {source_of[0].bank, low};
        for (int l = 0; l < 4; ++l) r[k].sel[l] = l < dot.dims ? uint8_t(source_of[l].n - low) : 0;
        r[k].s[1].r = {Bank::Internal, n};
        Instruction load;
        load.op = Opcode::LoadInternal;
        load.half = true;
        load.mask = uint8_t((1 << dot.dims) - 1);
        load.d = {Bank::Internal, n};
        load.s[0].r = texel;
        load.helpers = dot.helpers;
        for (int l = 0; l < 4; ++l) load.sel[l] = uint8_t(l);
        r.insert(r.begin() + long(k), load);
        // What only led here goes.
        size_t gone = 0;
        for (auto o = old.rbegin(); o != old.rend(); ++o) {
            std::vector<Effects> e;
            for (const Instruction& i : r) e.push_back(effects(i));
            const std::vector<Live> behind = liveness(r, e);
            if (std::any_of(e[size_t(*o)].writes.begin(), e[size_t(*o)].writes.end(), [&](int u) { return behind[size_t(*o)].test(size_t(u)); })) continue;
            r.erase(r.begin() + *o);
            ++gone;
        }
        if (gone < 2) continue;
        c = std::move(r);
        x.look();
        k = 0;
    }
}

bool number_inside(std::vector<Instruction>& c, size_t at, int s) {
    const Operand o = c[at].s[s];
    if (!c[at].wide || (o.r.bank != Bank::Temp && o.r.bank != Bank::Primary)) return false;
    int word = -1, lanes = 0;
    for (int l = 0; l < 4; ++l) if (c[at].mask >> l & 1) { if (word >= 0 && word != o.pick[l]) return false; word = o.pick[l]; lanes = l + 1; }
    if (word < 0 || word > 3) return false;
    const Code x(c);
    const int u = unit({o.r.bank, (o.r.n & ~1) + word}), m = x.writer(at, u);
    if (m < 0 || (x.behind[at].test(size_t(u)) && !touches(x.e[at].writes, u)) || x.e[size_t(m)].writes.size() != 1) return false;
    for (size_t k = size_t(m) + 1; k < at; ++k) if (touches(x.e[k].reads, u)) return false;
    for (int n = 2; n >= 0; --n) for (int l = 0; l < 4; ++l) {
        const int to = unit({Bank::Internal, n}, l);
        bool ok = true;
        for (size_t k = size_t(m); k <= at && ok; ++k) ok = !touches(x.e[k].reads, to) && !touches(x.e[k].writes, to) && !x.behind[k].test(size_t(to));
        Instruction number = c[size_t(m)];
        int pick[4] = {-1, -1, -1, -1};
        for (int q = 0; q < lanes; ++q) if (c[at].mask >> q & 1) pick[q] = l;
        if (!ok || !to_lane(number, l) || !complete_picks(c[at].op, s, pick, lanes)) continue;
        number.d = {Bank::Internal, n};
        try { (void)encode(number, 0); } catch (const Error&) { continue; }
        c[size_t(m)] = number;
        c[at].s[s].r = {Bank::Internal, n};
        for (int q = 0; q < 4; ++q) c[at].s[s].pick[q] = uint8_t(pick[q]);
        return true;
    }
    return false;
}

void square_inside(std::vector<Instruction>& c) {
    Code x(c);
    squares(x);
}

void shorten_transforms(std::vector<Instruction>& c) {
    Code x(c);
    squares(x);
    while (outputs(x)) {}
    ones(x);
    while (direct(x) || repeated(x)) {}
}

} // namespace vsc::usse
