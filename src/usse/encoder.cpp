#include "vita_shaderc/usse/encoder.hpp"

#include <map>

#include "vita_shaderc/compiler.hpp"

namespace vsc::usse {
namespace {

constexpr uint64_t bit(int k) { return uint64_t(1) << k; }
constexpr uint64_t field(uint64_t v, int lsb) { return v << lsb; }
constexpr uint64_t skip_invalid = bit(55);
constexpr uint64_t top(int op) { return field(uint64_t(op), 59); }

// The secondary program names its registers like primary attributes.
uint64_t dest_bank(const Reg& r) {
    switch (r.bank) {
    case Bank::Output: return field(1, 32);
    case Bank::Primary: case Bank::Secondary: return field(2, 32);
    case Bank::Temp: case Bank::Internal: return 0;
    default: throw Error("internal error: this register cannot be written");
    }
}
uint64_t source_bank(const Reg& r, bool secondary, int selector, int extension) {
    int s = 0, e = 0;
    switch (r.bank) {
    case Bank::Output: s = 1; break;
    case Bank::Primary: s = 2; break;
    case Bank::Secondary: s = secondary ? 2 : 3; break;
    case Bank::Constant: case Bank::Global: s = 1; e = 1; break;
    case Bank::Immediate: s = 2; e = 1; break;
    default: break;
    }
    return field(uint64_t(s), selector) | field(uint64_t(e), extension);
}

uint64_t check(int n, int limit) {
    if (n < 0 || n >= limit) throw Error("internal error: register number " + std::to_string(n) + " does not fit");
    return uint64_t(n);
}
uint64_t pair6(const Reg& r) { return r.bank == Bank::Internal ? uint64_t(60 + r.n) : check(r.n >> 1, 64); }
uint64_t pair7(const Reg& r) { return r.bank == Bank::Internal ? uint64_t(124 + r.n) : check(r.n >> 1, 128); }
uint64_t single7(const Reg& r) {
    return r.bank == Bank::Internal ? uint64_t(124 + r.n) : r.bank == Bank::Global ? uint64_t(0x40 | r.n) : check(r.n, 128);
}

uint64_t standard(Lanes l) { return l == Lanes::XX ? 0 : l == Lanes::YY ? 1 : 4; } // xxxx, yyyy, xyzw
uint64_t modifiers(const Operand& o) { return uint64_t(o.neg | o.abs << 1); }
bool first_bank(const Reg& r) { return r.bank == Bank::Primary || r.bank == Bank::Secondary; }
int format(Part p) { static const int f[] = {0, 1, 3, 4, 5}; return f[int(p)]; }

// The choices of lanes, in the order of their numbers
const char* const first_of_mad[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzxw", "xyww", "zwxy", nullptr};
const char* const second_of_mad[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xyyz", "yyww", "wyzw", nullptr};
const char* const third_of_mad[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xzww", "xxyz", "xyzz", nullptr};
const char* const second_of_others[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz", "xyxy", "xywz", "zxyw", "zwzw", "yzxz", "xxyy", "xzww", "xyz1", nullptr};

const char* const three_lanes[] = {"xxx", "yyy", "zzz", "www", "xyz", "yzw", "xxy", "xyx", "yyx", "yyz", "zxy", "xzy", "yzx", "zyx", "zzy", nullptr};

int choice(const char* const* table, const Operand& o, int lanes) {
    for (int k = 0; table[k]; ++k) {
        bool same = true;
        for (int l = 0; l < lanes; ++l) same = same && (o.pick[l] == 4 ? o.r.bank != Bank::Internal && (table[k][l] == 'z' || table[k][l] == 'w') : o.pick[l] == 5 ? table[k][l] == '1' : table[k][l] == "xyzw"[o.pick[l]]);
        if (same) return k;
    }
    return -1;
}
int choice(Opcode op, int form, int s, const Operand& o, int lanes) {
    if (form == 2) return choice(lanes == 3 ? three_lanes : second_of_others, o, lanes);
    if (op != Opcode::Mad) return s ? choice(second_of_others, o, lanes) : 0; // the first one takes any
    return choice(s == 0 ? first_of_mad : s == 1 ? second_of_mad : third_of_mad, o, lanes);
}

uint64_t encode_wide(const Instruction& i, uint64_t common) {
    const Operand &a = i.s[0], &b = i.s[1], &c = i.s[2];
    const bool mad = i.op == Opcode::Mad;
    if (i.predicate || i.secondary || i.op > Opcode::Max || i.op == Opcode::Dsx || i.op == Opcode::Dsy) throw Error("internal error: wide instruction");
    if (i.half ? !i.mask || i.mask > 15 || i.wide != 1 || i.op == Opcode::Frc : i.d.bank != Bank::Internal && (i.wide == 2 || i.mask > 3)) throw Error("internal error: result of a wide instruction");
    uint64_t code[3] = {};
    const int lanes = i.mask >= 8 ? 4 : i.mask >= 4 ? 3 : i.mask >= 2 ? 2 : 1;
    for (int s = 0; s < (mad ? 3 : 2); ++s) {
        // With 16 bits a pair has all four numbers.
        if (i.half ? choice(i.op, i.wide, s, i.s[s], lanes) < 0 || ((mad ? !s : s) && i.s[s].neg) || (mad && !s && i.s[s].r.bank != Bank::Temp && i.s[s].r.bank != Bank::Primary && i.s[s].r.bank != Bank::Internal)
                   : !wide_operand(i.op, i.wide, s, i.s[s], lanes)) throw Error("internal error: operand of a wide instruction");
        code[s] = uint64_t(choice(i.op, i.wide, s, i.s[s], lanes));
    }
    auto s1 = [](const Reg& r) { return source_bank(r, false, 30, 49); };
    auto s2 = [](const Reg& r) { return source_bank(r, false, 28, 48); };
    common |= field(i.mask, 39) | dest_bank(i.d) | field(pair6(i.d), 22);
    if (i.wide == 2) // Measured: only the second factor can have the sign.
        return common | top(3) | bit(53) | field(lanes == 4, 52) | field(3, 47) | field(a.abs, 46) | field(a.neg != b.neg, 38) | field(b.abs, 37) | field(c.neg, 36) | field(c.abs, 35)
            | field(uint64_t(a.r.n), 28) | field(code[0], 18) | field(code[2], 14) | field(uint64_t(c.r.n), 12) | field(code[1], 6) | pair6(b.r) | s1(b.r);
    if (mad)
        return common | field(i.half, 58) | field(code[0] >> 2, 53) | field(a.abs, 50) | field(code[2], 45) | field(code[1] >> 2, 44) | field(modifiers(b), 37) | field(modifiers(c), 35)
            | field(code[1] & 3, 20) | field(code[0] & 3, 18) | field(pair6(a.r), 12) | field(pair6(b.r), 6) | pair6(c.r) | field(first_bank(a.r), 34) | s1(b.r) | s2(c.r);
    uint64_t z = 0;
    for (int l = 0; l < 4; ++l) z |= uint64_t(l < lanes ? a.pick[l] : 0) << (3 * l);
    return common | top(i.half ? 2 : 1) | field(z >> 10, 53) | field(z >> 9 & 1, 50) | field(z >> 7 & 3, 34) | field(z & 127, 15) | field(code[1], 44) | field(modifiers(a), 37) | field(b.abs, 36)
        | field(uint64_t(i.op) - uint64_t(Opcode::Mul), 12) | field(pair6(a.r), 6) | pair6(b.r) | s1(a.r) | s2(b.r);
}

} // namespace

bool complete_picks(Opcode op, int s, int (&pick)[4], int lanes) {
    if (op != Opcode::Mad && s == 0) { for (int l = 0; l < 4; ++l) if (pick[l] < 0) pick[l] = l; return true; }
    const char* const* table = op != Opcode::Mad ? second_of_others : s == 0 ? first_of_mad : s == 1 ? second_of_mad : third_of_mad;
    // The straight order first
    for (int way = -1; way < 0 || table[way]; ++way) {
        const char* t = way < 0 ? "xyzw" : table[way];
        auto number = [&](int l) { return t[l] == '1' ? 5 : t[l] == 'w' ? 3 : t[l] - 'x'; };
        if (way >= 0 && t[3] == '1' && (lanes < 4 || pick[3] != 5)) continue; // only for those who want it
        bool same = true;
        for (int l = 0; l < lanes; ++l) same = same && (pick[l] < 0 || pick[l] == number(l));
        if (!same) continue;
        for (int l = 0; l < 4; ++l) pick[l] = number(l);
        return true;
    }
    return false;
}

bool wide_operand(Opcode op, int form, int s, const Operand& o, int lanes) {
    const bool mad = op == Opcode::Mad;
    if (form == 2) return mad && lanes > 2 && (s == 1 || o.r.bank == Bank::Internal) && choice(op, form, s, o, lanes) >= 0;
    // Measured: the third and fourth word of any other register read as 0, except in the
    // first operand of the operations that are not Mad.
    if ((mad || s == 1) && o.r.bank != Bank::Internal) for (int l = 0; l < lanes; ++l) if (o.pick[l] > 1 && (mad || o.pick[l] != 4)) return false;
    if (mad) for (int l = 0; l < lanes; ++l) if (o.pick[l] == 5) return false;
    if (o.neg && s == (mad ? 0 : 1)) return false;
    if (mad && s == 0 && o.r.bank != Bank::Temp && o.r.bank != Bank::Internal && o.r.bank != Bank::Primary) return false;
    return choice(op, form, s, o, lanes) >= 0;
}

uint64_t encode(const Instruction& i, int offset) {
    const bool sec = i.secondary;
    const uint64_t skip = i.helpers ? 0 : skip_invalid;
    const uint64_t pred = field(uint64_t(i.predicate), 56);
    const Operand &a = i.s[0], &b = i.s[1], &c = i.s[2];
    auto s1 = [&](const Reg& r) { return source_bank(r, sec, 30, 49); };
    auto s2 = [&](const Reg& r) { return source_bank(r, sec, 28, 48); };
    const uint64_t vector_pred = field(uint64_t(i.predicate < 5 ? i.predicate : i.predicate - 1), 56); // these count 4 = not p0
    auto short_pred = [&](bool mad) { // Two bits. Measured for mad: 1 = p0, 2 = not p0, 3 = each lane its own predicate
        if (mad ? i.predicate != 0 && i.predicate != 1 && i.predicate != 5 : i.predicate > 2) throw Error("internal error: predicate");
        return uint64_t(mad && i.predicate == 5 ? 2 : i.predicate);
    };
    uint64_t w = 0;
    if (i.op == Opcode::Dual) { // has no mark against a change of the thread, and needs none
        int extra;
        if (i.both.size() != 2 || !encode_dual(i.both[0], i.both[1], w, extra)) throw Error("internal error: a joint instruction does not fit");
        return w | skip;
    }
    // Measured: the hardware does not convert such a number to a float.
    if ((i.op == Opcode::Mad || i.op == Opcode::Mul || i.op == Opcode::Add || i.op == Opcode::Frc || i.op == Opcode::Min || i.op == Opcode::Max)
        && (a.r.bank == Bank::Immediate || b.r.bank == Bank::Immediate || (i.op == Opcode::Mad && c.r.bank == Bank::Immediate))) throw Error("internal error: a whole number in an instruction with floats");
    if (i.wide) return encode_wide(i, skip) | (i.no_switch ? bit(43) : 0);
    switch (i.op) {
    case Opcode::Mad:
        if (a.neg || a.lanes == Lanes::YX || b.lanes == Lanes::YX || c.lanes == Lanes::YX) throw Error("internal error: operand of mad");
        if (a.r.bank != Bank::Temp && a.r.bank != Bank::Internal && a.r.bank != Bank::Primary && !(sec && a.r.bank == Bank::Secondary)) throw Error("internal error: first operand of mad");
        w = skip | field(short_pred(true), 56) | field(standard(a.lanes) >> 2, 53) | field(a.abs, 50) | field(standard(c.lanes), 45) | field(standard(b.lanes) >> 2, 44)
            | field(i.mask, 39) | field(modifiers(b), 37) | field(modifiers(c), 35) | dest_bank(i.d) | field(pair6(i.d), 22) | field(standard(b.lanes) & 3, 20)
            | field(standard(a.lanes) & 3, 18) | field(pair6(a.r), 12) | field(pair6(b.r), 6) | pair6(c.r) | field(first_bank(a.r), 34) | s1(b.r) | s2(c.r);
        break;
    case Opcode::Mul: case Opcode::Add: case Opcode::Frc: case Opcode::Dsx: case Opcode::Dsy: case Opcode::Min: case Opcode::Max: {
        if (b.neg || b.lanes == Lanes::YX) throw Error("internal error: second operand");
        static const int half[4][2] = {{0, 0}, {1, 1}, {0, 1}, {1, 0}};
        // The selectors belong to the lanes of the destination.
        const int* h = half[int(a.lanes)];
        const uint64_t z = uint64_t(h[0] | h[1] << 3 | 2 << 6 | 3 << 9);
        w = top(1) | skip | vector_pred | field(z >> 10, 53) | field(z >> 9 & 1, 50) | field(z >> 7 & 3, 34) | field(z & 127, 15) | field(standard(b.lanes), 44)
            | field(i.mask, 39) | field(modifiers(a), 37) | field(b.abs, 36) | dest_bank(i.d) | field(pair6(i.d), 22)
            | field(uint64_t(i.op) - uint64_t(Opcode::Mul), 12) | field(pair6(a.r), 6) | pair6(b.r) | s1(a.r) | s2(b.r);
        break;
    }
    case Opcode::MovPair:
        if (a.neg || a.abs || a.lanes == Lanes::YX || (i.half && (i.mask != 3 || a.lanes != Lanes::XY))) throw Error("internal error: operand of mov");
        w = top(7) | skip | pred | field(i.half ? 4 : 5, 40) | field(standard(a.lanes), 35) | field(i.half ? 5 : i.mask, 24) | dest_bank(i.d) | field(pair6(i.d), 18) | field(pair6(a.r), 6) | s1(a.r);
        break;
    case Opcode::Mov:
        if (a.neg || a.abs) throw Error("internal error: operand of mov");
        if (a.r.bank == Bank::Constant)
            w = top(7) | skip | pred | field(5, 40) | field(uint64_t(a.r.n & 1), 35) | field(uint64_t(i.d.n & 1 ? 2 : 1), 24) | dest_bank(i.d) | field(pair6(i.d), 18)
                | field(pair6(a.r), 6) | s1(a.r);
        else w = top(10) | skip | pred | bit(35) | dest_bank(i.d) | field(single7(i.d), 21) | field(single7(a.r), 7) | s1(a.r) | s2({Bank::Immediate, 0});
        break;
    case Opcode::Cmov: {
        if (b.lanes != c.lanes || (i.half && (i.mask != 3 || b.lanes != Lanes::XY)) || b.lanes == Lanes::YX || b.neg || b.abs || c.neg || c.abs) throw Error("internal error: operands of cmov");
        static const int test1[] = {0, 1, 0, 1}, test2[] = {0, 0, 1, 1};
        w = top(7) | skip | pred | field(uint64_t(test2[int(i.test)]), 54) | field(1, 46) | field(i.half ? 4 : 5, 40) | field(uint64_t(test1[int(i.test)]), 39) | field(standard(b.lanes), 35)
            | field(first_bank(a.r), 34) | field(i.half ? 5 : i.mask, 24) | dest_bank(i.d) | field(pair6(i.d), 18) | field(pair6(a.r), 12) | field(pair6(b.r), 6) | pair6(c.r) | s1(b.r) | s2(c.r);
        break;
    }
    case Opcode::Rcp: case Opcode::Rsq: case Opcode::Log: case Opcode::Exp:
        w = top(6) | skip | pred | field(uint64_t(i.op) - uint64_t(Opcode::Rcp), 41) | field(modifiers(a), 37) | field(uint64_t(a.r.bank == Bank::Internal ? a.pick[0] : a.r.n & 1), 35) | dest_bank(i.d)
            | field(pair7(i.d), 21) | field(pair7(a.r), 7) | uint64_t(i.d.bank != Bank::Internal && i.d.n & 1 ? 2 : 1) | s1(a.r);
        break;
    case Opcode::And: case Opcode::Or: case Opcode::Xor: case Opcode::Shl: case Opcode::Shr: case Opcode::Asr: {
        static const int tops[] = {10, 10, 11, 12, 13, 13}, second[] = {0, 1, 0, 0, 0, 1};
        const int k = int(i.op) - int(Opcode::And);
        w = top(tops[k]) | skip | pred | field(uint64_t(second[k]), 35) | dest_bank(i.d) | field(single7(i.d), 21) | field(single7(a.r), 7) | s1(a.r) | s2(b.r);
        if (b.r.bank == Bank::Immediate) {
            check(i.imm, 65536);
            w |= uint64_t(i.imm & 127) | field(uint64_t(i.imm >> 7 & 127), 14) | field(uint64_t(i.imm >> 14 & 3), 36);
        } else w |= single7(b.r);
        break;
    }
    case Opcode::Imad:
        w = top(26) | skip | pred | field(a.r.bank == Bank::Output || (a.r.bank == Bank::Secondary && !sec), 47) | field(uint64_t(i.imm), 52) | field(i.is_signed, 41) | field(b.neg, 40) | field(c.neg, 39)
            | field(first_bank(a.r), 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(single7(a.r), 14) | field(single7(b.r), 7) | single7(c.r) | s1(b.r) | s2(c.r);
        break;
    case Opcode::Imad16:
        w = top(21) | skip | field(short_pred(false), 57) | field(2, 38) | field(first_bank(a.r), 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(single7(a.r), 14)
            | field(single7(b.r), 7) | single7(c.r) | s1(b.r) | s2(c.r);
        break;
    case Opcode::Unpack: {
        w = top(8) | skip | pred | field(uint64_t(format(i.part)), 41) | field(6, 38) | field(1, 34) | dest_bank(i.d) | field(single7(i.d), 21) | s1(a.r) | s2({Bank::Immediate, 0});
        int k = i.imm;
        w |= field(check(a.r.n >> 1, 64), 8);
        if (i.part == Part::F16) k += 2 * (a.r.n & 1);
        else w |= field(uint64_t(a.r.n & 1), 7);
        w |= uint64_t(k & 1) | uint64_t(k >> 1) << 1;
        if (i.mask == 3) {
            if (i.part != Part::F16 || i.imm || (i.d.n & 1)) throw Error("internal error: two numbers of 16 bits");
            w |= field(2, 34) | field(uint64_t(k + 1), 16);
        } else if (i.part == Part::F16) w |= field(uint64_t(k), 16); // measured: an odd register takes this choice, that of the second lane
        break;
    }
    case Opcode::Pack: {
        const uint64_t half = uint64_t(a.r.n & 1);
        if (i.mask == 3) { // a and b
            w = top(8) | skip | pred | field(6, 41) | field(uint64_t(format(i.part)), 38) | field(3, 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(uint64_t(2 + (b.r.n & 1)), 16)
                | field(pair6(a.r), 8) | field(pair6(b.r), 1) | half | s1(a.r) | s2(b.r);
            break;
        }
        w = top(8) | skip | pred | field(6, 41) | field(uint64_t(format(i.part)), 38) | field(uint64_t(1) << i.imm, 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(half, 19)
            | field(half, 16) | field(half, 14) | field(pair6(a.r), 8) | half | s1(a.r) | s2({Bank::Immediate, 0});
        break;
    }
    case Opcode::LoadInternal: case Opcode::PackHalf:
        if (i.op == Opcode::LoadInternal && i.half) {
            if (a.r.n & 1) throw Error("internal error: numbers of 16 bits for an internal register");
            w = top(8) | skip | pred | field(5, 41) | field(6, 38) | field(i.mask, 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(i.mask == 15 ? 3 : 0, 19) | field(1, 16) | field(2, 14) | field(pair6(a.r), 8)
                | s1(a.r) | s2({Bank::Immediate, 0});
            break;
        }
        w = top(8) | skip | pred | field(6, 41) | field(i.op == Opcode::PackHalf ? 5 : 6, 38) | field(i.mask, 34) | dest_bank(i.d) | field(single7(i.d), 21) | field(i.sel[3], 19)
            | field(i.sel[1], 16) | field(i.sel[2], 14) | field(pair6(a.r), 8) | field(uint64_t(i.sel[0] >> 1), 7) | field(pair6(b.r), 1) | uint64_t(i.sel[0] & 1) | s1(a.r) | s2(b.r);
        break;
    case Opcode::Dot:
        if (i.clip && i.d.bank != Bank::Output) throw Error("internal error: distance to a clip plane");
        w = top(3) | skip | vector_pred | field(i.clip > 0, 54) | field(uint64_t(i.clip ? check(i.clip - 1, 8) : 0), 34) | field(i.dims == 4, 52) | field(3, 47) | field(i.d.bank == Bank::Internal ? i.mask : i.d.n & 1 ? 2 : 1, 39) | field(a.neg, 38) | field(a.abs, 37) | dest_bank(i.d)
            | field(pair6(i.d), 22) | field(i.one ? 15 : 4, 18) | field(uint64_t(b.r.n), 28) | field(uint64_t(i.sel[0] | i.sel[1] << 3 | i.sel[2] << 6 | (i.dims == 4 ? i.sel[3] : 3) << 9), 6)
            | pair6(a.r) | s1(a.r);
        break;
    case Opcode::Sample: {
        const bool shared = a.r.bank == Bank::Secondary && !sec;
        if (i.half && (i.gather || i.d.n & 1)) throw Error("internal error: result of a texture");
        w = top(28) | pred | (i.lod >= 2 ? skip : 0) | field(shared || a.r.bank == Bank::Output, 50) | field(i.half ? 2 : 3, 46) | field(uint64_t(i.dims - 1), 42) | field(uint64_t(i.lod), 40)
            | field(i.d.bank == Bank::Primary, 39) | field(i.gather, 37) | field(first_bank(a.r), 34) | field(single7(i.d), 21) | field(pair7(a.r), 14) | field(pair7(b.r), 7)
            | (i.lod ? pair7(c.r) : 0) | s1(b.r) | s2(i.lod ? c.r : Reg{Bank::Immediate, 0});
        break;
    }
    case Opcode::Fetch: // a: register with the address, b: word or register with the byte offset
        w = top(29) | (sec ? skip_invalid : skip) | pred | field(!sec, 50) | field(check(i.imm - 1, 16), 44) | field(first_bank(i.d), 39) | bit(34) | field(single7(i.d), 21)
            | field(single7(a.r), 14) | field(check(b.r.n, 128), 7) | s1(b.r) | s2({Bank::Immediate, 0});
        break;
    case Opcode::Wait: w = 0xf920000000000000ull; break; // the mark below works here, too
    case Opcode::Test: case Opcode::TestBits: case Opcode::TestLess: {
        // Compares with zero: a, a ^ b, or a - b
        static const int zero[5][2] = {{1, 2}, {2, 1}, {2, 1}, {1, 2}, {1, 2}}, sign[5][2] = {{0, 0}, {0, 0}, {1, 2}, {1, 2}, {2, 1}};
        // "or equal" passes if one of the two tests passes, the others need both.
        const bool either = i.test == Test::Ge ? !i.inverted : (i.test == Test::Le && !i.inverted) || (i.test == Test::Lt && i.inverted);
        int s = sign[int(i.test)][i.inverted];
        if (i.reversed && s) s = 3 - s;
        w = top(9) | bit(51) | field(!either, 39) | bit(32) | skip | pred | field(uint64_t(s), 42) | field(uint64_t(zero[int(i.test)][i.inverted]), 40) | field(uint64_t(i.d.n), 34);
        if (i.op == Opcode::Test) {
            // The second operand is the first word of its pair, or the same one as in the first operand.
            const Reg second = b.r.valid() ? b.r : Reg{Bank::Constant, 0};
            if ((second.n & 1) && !(a.r.n & 1)) throw Error("internal error: operands of a test");
            if (i.larger.valid()) {
                // The value goes to the same word of a pair as the one that is tested.
                if ((i.larger.n ^ a.r.n) & 1 || i.larger.bank == Bank::Internal) throw Error("internal error: result of a test");
                w = (w & ~bit(51)  & ~field(3, 32)) | bit(20) | dest_bank(i.larger) | field(pair7(i.larger), 21);
            }
            w |= bit(47) | field(!(second.n & 1), 46) | field(i.larger.valid() ? 10 : 14, 14) | field(uint64_t(a.r.n & 1), 36) | field(pair7(a.r), 7) | pair7(second) | s1(a.r) | s2(second);
        }
        else {
            w |= i.op == Opcode::TestBits ? field(3, 18) | field(2, 14) : field(1, 18) | field(i.is_signed ? 14 : 15, 14);
            w |= field(single7(a.r), 7) | single7(b.r) | s1(a.r) | s2(b.r);
        }
        break;
    }
    case Opcode::TestFace: // the pixel belongs to a front face; a: a register that holds zero
        w = (0x48aa01817006a800ull & ~skip_invalid) | skip | field(uint64_t(i.d.n), 34) | single7(a.r);
        break;
    case Opcode::Branch: w = 0xf800004000000000ull | pred | (uint64_t(uint32_t(offset)) & 0xfffff); break;
    case Opcode::Kill: w = 0xf9300406f0000000ull | field(single7(a.r), 7) | single7(a.r); break; // keeps pixels with p1
    case Opcode::Depth: // imm: discards pixels without p1 as well
        w = 0xfb300000f0000000ull | field(i.imm ? 2 : 0, 41) | field(a.r.bank == Bank::Primary, 34) | field(single7(a.r), 14) | field(single7(b.r), 7) | single7(b.r);
        break;
    case Opcode::PhaseFirst: w = 0xfa44010000000000ull | field(uint64_t(i.imm), 45); break; // imm = 1: pixels take different ways
    case Opcode::PhaseLast: w = phase_last_word; break;
    case Opcode::Nop: w = 0xf800014000000000ull; break;
    case Opcode::NopEnd: w = 0xf804014000000000ull; break;
    case Opcode::Emit: w = 0xfb275000a0200000ull; break;
    case Opcode::Dual: break;
    case Opcode::Label: throw Error("internal error: a label has no code");
    }
    if (i.no_switch) w |= (w >> 59) <= 7 || (w >> 59) == 31 ? bit(43) : bit(54);
    return w;
}

std::vector<uint64_t> encode(const std::vector<Instruction>& code) {
    std::map<int, int> target;
    int at = 0;
    for (const Instruction& i : code) {
        if (i.op == Opcode::Label) target[i.imm] = at;
        else ++at;
    }
    std::vector<uint64_t> r;
    for (const Instruction& i : code) {
        if (i.op == Opcode::Label) continue;
        int offset = 0;
        if (i.op == Opcode::Branch) {
            const auto t = target.find(i.imm);
            if (t == target.end()) throw Error("internal error: a branch has no target");
            offset = t->second - int(r.size());
            if (offset < -0x80000 || offset > 0x7ffff) throw Error("the program is too long for its branches");
        }
        r.push_back(encode(i, offset));
    }
    return r;
}

} // namespace vsc::usse
