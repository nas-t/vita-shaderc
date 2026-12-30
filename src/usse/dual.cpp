// Two operations in one instruction.
//
// Such an instruction has one operand and one result anywhere, all others lie
// in internal registers, and the lanes can only be chosen from short lists.
// So this looks for two independent instructions that happen to fit.
#include <algorithm>
#include <cstring>
#include <set>

#include "vita_shaderc/compiler.hpp"
#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"

namespace vsc::usse {
namespace {

// Lanes an operand can choose, in the order of their numbers; h is 0.5
const char* const usual[2][16] = {{"xxx", "yyy", "zzz", "www", "xyz", "yzw", "xxy", "xyx", "yyx", "yyz", "zxy", "xzy", "000", "hhh", "111", "222"},
                                  {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz", "xyxy", "xywz", "zxyw", "zwzw", "0000", "hhhh", "1111", "2222"}};
const char* const others[2][16] = {{"xyy", "yxy", "xxz", "yxx", "xy0", "x10", "xzy", "yzx", "zyx", "zzy", "xy1", "xyz", "xyz", "xyz", "xyz", "xyz"},
                                   {"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww", "xwzx", "yyyx", "yyyz", "zwzw", "yzxz", "xxyy", "xzww", "xyz1"}};

struct Argument {
    Reg r;            // internal, or the even register of a pair; not valid if all lanes are numbers
    int pick[4] = {}; // words behind r; 4 to 7: the numbers 0, 1, 2, 0.5
    bool neg = false, abs = false;
};
struct Half {
    int code = 0, count = 0; // number of the operation and of its operands
    Argument arg[3];
    Reg d;
    int mask = 1;            // of the result
    int read = 1;            // lanes of the operands
    int dims = 0;            // 3, 4: only in this mode
    bool vector = false;     // the result has several lanes
    bool wide = false;       // the operands have
};

int number(float v) { return v == 0 ? 4 : v == 1 ? 5 : v == 2 ? 6 : v == 0.5f ? 7 : -1; }

// One lane of an operand joins the others.
bool add_lane(Argument& a, int lane, Reg r, int word) {
    if (r.bank == Bank::Constant) {
        for (const ConstantPair& p : constant_bank) if (p.entry == r.n / 2) { a.pick[lane] = number(p.value[word & 1]); return a.pick[lane] >= 0; }
        return false;
    }
    if (r.bank != Bank::Internal && r.bank != Bank::Temp && r.bank != Bank::Primary && r.bank != Bank::Secondary && r.bank != Bank::Output) return false;
    if (!a.r.valid()) a.r = r;
    if (a.r.bank != r.bank) return false;
    if (r.bank == Bank::Internal ? r.n != a.r.n : r.n < a.r.n || r.n - a.r.n + word > 3) return false;
    a.pick[lane] = r.bank == Bank::Internal ? word : r.n - a.r.n + word;
    return true;
}

bool operands(const Instruction& i, int count, int lanes, Argument* out) {
    for (int s = 0; s < count; ++s) {
        const Operand& o = i.s[s];
        out[s].neg = o.neg;
        out[s].abs = o.abs;
        for (int l = 0; l < 4; ++l) {
            if (!(lanes >> l & 1)) continue;
            const Reg base = o.r.bank == Bank::Internal ? o.r : Reg{o.r.bank, o.r.n & ~1};
            if (i.wide) {
                if (o.pick[l] > 3) { out[s].pick[l] = o.pick[l]; continue; }
                if (!add_lane(out[s], l, base, o.pick[l])) return false;
            } else {
                const bool second = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && l) || (o.lanes == Lanes::YX && !l);
                if (!add_lane(out[s], l, base, second)) return false;
            }
        }
    }
    return true;
}

// The ways to write an instruction as one half
std::vector<Half> forms(const Instruction& i) {
    std::vector<Half> r;
    if (i.predicate || i.half || i.secondary || i.no_switch) return r;
    Half h;
    h.d = i.d;
    auto swapped = [&](int a, int b) { Half s = h; std::swap(s.arg[a], s.arg[b]); return s; };
    // The sign of a product can stand at either factor.
    auto products = [&](bool commute) {
        const bool minus = h.arg[0].neg != h.arg[1].neg;
        for (int way = 0; way < (minus ? 2 : 1); ++way) {
            h.arg[0].neg = minus && !way;
            h.arg[1].neg = minus && way;
            r.push_back(h);
            if (commute) r.push_back(swapped(0, 1));
        }
    };
    switch (i.op) {
    case Opcode::Mad: case Opcode::Mul: case Opcode::Add: case Opcode::Frc: case Opcode::MovPair: {
        h.count = i.op == Opcode::Mad ? 3 : i.op == Opcode::MovPair ? 1 : 2;
        h.mask = i.mask;
        const bool one = i.d.bank != Bank::Internal && i.mask != 3; // one word of a pair
        if (i.d.bank != Bank::Internal && i.mask > 3) return r;
        if (!operands(i, h.count, i.mask, h.arg)) return r;
        const bool single = i.mask == 1 || i.mask == 2 || i.mask == 4 || i.mask == 8;
        const int lane = i.mask == 1 ? 0 : i.mask == 2 ? 1 : i.mask == 4 ? 2 : 3;
        auto narrow = [&](Half x, int code) {
            for (Argument& a : x.arg) a.pick[0] = a.pick[lane];
            x.code = code;
            x.read = 1;
            if (one) { x.d.n = (i.d.n & ~1) + lane; x.mask = 1; }
            return x;
        };
        std::vector<Half> all;
        h.read = i.mask;
        h.vector = h.wide = true;
        if (i.op == Opcode::Mul || i.op == Opcode::Mad) { products(true); all.swap(r); }
        else { all.push_back(h); if (i.op == Opcode::Add) all.push_back(swapped(0, 1)); }
        for (const Half& x : all) {
            static const int vector[] = {0, 3, 4}, scalar[] = {8, 10, 9, 11};
            if (!one && i.op != Opcode::Frc) { r.push_back(x); r.back().code = i.op == Opcode::MovPair ? 5 : vector[int(i.op)]; }
            if (single && i.op != Opcode::MovPair) { r.push_back(narrow(x, scalar[int(i.op)])); r.back().vector = r.back().wide = false; }
            if (i.op != Opcode::Mul || one) continue;
            // A product with 1 is a copy.
            bool copy = !x.arg[1].neg && !x.arg[1].r.valid();
            for (int l = 0; l < 4; ++l) if (i.mask >> l & 1) copy = copy && x.arg[1].pick[l] == 5;
            if (copy) { r.push_back(x); r.back().code = 5; r.back().count = 1; }
        }
        break;
    }
    case Opcode::Mov: {
        // One word: a product with 1
        const Reg s = i.s[0].r;
        if (s.bank == Bank::Internal || i.d.bank == Bank::Internal || !add_lane(h.arg[0], 0, {s.bank, s.n & ~1}, s.n & 1)) return r;
        h.code = 10;
        h.count = 2;
        h.arg[1].pick[0] = 5;
        r.push_back(h);
        break;
    }
    case Opcode::LoadInternal: {
        h.mask = h.read = i.mask;
        h.vector = h.wide = true;
        h.code = 5;
        h.count = 1;
        int low = 1 << 20;
        for (int l = 0; l < 4; ++l) if (i.mask >> l & 1) { const Reg& p = i.s[i.s[0].r.bank == Bank::Internal ? 0 : i.sel[l] >> 1].r; if (p.bank != Bank::Constant && p.bank != Bank::Internal) low = std::min(low, p.n & ~1); }
        for (int l = 0; l < 4; ++l) {
            if (!(i.mask >> l & 1)) continue;
            const Reg& p = i.s[i.s[0].r.bank == Bank::Internal ? 0 : i.sel[l] >> 1].r;
            if (p.bank == Bank::Internal) { if (!add_lane(h.arg[0], l, p, i.sel[l])) return r; continue; }
            if (p.bank == Bank::Constant) { if (!add_lane(h.arg[0], l, {p.bank, p.n & ~1}, i.sel[l] & 1)) return r; continue; }
            if (!add_lane(h.arg[0], l, {p.bank, low}, (p.n & ~1) - low + (i.sel[l] & 1))) return r;
        }
        r.push_back(h);
        break;
    }
    case Opcode::Rcp: case Opcode::Rsq: case Opcode::Log: case Opcode::Exp: {
        static const int codes[] = {7, 6, 13, 12};
        h.code = codes[int(i.op) - int(Opcode::Rcp)];
        h.count = 1;
        h.arg[0].neg = i.s[0].neg;
        h.arg[0].abs = i.s[0].abs;
        const Reg s = i.s[0].r;
        if (!add_lane(h.arg[0], 0, s.bank == Bank::Internal ? s : Reg{s.bank, s.n & ~1}, s.bank == Bank::Internal ? i.s[0].pick[0] : s.n & 1)) return r;
        r.push_back(h);
        break;
    }
    case Opcode::Dot: {
        if (i.clip) break; // only the single instruction can clip
        h.code = 1;
        h.count = 2;
        h.dims = i.dims;
        h.wide = true;
        h.read = i.dims == 4 ? 15 : 7;
        h.arg[0].neg = i.s[0].neg;
        h.arg[0].abs = i.s[0].abs;
        for (int l = 0; l < i.dims; ++l) {
            const Reg& a = i.s[0].r;
            if (!add_lane(h.arg[0], l, a.bank == Bank::Internal ? a : Reg{a.bank, a.n & ~1}, i.sel[l]) || !add_lane(h.arg[1], l, i.s[1].r, l)) return r;
        }
        if (i.one) h.arg[1].pick[3] = 5;
        if (i.d.bank == Bank::Internal) h.mask = i.mask;
        bool square = h.arg[0].r == h.arg[1].r && !h.arg[0].neg && !h.arg[0].abs;
        for (int l = 0; l < i.dims; ++l) square = square && h.arg[0].pick[l] == h.arg[1].pick[l];
        if (square) { Half s = h; s.code = 2; s.count = 1; r.push_back(s); }
        products(true);
        break;
    }
    default: break;
    }
    return r;
}

int lanes_code(const char* const* table, const Argument& a, int read) {
    for (int k = 0; k < 16; ++k) {
        bool same = true;
        for (int l = 0; l < 4 && same; ++l) if (read >> l & 1) same = table[k][l] == "xyzw012h"[a.pick[l]];
        if (same) return k;
    }
    return -1;
}

// Which operand each source is, for the numbers of operands of both halves and
// the arrangement: U anywhere, A, B and C in internal registers
const char* const first_sources[4][4] = {{}, {"U", "A", "B", "C"}, {"UB", "AU", "AB", ""}, {"UBC", "AUC", "ABU", "ABC"}};
const char* const second_sources[4][4][4] = {
    {}, {{}, {"A", "U", "U", "U"}, {"AB", "UB", "AU", "BU"}, {}},
    {{}, {"A", "B", "U", ""}, {"AC", "BC", "CU", ""}, {}},
    {{}, {"A", "B", "C", "U"}, {}, {}}};

// Measured: both halves need parts of the hardware of their own, otherwise the
// results are wrong. Vectors share one multiplier and adder, copies one path,
// and roots, 1/x, exp and log one unit. Only single numbers go together.
bool separate(int a, int b) {
    enum { vector, copy, function, scalar, mad };
    static const int unit[] = {vector, vector, vector, vector, vector, copy, function, function, mad, scalar, scalar, scalar, function, function};
    const int x = unit[a], y = unit[b];
    return x == y ? x == scalar : !(x == mad && y == scalar) && !(x == scalar && y == mad);
}

bool fits(const Half& x, const Half& y, bool four, uint64_t& word, int& extra) {
    if (!separate(x.code, y.code)) return false;
    // Measured: one operand in front of the three of a mad gives wrong sums. The other order is right.
    if (x.count == 1 && y.count == 3) return false;
    // Measured: four lanes with a sum or product leave nothing for a single number besides.
    if (four && y.code >= 8 && y.code <= 10 && x.code < 5) return false;
    if ((x.dims && x.dims != 3 + four) || (y.dims && y.dims != 3 + four) || (four && x.code >= 8)) return false;
    if (!four && ((x.mask | y.mask) & 8)) return false;
    auto bit = [](uint64_t v, int at) { return v << at; };
    for (int into = 0; into < 2; ++into) { // which half has the result anywhere
        const Half &u = into ? y : x, &g = into ? x : y;
        if (g.d.bank != Bank::Internal) continue;
        const bool inside = u.d.bank == Bank::Internal;
        if (inside ? !u.vector || u.d.n == g.d.n : u.vector ? u.mask != 3 || (u.d.n & 1) : u.mask != 1) continue;
        uint64_t w = bit(four ? 5 : 4, 59) | bit(uint64_t(x.code & 7), 44) | bit(uint64_t(y.code & 7), 18) | bit(uint64_t(y.code >> 3), 43) | bit(!into, 42) | bit(uint64_t(g.d.n), 28) | bit(uint64_t(g.mask & 7), 7)
            | bit(four ? uint64_t(g.mask >> 3) : uint64_t(x.code >> 3), 54);
        const int to = inside ? 124 + u.d.n : u.vector ? u.d.n >> 1 : u.d.n;
        if (to > 127) continue;
        w |= bit(uint64_t(to), 21) | bit(u.d.bank == Bank::Output ? 1 : u.d.bank == Bank::Primary ? 2 : 0, 32);
        extra = inside ? (four ? 15 : 7) & ~u.mask : 0;
        for (int way = 0; way < 4; ++way) {
            const char *s1 = first_sources[x.count][way], *s2 = second_sources[x.count][y.count][way];
            if (!s1 || !s2 || int(std::strlen(s1)) != x.count || int(std::strlen(s2)) != y.count) continue;
            uint64_t v = w | bit(uint64_t(way), 16);
            bool ok = true;
            for (int k = 0; k < x.count + y.count && ok; ++k) {
                const Half& h = k < x.count ? x : y;
                const Argument& a = k < x.count ? x.arg[k] : y.arg[k - x.count];
                const char at = k < x.count ? s1[k] : s2[k - x.count];
                const bool in = a.r.valid() && a.r.bank == Bank::Internal, none = !a.r.valid();
                const int plain = lanes_code(usual[four], a, h.read), more = lanes_code(others[four], a, h.read);
                if (at == 'U') {
                    const bool extended = plain < 0;
                    if ((plain < 0 && more < 0) || (x.count > 1 && (extended || a.abs))) { ok = false; break; }
                    int n = 0;
                    if (h.wide) n = none ? 0 : in ? 124 + a.r.n : a.r.n >> 1;
                    else if (in || none) { ok = false; break; } // one word: its register has a number of its own
                    else n = a.r.n + a.pick[0];
                    if (n > 127) { ok = false; break; }
                    const int bank = none || in || a.r.bank == Bank::Temp ? 0 : a.r.bank == Bank::Output ? 1 : a.r.bank == Bank::Primary ? 2 : 3;
                    v |= uint64_t(n) | bit(uint64_t(bank), 30) | bit(a.neg, 47) | bit(uint64_t(h.wide ? extended ? more : plain : 0), 48);
                    if (x.count < 2) v |= bit(a.abs, 14) | bit(h.wide && extended, 15);
                } else if (!in && !none) ok = false;
                else if (at == 'A') { ok = plain >= 0 && !a.neg && !a.abs; v |= bit(uint64_t(none ? 0 : a.r.n), 10) | bit(uint64_t(std::max(plain, 0)), 38); }
                else if (at == 'B') { ok = (plain >= 0 || more >= 0) && !a.abs; v |= bit(uint64_t(none ? 0 : a.r.n), 12) | bit(uint64_t(plain >= 0 ? plain : std::max(more, 0)), 34) | bit(plain < 0, 52) | bit(a.neg, 58); }
                else {
                    ok = in && !a.neg && !a.abs && (x.count >= 2 || a.r.n == 2);
                    for (int l = 0; l < 4; ++l) if (h.read >> l & 1) ok = ok && a.pick[l] == l;
                    if (x.count >= 2) v |= bit(uint64_t(a.r.n), 14);
                }
            }
            if (!ok) continue;
            word = v;
            extra = inside ? extra << (4 * u.d.n) : 0;
            return true;
        }
    }
    return false;
}

} // namespace

bool may_pair(const Instruction& a, const Instruction& b) {
    auto kind = [](const Instruction& i) {
        switch (i.op) {
        case Opcode::Mad: case Opcode::Mul: case Opcode::Add: case Opcode::Frc: case Opcode::MovPair: case Opcode::Mov: case Opcode::LoadInternal: case Opcode::Dot: return 1;
        case Opcode::Rcp: case Opcode::Rsq: case Opcode::Log: case Opcode::Exp: return 2;
        default: return 0;
        }
    };
    const int x = kind(a), y = kind(b);
    return x && y && x + y < 4 && (a.d.bank == Bank::Internal || b.d.bank == Bank::Internal);
}

bool encode_dual(const Instruction& a, const Instruction& b, uint64_t& word, int& extra) {
    const std::vector<Half> x = forms(a), y = forms(b);
    for (const Half& p : x) for (const Half& q : y)
        for (bool four : {false, true})
            if (fits(p, q, four, word, extra) || fits(q, p, four, word, extra)) return true;
    return false;
}

void pair_up(std::vector<Instruction>& c) {
    auto meet = [](const std::vector<int>& a, const std::vector<int>& b) { return std::find_first_of(a.begin(), a.end(), b.begin(), b.end()) != a.end(); };
    auto apart = [&](const Effects& a, const Effects& b) { return !meet(a.writes, b.reads) && !meet(a.reads, b.writes) && !meet(a.writes, b.writes); };
    std::vector<Effects> all;
    for (const Instruction& i : c) all.push_back(effects(i));
    for (size_t k = 0; k + 1 < c.size(); ++k) {
        if (forms(c[k]).empty()) continue;
        const Effects a = all[k];
        // Are these words of internal registers free behind position `at`?
        auto dead = [&](int words, size_t at, size_t without) {
            for (size_t p = at; p < c.size() && words; ++p) {
                if (p == without) continue;
                const Effects& e = all[p];
                for (int u : e.reads) if (u >= 1024 && u < 1036 && (words >> (u - 1024) & 1)) return false;
                for (int u : e.writes) if (u >= 1024 && u < 1036) words &= ~(1 << (u - 1024));
                if (ends_block(c[p].op)) break;
            }
            return true;
        };
        bool earlier = true, later = true; // the second one can move to the first, or the first to the second
        for (size_t j = k + 1; j < c.size() && j < k + 16 && !ends_block(c[j].op); ++j) {
            const Effects b = all[j];
            if (meet(a.writes, b.writes)) break;
            earlier = true;
            for (size_t p = k + 1; p < j && earlier; ++p) earlier = apart(all[p], b);
            const bool independent = !meet(a.writes, b.reads);
            uint64_t word = 0;
            int extra = 0;
            if (independent && (earlier || later) && encode_dual(c[k], c[j], word, extra)) {
                const bool up = earlier && dead(extra, k + 1, j), down = !up && later && dead(extra, j + 1, j);
                if (up || down) {
                    Instruction both;
                    both.op = Opcode::Dual;
                    both.helpers = c[k].helpers || c[j].helpers;
                    both.both = {c[k], c[j]};
                    both.imm = extra;
                    const size_t stays = up ? k : j, goes = up ? j : k;
                    c[stays] = both;
                    all[stays] = effects(both);
                    c.erase(c.begin() + long(goes));
                    all.erase(all.begin() + long(goes));
                    if (!up) --k;
                    break;
                }
            }
            later = later && apart(a, b);
        }
    }
}

} // namespace vsc::usse
