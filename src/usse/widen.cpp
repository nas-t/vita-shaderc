// Arithmetic with three and four numbers at once.
//
// Only internal registers take more than two results, there are three of them,
// and they are lost at every read of memory and every test. So this pass goes
// through each straight piece of finished code like a small register allocator:
// it joins neighbouring instructions with the same operation, keeps their
// results in internal registers and writes them to their usual registers where
// somebody needs them there. A piece only changes if it becomes shorter.
#include <cstdint>
#include <algorithm>
#include <bitset>
#include <cmath>
#include <functional>
#include <map>
#include <set>

#include "vita_shaderc/compiler.hpp"
#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"
#include "vita_shaderc/usse/scheduler.hpp"

namespace vsc::usse {
namespace {

// A sorted list of units that also answers quickly whether it has one
class Units {
public:
    size_t count(int u) const { return has.test(size_t(u)); }
    void insert(int u) { if (!count(u)) { has.set(size_t(u)); list.insert(std::lower_bound(list.begin(), list.end(), u), u); } }
    template <class I> void insert(I from, I to) { for (; from != to; ++from) insert(*from); }
    void erase(int u) { if (count(u)) { has.reset(size_t(u)); list.erase(std::lower_bound(list.begin(), list.end(), u)); } }
    std::vector<int>::const_iterator begin() const { return list.begin(); }
    std::vector<int>::const_iterator end() const { return list.end(); }
private:
    Live has;
    std::vector<int> list;
};

struct Quad {
    Reg lane[4];
    bool neg = false, abs = false;
};
struct Item {
    enum Kind { Single, Wide, Dot, Pack, Scalar } kind = Single;
    size_t first = 0, count = 1; // instructions
    Instruction like;            // operation and flags
    int lanes = 0;
    Reg d[4];
    Quad s[3];
    int sources = 0;
    Units reads, writes, live;   // live: behind it
    bool narrow = false;         // stays as it was. Dot, Scalar: the result goes to its usual register
    bool apart = false;    // may be two instructions, for two lanes each
};

bool general(const Reg& r) { return r.bank == Bank::Temp || r.bank == Bank::Primary || r.bank == Bank::Output; }
bool internal(int u) { return u >= 1024 && u < 2048; }
Reg half(const Operand& o, int k) {
    const bool second = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && k) || (o.lanes == Lanes::YX && !k);
    return {o.r.bank, (o.r.n & ~1) + second};
}
bool widenable(const Instruction& i) {
    const bool op = i.op == Opcode::Mad || i.op == Opcode::Mul || i.op == Opcode::Add || i.op == Opcode::Min || i.op == Opcode::Max || i.op == Opcode::Frc;
    if (!op || i.wide || i.predicate || !general(i.d)) return false;
    for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) if (i.s[s].r.bank == Bank::Internal || i.s[s].r.bank == Bank::Global || i.s[s].r.bank == Bank::Immediate) return false;
    return true;
}
int lanes_of(const Instruction& i) { return i.mask == 3 ? 2 : 1; }
std::map<int, int> group_sizes(const std::vector<Instruction>& c) {
    std::map<int, int> n;
    for (const Instruction& i : c) if (widenable(i)) n[i.group] += lanes_of(i);
    return n;
}
bool together(const Instruction& a, const Instruction& b, const std::map<int, int>& sizes) {
    return a.group == b.group || (sizes.at(a.group) < 3 && sizes.at(b.group) < 3);
}

// Splits a piece into items. Returns false if it holds something unexpected.
// tags: only what came from one operation with vectors, or single numbers, goes together.
bool split(const std::vector<Instruction>& c, size_t first, size_t last, std::vector<Item>& items, bool tags = false) {
    const std::map<int, int> sizes = tags ? group_sizes(c) : std::map<int, int>();
    Reg content[3][4]; // of the internal registers
    for (size_t k = first; k < last;) {
        const Instruction& i = c[k];
        Item t;
        t.first = k;
        t.like = i;
        const Effects own = effects(i);
        if (i.op == Opcode::LoadInternal && !i.predicate) {
            for (int l = 0; l < 4; ++l) {
                if (!(i.mask >> l & 1)) continue;
                const Reg& p = i.s[i.sel[l] >> 1].r;
                if (p.bank == Bank::Internal) return false;
                content[i.d.n][l] = {p.bank, (p.n & ~1) + (i.sel[l] & 1)};
            }
            ++k;
            continue;
        }
        if (i.op == Opcode::Dot && !i.predicate) {
            t.kind = Item::Dot;
            t.narrow = true;
            t.lanes = i.dims;
            t.sources = 2;
            t.d[0] = i.d;
            t.s[0].neg = i.s[0].neg;
            t.s[0].abs = i.s[0].abs;
            for (int l = 0; l < i.dims; ++l) {
                const Reg& a = i.s[0].r;
                t.s[0].lane[l] = a.bank == Bank::Internal ? content[a.n][i.sel[l]] : Reg{a.bank, (a.n & ~1) + i.sel[l]};
                t.s[1].lane[l] = content[i.s[1].r.n][l];
                if (!t.s[0].lane[l].valid() || !t.s[1].lane[l].valid()) return false;
            }
        } else if (i.op == Opcode::PackHalf && !i.predicate) {
            t.kind = Item::Pack;
            t.lanes = 4;
            t.sources = 1;
            for (int l = 0; l < 4; ++l) {
                if (!(i.mask >> l & 1)) continue;
                const Reg& p = i.s[i.sel[l] >> 1].r;
                if (p.bank == Bank::Internal) return false;
                t.s[0].lane[l] = {p.bank, (p.n & ~1) + (i.sel[l] & 1)};
            }
        } else if (i.op >= Opcode::Rcp && i.op <= Opcode::Exp && !i.predicate && general(i.d)) {
            t.kind = Item::Scalar;
            t.narrow = true;
            t.d[0] = i.d;
        } else if (widenable(i)) {
            Units written;
            size_t end = k;
            int lanes = 0;
            while (end < last && widenable(c[end]) && c[end].op == i.op && c[end].helpers == i.helpers && lanes + lanes_of(c[end]) <= 4 && (!tags || together(i, c[end], sizes))) {
                const Effects e = effects(c[end]);
                bool fits = true;
                for (int u : e.reads) fits = fits && !written.count(u);
                for (int u : e.writes) fits = fits && !written.count(u);
                for (int s = 0; s < 3; ++s) fits = fits && c[end].s[s].neg == i.s[s].neg && c[end].s[s].abs == i.s[s].abs;
                if (!fits) break;
                written.insert(e.writes.begin(), e.writes.end());
                lanes += lanes_of(c[end++]);
            }
            if (lanes <= 2) { end = k + 1; t.narrow = true; }
            {
                t.kind = Item::Wide;
                t.count = end - k;
                t.sources = i.op == Opcode::Mad ? 3 : 2;
                for (int s = 0; s < t.sources; ++s) { t.s[s].neg = i.s[s].neg; t.s[s].abs = i.s[s].abs; }
                for (size_t q = k; q < end; ++q)
                    for (int h = 0; h < 2; ++h) {
                        if (!(c[q].mask >> h & 1)) continue;
                        for (int s = 0; s < t.sources; ++s) t.s[s].lane[t.lanes] = half(c[q].s[s], h);
                        t.d[t.lanes++] = {c[q].d.bank, (c[q].d.n & ~1) + h};
                    }
            }
        }
        for (size_t q = t.first; q < t.first + t.count; ++q) {
            const Effects e = effects(c[q]);
            t.writes.insert(e.writes.begin(), e.writes.end());
            if (t.kind == Item::Single || t.kind == Item::Scalar || t.kind == Item::Wide) t.reads.insert(e.reads.begin(), e.reads.end());
        }
        if (t.kind == Item::Dot || t.kind == Item::Pack)
            for (int s = 0; s < t.sources; ++s) for (const Reg& r : t.s[s].lane) if (r.valid() && general(r)) t.reads.insert(unit(r));
        if (t.kind == Item::Pack && t.like.mask != 15) t.reads.insert(own.reads.begin(), own.reads.end());
        // A copy in an internal register is only good while its source stays.
        for (int u : t.writes) for (auto& x : content) for (Reg& r : x) if (internal(u) || (r.valid() && general(r) && unit(r) == u)) r = {};
        k += t.count;
        items.push_back(t);
    }
    return true;
}

// Instructions first, then the operands from outside of the internal registers
size_t cost(const std::vector<Instruction>& c) {
    size_t n = 64 * c.size();
    for (const Instruction& i : c)
        for (const Operand& o : i.s) if (o.r.valid() && o.r.bank != Bank::Internal && o.r.bank != Bank::Constant && o.r.bank != Bank::Immediate) ++n;
    return n;
}

struct Machine {
    const std::vector<Instruction>& code;
    const std::vector<Item>& items;
    const std::vector<std::vector<int>>& readers; // numbers of the items that read a unit
    size_t limit; // of the cost; more is of no use
    std::vector<Instruction> out;
    struct Content { Reg lane[4]; bool dirty[4] = {}; bool minus = false; } ir[3]; // minus: holds the opposite
    size_t now = 0;
    bool failed = false;
    bool flips = false; // may calculate b - a for a - b

    // Where the only valid copy lies
    bool stale(const Reg& r) const {
        for (const Content& c : ir) for (int l = 0; l < 4; ++l) if (c.dirty[l] && c.lane[l] == r) return true;
        return false;
    }
    void forget(const Reg& r) {
        for (Content& c : ir) for (int l = 0; l < 4; ++l) if (c.lane[l] == r) { c.lane[l] = {}; c.dirty[l] = false; }
    }
    bool wanted(const Reg& r, bool before) const {
        if (!general(r)) return false;
        const Item& t = items[now];
        return (before && t.reads.count(unit(r))) || (t.live.count(unit(r)) && !t.writes.count(unit(r)));
    }
    Instruction fresh(Opcode op) const {
        Instruction i;
        i.op = op;
        i.helpers = items[now].like.helpers;
        return i;
    }

    // Writes lanes of an internal register to their usual places.
    template <class Which> void store(int n, Which which) {
        Content& c = ir[n];
        for (int l = 0; l < 4; ++l) {
            if (!c.dirty[l] || !which(c.lane[l])) continue;
            Instruction i = fresh(Opcode::Mul); // by 1: the only copy that takes any two lanes
            i.wide = 1;
            i.mask = 0;
            i.d = {c.lane[l].bank, c.lane[l].n & ~1};
            i.s[0].r = {Bank::Internal, n};
            i.s[0].neg = c.minus;
            i.s[1].r = {Bank::Constant, 2};
            for (uint8_t& p : i.s[1].pick) p = 1;
            for (int q = l; q < 4; ++q) {
                if (!c.dirty[q] || c.lane[q].bank != i.d.bank || (c.lane[q].n & ~1) != i.d.n) continue;
                if (q != l && !which(c.lane[q]) && !wanted(c.lane[q], true)) continue;
                i.mask = uint8_t(i.mask | 1 << (c.lane[q].n & 1));
                i.s[0].pick[c.lane[q].n & 1] = uint8_t(q);
                c.dirty[q] = false;
            }
            out.push_back(i);
        }
    }
    void store_all(bool clear) {
        for (int n = 0; n < 3; ++n) {
            store(n, [&](const Reg& r) { return wanted(r, true); });
            if (clear) ir[n] = {};
        }
    }

    int next_use(const Content& c) const {
        int best = 1 << 20;
        for (const Reg& r : c.lane) {
            if (!r.valid() || !general(r)) continue;
            const std::vector<int>& l = readers[size_t(unit(r))];
            const auto k = std::upper_bound(l.begin(), l.end(), int(now));
            if (k != l.end()) best = std::min(best, *k - int(now));
        }
        return best;
    }
    // An internal register for a new value. before: the current item still reads its operands.
    int take(int keep, bool before) {
        int best = -1, best_cost = 0, best_next = 0;
        for (int n = 0; n < 3; ++n) {
            if (keep >> n & 1) continue;
            int cost = 0;
            for (int l = 0; l < 4; ++l) if (ir[n].dirty[l] && wanted(ir[n].lane[l], before)) ++cost;
            const int next = next_use(ir[n]);
            cost = (cost + 1) / 2;
            if (best < 0 || cost < best_cost || (cost == best_cost && next > best_next)) { best = n; best_cost = cost; best_next = next; }
        }
        if (best < 0) { failed = true; return 0; }
        store(best, [&](const Reg& r) { return wanted(r, before); });
        return best;
    }

    // Finds the lanes in one register that the instruction can read directly.
    bool find(const Quad& q, int lanes, const std::function<bool(const Operand&)>& fits, Operand& o, bool numbers = false, bool zeros = false) const {
        o.neg = q.neg;
        o.abs = q.abs;
        auto value = [](const Reg& r) { for (const ConstantPair& p : constant_bank) if (p.entry == r.n / 2) return p.value[r.n & 1]; return -1.0f; };
        if (numbers) {
            // Lanes with 0, 1, 2 and 0.5 need no register.
            int number[4] = {}, first = -1;
            for (int l = 0; l < lanes; ++l) {
                const float v = q.lane[l].bank == Bank::Constant ? value(q.lane[l]) : -1;
                number[l] = v == 0 ? 4 : v == 1 ? 5 : v == 2 ? 6 : v == 0.5f ? 7 : 0;
                if (!number[l] && first < 0) first = l;
            }
            Quad rest = q;
            for (int l = 0; l < lanes; ++l) if (number[l] && first >= 0) rest.lane[l] = q.lane[first];
            if (first < 0) o.r = {Bank::Constant, 0};
            else if (!find(rest, lanes, fits, o)) return false;
            for (int l = 0; l < lanes; ++l) if (number[l]) o.pick[l] = uint8_t(number[l]);
            return true;
        }
        if (zeros && lanes > 2 && q.lane[0].bank != Bank::Constant) {
            // 0 in the third and fourth lane comes with every other register.
            bool any = false, all = true;
            for (int l = 2; l < lanes; ++l) { const bool z = q.lane[l].bank == Bank::Constant && value(q.lane[l]) == 0; any |= z; all = all && z; }
            Operand two;
            if (any && all && find(q, 2, [](const Operand& x) { return x.r.bank != Bank::Internal && x.pick[0] < 2 && x.pick[1] < 2; }, two)) {
                for (int l = 2; l < lanes; ++l) two.pick[l] = 4;
                if (fits(two)) { o = two; return true; }
            }
        }
        for (int n = 0; n < 3; ++n) {
            bool all = true;
            for (int l = 0; l < lanes && all; ++l) {
                int at = -1;
                for (int p = 0; p < 4; ++p) if (ir[n].lane[p].valid() && ir[n].lane[p] == q.lane[l] && (at < 0 || p == l)) at = p;
                all = at >= 0;
                o.pick[l] = uint8_t(at < 0 ? 0 : at);
            }
            o.r = {Bank::Internal, n};
            if (ir[n].minus) o.neg = !q.neg;
            if (all && fits(o)) return true;
            o.neg = q.neg;
        }
        if (q.lane[0].bank == Bank::Constant) {
            // Any entry of the constant bank with these numbers in its two words
            for (const ConstantPair& p : constant_bank) {
                bool all = true;
                for (int l = 0; l < lanes && all; ++l) {
                    const float v = value(q.lane[l]);
                    all = q.lane[l].bank == Bank::Constant && v >= 0 && (v == p.value[0] || v == p.value[1]);
                    o.pick[l] = v == p.value[0] ? 0 : 1;
                }
                o.r = {Bank::Constant, p.entry * 2};
                if (all && fits(o)) return true;
            }
        }
        int low = 1 << 20;
        for (int l = 0; l < lanes; ++l) { low = std::min(low, q.lane[l].n & ~1); if (q.lane[l].bank != q.lane[0].bank || stale(q.lane[l])) return false; }
        o.r = {q.lane[0].bank, low};
        for (int l = 0; l < lanes; ++l) {
            const int at = q.lane[l].n - low;
            if (at > 3 || (o.r.bank == Bank::Constant && (at > 1 || q.lane[l].n != q.lane[0].n))) return false;
            o.pick[l] = uint8_t(at);
        }
        return fits(o);
    }
    // How many instructions bring the lanes together
    int loads(const Quad& q, int lanes) const {
        std::set<int> inner;
        std::set<std::pair<int, int>> pairs;
        for (int l = 0; l < lanes; ++l) {
            const int n = holder(q.lane[l]);
            if (n >= 0 && stale(q.lane[l])) inner.insert(n); else pairs.insert({int(q.lane[l].bank), q.lane[l].n & ~1});
        }
        return int(inner.size() + (pairs.size() + 1) / 2);
    }
    int holder(const Reg& r) const {
        for (int n = 0; n < 3; ++n) for (const Reg& x : ir[n].lane) if (x.valid() && x == r) return n;
        return -1;
    }
    Operand gather(const Quad& q, int lanes, int& keep) {
        // One internal register that has all lanes, else that and the usual places
        int sources = 0;
        for (int l = 0; l < lanes; ++l) if (stale(q.lane[l])) sources |= 1 << holder(q.lane[l]);
        if ((sources | keep) == 7) {
            // No register is free: the lanes go to their usual places first.
            for (int n = 0; n < 3; ++n) store(n, [&](const Reg& r) { return std::find(q.lane, q.lane + lanes, r) != q.lane + lanes; });
            sources = 0;
        }
        const int n = take(keep | sources, true);
        Content c;
        std::vector<char> done(size_t(lanes), 0);
        for (int k = 0; k < 3; ++k) {
            if (!(sources >> k & 1)) continue;
            if (ir[k].minus) failed = true; // a load cannot change signs
            Instruction i = fresh(Opcode::LoadInternal);
            i.d = {Bank::Internal, n};
            i.mask = 0;
            i.s[0].r = {Bank::Internal, k};
            i.s[1].r = {Bank::Immediate, 0};
            for (int l = 0; l < lanes; ++l)
                for (int p = 0; p < 4 && !done[size_t(l)]; ++p)
                    if (ir[k].lane[p].valid() && ir[k].lane[p] == q.lane[l]) { i.sel[l] = uint8_t(p); i.mask = uint8_t(i.mask | 1 << l); done[size_t(l)] = 1; }
            out.push_back(i);
        }
        for (;;) {
            Instruction i = fresh(Opcode::LoadInternal);
            i.d = {Bank::Internal, n};
            i.mask = 0;
            int pairs = 0;
            for (int l = 0; l < lanes; ++l) {
                if (done[size_t(l)]) continue;
                const Reg p{q.lane[l].bank, q.lane[l].n & ~1};
                int at = 0;
                while (at < pairs && i.s[at].r != p) ++at;
                if (at == pairs) { if (pairs == 2) continue; i.s[pairs++].r = p; }
                i.sel[l] = uint8_t(at * 2 + (q.lane[l].n & 1));
                i.mask = uint8_t(i.mask | 1 << l);
                done[size_t(l)] = 1;
            }
            if (!i.mask) break;
            if (pairs == 1) i.s[1] = i.s[0];
            out.push_back(i);
        }
        for (int l = 0; l < lanes; ++l) if (general(q.lane[l]) || q.lane[l].bank == Bank::Secondary || q.lane[l].bank == Bank::Constant) c.lane[l] = q.lane[l];
        ir[n] = c;
        keep |= 1 << n;
        Operand o;
        o.neg = q.neg;
        o.abs = q.abs;
        o.r = {Bank::Internal, n};
        return o;
    }

    void written() {
        for (int u : items[now].writes)
            for (Content& c : ir) for (int l = 0; l < 4; ++l) if (c.lane[l].valid() && general(c.lane[l]) && unit(c.lane[l]) == u) { c.lane[l] = {}; c.dirty[l] = false; }
    }
    // The last instruction leaves its one result in an internal register.
    void result(const Item& t) {
        const int n = take(0, false);
        // What take() has stored comes behind it, but the old content must go first.
        const auto last = std::find_if(out.rbegin(), out.rend(), [&](const Instruction& i) { return i.op == t.like.op; });
        std::rotate(last.base() - 1, last.base(), out.end());
        out.back().d = {Bank::Internal, n};
        written();
        ir[n] = {};
        ir[n].lane[0] = t.d[0];
        ir[n].dirty[0] = true;
    }
    void single(const Item& t) {
        bool lost = false;
        for (int u : t.reads) lost |= internal(u);
        for (int u : t.writes) lost |= internal(u);
        if (t.kind == Item::Scalar) {
            // The operand may lie in an internal register.
            Instruction i = code[t.first];
            const Reg r = i.s[0].r;
            for (int n = 0; n < 3 && i.s[0].r == r; ++n)
                for (int l = 0; l < 4; ++l) if (general(r) && ir[n].lane[l].valid() && ir[n].lane[l] == r) {
                    i.s[0].r = {Bank::Internal, n};
                    i.s[0].pick[0] = uint8_t(l);
                    if (ir[n].minus && !i.s[0].abs) i.s[0].neg = !i.s[0].neg;
                    break;
                }
            out.push_back(i);
            if (!t.narrow) result(t); else written();
            return;
        }
        if (lost) store_all(true);
        else for (int n = 0; n < 3; ++n) store(n, [&](const Reg& r) { return general(r) && t.reads.count(unit(r)) != 0; });
        for (size_t k = 0; k < t.count; ++k) out.push_back(code[t.first + k]);
        written();
    }
    // Lanes from..to-1 of an operand without a load
    bool part(const Item& t, const Quad& q, int s, int from, int to, Operand& o) const {
        int pick[4] = {-1, -1, -1, -1};
        o = {};
        o.neg = q.neg;
        o.abs = q.abs;
        bool found = false;
        for (int n = 0; n < 3 && !found; ++n) {
            found = true;
            for (int l = from; l < to && found; ++l) {
                pick[l] = -1;
                for (int p = 0; p < 4; ++p) if (ir[n].lane[p].valid() && ir[n].lane[p] == q.lane[l]) pick[l] = p;
                found = pick[l] >= 0;
            }
            if (!found) continue;
            o.r = {Bank::Internal, n};
            if (ir[n].minus) o.neg = !q.neg;
        }
        if (!found) {
            o.r = {q.lane[from].bank, q.lane[from].n & ~1};
            for (int l = from; l < to; ++l) {
                if (q.lane[l].bank != o.r.bank || (q.lane[l].n & ~1) != o.r.n || stale(q.lane[l])) return false;
                pick[l] = q.lane[l].n & 1;
            }
        }
        if (!complete_picks(t.like.op, s, pick, to)) return false;
        for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(pick[l]);
        return wide_operand(t.like.op, 1, s, o, to);
    }
    // Two instructions that read everything from its usual place, instead of two loads and one
    bool halves(const Item& t) {
        if (!t.apart || t.lanes < 3 || t.like.op == Opcode::Frc) return false;
        for (int swap = 0; swap < 2; ++swap) {
            Quad q[3] = {t.s[swap], t.s[1 - swap], t.s[2]};
            if (t.like.op == Opcode::Mul && q[1].neg) { q[0].neg = !q[0].neg; q[1].neg = false; }
            if (t.like.op == Opcode::Mad && q[0].neg) { q[1].neg = !q[1].neg; q[0].neg = false; }
            Instruction i[2] = {fresh(t.like.op), fresh(t.like.op)};
            bool ok = true;
            int keep = 0;
            for (int h = 0; h < 2; ++h) {
                i[h].wide = 1;
                i[h].mask = uint8_t(h ? (1 << t.lanes) - 4 : 3);
                for (int s = 0; s < t.sources && ok; ++s) {
                    ok = part(t, q[s], s, 2 * h, h ? t.lanes : 2, i[h].s[s]);
                    if (ok && i[h].s[s].r.bank == Bank::Internal) keep |= 1 << i[h].s[s].r.n;
                }
                // Not with two different secondary attributes. Measured with whole programs: one took 3 % longer that way,
                // another one 3 % less, a third one the same. The reason is not known.
                std::set<int> uniforms;
                for (int s = 0; s < t.sources && ok; ++s) if (i[h].s[s].r.bank == Bank::Secondary) uniforms.insert(i[h].s[s].r.n);
                ok = ok && uniforms.size() < 2;
            }
            if (!ok || keep == 7) continue;
            const int n = take(keep, false);
            for (Instruction& x : i) { x.d = {Bank::Internal, n}; out.push_back(x); }
            written();
            ir[n] = {};
            for (int l = 0; l < t.lanes; ++l) { ir[n].lane[l] = t.d[l]; ir[n].dirty[l] = true; }
            return true;
        }
        return false;
    }
    void wide(const Item& t) {
        Instruction best;
        bool best_minus = false;
        int best_cost = 1 << 20;
        bool ready[3] = {}, best_ready[3] = {};
        Quad best_q[3];
        for (int way = 0; way < (t.like.op == Opcode::Frc ? 1 : t.like.op == Opcode::Mad || (flips && t.like.op == Opcode::Add) ? 4 : 2); ++way) {
            const int swap = way & 1, form = t.like.op == Opcode::Mad ? 1 + way / 2 : 1;
            const bool minus = t.like.op == Opcode::Add && way > 1;
            if (form == 2 && t.lanes <= 2) break;
            Quad q[3] = {t.s[swap], t.s[1 - swap], t.s[2]};
            if (t.like.op == Opcode::Mul && q[1].neg) { q[0].neg = !q[0].neg; q[1].neg = false; }
            if (t.like.op == Opcode::Mad && form == 1 && q[0].neg) { q[1].neg = !q[1].neg; q[0].neg = false; }
            if (minus) for (int s = 0; s < 2; ++s) q[s].neg = !q[s].neg;
            if (t.like.op != Opcode::Mad && q[1].neg) continue;
            Instruction i = fresh(t.like.op);
            i.wide = form;
            i.mask = uint8_t((1 << t.lanes) - 1);
            i.d = {Bank::Internal, 0};
            int cost = 0;
            for (int s = 0; s < t.sources; ++s) {
                ready[s] = find(q[s], t.lanes, [&](const Operand& o) { return wide_operand(i.op, form, s, o, t.lanes); }, i.s[s], !s && i.op != Opcode::Mad, s == 1 && i.op != Opcode::Mad);
                if (!ready[s]) cost += loads(q[s], t.lanes);
            }
            if (cost >= best_cost) continue;
            best_cost = cost;
            best = i;
            best_minus = minus;
            for (int s = 0; s < 3; ++s) { best_ready[s] = ready[s]; best_q[s] = q[s]; }
        }
        if (best_cost > 1 && halves(t)) return;
        if (best_cost == 1 << 20) { single(t); return; }
        int keep = 0;
        for (int s = 0; s < t.sources; ++s) if (best_ready[s] && best.s[s].r.bank == Bank::Internal) keep |= 1 << best.s[s].r.n;
        for (int s = 0; s < t.sources; ++s) {
            if (best_ready[s]) continue;
            // An operand in front may have brought the same lanes.
            if (find(best_q[s], t.lanes, [&](const Operand& o) { return wide_operand(best.op, best.wide, s, o, t.lanes); }, best.s[s], !s && best.op != Opcode::Mad, s == 1 && best.op != Opcode::Mad)) { if (best.s[s].r.bank == Bank::Internal) keep |= 1 << best.s[s].r.n; continue; }
            if (keep == 7) { failed = true; return; }
            best.s[s] = gather(best_q[s], t.lanes, keep);
        }
        best.d.n = take(0, false);
        out.push_back(best);
        written();
        Content& c = ir[best.d.n];
        c = {};
        c.minus = best_minus;
        for (int l = 0; l < t.lanes; ++l) { c.lane[l] = t.d[l]; c.dirty[l] = true; }
    }
    void dot(const Item& t) {
        auto in_order = [&](const Operand& o) {
            if (o.r.bank != Bank::Internal) return false;
            for (int l = 0; l < t.lanes; ++l) if (o.pick[l] != l) return false;
            return true; // a minus goes to the other one
        };
        auto any = [](const Operand& o) { return o.r.bank != Bank::Constant; };
        Operand a, b;
        int best = 0, best_cost = 1 << 20;
        for (int swap = 0; swap < (t.s[0].neg || t.s[0].abs ? 1 : 2); ++swap) {
            const int cost = (find(t.s[swap], t.lanes, any, a) ? 0 : loads(t.s[swap], t.lanes)) + (find(t.s[1 - swap], t.lanes, in_order, b) ? 0 : loads(t.s[1 - swap], t.lanes));
            if (cost < best_cost) { best = swap; best_cost = cost; }
        }
        int keep = 0;
        const bool has_a = find(t.s[best], t.lanes, any, a), has_b = find(t.s[1 - best], t.lanes, in_order, b);
        if (has_a && a.r.bank == Bank::Internal) keep |= 1 << a.r.n;
        if (has_b) keep |= 1 << b.r.n;
        if (!has_b) b = gather(t.s[1 - best], t.lanes, keep);
        if (!has_a && !find(t.s[best], t.lanes, any, a)) a = gather(t.s[best], t.lanes, keep);
        Instruction i = t.like;
        i.s[0] = a;
        i.s[1] = b;
        if (b.neg != t.s[1 - best].neg) i.s[0].neg = !i.s[0].neg;
        i.s[1].neg = i.s[1].abs = false;
        for (int l = 0; l < 4; ++l) i.sel[l] = l < t.lanes ? a.pick[l] : 0;
        out.push_back(i);
        if (t.narrow) written(); else result(t);
    }
    void pack(const Item& t) {
        // One instruction for each internal register, the rest from the usual places
        int from[4], inner = 0;
        bool outside = false;
        for (int l = 0; l < 4; ++l) {
            from[l] = t.like.mask >> l & 1 ? holder(t.s[0].lane[l]) : -2;
            if (from[l] >= 0) inner |= 1 << from[l];
            outside |= from[l] == -1;
        }
        // What is not only in an internal register can come from outside, too.
        if (inner && outside) for (int l = 0; l < 4; ++l) if (from[l] >= 0 && !stale(t.s[0].lane[l])) from[l] = -1;
        inner = 0;
        outside = false;
        for (int f : from) { if (f >= 0) inner |= 1 << f; outside |= f == -1; }
        if (!inner) { single(t); return; }
        if (outside) {
            std::set<std::pair<int, int>> pairs;
            for (int l = 0; l < 4; ++l) if (from[l] == -1) {
                const Reg& r = t.s[0].lane[l];
                pairs.insert({int(r.bank), r.n & ~1});
                if (r.bank == Bank::Constant || t.writes.count(unit(r))) { single(t); return; }
            }
            if (pairs.size() > 2) { single(t); return; }
        }
        for (int n = -1; n < 3; ++n) {
            if (n < 0 ? !outside : !(inner >> n & 1)) continue;
            if (n >= 0 && ir[n].minus) failed = true;
            Instruction i = t.like;
            i.mask = 0;
            int pairs = 0;
            if (n >= 0) { i.s[0].r = {Bank::Internal, n}; i.s[1].r = {Bank::Immediate, 0}; }
            for (int l = 0; l < 4; ++l) {
                i.sel[l] = 0;
                if (from[l] != n) continue;
                i.mask = uint8_t(i.mask | 1 << l);
                if (n >= 0) { for (int p = 0; p < 4; ++p) if (ir[n].lane[p].valid() && ir[n].lane[p] == t.s[0].lane[l]) i.sel[l] = uint8_t(p); continue; }
                const Reg p{t.s[0].lane[l].bank, t.s[0].lane[l].n & ~1};
                int at = 0;
                while (at < pairs && i.s[at].r != p) ++at;
                if (at == pairs) i.s[pairs++].r = p;
                i.sel[l] = uint8_t(at * 2 + (t.s[0].lane[l].n & 1));
            }
            if (n < 0 && pairs == 1) i.s[1] = i.s[0];
            // Two halves of the same register go together.
            bool merged = false;
            for (size_t back = 1; back <= 2 && back <= out.size() && n >= 0 && !merged; ++back) {
                Instruction& p = out[out.size() - back];
                if (p.op != Opcode::PackHalf || p.d != i.d || (p.mask & i.mask) || p.helpers != i.helpers || p.predicate) break;
                if (p.s[0].r != i.s[0].r) continue;
                for (int l = 0; l < 4; ++l) if (i.mask >> l & 1) p.sel[l] = i.sel[l];
                p.mask = uint8_t(p.mask | i.mask);
                merged = true;
            }
            if (merged) continue;
            out.push_back(i);
        }
        written();
    }
    void run() {
        for (now = 0; now < items.size() && !failed; ++now) {
            const Item& t = items[now];
            if (t.kind == Item::Dot) dot(t);
            else if (t.kind == Item::Pack) pack(t);
            else if (t.kind == Item::Wide && !t.narrow) wide(t);
            else single(t);
            failed = failed || 64 * out.size() >= limit;
        }
        if (failed || items.empty()) return;
        now = items.size() - 1;
        for (int n = 0; n < 3; ++n) store(n, [&](const Reg& r) { return general(r) && items[now].live.count(unit(r)) != 0; });
    }
};

// Gives values that die within the piece registers of their own, from `next`
// on, so that a register with a new value does not keep instructions in order.
std::vector<Instruction> rename_values(const std::vector<Instruction>& c, const std::vector<int>& live_behind, int next) {
    std::vector<Instruction> r = c;
    for (size_t k = 0; k < r.size() && next < max_temp - 2; ++k) {
        if (!widenable(r[k])) continue;
        if (r[k].mask != 3) continue;
        const std::vector<int> value = effects(r[k]).writes;
        const Reg old{r[k].d.bank, r[k].d.n & ~1};
        std::vector<Instruction> t = r;
        t[k].d = {Bank::Temp, next};
        std::set<int> open(value.begin(), value.end());
        bool ok = true, reused = false;
        for (size_t q = k + 1; q < r.size() && !open.empty() && ok; ++q) {
            const Effects e = effects(r[q]);
            bool reads = false;
            for (int u : e.reads) reads |= open.count(u) != 0;
            if (reads && r[q].op == Opcode::Sample && r[q].dims == 2 && !r[q].predicate && r[q].s[0].r == old && open.count(unit(old)) && open.count(unit({old.bank, old.n + 1}))
                && (!r[q].lod || r[q].s[2].r.bank != old.bank || (r[q].s[2].r.n & ~1) != old.n) && r[q].lod != 3) {
                t[q].s[0].r = {Bank::Temp, next}; // the coordinates of a texture
            } else if (reads) {
                ok = widenable(r[q]);
                for (int s = 0; s < (r[q].op == Opcode::Mad ? 3 : 2) && ok; ++s) {
                    const Reg p{r[q].s[s].r.bank, r[q].s[s].r.n & ~1};
                    if (p != old) continue;
                    // All words of the operand must be this value.
                    for (int h = 0; h < 2; ++h) if (r[q].mask >> h & 1) ok = ok && open.count(unit(half(r[q].s[s], h)));
                    t[q].s[s].r = {Bank::Temp, next};
                }
            }
            for (int u : e.writes) reused |= open.erase(u) != 0;
        }
        for (int u : open) ok = ok && !std::count(live_behind.begin(), live_behind.end(), u);
        if (!ok || !reused) continue;
        r = std::move(t);
        next += 2;
    }
    return r;
}

// Moves instructions with the same operation side by side, where nothing in between minds.
std::vector<Instruction> gather_alike(const std::vector<Instruction>& c, size_t first, size_t last, bool tags = false) {
    const std::map<int, int> sizes = tags ? group_sizes(c) : std::map<int, int>();
    std::vector<Instruction> r(c.begin() + long(first), c.begin() + long(last));
    auto meet = [](const std::vector<int>& a, const std::vector<int>& b) { return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end(); };
    for (size_t k = 0; k < r.size();) {
        if (!widenable(r[k])) { ++k; continue; }
        size_t end = k + 1;
        int lanes = lanes_of(r[k]);
        for (size_t q = end; q < r.size() && q < end + 16 && lanes < 4; ++q) {
            bool fits = widenable(r[q]) && r[q].op == r[k].op && r[q].helpers == r[k].helpers && lanes + lanes_of(r[q]) <= 4 && (!tags || together(r[k], r[q], sizes));
            for (int s = 0; s < 3; ++s) fits = fits && r[q].s[s].neg == r[k].s[s].neg && r[q].s[s].abs == r[k].s[s].abs;
            const Effects e = effects(r[q]);
            for (size_t p = k; p < q && fits; ++p) {
                const Effects o = effects(r[p]);
                fits = !meet(e.reads, o.writes) && !meet(e.writes, o.writes) && !meet(e.writes, o.reads);
            }
            if (!fits) continue;
            lanes += lanes_of(r[q]);
            std::rotate(r.begin() + long(end), r.begin() + long(q), r.begin() + long(q) + 1);
            ++end;
        }
        k = end;
    }
    return r;
}

} // namespace

bool half_sums(std::vector<Instruction>& c, const std::function<Reg(float)>& half_constant, const std::function<bool(Reg, float&)>& value, int early, bool& early_half) {
    // The last straight piece, which ends with the colour
    size_t last = c.size();
    while (last > 0 && ends_block(c[last - 1].op)) --last;
    size_t first = last;
    while (first > 0 && !ends_block(c[first - 1].op)) --first;
    if (first == last || c[last - 1].op != Opcode::PackHalf) return false;
    for (size_t k = first; k < last; ++k) if (c[k].op == Opcode::LoadInternal || c[k].op == Opcode::Dot || c[k].predicate) return false;
    for (size_t k = 0; k < c.size(); ++k) if (c[k].op == Opcode::Branch || c[k].op == Opcode::Label) return false;
    const std::vector<Instruction> piece(c.begin() + long(first), c.begin() + long(last));
    std::vector<int> live_behind{unit({Bank::Primary, 0}), unit({Bank::Primary, 1})};
    int fresh = 0;
    for (const Instruction& i : c)
        for (const Reg& r : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (r.bank == Bank::Temp && r.valid()) fresh = std::max(fresh, (r.n & ~1) + (is_memory(i.op) ? 16 : 4));
    const std::vector<Instruction> renamed = rename_values(piece, live_behind, fresh);
    for (const std::vector<Instruction>& order : {piece, gather_alike(piece, 0, piece.size()), gather_alike(renamed, 0, renamed.size())}) {
        std::vector<Item> items;
        if (!split(order, 0, order.size(), items) || items.size() < 2 || items.back().kind != Item::Pack || items.back().like.mask != 15) continue;
        // Values with four numbers: 0 the texel at the start, else that of item number - 1
        struct Node { bool ok = false; Reg at; int s[3] = {-1, -1, -1}; float k = 0; };
        std::vector<Node> nodes(items.size() + 1);
        std::map<int, std::pair<int, int>> now;
        auto quad = [&](const Reg* lane) {
            int n = -1;
            for (int l = 0; l < 4; ++l) {
                const auto f = lane[l].valid() ? now.find(unit(lane[l])) : now.end();
                if (f == now.end() || f->second.second != l || (l && f->second.first != n)) return -1;
                n = f->second.first;
            }
            return n;
        };
        if (early >= 0) {
            nodes[0].ok = true;
            nodes[0].at = {Bank::Primary, early};
            for (int l = 0; l < 4; ++l) now[unit({Bank::Primary, early + l})] = {0, l};
        }
        int sums = 0, root = -1;
        for (size_t k = 0; k < items.size(); ++k) {
            const Item& t = items[k];
            Node& n = nodes[k + 1];
            const Instruction& i = order[t.first];
            std::set<int> used;
            if (k + 1 == items.size()) {
                root = quad(t.s[0].lane);
                if (root >= 0) used.insert(root);
            } else if (i.op == Opcode::Sample) {
                n.ok = !i.half && !i.gather && !(i.d.n & 1);
                n.at = i.d;
            } else if (t.kind == Item::Wide && t.lanes == 4 && (t.like.op == Opcode::Add || t.like.op == Opcode::Mul || t.like.op == Opcode::Mad) && !(t.d[0].n & 1) && t.d[1] == Reg{t.d[0].bank, t.d[0].n + 1}) {
                bool ok = true;
                int factors = 0, terms = 0;
                for (int s = 0; s < t.sources; ++s) {
                    ok = ok && !t.s[s].neg && !t.s[s].abs;
                    float v = 0;
                    const int q = quad(t.s[s].lane);
                    if (q >= 0) { n.s[s] = q; used.insert(q); ++terms; continue; }
                    for (int l = 1; l < 4; ++l) ok = ok && t.s[s].lane[l] == t.s[s].lane[0];
                    ok = ok && s < 2 && t.like.op != Opcode::Add && value(t.s[s].lane[0], v) && std::fabs(v) <= 1 && v == v;
                    n.k = v;
                    ++factors;
                }
                n.ok = ok && terms && factors == (t.like.op == Opcode::Add ? 0 : 1);
                n.at = t.d[0];
                sums += n.ok;
            }
            // Everybody else needs 32 bits.
            for (int u : t.reads) { const auto f = now.find(u); if (f != now.end() && !(used.count(f->second.first) && (n.ok || k + 1 == items.size()))) nodes[size_t(f->second.first)].ok = false; }
            for (int u : t.writes) now.erase(u);
            if (n.ok) for (int l = 0; l < 4; ++l) now[unit(i.op == Opcode::Sample ? Reg{i.d.bank, i.d.n + l} : t.d[l])] = {int(k) + 1, l};
        }
        if (root < 0 || !sums) continue;
        // All or nothing
        bool ok = true;
        std::set<int> tree;
        std::vector<int> work{root};
        while (!work.empty() && ok) {
            const int n = work.back();
            work.pop_back();
            if (!tree.insert(n).second) continue;
            ok = nodes[size_t(n)].ok;
            for (int s : nodes[size_t(n)].s) if (s >= 0) work.push_back(s);
        }
        if (!ok || root == 0) continue;
        const Reg out{Bank::Primary, 0};
        bool direct = order[items[size_t(root) - 1].first].op != Opcode::Sample;
        for (size_t k = size_t(root); k + 1 < items.size(); ++k)
            for (const Units* l : {&items[k].reads, &items[k].writes}) for (int h = 0; h < 2; ++h) direct = direct && !l->count(unit({Bank::Primary, h}));
        std::vector<Instruction> r(c.begin(), c.begin() + long(first));
        for (size_t k = 0; k < items.size(); ++k) {
            const Item& t = items[k];
            const Node& n = nodes[k + 1];
            if (k + 1 == items.size()) {
                if (direct) break;
                Instruction i;
                i.op = Opcode::MovPair;
                i.half = true;
                i.mask = 3;
                i.d = out;
                i.s[0].r = nodes[size_t(root)].at;
                i.s[0].lanes = Lanes::XY;
                i.helpers = t.like.helpers;
                r.push_back(i);
            } else if (!tree.count(int(k) + 1)) r.insert(r.end(), order.begin() + long(t.first), order.begin() + long(t.first + t.count));
            else if (order[t.first].op == Opcode::Sample) { r.push_back(order[t.first]); r.back().half = true; }
            else {
                Instruction i;
                i.op = t.like.op;
                i.helpers = t.like.helpers;
                i.wide = 1;
                i.half = true;
                i.mask = 15;
                i.d = direct && int(k) + 1 == root ? out : n.at;
                for (int s = 0; s < t.sources; ++s) {
                    if (n.s[s] >= 0) { i.s[s].r = nodes[size_t(n.s[s])].at; continue; }
                    const Reg w = half_constant(n.k);
                    i.s[s].r = {w.bank, w.n & ~1};
                    for (uint8_t& p : i.s[s].pick) p = uint8_t(2 * (w.n & 1));
                }
                if (i.op != Opcode::Add && n.s[0] < 0) std::swap(i.s[0], i.s[1]);
                r.push_back(i);
            }
        }
        r.insert(r.end(), c.begin() + long(last), c.end());
        early_half = tree.count(0) != 0;
        c = std::move(r);
        return true;
    }
    return false;
}

void close_gaps(std::vector<Instruction>& c) {
    std::vector<char> used(size_t(max_temp) / 2 + 1);
    for (const Instruction& i : c) {
        const Effects e = effects(i);
        for (const std::vector<int>* l : {&e.reads, &e.writes}) for (int u : *l) if (u < max_temp) used[size_t(u) / 2] = 1;
    }
    std::vector<int> to(used.size());
    for (size_t k = 0, n = 0; k < used.size(); ++k) { to[k] = int(n); n += size_t(used[k]); }
    auto move = [&](Reg& r) { if (r.valid() && r.bank == Bank::Temp) r.n = 2 * to[size_t(r.n) / 2] + (r.n & 1); };
    auto each = [&](Instruction& i) { move(i.d); move(i.larger); for (Operand& o : i.s) move(o.r); };
    for (Instruction& i : c) { each(i); for (Instruction& x : i.both) each(x); }
}

int share_places(std::vector<Instruction>& c, int primary) {
    constexpr int temps = max_temp / 2, places = temps + max_primary / 2;
    auto pair_of = [&](int u) {
        if (u < max_temp) return u / 2;
        const int p = u - unit({Bank::Primary, 0});
        return p >= 0 && p < max_primary ? temps + p / 2 : -1;
    };
    std::vector<Effects> e;
    for (const Instruction& i : c) e.push_back(effects(i));
    const std::vector<Live> behind = liveness(c, e);
    // Which pairs hold something at the same time? The memory unit uses registers until the next wait.
    using Pairs = std::bitset<size_t(places)>;
    std::vector<Pairs> meets(static_cast<size_t>(places));
    Pairs busy, used;
    auto together = [&](const Pairs& l) { for (size_t p = 0; p < l.size(); ++p) if (l[p]) meets[p] |= l; };
    auto add = [&](Pairs& l, int u) { const int p = pair_of(u); if (p >= 0) l.set(size_t(p)); };
    for (size_t k = 0; k < c.size(); ++k) {
        Pairs l;
        if (k == 0) {
            for (int u = 0; u < int(Live().size()); ++u) if (behind[0].test(size_t(u)) || std::count(e[0].reads.begin(), e[0].reads.end(), u)) add(l, u);
            together(l);
        }
        if (is_memory(c[k].op)) for (const std::vector<int>* w : {&e[k].reads, &e[k].writes}) for (int u : *w) add(busy, u);
        for (int u = 0; u < int(Live().size()); ++u) if (behind[k].test(size_t(u))) add(l, u);
        for (int u : e[k].writes) add(l, u);
        for (const std::vector<int>* w : {&e[k].reads, &e[k].writes}) for (int u : *w) add(used, u);
        together(l | busy);
        if (c[k].op == Opcode::Wait) busy.reset();
    }
    // Pairs that one operand spans stay side by side.
    std::vector<int> base(static_cast<size_t>(temps));
    for (int p = 0; p < temps; ++p) base[size_t(p)] = p;
    auto tie = [&](const Reg& r, const std::vector<int>& units, int words) {
        if (!r.valid() || r.bank != Bank::Temp) return;
        const int first = r.n & ~1;
        for (int u : units) {
            if (u < first || u >= std::min(first + words, int(max_temp))) continue;
            const int a = base[size_t(first / 2)], b = base[size_t(u / 2)];
            for (int& x : base) if (x == a || x == b) x = std::min(a, b);
        }
    };
    for (size_t k = 0; k < c.size(); ++k) {
        auto each = [&](const Instruction& i) {
            tie(i.d, e[k].writes, is_memory(i.op) ? 16 : 4);
            for (const Operand& o : i.s) tie(o.r, e[k].reads, 4);
        };
        each(c[k]);
        for (const Instruction& i : c[k].both) each(i);
    }
    // Nobody promises that temporary registers keep their values where the last phase begins: what is needed behind that goes to primary ones.
    std::vector<char> crosses(static_cast<size_t>(temps));
    bool must = false;
    for (size_t k = 0; k < c.size(); ++k) {
        if (c[k].op != Opcode::PhaseLast) continue;
        for (int u = 0; u < max_temp; ++u) if (behind[k].test(size_t(u))) must = crosses[size_t(base[size_t(u / 2)])] = 1;
    }
    std::vector<int> to(static_cast<size_t>(temps), -1);
    int most = 0, before = 0, wanted = primary;
    std::vector<Pairs> here(static_cast<size_t>(places)); // the old pairs in every new place
    for (int p = 0; p < places; ++p) if (p >= temps) here[size_t(p)].set(size_t(p));
    for (int p = 0; p < temps; ++p) if (used[size_t(p)]) before = p + 1;
    std::vector<int> order;
    auto next = [&](int u) { const int p = u < max_temp ? base[size_t(u / 2)] : -1; if (p >= 0 && !std::count(order.begin(), order.end(), p)) order.push_back(p); };
    for (const Effects& x : e) { for (int u : x.reads) next(u); for (int u : x.writes) next(u); }
    std::stable_partition(order.begin(), order.end(), [&](int b) { return crosses[size_t(b)] != 0; });
    for (int b : order) {
        std::vector<int> pairs;
        for (int p = 0; p < temps; ++p) if (base[size_t(p)] == b) pairs.push_back(p);
        const int low = pairs.front();
        int place = -1;
        auto fits = [&](int at, int end) {
            for (int p : pairs) if (at + p - low >= end || (here[size_t(at + p - low)] & meets[size_t(p)]).any()) return false;
            return true;
        };
        for (int at = temps; at < temps + primary / 2 && place < 0; ++at) if (fits(at, temps + primary / 2)) place = at;
        if (crosses[size_t(b)]) {
            for (int at = temps + primary / 2; at < places && place < 0; ++at) if (fits(at, places)) place = at;
            if (place < 0) throw Error("too many values are needed behind a discard");
        }
        for (int at = 0; at < temps && place < 0; ++at) if (fits(at, temps)) place = at;
        if (place < 0 && must) throw Error("too many registers in a program that discards pixels");
        if (place < 0) return primary;
        for (int p : pairs) {
            to[size_t(p)] = place + p - low;
            here[size_t(place + p - low)].set(size_t(p));
            if (place < temps) most = std::max(most, place + p - low + 1);
            else wanted = std::max(wanted, 2 * (place + p - low - temps + 1));
        }
    }
    if (most >= before && !must) return primary;
    std::vector<Instruction> r = c;
    auto move = [&](Reg& x) {
        if (!x.valid() || x.bank != Bank::Temp) return;
        const int p = std::max(to[size_t(x.n) / 2], 0);
        x = p < temps ? Reg{Bank::Temp, 2 * p + (x.n & 1)} : Reg{Bank::Primary, 2 * (p - temps) + (x.n & 1)};
    };
    auto each = [&](Instruction& i) { move(i.d); move(i.larger); for (Operand& o : i.s) move(o.r); };
    for (Instruction& i : r) { each(i); for (Instruction& x : i.both) each(x); }
    const std::string problem = validate(r);
    if (!problem.empty()) {
        if (must) throw Error("internal error: " + problem);
        return primary;
    }
    c = std::move(r);
    return wanted;
}

bool late_textures(std::vector<Instruction>& c) {
    int fresh = 0;
    for (const Instruction& i : c)
        for (const Reg& r : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (r.bank == Bank::Temp && r.valid()) fresh = std::max(fresh, (r.n & ~1) + (is_memory(i.op) ? 16 : 4));
    std::vector<Effects> all;
    for (const Instruction& i : c) all.push_back(effects(i));
    const std::vector<Live> behind = liveness(c, all);
    auto meet = [](const std::vector<int>& a, const std::vector<int>& b) { return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end(); };
    bool changed = false;
    std::vector<Instruction> result;
    for (size_t first = 0; first < c.size();) {
        if (ends_block(c[first].op)) { result.push_back(c[first++]); continue; }
        size_t last = first;
        while (last < c.size() && !ends_block(c[last].op)) ++last;
        std::vector<Instruction> r(c.begin() + long(first), c.begin() + long(last));
        first = last;
        if (std::any_of(r.begin(), r.end(), [](const Instruction& i) { return i.op == Opcode::Sample; })) {
            std::vector<int> live_behind;
            for (int u = 0; u < 1024; ++u) if (behind[last - 1].test(size_t(u))) live_behind.push_back(u);
            r = rename_values(r, live_behind, fresh);
            for (size_t k = r.size(); k-- > 0;) {
                if (r[k].op != Opcode::Sample) continue;
                const Effects a = effects(r[k]);
                for (size_t q = k; q + 1 < r.size() && !is_memory(r[q + 1].op); ++q) {
                    const Effects b = effects(r[q + 1]);
                    if (meet(a.writes, b.reads) || meet(a.reads, b.writes) || meet(a.writes, b.writes)) break;
                    std::swap(r[q], r[q + 1]);
                    changed = true;
                }
            }
        }
        result.insert(result.end(), r.begin(), r.end());
    }
    if (changed) c = std::move(result);
    return changed;
}

bool early_textures(std::vector<Instruction>& c, int most_registers) {
    int fresh = 0;
    for (const Instruction& i : c)
        for (const Reg& r : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (r.bank == Bank::Temp && r.valid()) fresh = std::max(fresh, (r.n & ~1) + (is_memory(i.op) ? 16 : 4));
    std::vector<Effects> all;
    for (const Instruction& i : c) all.push_back(effects(i));
    const std::vector<Live> behind = liveness(c, all);
    auto meet = [](const std::vector<int>& a, const std::vector<int>& b) { return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end(); };
    bool changed = false;
    for (size_t first = 0; first < c.size();) {
        if (ends_block(c[first].op)) { ++first; continue; }
        size_t last = first;
        while (last < c.size() && !ends_block(c[last].op)) ++last;
        std::vector<Instruction> r(c.begin() + long(first), c.begin() + long(last));
        // Values that share a register with others would keep the textures in their places.
        std::vector<int> live_behind;
        for (int u = 0; u < 1024; ++u) if (behind[last - 1].test(size_t(u))) live_behind.push_back(u);
        r = rename_values(r, live_behind, fresh);
        for (const Instruction& i : r) for (const Reg& x : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (x.bank == Bank::Temp && x.valid()) fresh = std::max(fresh, (x.n & ~1) + 2);
        // Every texture gets registers of its own, and its coordinates lie in the same ones.
        for (size_t k = 0; k < r.size(); ++k) {
            if (r[k].op != Opcode::Sample || r[k].predicate || r[k].gather || (r[k].d.n & 1) || fresh + 4 > most_registers) continue;
            std::vector<Instruction> t = r;
            const Reg old = r[k].d;
            const int words = r[k].half ? 2 : 4;
            const std::vector<int> w = effects(r[k]).writes;
            std::set<int> open;
            for (int u : w) if (u < 1024) open.insert(u);
            bool ok = true;
            t[k].d = {Bank::Temp, fresh};
            for (size_t q = k + 1; q < r.size() && !open.empty() && ok; ++q) {
                const Effects e = effects(r[q]);
                bool own = false, other = false;
                for (int u : e.reads) for (int l = 0; l < words; ++l) if (u == unit({old.bank, old.n + l})) (open.count(u) ? own : other) = true;
                if (own) {
                    ok = !other && !r[q].predicate;
                    for (Operand& o : t[q].s) if (o.r.valid() && o.r.bank == old.bank && o.r.n >= old.n && o.r.n < old.n + words) o.r = {Bank::Temp, o.r.n - old.n + fresh};
                }
                for (int u : e.writes) open.erase(u);
            }
            for (int u : open) ok = ok && !behind[last - 1].test(size_t(u));
            if (!ok) continue;
            r = std::move(t);
            const Reg at = r[k].s[0].r;
            for (size_t q = k; r[k].dims == 2 && !(at.n & 1) && q-- > 0;) {
                const std::vector<int> value{unit(at), unit({at.bank, at.n + 1})};
                const Effects e = effects(r[q]);
                if (!meet(e.writes, value)) { if (meet(e.reads, value)) break; continue; }
                bool only = widenable(r[q]) && r[q].mask == 3 && r[q].d.bank == at.bank && (r[q].d.n & ~1) == at.n;
                std::set<int> rest(value.begin(), value.end());
                for (size_t p = k + 1; p < r.size() && only; ++p) {
                    const Effects x = effects(r[p]);
                    for (int u : x.reads) only = only && !rest.count(u);
                    for (int u : x.writes) rest.erase(u);
                }
                for (int u : rest) only = only && !behind[last - 1].test(size_t(u));
                if (only) { r[q].d = {Bank::Temp, fresh}; r[k].s[0].r = {Bank::Temp, fresh}; }
                break;
            }
            fresh += 4;
        }
        // Textures and what they need go to the front.
        size_t front = 0;
        for (size_t k = 0; k < r.size(); ++k) {
            if (r[k].op != Opcode::Sample || k < front) continue;
            std::vector<size_t> list{k};
            std::vector<int> needs = effects(r[k]).reads;
            for (size_t q = k; q-- > front;) {
                const Effects e = effects(r[q]);
                if (!meet(e.writes, needs)) continue;
                list.push_back(q);
                needs.insert(needs.end(), e.reads.begin(), e.reads.end());
            }
            std::reverse(list.begin(), list.end());
            bool ok = true;
            for (size_t x : list) {
                Effects e = effects(r[x]);
                e.writes.erase(std::remove_if(e.writes.begin(), e.writes.end(), internal), e.writes.end());
                for (size_t q = front; q < x && ok; ++q) {
                    if (std::count(list.begin(), list.end(), q)) continue;
                    const Effects o = effects(r[q]);
                    ok = !meet(e.writes, o.writes) && !meet(e.writes, o.reads) && r[q].op != Opcode::LoadInternal && r[q].op != Opcode::Dot;
                    for (int u : o.reads) ok = ok && !internal(u);
                }
            }
            if (!ok) continue;
            for (size_t x : list) { std::rotate(r.begin() + long(front), r.begin() + long(x), r.begin() + long(x) + 1); ++front; }
        }
        for (size_t k = 0; k < r.size(); ++k) c[first + k] = r[k];
        changed = true;
        first = last;
    }
    return changed;
}

void widen(std::vector<Instruction>& c, const std::function<size_t(const std::vector<Instruction>&)>& steps, size_t effort) {
    std::vector<Effects> e;
    for (const Instruction& i : c) e.push_back(effects(i));
    const std::vector<Live> behind = liveness(c, e);
    std::vector<Instruction> result;
    int fresh = 0; // no register of the program
    for (const Instruction& i : c)
        for (const Reg& r : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (r.bank == Bank::Temp && r.valid()) fresh = std::max(fresh, (r.n & ~1) + (is_memory(i.op) ? 16 : 4));
    for (size_t first = 0; first < c.size();) {
        if (ends_block(c[first].op)) { result.push_back(c[first++]); continue; }
        size_t last = first;
        while (last < c.size() && !ends_block(c[last].op)) ++last;
        std::vector<Instruction> best(c.begin() + long(first), c.begin() + long(last));
        std::vector<int> live_behind;
        for (int u = 0; u < 1024; ++u) if (behind[last - 1].test(size_t(u))) live_behind.push_back(u);
        const std::vector<Instruction> renamed = rename_values(best, live_behind, fresh);
        const std::vector<Instruction> orders[6] = {best, gather_alike(best, 0, best.size()), gather_alike(renamed, 0, renamed.size()),
                                                    best, gather_alike(best, 0, best.size(), true), gather_alike(renamed, 0, renamed.size(), true)};
        constexpr size_t Unrated = SIZE_MAX / 4, Refused = SIZE_MAX / 2;
        size_t length = 0; // of the shortest version, before the scheduler
        std::set<uint64_t> seen; // versions that were rated already
        auto rated = [&](const std::vector<Instruction>& x) {
            if (!steps) return cost(x);
            uint64_t h = x.size(); // also where size_t has 32 bits
            auto add = [&](int v) { h = h * 1099511628211u + uint64_t(int64_t(v)) + 7; };
            for (const Instruction& i : x) {
                add(int(i.op) | i.mask << 8 | i.wide << 16);
                add(i.d.n * 16 + int(i.d.bank));
                for (const Operand& o : i.s) {
                    add(o.r.n * 16 + int(o.r.bank));
                    add(o.pick[0] | o.pick[1] << 3 | o.pick[2] << 6 | o.pick[3] << 9 | int(o.lanes) << 12 | o.neg << 14 | o.abs << 15);
                }
                add(i.sel[0] | i.sel[1] << 3 | i.sel[2] << 6 | i.sel[3] << 9);
            }
            if (!seen.insert(h).second || (length && x.size() > length + 8)) return Refused;
            if (!length || x.size() < length) length = x.size();
            return 4096 * steps(x) + cost(x);
        };
        size_t shortest = rated(best);
        for (const std::vector<Instruction>& order : orders) {
            std::vector<Item> items;
            if (!split(order, 0, order.size(), items, &order >= orders + 3) || items.empty()) continue;
            Units live;
            live.insert(live_behind.begin(), live_behind.end());
            std::vector<size_t> groups, small;
            for (size_t k = items.size(); k-- > 0;) {
                items[k].live = live;
                for (int u : items[k].writes) live.erase(u);
                for (int u : items[k].reads) if (u < 1024) live.insert(u);
                if (items[k].kind == Item::Wide || items[k].kind == Item::Scalar || (items[k].kind == Item::Dot && general(items[k].d[0]))) (items[k].narrow ? small : groups).push_back(k);
            }
            if (groups.empty()) continue;
            const size_t large = groups.size();
            groups.insert(groups.end(), small.begin(), small.end());
            std::vector<std::vector<int>> readers(2056);
            for (size_t k = 0; k < items.size(); ++k) for (int u : items[k].reads) readers[size_t(u)].push_back(int(k));
            // Steps on the way may still be longer than the best version of all.
            size_t current = Unrated;
            auto attempt = [&]() {
                bool better = false;
                for (bool flips : {false, true}) {
                    Machine m{order, items, readers, steps ? Unrated : current, {}, {}, 0, false, flips};
                    m.run();
                    if (m.failed) continue;
                    const size_t now = rated(m.out);
                    if (now >= current) continue;
                    current = now;
                    better = true;
                    if (current < shortest) { shortest = current; best = m.out; }
                }
                return better;
            };
            if (!groups.empty()) attempt();
            // Leaves out what does not pay. Very long pieces get one round.
            size_t tries = effort, pairs = effort;
            for (bool again = groups.size() > 0; again;) {
                again = false;
                for (size_t g : groups) {
                    if (!tries) break;
                    --tries;
                    items[g].narrow = !items[g].narrow;
                    if (attempt()) again = true;
                    else items[g].narrow = !items[g].narrow;
                }
                // Operands from small instructions in front of a large one may only pay together.
                for (size_t n = 0; n < large; ++n) {
                    std::vector<size_t> front;
                    for (size_t g : small) if (g < groups[n] && items[g].narrow) {
                        bool feeds = false;
                        for (int u : items[g].writes) feeds = feeds || items[groups[n]].reads.count(u);
                        if (feeds) front.push_back(g);
                    }
                    if (front.empty() || !tries) continue;
                    --tries;
                    for (size_t g : front) items[g].narrow = false;
                    if (attempt()) again = true;
                    else for (size_t g : front) items[g].narrow = true;
                }
                if (again) continue;
                for (size_t n = 0; n < large; ++n) {
                    Item& t = items[groups[n]];
                    if (t.kind != Item::Wide || t.narrow || t.lanes < 3 || !tries) continue;
                    --tries;
                    t.apart = !t.apart;
                    if (attempt()) again = true;
                    else t.apart = !t.apart;
                }
                if (!steps || again) continue;
                // Two at a time: a result may move out of the internal registers for another one.
                std::vector<size_t> sorted = groups;
                std::sort(sorted.begin(), sorted.end());
                for (size_t n = 0; n < sorted.size() && !again; ++n)
                    for (size_t q = n + 1; q < sorted.size() && q < n + 8 && pairs && !again; ++q) {
                        --pairs;
                        for (size_t g : {sorted[n], sorted[q]}) items[g].narrow = !items[g].narrow;
                        if (attempt()) again = true;
                        else for (size_t g : {sorted[n], sorted[q]}) items[g].narrow = !items[g].narrow;
                    }
            }
        }
        result.insert(result.end(), best.begin(), best.end());
        first = last;
    }
    c = std::move(result);
}

} // namespace vsc::usse
