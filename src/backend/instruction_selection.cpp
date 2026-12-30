#include "vita_shaderc/backend/instruction_selection.hpp"

#include <algorithm>
#include <cmath>

#include "vita_shaderc/backend/value_mapping.hpp"

namespace vsc::backend {

using usse::Lanes;
using usse::Operand;

Src Src::raw(uint32_t b) { Src s; s.constant = true; s.bits = b; return s; }
Src Src::number(float f) { return raw(as_bits(f)); }

Vec negate(Vec v) {
    for (Src& s : v) { if (s.constant) s.bits ^= 0x80000000u; else s.neg = !s.neg; }
    return v;
}
Vec magnitude(Vec v) {
    for (Src& s : v) { if (s.constant) s.bits &= 0x7fffffffu; else { s.neg = false; s.abs = true; } }
    return v;
}
Vec registers(const Regs& r) { Vec v; for (const Reg& x : r) v.push_back(Src::reg(x)); return v; }

usse::Instruction Emitter::make(Opcode o) const {
    usse::Instruction i;
    i.op = o;
    return i;
}
void Emitter::emit(usse::Instruction i) {
    i.secondary = secondary;
    i.helpers = helpers && !secondary;
    i.group = group;
    // What does i0 hold afterwards?
    if (i.op != Opcode::LoadInternal && !held.empty()) {
        const usse::Effects e = usse::effects(i);
        bool lost = usse::ends_block(i.op);
        for (int u : e.writes) {
            if (u >= 1024 && u < 1028) lost = true;
            for (const Reg& r : held) lost |= r.bank != Bank::Constant && u == usse::unit(r);
        }
        if (lost) held.clear();
    }
    code->push_back(i);
}
void Emitter::label(int n) { usse::Instruction i = make(Opcode::Label); i.imm = n; emit(i); }
void Emitter::branch(int p, int n) { usse::Instruction i = make(Opcode::Branch); i.predicate = p; i.imm = n; i.apart = apart; emit(i); }

// ---- registers ----

Regs Emitter::scratch(int count, int parity) {
    Regs r;
    for (int left = count; left > 0; left -= 4) // Larger values are vectors of four words.
        for (const Reg& x : row(std::min(left, 4), parity)) r.push_back(x);
    return r;
}
Regs Emitter::row(int n, int parity) {
    Reg x;
    if (secondary) x = file.take(Bank::Secondary, n, parity);
    else {
        x = file.take(Bank::Primary, n, parity, file.top(Bank::Primary));
        if (!x.valid()) x = file.take(Bank::Temp, n, parity);
    }
    if (!x.valid()) throw usse::OutOfRegisters{secondary ? "secondary attributes" : "temporary registers"};
    Regs r;
    for (int k = 0; k < n; ++k) { r.push_back({x.bank, x.n + k}); taken.push_back(r.back()); }
    return r;
}
void Emitter::release_scratch() {
    for (const Reg& r : taken) file.release(r);
    taken.clear();
}
Regs Emitter::like(const Regs& d) {
    int low = d[0].n, high = d[0].n;
    bool same = true;
    for (const Reg& r : d) { low = std::min(low, r.n); high = std::max(high, r.n); same = same && r.bank == d[0].bank; }
    low &= ~1;
    Regs r;
    if (same && high - low < 4) {
        if (d.size() == 1) return scratch(1, d[0].n & 1);
        const Regs s = scratch(high - low + 1);
        for (const Reg& x : d) r.push_back(s[size_t(x.n - low)]);
    } else for (const Reg& x : d) r.push_back(scratch(1, x.n & 1)[0]);
    return r;
}

int Emitter::data_word(int count, int align) {
    if (count == 1 && !data.gaps.empty()) { const int k = data.gaps.back(); data.gaps.pop_back(); return k; }
    while ((data.base + data.used) % align) data.gaps.push_back(data.used++);
    const int k = data.used;
    data.used += count;
    if (data.base + data.used > usse::max_secondary) throw usse::OutOfRegisters{"secondary attributes for constants"};
    return k;
}
Reg Emitter::literal(uint32_t bits) {
    const auto it = data.single.find(bits);
    if (it != data.single.end()) return {Bank::Secondary, data.base + it->second};
    const int k = data_word(1, 1);
    data.literals.push_back({k, bits});
    data.single[bits] = k;
    return {Bank::Secondary, data.base + k};
}
Reg Emitter::sampler(int unit) {
    for (const auto& s : data.samplers) if (s.first == unit) return {Bank::Secondary, data.base + s.second};
    const int k = data_word(4, 2);
    data.samplers.push_back({unit, k});
    return {Bank::Secondary, data.base + k};
}

// ---- operands ----

// Gives a constant a register. signs: the instruction can negate it.
Src Emitter::place(const Src& s, int parity, bool signs) {
    if (!s.constant) return s;
    const float v = as_float(s.bits);
    for (int sign = 0; sign < (signs ? 2 : 1); ++sign)
        for (const usse::ConstantPair& c : usse::constant_bank)
            for (int k = 0; k < 2; ++k)
                if (as_bits(c.value[k]) == as_bits(sign ? -v : v) && (parity < 0 || parity == k)) {
                    Src r = Src::reg({Bank::Constant, c.entry * 2 + k});
                    r.neg = sign;
                    return r;
                }
    if (parity < 0) return Src::reg(literal(s.bits));
    const auto it = data.single.find(s.bits);
    if (it != data.single.end() && ((data.base + it->second) & 1) == parity) return Src::reg({Bank::Secondary, data.base + it->second});
    const auto key = std::make_pair(s.bits, s.bits);
    if (!data.pairs.count(key)) {
        const int k = data_word(2, 2);
        data.literals.push_back({k, s.bits});
        data.literals.push_back({k + 1, s.bits});
        data.pairs[key] = k;
    }
    return Src::reg({Bank::Secondary, data.base + data.pairs[key] + parity});
}

bool Emitter::pair(const Src* in, int count, Pair& p, bool signs) {
    Src s[2];
    if (count == 2 && in[0].constant && in[1].constant && in[0].bits != in[1].bits) {
        for (int sign = 0; sign < (signs ? 2 : 1); ++sign)
            for (const usse::ConstantPair& c : usse::constant_bank) {
                const uint32_t flip = sign ? 0x80000000u : 0;
                if (as_bits(c.value[0]) != (in[0].bits ^ flip) || as_bits(c.value[1]) != (in[1].bits ^ flip)) continue;
                p = {{Bank::Constant, c.entry * 2}, Lanes::XY, sign == 1, false};
                return true;
            }
        const auto key = std::make_pair(in[0].bits, in[1].bits);
        if (!data.pairs.count(key)) {
            const int k = data_word(2, 2);
            data.literals.push_back({k, in[0].bits});
            data.literals.push_back({k + 1, in[1].bits});
            data.pairs[key] = k;
            data.single.emplace(in[0].bits, k);
            data.single.emplace(in[1].bits, k + 1);
        }
        p = {{Bank::Secondary, data.base + data.pairs[key]}, Lanes::XY, false, false};
        return true;
    }
    if (count == 2 && in[0].constant != in[1].constant) return uniform_pair(in, p);
    for (int k = 0; k < count; ++k) s[k] = place(in[k], -1, signs);
    p.r = {s[0].r.bank, s[0].r.n & ~1};
    p.neg = s[0].neg;
    p.abs = s[0].abs;
    const int a = s[0].r.n & 1;
    if (count == 1) { p.lanes = a ? Lanes::YY : Lanes::XX; return true; }
    if (s[1].r.bank != s[0].r.bank || (s[1].r.n & ~1) != p.r.n || s[0].neg != s[1].neg || s[0].abs != s[1].abs) return uniform_pair(in, p);
    const int b = s[1].r.n & 1;
    p.lanes = a == b ? (a ? Lanes::YY : Lanes::XX) : a ? Lanes::YX : Lanes::XY;
    return true;
}

// Two uniforms or numbers that do not lie side by side, or with different signs:
// the secondary program puts them together.
bool Emitter::uniform_pair(const Src* in, Pair& p) {
    if (!uniform_code || secondary) return false;
    std::array<uint64_t, 2> key;
    for (int k = 0; k < 2; ++k) {
        if (!in[k].constant && in[k].r.bank != Bank::Secondary) return false;
        key[size_t(k)] = in[k].constant ? uint64_t(1) << 40 | in[k].bits : uint64_t(in[k].r.n) << 2 | uint64_t(in[k].neg) << 1 | uint64_t(in[k].abs);
    }
    auto known = uniform_pairs.find(key);
    if (known == uniform_pairs.end()) {
        const Reg free = file.take(Bank::Secondary, 2, 0);
        if (!free.valid()) return false;
        file.release(free);
        const Reg r = in_secondary(2, [&](Reg d) { move({d, {d.bank, d.n + 1}}, {in[0], in[1]}); });
        known = uniform_pairs.emplace(key, r).first;
    }
    p = {known->second, Lanes::XY, false, false};
    return true;
}

Reg Emitter::in_secondary(int count, const std::function<void(Reg)>& calculate) {
    const Reg r = file.take(Bank::Secondary, count, count > 1 ? 0 : -1);
    if (!r.valid()) throw usse::OutOfRegisters{"secondary attributes"};
    std::vector<usse::Instruction>* const before = code;
    const Regs mine = std::move(taken), inner = std::move(held); // the other program has internal registers of its own
    held.clear();
    taken.clear();
    code = uniform_code;
    secondary = true;
    calculate(r);
    release_scratch();
    secondary = false;
    code = before;
    taken = mine;
    held.clear();
    bool lost = false;
    for (int k = 0; k < count; ++k) lost = lost || std::find(inner.begin(), inner.end(), Reg{r.bank, r.n + k}) != inner.end();
    if (!lost) held = inner;
    return r;
}

bool Emitter::readable_first(const Reg& r) const {
    return r.bank == Bank::Temp || r.bank == Bank::Primary || r.bank == Bank::Internal || (secondary && r.bank == Bank::Secondary);
}

template <class F> void Emitter::lanes(const Regs& d, F f) {
    for (size_t k = 0; k < d.size();) {
        const Reg p{d[k].bank, d[k].n & ~1};
        if (!(d[k].n & 1) && k + 1 < d.size() && d[k + 1] == Reg{d[k].bank, d[k].n + 1} && f(p, 3, k, 2)) { k += 2; continue; }
        if (!f(p, d[k].n & 1 ? 2 : 1, k, 1)) throw Error("internal error: an operand does not fit");
        ++k;
    }
}

static Operand operand(Reg r, Lanes l, bool neg, bool abs) { return {r, l, neg, abs}; }

Vec Emitter::alu(Opcode op, const Vec& a, const Vec& b, const Regs* to) {
    const Regs d = target(to, a.size());
    ++group;
    lanes(d, [&](Reg r, int mask, size_t k, int count) {
        Pair x, y;
        if (!pair(&a[k], count, x, true) || !pair(&b[k], count, y, true)) return false;
        if (op == Opcode::Mul) { x.neg = x.neg != y.neg; y.neg = false; }
        const bool commutes = op != Opcode::Frc && op != Opcode::Dsx && op != Opcode::Dsy;
        if (commutes && (y.neg || y.lanes == Lanes::YX)) std::swap(x, y);
        if (y.lanes == Lanes::YX) return false;
        if (y.neg) {
            if (count == 2) return false;
            const Regs t = scratch(1);
            Src s = Src::reg({y.r.bank, y.r.n + (y.lanes == Lanes::YY)});
            s.neg = y.neg;
            s.abs = y.abs;
            move(t, {s});
            const Src u = Src::reg(t[0]);
            pair(&u, 1, y, false);
        }
        usse::Instruction i = make(op);
        i.d = r;
        i.mask = uint8_t(mask);
        i.s[0] = operand(x.r, x.lanes, x.neg, x.abs);
        i.s[1] = operand(y.r, y.lanes, y.neg, y.abs);
        emit(i);
        return true;
    });
    return registers(d);
}

Vec Emitter::mad(const Vec& a, const Vec& b, const Vec& c, const Regs* to) {
    const Regs d = target(to, a.size());
    ++group;
    lanes(d, [&](Reg r, int mask, size_t k, int count) {
        Pair x, y, z;
        if (!pair(&a[k], count, x, true) || !pair(&b[k], count, y, true) || !pair(&c[k], count, z, true)) return false;
        if (x.lanes == Lanes::YX || y.lanes == Lanes::YX || z.lanes == Lanes::YX) return false;
        const bool n = x.neg != y.neg;
        x.neg = y.neg = false;
        if (!readable_first(x.r)) std::swap(x, y);
        if (!readable_first(x.r)) {
            const Regs t = scratch(2);
            usse::Instruction i = make(Opcode::MovPair);
            i.d = t[0];
            i.mask = 3;
            i.s[0] = operand(x.r, x.lanes, false, false);
            emit(i);
            x.r = t[0];
            if (x.lanes != Lanes::XY) x.lanes = Lanes::XX;
        }
        usse::Instruction i = make(Opcode::Mad);
        i.d = r;
        i.mask = uint8_t(mask);
        i.s[0] = operand(x.r, x.lanes, false, x.abs);
        i.s[1] = operand(y.r, y.lanes, n, y.abs);
        i.s[2] = operand(z.r, z.lanes, z.neg, z.abs);
        emit(i);
        return true;
    });
    return registers(d);
}

Vec Emitter::scalar(Opcode op, const Vec& a, const Regs* to) {
    const Regs d = target(to, a.size());
    for (size_t k = 0; k < a.size(); ++k) {
        const Src s = place(a[k], -1, true);
        usse::Instruction i = make(op);
        i.d = d[k];
        i.s[0] = operand(s.r, Lanes::XX, s.neg, s.abs);
        emit(i);
    }
    return registers(d);
}

// ---- moves ----

void Emitter::move(const Regs& d, const Vec& s, int predicate) {
    const Src one = Src::number(1);
    for (size_t k = 0; k < d.size();) {
        Pair p;
        const bool even = !(d[k].n & 1) && k + 1 < d.size() && d[k + 1] == Reg{d[k].bank, d[k].n + 1};
        const int count = even && pair(&s[k], 2, p, true) && (p.lanes != Lanes::YX || p.neg || p.abs) ? 2 : 1;
        if (count == 1) {
            const Src x = place(s[k], -1, true);
            pair(&x, 1, p, true);
            if (x.plain()) {
                if (x.r != d[k]) {
                    usse::Instruction i = make(Opcode::Mov);
                    i.d = d[k];
                    i.predicate = predicate;
                    i.s[0].r = x.r;
                    emit(i);
                }
                ++k;
                continue;
            }
        } else if (!p.neg && !p.abs) {
            if (!(p.r == d[k] && p.lanes == Lanes::XY)) {
                usse::Instruction i = make(Opcode::MovPair);
                i.d = d[k];
                i.mask = 3;
                i.predicate = predicate;
                i.s[0] = operand(p.r, p.lanes, false, false);
                emit(i);
            }
            k += 2;
            continue;
        }
        Pair y;
        pair(&one, 1, y, false);
        usse::Instruction i = make(Opcode::Mul);
        i.d = {d[k].bank, d[k].n & ~1};
        i.mask = uint8_t(count == 2 ? 3 : d[k].n & 1 ? 2 : 1);
        i.predicate = predicate;
        i.s[0] = operand(p.r, p.lanes, p.neg, p.abs);
        i.s[1] = operand(y.r, y.lanes, false, false);
        emit(i);
        k += size_t(count);
    }
}

void Emitter::parallel_move(std::vector<std::pair<Reg, Src>> moves) {
    auto done = [](const std::pair<Reg, Src>& m) { return !m.second.constant && m.second.plain() && m.second.r == m.first; };
    moves.erase(std::remove_if(moves.begin(), moves.end(), done), moves.end());
    auto read_by_other = [&](size_t k, size_t partner) {
        for (size_t q = 0; q < moves.size(); ++q) if (q != k && q != partner && !moves[q].second.constant && moves[q].second.r == moves[k].first) return true;
        return false;
    };
    while (!moves.empty()) {
        bool progress = false;
        for (size_t k = 0; k < moves.size() && !progress; ++k) {
            // Two neighbours at once
            for (size_t q = 0; q < moves.size() && !progress; ++q) {
                if (q == k || (moves[k].first.n & 1) || !(moves[q].first == Reg{moves[k].first.bank, moves[k].first.n + 1})) continue;
                if (read_by_other(k, q) || read_by_other(q, k)) continue;
                const Vec s{moves[k].second, moves[q].second};
                Pair p;
                if (s[0].constant != s[1].constant || !pair(s.data(), 2, p, true) || (p.lanes == Lanes::YX && !p.neg && !p.abs)) continue;
                move({moves[k].first, moves[q].first}, s);
                moves.erase(moves.begin() + long(std::max(k, q)));
                moves.erase(moves.begin() + long(std::min(k, q)));
                progress = true;
            }
            if (progress || read_by_other(k, k)) continue;
            move({moves[k].first}, {moves[k].second});
            moves.erase(moves.begin() + long(k));
            progress = true;
        }
        if (progress) continue;
        // Only circles are left: save one register.
        const Reg saved = moves[0].first;
        const Reg t = scratch(1, saved.n & 1)[0];
        move({t}, {Src::reg(saved)});
        for (auto& x : moves) if (!x.second.constant && x.second.r == saved) x.second.r = t;
    }
}

Vec Emitter::plain(const Vec& v) {
    Vec r = v;
    Vec bad;
    for (const Src& s : v) if (!s.plain()) bad.push_back(s);
    if (bad.empty()) return r;
    const Regs t = scratch(int(bad.size()));
    move(t, bad);
    size_t n = 0;
    for (Src& s : r) if (!s.plain()) s = Src::reg(t[n++]);
    return r;
}
Src Emitter::placed(const Src& s, int parity) {
    if (!s.constant && s.plain() && readable_first(s.r) && s.r.bank != Bank::Internal && (parity < 0 || (s.r.n & 1) == parity)) return s;
    const Regs t = scratch(1, parity);
    move(t, {s});
    return Src::reg(t[0]);
}

// ---- four lanes ----

void Emitter::load_internal(int n, const Regs& s) {
    std::vector<char> done(s.size());
    for (size_t left = s.size(); left;) {
        usse::Instruction i = make(Opcode::LoadInternal);
        i.d = {Bank::Internal, n};
        i.mask = 0;
        int pairs = 0;
        for (size_t k = 0; k < s.size(); ++k) {
            if (done[k]) continue;
            const Reg p{s[k].bank, s[k].n & ~1};
            int q = 0;
            while (q < pairs && i.s[q].r != p) ++q;
            if (q == pairs) { if (pairs == 2) continue; i.s[pairs++].r = p; }
            i.sel[k] = uint8_t(q * 2 + (s[k].n & 1));
            i.mask = uint8_t(i.mask | 1 << k);
            done[k] = 1;
            --left;
        }
        if (pairs == 1) i.s[1] = i.s[0];
        emit(i);
    }
}

// The nearest number with 16 bits, the even one of two
uint32_t half_bits(float v) {
    const uint32_t sign = as_bits(v) >> 16 & 0x8000;
    const float a = std::fabs(v);
    if (std::isnan(v)) return sign | 0x7e00;
    if (a >= 65520) return sign | 0x7c00;
    if (a < 0x1p-14f) return sign | uint32_t(std::nearbyint(a * 0x1p24f));
    int e = 0;
    const float m = std::frexp(a, &e); // 0.5 to 1
    return sign | ((uint32_t(e + 13) << 10) + uint32_t(std::nearbyint(m * 2048))); // the highest bit adds one to the exponent
}

void Emitter::pack_half(Reg d, const Vec& in) {
    Vec s = in;
    s.resize(4, s.at(0));
    if (std::all_of(s.begin(), s.end(), [](const Src& x) { return x.constant; })) {
        // Finished numbers
        Src both[2];
        for (size_t k = 0; k < 2; ++k) both[k] = Src::raw(half_bits(as_float(s[2 * k].bits)) | half_bits(as_float(s[2 * k + 1].bits)) << 16);
        Pair p;
        if (both[0].bits != both[1].bits && pair(both, 2, p, false) && p.r.bank == Bank::Secondary) {
            usse::Instruction i = make(Opcode::MovPair);
            i.half = true;
            i.mask = 3;
            i.d = d;
            i.s[0] = operand(p.r, p.lanes, false, false);
            emit(i);
            return;
        }
        for (int k = 0; k < 2; ++k) {
            usse::Instruction i = make(Opcode::Or);
            i.d = {d.bank, d.n + k};
            i.s[0].r = literal(half_bits(as_float(s[size_t(2 * k)].bits)) | half_bits(as_float(s[size_t(2 * k + 1)].bits)) << 16);
            i.s[1].r = {Bank::Immediate, 0};
            emit(i);
        }
        return;
    }
    // The instruction reads any words of two pairs, but no constants of the hardware.
    for (Src& x : s) if (x.constant) x = Src::reg(literal(x.bits));
    s = plain(s);
    auto part = [&](size_t from, size_t to) {
        Regs p;
        for (size_t k = from; k < to; ++k) {
            const Reg r{s[k].r.bank, s[k].r.n & ~1};
            if (std::find(p.begin(), p.end(), r) == p.end()) p.push_back(r);
        }
        return p;
    };
    auto pack = [&](size_t from, size_t to) {
        const Regs p = part(from, to);
        usse::Instruction i = make(Opcode::PackHalf);
        i.d = d;
        i.mask = uint8_t((1 << to) - (1 << from));
        for (size_t k = 0; k < 4; ++k) {
            const Reg& r = s[std::clamp(k, from, to - 1)].r;
            i.sel[k] = uint8_t((r.bank == p[0].bank && (r.n & ~1) == p[0].n ? 0 : 2) + (r.n & 1));
        }
        i.s[0].r = p[0];
        i.s[1].r = p.back();
        emit(i);
    };
    if (part(0, 4).size() > 2) {
        // Two halves, if the first one does not overwrite what the second one reads
        const bool first = s[2].r != d && s[3].r != d, second = s[0].r != Reg{d.bank, d.n + 1} && s[1].r != Reg{d.bank, d.n + 1};
        if (first) { pack(0, 2); pack(2, 4); return; }
        if (second) { pack(2, 4); pack(0, 2); return; }
        const Regs t = scratch(4);
        move(t, s);
        s = registers(t);
    }
    pack(0, 4);
}

Src Emitter::dot(const Vec& x, const Vec& y, const Reg* to, int clip) {
    const Reg d = to ? *to : scratch(1)[0];
    const size_t n = x.size();
    if (n == 2) {
        // x.x * y.x + x.y * y.y
        const Regs one{d};
        const Vec t = mul({x[1]}, {y[1]});
        mad({x[0]}, {y[0]}, t, &one);
        return Src::reg(d);
    }
    if (n == 1) { const Regs one{d}; mul(x, y, &one); return Src::reg(d); }
    Vec v[2] = {x, y};
    bool even_signs[2];
    for (int q = 0; q < 2; ++q) {
        for (Src& s : v[q]) s = place(s, -1, false);
        even_signs[q] = true;
        for (const Src& s : v[q]) if (s.neg != v[q][0].neg || s.abs != v[q][0].abs) even_signs[q] = false;
    }
    auto regs = [](const Vec& s) { Regs r; for (const Src& e : s) r.push_back(e.r); return r; };
    auto simple = [&](int q) { return even_signs[q] && v[q][0].plain(); };
    int in = simple(0) && held == regs(v[0]) ? 0 : 1;
    const bool holds = simple(in) && held == regs(v[in]);
    if (!holds && !simple(in) && simple(1 - in)) in = 1 - in;
    // The other operand is read from its registers if they lie side by side. So the one that does not
    // goes to the internal register, where the next dot product, often of the same matrix, finds it again.
    auto side_by_side = [&](int q) {
        int first = 1000;
        for (const Src& s : v[q]) first = std::min(first, s.r.n);
        first &= ~1;
        return even_signs[q] && v[q][0].r.bank != Bank::Constant && std::all_of(v[q].begin(), v[q].end(), [&](const Src& s) { return s.r.bank == v[q][0].r.bank && s.r.n - first < 4; });
    };
    if (!holds && !side_by_side(1 - in) && side_by_side(in) && simple(1 - in)) in = 1 - in;
    if (!simple(in)) v[in] = plain(v[in]);
    if (!even_signs[1 - in]) v[1 - in] = plain(v[1 - in]);
    Vec& o = v[1 - in];
    int low = 1000;
    bool direct = o[0].r.bank != Bank::Constant;
    for (const Src& s : o) low = std::min(low, s.r.n);
    low &= ~1;
    for (const Src& s : o) direct = direct && s.r.bank == o[0].r.bank && s.r.n - low < 4;
    const Regs inner = regs(v[in]);
    if (held != inner) { held.clear(); load_internal(0, inner); held = inner; }
    usse::Instruction i = make(Opcode::Dot);
    i.dims = int(n);
    i.d = d;
    i.clip = clip;
    i.s[0] = operand({o[0].r.bank, low}, Lanes::XX, o[0].neg, o[0].abs);
    i.s[1].r = {Bank::Internal, 0};
    if (direct) for (size_t k = 0; k < n; ++k) i.sel[k] = uint8_t(o[k].r.n - low);
    else {
        load_internal(1, regs(o));
        i.s[0].r = {Bank::Internal, 1};
        for (size_t k = 0; k < n; ++k) i.sel[k] = uint8_t(k);
    }
    const Regs kept = held;
    emit(i);
    // The next dot product may read i0 again, if its registers stay the same.
    if (std::find(kept.begin(), kept.end(), d) == kept.end()) held = kept;
    return Src::reg(d);
}

// ---- conditions ----

Vec Emitter::select(Test test, const Vec& t, const Vec& x, const Vec& y, const Regs* to) {
    std::vector<Condition> c;
    for (const Src& s : t) { Condition k; k.kind = Condition::Float; k.test = test; k.a = s; c.push_back(k); }
    return select(c, x, y, to);
}

Vec Emitter::select(const std::vector<Condition>& in, const Vec& xs0, const Vec& ys0, const Regs* to) {
    std::vector<Condition> c = in;
    Vec xs = xs0, ys = ys0;
    const size_t n = c.size();
    for (size_t k = 0; k < n; ++k) {
        // Lists have no opposite.
        if (c[k].kind == Condition::All && c[k].inverted) { c[k].inverted = false; std::swap(xs[k], ys[k]); }
    }
    // a < b is not (b - a <= 0), and the instruction treats both zeros alike there.
    if (std::all_of(c.begin(), c.end(), [&](const Condition& k) { return k.kind == Condition::Float && k.two && k.test == c[0].test; }))
        for (Condition& k : c) {
            if (k.test == Test::Lt) { std::swap(k.a, k.b); k.test = Test::Le; k.inverted = !k.inverted; }
            if (k.b.constant && (k.b.bits & 0x7fffffffu) == 0) { k.b = {}; k.two = false; }
        }
    const Regs d = target(to, n);
    bool same = true, floats = true;
    for (const Condition& k : c) {
        same = same && k == c[0];
        floats = floats && k.kind == Condition::Float && k.test == c[0].test && (k.two || !k.a.constant);
    }
    if (!floats) {
        // With a predicate, one group of lanes with the same condition at a time
        move(d, ys);
        for (size_t k = 0; k < n; ++k) {
            const size_t end = same ? n : k + 1;
            if (c[k].kind == Condition::Fixed) {
                if (c[k].value != c[k].inverted) move({d.begin() + long(k), d.begin() + long(end)}, {xs.begin() + long(k), xs.begin() + long(end)});
            } else {
                predicate(0, c[k]);
                move({d.begin() + long(k), d.begin() + long(end)}, {xs.begin() + long(k), xs.begin() + long(end)}, 1);
            }
            k = end - 1;
        }
        return registers(d);
    }
    if (std::any_of(c.begin(), c.end(), [](const Condition& k) { return k.two; })) {
        const Regs place = like(d);
        for (size_t k = 0; k < n;) {
            size_t end = k;
            Vec a, b;
            Regs to;
            for (; end < n && c[end].two; ++end) { a.push_back(c[end].a); b.push_back(c[end].b); to.push_back(place[end]); c[end].two = false; }
            if (to.empty()) { ++k; continue; }
            sub(a, b, &to);
            for (size_t l = k; l < end; ++l) c[l].a = Src::reg(place[l]);
            k = end;
        }
    }
    // The tested value must lie in the same half of a pair as the result.
    Vec x = xs, y = ys;
    for (size_t k = 0; k < n; ++k) if (c[k].inverted) std::swap(x[k], y[k]);
    x = plain(x);
    y = plain(y);
    Regs t;
    bool fits = true;
    for (size_t k = 0; k < n; ++k) fits = fits && c[k].a.plain() && readable_first(c[k].a.r) && (c[k].a.r.n & 1) == (d[k].n & 1);
    Vec tested;
    for (const Condition& k : c) tested.push_back(k.a);
    if (c[0].test == Test::Lt) {
        // cmov takes -0 for a negative number; -0 + 0 is +0.
        t = like(d);
        add(tested, splat(0, n), &t);
    } else if (fits) for (const Src& s : tested) t.push_back(s.r);
    else {
        t = like(d);
        move(t, tested);
    }
    lanes(d, [&](Reg r, int mask, size_t k, int count) {
        Pair p, q;
        if (count == 2) {
            if (!pair(&x[k], 2, p, false) || !pair(&y[k], 2, q, false) || p.lanes == Lanes::YX || p.lanes != q.lanes) return false;
            if (t[k].bank != t[k + 1].bank || t[k + 1].n != t[k].n + 1) return false;
        } else {
            // Both come from the same half of their pairs.
            Src a = x[k], b = y[k];
            if (!a.constant) b = b.constant || (b.r.n & 1) == (a.r.n & 1) ? place(b, a.r.n & 1, false) : placed(b, a.r.n & 1);
            else if (!b.constant) a = place(a, b.r.n & 1, false);
            else { a = place(a, -1, false); b = place(b, a.r.n & 1, false); }
            pair(&a, 1, p, false);
            pair(&b, 1, q, false);
        }
        usse::Instruction i = make(Opcode::Cmov);
        i.test = c[0].test;
        i.d = r;
        i.mask = uint8_t(mask);
        i.s[0].r = {t[k].bank, t[k].n & ~1};
        i.s[1] = operand(p.r, p.lanes, false, false);
        i.s[2] = operand(q.r, q.lanes, false, false);
        emit(i);
        return true;
    });
    return registers(d);
}

void Emitter::predicate(int p, const Condition& c, bool inverted, bool only_if) {
    usse::Instruction i;
    if (c.kind == Condition::All) {
        if (c.inverted == inverted) {
            for (const Condition& k : c.list) { predicate(p, k, false, only_if); only_if = true; }
            return;
        }
        // Not all: p2 tells whether all are true, and then p becomes false.
        Condition fixed;
        fixed.value = true;
        if (!only_if) predicate(p, fixed);
        for (size_t k = 0; k < c.list.size(); ++k) predicate(2, c.list[k], false, k > 0);
        i = make(Opcode::TestBits);
        i.s[0].r = i.s[1].r = {Bank::Immediate, 0};
        i.test = Test::Eq;
        i.inverted = true;
        i.d = {Bank::Predicate, p};
        i.predicate = 3;
        emit(i);
        return;
    }
    const bool inv = c.inverted != inverted;
    const Reg zero{Bank::Immediate, 0};
    switch (c.kind) {
    case Condition::All: return;
    case Condition::Fixed:
        i = make(Opcode::TestBits);
        i.s[0].r = i.s[1].r = zero;
        i.test = Test::Eq;
        i.inverted = c.value == inv;
        break;
    case Condition::Float: {
        Src a = c.a.constant ? place(c.a, -1, false) : c.a;
        if (!a.plain()) a = placed(a);
        i = make(Opcode::Test);
        i.s[0].r = a.r;
        if (c.two) {
            Src b = c.b.constant ? place(c.b, -1, false) : c.b;
            i.s[1].r = b.r;
            // The second operand is the first word of a pair, if the other one is.
            if ((b.r.n & 1) && !(a.r.n & 1)) { std::swap(i.s[0].r, i.s[1].r); i.reversed = true; }
        }
        i.test = c.test;
        i.inverted = inv;
        break;
    }
    case Condition::Equal: {
        Src a = c.a, b = c.b;
        if (a.constant) std::swap(a, b);
        i = make(Opcode::TestBits);
        i.s[0].r = a.constant ? literal(a.bits) : a.r;
        i.s[1].r = !b.constant ? b.r : b.bits < 128 ? Reg{Bank::Immediate, int(b.bits)} : literal(b.bits);
        i.test = Test::Eq;
        i.inverted = inv;
        break;
    }
    case Condition::Less: {
        // The test sees the whole difference, also if it does not fit into 32 bits.
        Src a = c.a, b = c.b;
        if (!c.is_signed) {
            const Src top = Src::raw(0x80000000u);
            a = a.constant ? Src::raw(a.bits ^ top.bits) : bits(Opcode::Xor, a, top);
            b = b.constant ? Src::raw(b.bits ^ top.bits) : bits(Opcode::Xor, b, top);
        }
        i = make(Opcode::TestLess);
        i.is_signed = true;
        i.s[0].r = a.constant ? literal(a.bits) : a.r;
        i.s[1].r = !b.constant ? b.r : b.bits < 128 ? Reg{Bank::Immediate, int(b.bits)} : literal(b.bits);
        i.test = inv ? Test::Ge : Test::Lt;
        break;
    }
    }
    i.d = {Bank::Predicate, p};
    if (only_if) i.predicate = p + 1;
    emit(i);
}

// ---- integers ----

Src Emitter::bits(Opcode op, const Src& a0, const Src& b0, const Reg* to) {
    const Reg d = to ? *to : scratch(1)[0];
    Src a = a0, b = b0;
    if (a.constant && (op == Opcode::And || op == Opcode::Or || op == Opcode::Xor)) std::swap(a, b);
    usse::Instruction i = make(op);
    i.d = d;
    i.s[0].r = a.constant ? literal(a.bits) : a.r;
    if (b.constant && b.bits < 65536) { i.s[1].r = {Bank::Immediate, 0}; i.imm = int(b.bits); }
    else i.s[1].r = b.constant ? literal(b.bits) : b.r;
    emit(i);
    return Src::reg(d);
}
Src Emitter::integer_mad(const Src& a, const Src& b, const Src& c, bool nb, bool nc, const Reg* to) {
    const Reg d = to ? *to : scratch(1)[0];
    auto reg = [&](const Src& s) { return !s.constant ? s.r : s.bits < 128 ? Reg{Bank::Immediate, int(s.bits)} : literal(s.bits); };
    usse::Instruction i = make(Opcode::Imad);
    if (!b.constant || b.bits > 0xffff) {
        // One instruction multiplies with half of b, so this takes two.
        if (a.constant && a.bits <= 0xffff && !b.constant) return integer_mad(b, a, c, nb, nc, to);
        if (nb) return integer_mad(c, Src::raw(1), integer_mad(a, b, Src::raw(0), false, false), nc, true, to);
        i.d = {Bank::Internal, 2};
        i.s[0].r = a.constant ? literal(a.bits) : a.r;
        i.s[1].r = reg(b);
        i.s[2] = operand(reg(c), Lanes::XX, nc, false);
        const usse::Instruction low = i;
        i.d = d;
        i.s[2] = operand({Bank::Internal, 2}, Lanes::XX, false, false);
        i.imm = 1;
        emit(low);
        emit(i);
        return Src::reg(d);
    }
    i.d = d;
    i.s[0].r = a.constant ? literal(a.bits) : a.r;
    i.s[1] = operand(reg(b), Lanes::XX, nb, false);
    i.s[2] = operand(reg(c), Lanes::XX, nc, false);
    emit(i);
    return Src::reg(d);
}
Src Emitter::integer_add(const Src& a, const Src& b, const Reg* d) {
    if (b.constant && int32_t(b.bits) < 0 && int32_t(b.bits) > -128) return integer_mad(a, Src::raw(1), Src::raw(-b.bits), false, true, d);
    return a.constant ? integer_mad(b, Src::raw(1), a, false, false, d) : integer_mad(a, Src::raw(1), b, false, false, d);
}
Src Emitter::integer_sub(const Src& a, const Src& b, const Reg* d) {
    return a.constant ? integer_mad(b, Src::raw(1), a, true, false, d) : integer_mad(a, Src::raw(1), b, false, true, d);
}
Src Emitter::unpack(const Src& s, Part p, int part, const Reg* to) {
    const Reg d = to ? *to : scratch(1)[0];
    usse::Instruction i = make(Opcode::Unpack);
    i.d = d;
    i.s[0].r = s.constant ? literal(s.bits) : s.r;
    i.part = p;
    i.imm = part;
    emit(i);
    return Src::reg(d);
}
void Emitter::unpack_pair(Reg d, Reg s) {
    usse::Instruction i = make(Opcode::Unpack);
    i.d = d;
    i.s[0].r = s;
    i.part = Part::F16;
    i.mask = 3;
    emit(i);
}
void Emitter::half_step(Opcode op, Reg d, Reg a, float k, Reg b) {
    usse::Instruction i = make(op);
    i.d = d;
    i.wide = 1;
    i.half = true;
    i.mask = 15;
    i.s[0].r = a;
    if (op != Opcode::Add) {
        const uint32_t h = half_bits(k);
        const Reg w = literal(h | h << 16);
        i.s[1].r = {w.bank, w.n & ~1};
        for (uint8_t& p : i.s[1].pick) p = uint8_t(2 * (w.n & 1));
    }
    if (op != Opcode::Mul) i.s[op == Opcode::Add ? 1 : 2].r = b;
    emit(i);
}
void Emitter::pack(Reg d, const Src& s, Part p, int part) {
    Src x = s.constant ? place(s, -1, false) : s;
    if (!x.plain()) x = placed(x);
    usse::Instruction i = make(Opcode::Pack);
    i.d = d;
    i.s[0].r = x.r;
    i.part = p;
    i.imm = part;
    emit(i);
}
Src Emitter::to_float(const Src& s, bool is_signed, const Reg* to) {
    if (s.constant) {
        const Src v = Src::number(is_signed ? float(int32_t(s.bits)) : float(s.bits));
        if (to) move({*to}, {v});
        return to ? Src::reg(*to) : v;
    }
    const Src low = unpack(s, Part::U16, 0), high = unpack(s, is_signed ? Part::S16 : Part::U16, 1);
    Regs one;
    if (to) one = {*to};
    return mad({high}, {Src::number(65536)}, {low}, to ? &one : nullptr)[0];
}
Src Emitter::to_integer(const Src& s, const Reg* to) {
    // high = floor(s / 65536), low = s - high * 65536
    const Reg d = to ? *to : scratch(1)[0];
    const Vec minus_high = alu(Opcode::Frc, {Src::number(0)}, mul({s}, {Src::number(1.0f / 65536)}));
    const Vec low = mad(minus_high, {Src::number(65536)}, {s});
    const Vec high = add(negate(minus_high), {Src::number(0)}); // never -0, which cmov takes for negative
    // Below zero the part has a sign, above 32767 it has none.
    const Src lower = placed(low[0]), upper = placed(select(Test::Lt, high, add(high, {Src::number(65536)}), high)[0]);
    usse::Instruction i = make(Opcode::Pack);
    i.d = d;
    i.mask = 3;
    i.s[0].r = lower.r;
    i.s[1].r = upper.r;
    i.part = Part::U16;
    emit(i);
    return Src::reg(d);
}

} // namespace vsc::backend
