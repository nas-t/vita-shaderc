// Hands values over in internal registers. These keep 32 bits, but instructions
// with 16-bit numbers read and write them as well. So a value that goes from one
// kind of arithmetic to the other needs no conversion of its own.
#include <algorithm>

#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"
#include "vita_shaderc/usse/scheduler.hpp"

namespace vsc::usse {
namespace {

bool touches(const std::vector<int>& a, int u) { return std::find(a.begin(), a.end(), u) != a.end(); }
int operands(const Instruction& i) { return i.op == Opcode::Mad ? 3 : 2; }
int width(int mask) { return mask >= 8 ? 4 : mask >= 4 ? 3 : mask >= 2 ? 2 : 1; }

// An internal register that nobody uses from `first` to `last`, or -1
int free_internal(const std::vector<Effects>& e, const std::vector<Live>& behind, size_t first, size_t last) {
    for (int n = 2; n >= 0; --n) {
        bool ok = true;
        for (size_t k = first; k <= last && ok; ++k)
            for (int l = 0; l < 4; ++l) {
                const int u = 1024 + 4 * n + l;
                ok = ok && !touches(e[k].reads, u) && !touches(e[k].writes, u) && !behind[k].test(size_t(u));
            }
        if (ok) return n;
    }
    return -1;
}

// Does operand s of i take these words of an internal register in place of what it has?
bool takes_internal(const Instruction& i, int s, const uint8_t (&pick)[4], Operand& o) {
    o = i.s[s];
    int want[4];
    const int lanes = width(i.mask);
    for (int l = 0; l < 4; ++l) want[l] = l < lanes && (i.mask >> l & 1) ? pick[l] : -1;
    if (!complete_picks(i.op, s, want, lanes)) return false;
    for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(want[l]);
    o.r = {Bank::Internal, 0};
    return true;
}

// Moves what the last instruction needs to the front of first..last, the rest
// behind it. Reads of memory between two uses of an internal register go away so.
bool gather(std::vector<Instruction>& c, size_t first, size_t last, const std::vector<size_t>& wanted) {
    std::vector<char> keep(last + 1 - first);
    for (size_t k : wanted) keep[k - first] = 1;
    const std::vector<Dependency> all = dependencies(c, first, last + 1);
    for (bool again = true; again;) {
        again = false;
        for (const Dependency& d : all) if (keep[size_t(d.to) - first] && !keep[size_t(d.from) - first]) again = keep[size_t(d.from) - first] = 1;
    }
    std::vector<Instruction> front, rest;
    for (size_t k = first; k <= last; ++k) {
        if (keep[k - first] && (is_memory(c[k].op) || c[k].op == Opcode::Test || c[k].op == Opcode::TestBits || c[k].op == Opcode::TestLess)) return false;
        (keep[k - first] ? front : rest).push_back(c[k]);
    }
    if (rest.empty() || std::equal(keep.begin() + 1, keep.end(), keep.begin(), [](char b, char a) { return a >= b; })) return false; // in this order already
    std::copy(rest.begin(), rest.end(), std::copy(front.begin(), front.end(), c.begin() + long(first)));
    return true;
}

// An operation with 32 bits that can write one lane to an internal register
bool scalar(const Instruction& i) {
    if (i.predicate || i.wide || i.secondary) return false;
    switch (i.op) {
    case Opcode::Mad: case Opcode::Mul: case Opcode::Add: case Opcode::Frc: case Opcode::Min: case Opcode::Max: return i.mask == 1 || i.mask == 2;
    case Opcode::Rcp: case Opcode::Rsq: case Opcode::Log: case Opcode::Exp: return true;
    default: return false;
    }
}
void to_internal(Instruction& i, int n) {
    if (i.op >= Opcode::Rcp) { i.d = {Bank::Internal, n}; return; }
    const int lane = i.mask == 2;
    for (int s = 0; s < operands(i); ++s) {
        Operand& o = i.s[s];
        const int word = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && lane) || (o.lanes == Lanes::YX && !lane);
        int pick[4] = {word, -1, -1, -1};
        complete_picks(i.op, s, pick, 1);
        for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(pick[l]);
        o.r.n &= ~1;
    }
    i.wide = 1;
    i.mask = 1;
    i.d = {Bank::Internal, n};
}

// c[k] packs one number, and only arithmetic with 16 bits reads it.
bool skip_pack(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t k, bool& gathered) {
    const Instruction& p = c[k];
    if (p.op != Opcode::PackHalf || p.predicate || p.secondary) return false;
    const bool inside = p.s[0].r.bank == Bank::Internal; // the numbers lie in such a register already
    Reg word;
    for (int l = 0; l < 4 && !inside; ++l) {
        if (!(p.mask >> l & 1)) continue;
        const Reg& r = p.s[p.sel[l] >> 1].r;
        const Reg w{r.bank, (r.n & ~1) + (p.sel[l] & 1)};
        if (word.valid() && !(w == word)) return false;
        word = w;
    }
    // Who calculates it?
    size_t m = k;
    if (!inside) {
        if (word.bank != Bank::Temp && word.bank != Bank::Primary) return false;
        const int source = unit(word);
        if (behind[k].test(size_t(source)) && !touches(e[k].writes, source)) return false;
        while (m > 0 && !ends_block(c[m - 1].op) && !touches(e[m - 1].writes, source) && !touches(e[m - 1].reads, source)) --m;
        if (m == 0 || !touches(e[m - 1].writes, source) || !scalar(c[m - 1])) return false;
        --m;
    }
    // Who reads the packed number?
    const int packed[2] = {unit(p.d), unit(p.d) + 1};
    int alive = 0;
    for (int w = 0; w < 2; ++w) if (touches(e[k].writes, packed[w])) alive |= 1 << w;
    if ((p.mask & 3) != 3 && (alive & 1)) return false;
    if ((p.mask & 12) != 12 && (alive & 2)) return false;
    struct Use { size_t at; int s; Operand o; };
    std::vector<Use> uses;
    size_t last = k;
    for (size_t j = k + 1; j < c.size() && alive; ++j) {
        if (ends_block(c[j].op)) break;
        bool reads = false;
        for (int w = 0; w < 2; ++w) reads = reads || ((alive >> w & 1) && touches(e[j].reads, packed[w]));
        if (reads) {
            const Instruction& i = c[j];
            if (!i.wide || !i.half) return false;
            for (int w = 0; w < 2; ++w) { // written in part, so the rest must stay
                const int lanes = i.mask >> (2 * w) & 3;
                if (i.keep && (lanes == 1 || lanes == 2) && i.d.bank == p.d.bank && (i.d.n & ~1) + w == (p.d.n & ~1) + w) return false;
            }
            for (int s = 0; s < operands(i); ++s) {
                if (i.s[s].r.bank != p.d.bank || (i.s[s].r.n & ~1) != p.d.n) continue;
                Use u{j, s, {}};
                uint8_t pick[4] = {0, 0, 0, 0};
                for (int l = 0; l < 4; ++l) {
                    if (i.s[s].pick[l] > 3) pick[l] = i.s[s].pick[l];
                    else if (inside) {
                        pick[l] = p.sel[i.s[s].pick[l]];
                        if (l < width(i.mask) && (i.mask >> l & 1) && !(p.mask >> i.s[s].pick[l] & 1)) return false;
                    }
                }
                if (!takes_internal(i, s, pick, u.o)) return false;
                uses.push_back(u);
            }
            last = j;
        }
        for (int w = 0; w < 2; ++w) if (touches(e[j].writes, packed[w])) alive &= ~(1 << w);
        if (alive) for (int w = 0; w < 2; ++w) if ((alive >> w & 1) && !behind[j].test(size_t(packed[w]))) alive &= ~(1 << w);
    }
    if (alive || uses.empty()) return false;
    int n = p.s[0].r.n;
    if (inside) {
        for (size_t j = k + 1; j < last; ++j) for (int l = 0; l < 4; ++l) if (touches(e[j].writes, 1024 + 4 * n + l)) return false;
    } else {
        n = free_internal(e, behind, m, last);
        if (n < 0) {
            std::vector<size_t> wanted{m, k};
            for (const Use& u : uses) wanted.push_back(u.at);
            return !gathered && gather(c, m, last, wanted) && (gathered = true);
        }
        to_internal(c[m], n);
    }
    for (Use& u : uses) { u.o.r.n = n; c[u.at].s[u.s] = u.o; }
    c.erase(c.begin() + long(k));
    return true;
}

// c[k] calculates with 16 bits, and only conversions to 32 bits read the result.
bool skip_unpack(std::vector<Instruction>& c, const std::vector<Effects>& e, const std::vector<Live>& behind, size_t k, bool& gathered) {
    const Instruction& p = c[k];
    if (!p.wide || !p.half || p.keep || p.d.bank == Bank::Internal || p.secondary || p.predicate) return false;
    int alive = 0;
    for (int w = 0; w < 2; ++w) if (p.mask >> (2 * w) & 3) alive |= 1 << w;
    struct Use { size_t at; int s; Operand o; bool inside; };
    std::vector<Use> uses;
    std::vector<size_t> gone;
    size_t last = k;
    // Which lane does a word hold that was unpacked?
    std::vector<std::pair<int, int>> words;
    for (size_t j = k + 1; j < c.size(); ++j) {
        if (!alive && words.empty()) break;
        if (ends_block(c[j].op)) {
            if (alive || !words.empty()) return false;
            break;
        }
        const Instruction& i = c[j];
        bool reads = false;
        for (int w = 0; w < 2; ++w) reads = reads || ((alive >> w & 1) && touches(e[j].reads, unit(p.d) + w));
        if (reads) {
            if (i.op != Opcode::Unpack || i.part != Part::F16 || i.predicate) return false;
            const int first = 2 * (i.s[0].r.n - p.d.n) + (i.mask == 3 ? 0 : i.imm);
            for (int l = 0; l < (i.mask == 3 ? 2 : 1); ++l) {
                if (!(p.mask >> (first + l) & 1)) return false;
                words.push_back({unit(i.d) + l, first + l});
            }
            gone.push_back(j);
        } else {
            bool any = false;
            for (const auto& w : words) any = any || touches(e[j].reads, w.first);
            if (any) {
                if (i.wide || i.predicate || i.op > Opcode::Max || i.op == Opcode::Dsx || i.op == Opcode::Dsy) return false;
                Instruction x = i;
                for (int s = 0; s < operands(i); ++s) {
                    uint8_t pick[4] = {0, 0, 0, 0};
                    int inside = 0, lanes = 0;
                    for (int l = 0; l < 2; ++l) {
                        const Operand& o = i.s[s];
                        const int word = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && l) || (o.lanes == Lanes::YX && !l);
                        if (!(i.mask >> l & 1)) continue;
                        ++lanes;
                        pick[l] = uint8_t(word);
                        for (const auto& w : words) if (o.r.bank != Bank::Internal && unit({o.r.bank, (o.r.n & ~1) + word}) == w.first) { pick[l] = uint8_t(w.second); ++inside; }
                    }
                    if (inside && inside != lanes) return false;
                    int want[4] = {i.mask & 1 ? pick[0] : -1, i.mask & 2 ? pick[1] : -1, -1, -1};
                    if (!complete_picks(i.op, s, want, i.mask & 2 ? 2 : 1)) return false;
                    x.s[s].r.n &= ~1;
                    for (int l = 0; l < 4; ++l) x.s[s].pick[l] = uint8_t(want[l]);
                    uses.push_back({j, s, x.s[s], inside != 0});
                }
                last = j;
            }
            for (size_t w = words.size(); w-- > 0;) if (touches(e[j].writes, words[w].first)) words.erase(words.begin() + long(w));
        }
        for (int w = 0; w < 2; ++w) if ((alive >> w & 1) && (touches(e[j].writes, unit(p.d) + w) || !behind[j].test(size_t(unit(p.d) + w)))) alive &= ~(1 << w);
        for (size_t w = words.size(); w-- > 0;) if (!behind[j].test(size_t(words[w].first))) words.erase(words.begin() + long(w));
    }
    if (alive || !words.empty() || gone.empty() || uses.empty()) return false;
    const int n = free_internal(e, behind, k, last);
    if (n < 0) {
        std::vector<size_t> wanted{k};
        wanted.insert(wanted.end(), gone.begin(), gone.end());
        for (const Use& u : uses) wanted.push_back(u.at);
        return !gathered && gather(c, k, last, wanted) && (gathered = true);
    }
    int read = 0;
    for (const Use& u : uses) if (u.inside) for (int l = 0; l < 2; ++l) if (c[u.at].mask >> l & 1) read |= 1 << u.o.pick[l];
    c[k].mask = uint8_t(read);
    for (Use& u : uses) {
        if (u.inside) u.o.r = {Bank::Internal, n};
        c[u.at].s[u.s] = u.o;
        c[u.at].wide = 1;
        c[u.at].d.n &= ~1;
    }
    c[k].d = {Bank::Internal, n};
    for (size_t g = gone.size(); g-- > 0;) c.erase(c.begin() + long(gone[g]));
    return true;
}

} // namespace

bool uniform_inside(std::vector<Instruction>& c, size_t at, int s) {
    const Operand o = c[at].s[s];
    if (!c[at].wide || c[at].half || o.r.bank != Bank::Secondary || (o.r.n & 1)) return false;
    std::vector<Effects> e;
    for (const Instruction& i : c) e.push_back(effects(i));
    const int n = free_internal(e, liveness(c, e), at, at);
    if (n < 0) return false;
    Instruction load;
    load.op = Opcode::LoadInternal;
    load.d = {Bank::Internal, n};
    load.mask = 0;
    load.helpers = c[at].helpers;
    load.s[0].r = o.r;
    load.s[1].r = {o.r.bank, o.r.n + 2};
    uint8_t pick[4] = {0, 1, 2, 3};
    for (int l = 0; l < width(c[at].mask); ++l) {
        if (!(c[at].mask >> l & 1)) continue;
        if (o.pick[l] > 3) return false;
        load.mask |= uint8_t(1 << l);
        load.sel[l] = o.pick[l];
    }
    Operand to;
    if (!takes_internal(c[at], s, pick, to)) return false;
    to.r.n = n;
    c[at].s[s] = to;
    c.insert(c.begin() + long(at), load);
    return true;
}

void through_internal(std::vector<Instruction>& c) {
    bool gathered = false; // the order was changed, but this has not helped yet
    std::vector<Instruction> before;
    for (bool again = true; again;) {
        again = false;
        if (!gathered) before = c;
        std::vector<Effects> e;
        for (const Instruction& i : c) e.push_back(effects(i));
        const std::vector<Live> behind = liveness(c, e);
        const size_t size = c.size();
        for (size_t k = 0; k < c.size() && !again; ++k) again = skip_pack(c, e, behind, k, gathered) || skip_unpack(c, e, behind, k, gathered);
        if (c.size() < size) gathered = false;
        if (!again && gathered) c = before;
    }
}

} // namespace vsc::usse
