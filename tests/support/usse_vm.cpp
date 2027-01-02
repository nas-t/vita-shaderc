#include "usse_vm.hpp"

#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <limits>

namespace vsc::vm {
namespace {

uint32_t bits(uint64_t w, int lsb, int count) { return uint32_t(w >> lsb) & ((1u << count) - 1u); }
uint32_t rd32(const std::vector<uint8_t>& b, size_t o) {
    uint32_t v = 0;
    if (o + 4 <= b.size()) std::memcpy(&v, b.data() + o, 4);
    return v;
}
uint16_t rd16(const std::vector<uint8_t>& b, size_t o) {
    uint16_t v = 0;
    if (o + 2 <= b.size()) std::memcpy(&v, b.data() + o, 2);
    return v;
}
float as_float(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
uint32_t as_bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

float half_to_float(uint16_t h) {
    const int sign = h >> 15, exponent = (h >> 10) & 31, mantissa = h & 1023;
    float v;
    if (exponent == 31) v = mantissa ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    else if (exponent == 0) v = std::ldexp(float(mantissa), -24);
    else v = std::ldexp(float(mantissa + 1024), exponent - 25);
    return sign ? -v : v;
}
uint16_t float_to_half(float f) {
    const uint16_t sign = std::signbit(f) ? 0x8000 : 0;
    if (std::isnan(f)) return sign | 0x7e00;
    float a = std::fabs(f);
    if (a >= 65520.0f) return sign | 0x7c00;
    if (a < std::ldexp(1.0f, -14)) return uint16_t(sign | uint16_t(std::nearbyint(std::ldexp(a, 24))));
    int e;
    std::frexp(a, &e);
    e -= 1;
    uint32_t m = uint32_t(std::nearbyint(std::ldexp(a, 10 - e)));
    return uint16_t(sign | (((e + 15) << 10) + (m - 1024)));
}

// Values of the hardware constant bank, first and second word of each entry.
const uint32_t const_lo[] = {
    0, 0, 0x3F800000, 0x3F800000, 0x40000000, 0x41000000, 0x42000000, 0x43000000, 0x44000000, 0x45000000,
    0x46000000, 0x47000000, 0x3F000000, 0x3E000000, 0x3D000000, 0x3C000000, 0x3B000000, 0x3A000000, 0x39000000,
    0x38000000, 0x402DF854, 0x3FB504F3, 0x40490FDB, 0x3F490FDB, 0x40C90FDB, 0x41C90FDB, 0x37800000, 0x37800080,
    0x35D00D01, 0x39888889, 0x3CAAAAAB, 0x3F000000, 0, 0, 0x3C003C00, 0x44004000, 0x54005000, 0x64006000,
    0x74007000, 0x34003800, 0x24002800, 0x14001800, 0x04000800};
const uint32_t const_hi[] = {
    0, 0x3F800000, 0, 0x3F800000, 0x40800000, 0x41800000, 0x42800000, 0x43800000, 0x44800000, 0x45800000,
    0x46800000, 0x47800000, 0x3E800000, 0x3D800000, 0x3C800000, 0x3B800000, 0x3A800000, 0x39800000, 0x38800000,
    0x37800000, 0x3EBC5AB2, 0x3F3504F3, 0x3FC90FDB, 0x3EC90FDB, 0x41490FDB, 0, 0x38000000, 0x38000100,
    0x37B60B61, 0x3B2AAAAB, 0x3E000000, 0x3F800000, 0x3C000000, 0, 0x3C003C00, 0x4C004800, 0x5C005800,
    0x6C006800, 0x00007800, 0x2C003000, 0x1C002000, 0x0C001000, 0};
constexpr unsigned const_count = 43;

enum class Bank { Temp, Output, Primary, Secondary, Internal, Constant, Global, Immediate, Index, Indexed1, Indexed2, Bad };
enum class Fmt { F32, F16, C10, U32, S32, U16, S16, U8, S8, O8 };

// Swizzle selectors 0..3 are xyzw, 4..7 the constants 0, 1, 2 and 0.5.
struct Swz { uint8_t c[4]; };
Swz sw(const char* s) {
    Swz r{{0, 1, 2, 3}};
    for (int i = 0; s[i] && i < 4; ++i) {
        const char* names = "xyzw012h";
        r.c[i] = uint8_t(std::strchr(names, s[i]) - names);
    }
    return r;
}
const char* const vec4_std[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz", "xyxy", "xywz", "zxyw", "zwzw", "yzxz", "xxyy", "xzww", "xyz1"};
const char* const vec4_ext[] = {"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww", "xwzx", "yyyx", "yyyz", "xzyw", "xxxy", "zyxw", "yyzz", "zzzy"};
const char* const vec3_std[] = {"xxx", "yyy", "zzz", "www", "xyz", "yzw", "xxy", "xyx", "yyx", "yyz", "zxy", "xzy", "yzx", "zyx", "zzy", "xy1"};
const char* const vec3_ext[] = {"xyy", "yxy", "xxz", "yxx", "xy0", "x10", "000", "111", "hhh", "222", "x00", "xyz", "xyz", "xyz", "xyz", "xyz"};
const char* const dual4_std[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz", "xyxy", "xywz", "zxyw", "zwzw", "0000", "hhhh", "1111", "2222"};
const char* const dual4_ext[] = {"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww", "xwzx", "yyyx", "yyyz", "zwzw", "yzxz", "xxyy", "xzww", "xyz1"};
const char* const dual3_std[] = {"xxx", "yyy", "zzz", "www", "xyz", "yzw", "xxy", "xyx", "yyx", "yyz", "zxy", "xzy", "000", "hhh", "111", "222"};
const char* const dual3_ext[] = {"xyy", "yxy", "xxz", "yxx", "xy0", "x10", "xzy", "yzx", "zyx", "zzy", "xy1", "xyz", "xyz", "xyz", "xyz", "xyz"};
const char* const mad2_s0[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzxw", "xyww", "zwxy"};
const char* const mad2_s1[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xyyz", "yyww", "wyzw"};
const char* const mad2_s2[] = {"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xzww", "xxyz", "xyzz"};

struct Opnd {
    Bank bank = Bank::Bad;
    int num = 0;
    Fmt fmt = Fmt::F32;
    Swz swz{{0, 1, 2, 3}};
    bool neg = false, abs = false;
    uint8_t inner = 5, scale = 1; // indexed operands: position of the bank, registers per step
};

int size_of(Fmt f) {
    switch (f) {
    case Fmt::F32: case Fmt::U32: case Fmt::S32: return 4;
    case Fmt::F16: case Fmt::U16: case Fmt::S16: return 2;
    default: return 1;
    }
}
bool is_float(Fmt f) { return f == Fmt::F32 || f == Fmt::F16 || f == Fmt::C10; }

struct Context { bool secondary; };

Opnd finish(Bank bank, int num, bool dbl, int width, bool secondary, bool special) {
    Opnd o;
    o.bank = bank;
    o.num = num;
    if (special) {
        o.bank = (num & 0x40) ? Bank::Global : Bank::Constant;
        o.num = num & 0x3f;
        return o;
    }
    if (bank == Bank::Immediate) return o;
    if (dbl) o.num = (num << 1) & 0xff;
    o.inner = uint8_t(width - 2);
    o.scale = dbl ? 2 : 1;
    const int slots = dbl ? 8 : 4;
    const int limit = (1 << width) - slots;
    if (bank == Bank::Temp && o.num >= limit) {
        o.num -= limit;
        if (dbl) o.num >>= 1;
        o.bank = Bank::Internal;
        return o;
    }
    if (secondary) o.bank = Bank::Secondary;
    return o;
}
Opnd dest_op(int num, int sel, bool ext, bool dbl, int width, bool secondary) {
    static const Bank plain[] = {Bank::Temp, Bank::Output, Bank::Primary, Bank::Indexed1};
    static const Bank extended[] = {Bank::Secondary, Bank::Bad, Bank::Index, Bank::Indexed2};
    if (ext && sel == 2) { Opnd o; o.bank = Bank::Index; o.num = num; return o; }
    return finish(ext ? extended[sel] : plain[sel], num, dbl, width, secondary, ext && sel == 1);
}
Opnd src0_op(int num, int sel, bool ext, bool dbl, int width, bool secondary) {
    static const Bank plain[] = {Bank::Temp, Bank::Primary};
    static const Bank extended[] = {Bank::Output, Bank::Secondary};
    return finish(ext ? extended[sel] : plain[sel], num, dbl, width, secondary, false);
}
Opnd src_op(int num, int sel, bool ext, bool dbl, int width, bool secondary) {
    static const Bank plain[] = {Bank::Temp, Bank::Output, Bank::Primary, Bank::Secondary};
    static const Bank extended[] = {Bank::Indexed1, Bank::Bad, Bank::Immediate, Bank::Indexed2};
    return finish(ext ? extended[sel] : plain[sel], num, dbl, width, secondary, ext && sel == 1);
}

enum class Op {
    Unknown, Nop, End, Emit, Wait, Phase, Kill, Branch, Limm, Smlsi, Smbo, Depth,
    Mad, Mul, Add, Frc, Dsx, Dsy, Min, Max, Dot, Rcp, Rsq, Log, Exp,
    Mov, Cmov, CmovU8, Pack, Test, TestMask, Bit, Imad16, Imad, Imad2, Sop2m, Sample, Load, Store, Dual
};
const char* const op_names[] = {
    "???", "nop", "end", "emit", "wait", "phas", "kill", "br", "limm", "smlsi", "smbo", "depthf",
    "mad", "mul", "add", "frc", "dsx", "dsy", "min", "max", "dp", "rcp", "rsq", "log", "exp",
    "mov", "cmov", "cmovu8", "pck", "tst", "tstmsk", "bit", "imad16", "imad", "imad2", "sop2m", "smp", "ldr", "str", "dual"};

struct Ins {
    uint64_t word = 0;
    Op op = Op::Unknown;
    int pred = 0; // 0 none, 1..4 P0..P3, 5/6/8 !P0/!P1/!P2, 7 PN
    Opnd d, s0, s1, s2;
    int nsrc = 0;
    int mask = 1;
    int dims = 4;          // dot products
    int repeat = 0, repeat_mode = 3;
    int mult[4] = {2, 2, 2, 2}; // s0, s1, s2, dest
    bool end = false;
    int a = 0, b = 0, c = 0; // op specific
    int32_t imm = 0;
    // second half of dual instructions
    Op op2 = Op::Unknown;
    Opnd d2, t[3], u[3];
    int n1 = 0, n2 = 0, mask2 = 0;
};

void mods(Opnd& o, int m) { o.neg = m & 1; o.abs = m & 2; }
int vecpred(int p) { static const int t[] = {0, 1, 2, 3, 5, 6, 8, 7}; return t[p]; }
int shortpred(int p) { static const int t[] = {0, 1, 2, 5}; return t[p]; }
int short_vecpred(int p) { static const int t[] = {0, 1, 5, 7}; return t[p]; } // mad and two operations in one, measured
int fixmask(const Opnd& d, int mask, bool half) {
    if (d.bank == Bank::Internal) return mask;
    if (half) return ((mask & 1) ? 3 : 0) | ((mask & 4) ? 12 : 0);
    return mask & 3;
}
void setfmt(Ins& i, Fmt f) { i.d.fmt = i.s0.fmt = i.s1.fmt = i.s2.fmt = f; }

Ins decode(uint64_t w, bool sec) {
    Ins i;
    i.word = w;
    const int top = bits(w, 59, 5);
    const bool dx = bits(w, 51, 1), x1 = bits(w, 49, 1), x2 = bits(w, 48, 1);
    const int db = bits(w, 32, 2), b1 = bits(w, 30, 2), b2 = bits(w, 28, 2), b0 = bits(w, 34, 1);
    const int n7d = bits(w, 21, 7), n7a = bits(w, 14, 7), n7b = bits(w, 7, 7), n7c = bits(w, 0, 7);
    switch (top) {
    case 0: {
        const bool half = bits(w, 58, 1);
        i.op = Op::Mad;
        i.pred = short_vecpred(bits(w, 56, 2));
        i.d = dest_op(bits(w, 22, 6), db, false, true, 7, sec);
        i.s0 = src0_op(bits(w, 12, 6), b0, false, true, 7, sec);
        i.s1 = src_op(bits(w, 6, 6), b1, x1, true, 7, sec);
        i.s2 = src_op(bits(w, 0, 6), b2, x2, true, 7, sec);
        setfmt(i, half ? Fmt::F16 : Fmt::F32);
        i.s0.swz = sw(mad2_s0[bits(w, 18, 2) | bits(w, 53, 1) << 2]);
        i.s1.swz = sw(mad2_s1[bits(w, 20, 2) | bits(w, 44, 1) << 2]);
        i.s2.swz = sw(mad2_s2[bits(w, 45, 3)]);
        i.s0.abs = bits(w, 50, 1);
        mods(i.s1, bits(w, 37, 2));
        mods(i.s2, bits(w, 35, 2));
        i.mask = fixmask(i.d, bits(w, 39, 4), half);
        i.nsrc = 3;
        break;
    }
    case 1: case 2: {
        static const Op ops[] = {Op::Mul, Op::Add, Op::Frc, Op::Dsx, Op::Dsy, Op::Min, Op::Max, Op::Dot};
        i.op = ops[bits(w, 12, 3)];
        i.pred = vecpred(bits(w, 56, 3));
        i.d = dest_op(bits(w, 22, 6), db, dx, true, 7, sec);
        i.s1 = src_op(bits(w, 6, 6), b1, x1, true, 7, sec);
        i.s2 = src_op(bits(w, 0, 6), b2, x2, true, 7, sec);
        setfmt(i, top == 1 ? Fmt::F32 : Fmt::F16);
        const int s = bits(w, 15, 7) | bits(w, 34, 2) << 7 | bits(w, 50, 1) << 9 | bits(w, 53, 2) << 10;
        for (int k = 0; k < 4; ++k) i.s1.swz.c[k] = uint8_t(s >> (3 * k) & 7);
        i.s2.swz = sw(vec4_std[bits(w, 44, 4)]);
        mods(i.s1, bits(w, 37, 2));
        i.s2.abs = bits(w, 36, 1);
        i.mask = bits(w, 39, 4);
        i.nsrc = 2;
        break;
    }
    case 3: {
        const bool four = bits(w, 52, 1);
        i.pred = vecpred(bits(w, 56, 3));
        i.d = dest_op(bits(w, 22, 6), db, dx, true, 7, sec);
        i.s1 = src_op(bits(w, 0, 6), b1, x1, true, 7, sec);
        i.repeat = bits(w, 44, 2);
        i.repeat_mode = bits(w, 47, 2);
        i.end = bits(w, 50, 1);
        i.mask = bits(w, 39, 4);
        i.s1.neg = bits(w, 38, 1);
        i.s1.abs = bits(w, 37, 1);
        if (bits(w, 53, 1)) {
            i.op = Op::Mad;
            i.nsrc = 3;
            i.mult[3] = 4;
            i.s0.bank = i.s2.bank = Bank::Internal;
            i.s0.num = bits(w, 28, 2);
            i.s2.num = bits(w, 12, 2);
            i.s0.abs = bits(w, 46, 1);
            if (bits(w, 11, 1)) i.op = Op::Unknown; // is no sign of the first operand; meaning not known
            i.s2.neg = bits(w, 36, 1);
            i.s2.abs = bits(w, 35, 1);
            auto pick = [&](int code, bool ext) { return sw(four ? (ext ? vec4_ext : vec4_std)[code] : (ext ? vec3_ext : vec3_std)[code]); };
            i.s0.swz = pick(bits(w, 18, 4), bits(w, 34, 1));
            i.s1.swz = pick(bits(w, 6, 4), bits(w, 10, 1));
            i.s2.swz = pick(bits(w, 14, 4), bits(w, 54, 1));
        } else {
            i.op = Op::Dot;
            i.nsrc = 2;
            i.dims = four ? 4 : 3;
            i.s2.bank = Bank::Internal;
            i.s2.num = bits(w, 28, 2);
            i.s2.abs = bits(w, 46, 1);
            i.s2.swz = sw((four ? vec4_std : vec3_std)[bits(w, 18, 4)]);
            for (int k = 0; k < 4; ++k) i.s1.swz.c[k] = uint8_t(bits(w, 6 + 3 * k, 3));
            i.a = bits(w, 54, 1);
            i.b = bits(w, 34, 3);
        }
        break;
    }
    case 4: case 5: {
        const bool four = bits(w, 59, 1), half = bits(w, 53, 1);
        const Fmt f = half ? Fmt::F16 : Fmt::F32;
        static const Op ops[] = {Op::Mad, Op::Dot, Op::Dot, Op::Mul, Op::Add, Op::Mov, Op::Rsq, Op::Rcp,
                                 Op::Mad, Op::Add, Op::Mul, Op::Frc, Op::Exp, Op::Log, Op::Unknown, Op::Unknown};
        static const int counts[] = {3, 2, 1, 2, 2, 1, 1, 1, 3, 2, 2, 2, 1, 1, 0, 0};
        static const bool vec_in[] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        static const bool vec_out[] = {1, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const int e1 = bits(w, 44, 3) | ((!four && bits(w, 54, 1)) ? 8 : 0);
        const int e2 = bits(w, 18, 3) | bits(w, 43, 1) << 3;
        i.op = Op::Dual;
        i.a = e1;
        i.b = e2;
        i.pred = short_vecpred(bits(w, 56, 2));
        i.op2 = ops[e2];
        i.c = int(ops[e1]);
        i.n1 = counts[e1];
        i.n2 = counts[e2];
        i.dims = four ? 4 : 3;
        const bool prim_unified = bits(w, 42, 1);
        const bool uv = prim_unified ? vec_out[e1] : vec_out[e2];
        Opnd uni = dest_op(bits(w, 21, 7), db, false, uv, uv ? 8 : 7, sec);
        uni.fmt = f;
        Opnd in;
        in.bank = Bank::Internal;
        in.num = bits(w, 28, 2);
        in.fmt = f;
        i.d = prim_unified ? uni : in;
        i.d2 = prim_unified ? in : uni;
        auto auto_mask = [&](int e, const Opnd& d) {
            if (d.bank == Bank::Internal) return four ? 15 : 7;
            return vec_out[e] ? (half ? 15 : 3) : (half ? 3 : 1);
        };
        const int given = bits(w, 7, 3) | ((four && bits(w, 54, 1)) ? 8 : 0);
        i.mask = prim_unified ? auto_mask(e1, i.d) : given;
        i.mask2 = prim_unified ? given : auto_mask(e2, i.d2);
        const int cfg = bits(w, 16, 2);
        // U unified, A/B/C internal operand 0/1/2
        static const char* const lay1[4][4] = {{}, {"U", "A", "B", "C"}, {"UB", "AU", "AB", ""}, {"UBC", "AUC", "ABU", "ABC"}};
        static const char* const lay2[4][4][4] = {
            {}, {{}, {"A", "U", "U", "U"}, {"AB", "UB", "AU", "BU"}, {"ABC", "UBC", "AUC", "AUB"}},
            {{}, {"A", "B", "U", ""}, {"AC", "BC", "CU", ""}, {}},
            {{}, {"A", "B", "C", "U"}, {}, {}}};
        auto build = [&](const char* lay, int e, Opnd* out, int n) {
            for (int k = 0; k < n; ++k) {
                Opnd o;
                const char c = lay && int(std::strlen(lay)) > k ? lay[k] : '?';
                if (c == 'U') {
                    o = src_op(bits(w, 0, 7), b1, false, vec_in[e], vec_in[e] ? 8 : 7, sec);
                    const int code = bits(w, 48, 4);
                    const bool ext = i.n1 < 2 && bits(w, 15, 1);
                    o.swz = sw(four ? (ext ? dual4_ext : dual4_std)[code] : (ext ? dual3_ext : dual3_std)[code]);
                    o.abs = i.n1 < 2 && bits(w, 14, 1);
                    o.neg = bits(w, 47, 1);
                } else if (c == 'A') {
                    o.bank = Bank::Internal; o.num = bits(w, 10, 2);
                    o.swz = sw((four ? dual4_std : dual3_std)[bits(w, 38, 4)]);
                } else if (c == 'B') {
                    o.bank = Bank::Internal; o.num = bits(w, 12, 2);
                    const bool ext = bits(w, 52, 1);
                    const int code = bits(w, 34, 4);
                    o.swz = sw(four ? (ext ? dual4_ext : dual4_std)[code] : (ext ? dual3_ext : dual3_std)[code]);
                    o.neg = bits(w, 58, 1);
                } else if (c == 'C') {
                    o.bank = Bank::Internal; o.num = i.n1 >= 2 ? int(bits(w, 14, 2)) : 2;
                }
                o.fmt = f;
                out[k] = o;
            }
        };
        build(lay1[i.n1][cfg], e1, i.t, i.n1);
        build(i.n2 ? lay2[i.n1][i.n2][cfg] : "", e2, i.u, i.n2);
        break;
    }
    case 6: {
        static const Op ops[] = {Op::Rcp, Op::Rsq, Op::Log, Op::Exp};
        static const Fmt f[] = {Fmt::F32, Fmt::F16, Fmt::C10, Fmt::F32};
        i.op = ops[bits(w, 41, 2)];
        i.pred = bits(w, 56, 3);
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 4);
        i.d = dest_op(n7d, db, dx, true, 8, sec);
        i.s1 = src_op(n7b, b1, x1, true, 8, sec);
        i.d.fmt = f[bits(w, 53, 2)];
        i.s1.fmt = f[bits(w, 39, 2)];
        mods(i.s1, bits(w, 37, 2));
        const uint8_t c = uint8_t(bits(w, 35, 2));
        i.s1.swz = Swz{{c, c, c, c}};
        i.mask = bits(w, 0, 4);
        i.nsrc = 1;
        break;
    }
    case 7: {
        static const Fmt f[] = {Fmt::S8, Fmt::S16, Fmt::S32, Fmt::C10, Fmt::F16, Fmt::F32, Fmt::F32, Fmt::F32};
        const int t = bits(w, 40, 3), mt = bits(w, 46, 2);
        const bool dbl = t >= 3;
        i.op = mt == 0 ? Op::Mov : (mt == 1 ? Op::Cmov : Op::CmovU8);
        i.pred = bits(w, 56, 3);
        i.repeat = bits(w, 44, 2);
        const int width = dbl ? 7 : 6;
        i.d = dest_op(bits(w, 18, 6), db, dx, dbl, width, sec);
        i.s1 = src_op(bits(w, 6, 6), b1, x1, dbl, width, sec);
        const Swz s = dbl ? sw(vec4_std[bits(w, 35, 4)]) : sw("xyzw");
        i.nsrc = 1;
        if (mt) {
            i.s0 = src0_op(bits(w, 12, 6), b0, bits(w, 50, 1), dbl, width, sec);
            i.s2 = src_op(bits(w, 0, 6), b2, x2, dbl, width, sec);
            i.nsrc = 3;
            i.a = bits(w, 54, 1) << 1 | bits(w, 39, 1);
        } else {
            i.end = bits(w, 50, 1);
        }
        setfmt(i, f[t]);
        if (mt == 2) i.s0.fmt = Fmt::U8;
        i.s1.swz = i.s2.swz = s;
        if (bits(w, 53, 1)) i.s0.swz = s;
        i.mask = bits(w, 24, 4);
        if (t == 4 || t == 5) i.mask = fixmask(i.d, i.mask, t == 4);
        else if (!dbl) i.mask = 1;
        if (t != 4 && t != 5) for (int& m : i.mult) m = 1;
        break;
    }
    case 8: {
        static const Fmt f[] = {Fmt::U8, Fmt::S8, Fmt::O8, Fmt::U16, Fmt::S16, Fmt::F16, Fmt::F32, Fmt::C10};
        i.op = Op::Pack;
        i.pred = bits(w, 56, 3);
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 4);
        const Fmt sf = f[bits(w, 41, 3)], df = f[bits(w, 38, 3)];
        i.mask = bits(w, 34, 4);
        i.a = bits(w, 18, 1); // scale
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        const int low = bits(w, 7, 1), raw2 = bits(w, 1, 6);
        i.s1 = is_float(sf) ? src_op(bits(w, 8, 6), b1, x1, true, 7, sec) : src_op(bits(w, 8, 6) << 1 | low, b1, x1, false, 7, sec);
        i.s2 = src_op(raw2, b2, x2, true, 7, sec);
        i.d.fmt = df;
        i.s1.fmt = i.s2.fmt = sf;
        const int c0 = bits(w, 0, 1) | (sf == Fmt::F32 ? low : (raw2 & 1)) << 1;
        i.s1.swz = Swz{{uint8_t(c0), uint8_t(bits(w, 16, 2)), uint8_t(bits(w, 14, 2)), uint8_t(bits(w, 19, 2))}};
        const bool direct = (is_float(sf) && is_float(df)) || (i.a && (sf == Fmt::U8 || df == Fmt::U8));
        if (!direct) {
            const Swz t = i.s1.swz;
            const bool two = sf == Fmt::U8 || df == Fmt::U8;
            int taken = 0;
            for (int k = 0; k < 4; ++k)
                if (i.mask >> k & 1) i.s1.swz.c[k] = (two && i.mask == 15) ? t.c[k % 2] : t.c[taken++];
        }
        // Measured: the first lane of a result in an odd register takes the choice of the second lane.
        else if (df == Fmt::F32 && i.d.bank != Bank::Internal && (n7d & 1)) for (int k = 0; k < 3; ++k) i.s1.swz.c[k] = i.s1.swz.c[k + 1];
        i.mult[0] = 1; i.mult[3] = 1;
        i.mult[1] = i.mult[2] = is_float(sf) ? 2 : 1;
        i.nsrc = sf == Fmt::F32 ? 2 : 1;
        break;
    }
    case 9: case 15: {
        const int sel = bits(w, 18, 2), code = bits(w, 14, 4);
        i.op = top == 9 ? Op::Test : Op::TestMask;
        i.pred = bits(w, 56, 3);
        i.a = sel << 4 | code;
        const bool dbl = sel == 0;
        const int width = dbl ? 8 : 7;
        i.s1 = src_op(n7b, b1, x1, dbl, width, sec);
        i.s2 = src_op(n7c, b2, x2, dbl, width, sec);
        Fmt f = Fmt::U32;
        if (sel == 0) f = bits(w, 47, 1) ? Fmt::F32 : Fmt::F16;
        if (sel == 1) f = code >= 12 ? ((code == 12 || code == 14) ? Fmt::S32 : Fmt::U32) : (code >= 9 ? Fmt::U16 : Fmt::S16);
        if (sel == 2) f = Fmt::U8;
        setfmt(i, f);
        i.s1.neg = bits(w, 50, 1);
        if (dbl && bits(w, 46, 1)) i.s2.swz = sw("xxxx");
        i.nsrc = 2;
        i.b = bits(w, 40, 2) | bits(w, 42, 2) << 2 | bits(w, 39, 1) << 4; // zero, sign, all
        if (top == 9) {
            i.c = bits(w, 36, 3);
            i.d.bank = Bank::Bad;
            i.d.num = bits(w, 34, 2);
            i.mask = int(bits(w, 20, 1)); // the value is written as well
            i.d2 = dest_op(n7d, db, dx, dbl, width, sec);
            i.d2.fmt = f;
        } else {
            i.c = bits(w, 36, 2);
            i.d = dest_op(n7d, db, dx, dbl, width, sec);
            i.d.fmt = f;
        }
        break;
    }
    case 10: case 11: case 12: case 13: {
        i.op = Op::Bit;
        i.pred = bits(w, 56, 3);
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 4);
        i.a = (top - 10) << 1 | bits(w, 35, 1);
        i.b = bits(w, 43, 1) | bits(w, 38, 5) << 1;
        i.c = bits(w, 34, 1);
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        setfmt(i, i.c ? Fmt::U16 : Fmt::U32);
        if (i.s2.bank == Bank::Immediate) i.s2.num |= bits(w, 14, 7) << 7 | bits(w, 36, 2) << 14;
        for (int& m : i.mult) m = 1;
        i.nsrc = 2;
        break;
    }
    case 18: {
        i.op = Op::Sop2m;
        i.pred = shortpred(bits(w, 57, 2));
        i.end = bits(w, 50, 1);
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        setfmt(i, Fmt::U8);
        i.mask = bits(w, 43, 4);
        i.nsrc = 2;
        break;
    }
    case 20: {
        const int mode = bits(w, 42, 2);
        i.op = Op::Imad16;
        i.pred = shortpred(bits(w, 57, 2));
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 3);
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        i.s0 = src0_op(n7a, b0, false, false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        setfmt(i, mode >= 2 ? Fmt::S16 : Fmt::U16);
        if (bits(w, 38, 2)) { i.s1.fmt = mode >= 2 ? Fmt::S8 : Fmt::U8; if (bits(w, 52, 1)) i.s1.swz = sw("yyyy"); }
        if (bits(w, 40, 2)) { i.s2.fmt = mode >= 2 ? Fmt::S8 : Fmt::U8; if (bits(w, 37, 1)) i.s2.swz = sw("yyyy"); }
        i.s2.neg = bits(w, 53, 1);
        i.a = mode;
        i.nsrc = 3;
        break;
    }
    case 21: {
        const bool s = bits(w, 43, 1);
        i.op = Op::Imad;
        i.pred = shortpred(bits(w, 57, 2));
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 3);
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        i.s0 = src0_op(n7a, b0, false, false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        i.d.fmt = s ? Fmt::S32 : Fmt::U32;
        i.s0.fmt = i.s1.fmt = i.s2.fmt = s ? Fmt::S16 : Fmt::U16;
        if (bits(w, 56, 1)) i.s0.swz = sw("yyyy");
        if (bits(w, 53, 1)) i.s1.swz = sw("yyyy");
        if (bits(w, 38, 2) == 2) i.s2.fmt = i.d.fmt;
        else if (bits(w, 52, 1)) i.s2.swz = sw("yyyy");
        for (int& m : i.mult) m = 1;
        i.nsrc = 3;
        break;
    }
    case 26: {
        i.op = Op::Imad2;
        i.pred = bits(w, 56, 3);
        i.end = bits(w, 50, 1);
        i.repeat = bits(w, 44, 3);
        i.a = bits(w, 52, 2);
        i.d = dest_op(n7d, db, dx, false, 7, sec);
        i.s0 = src0_op(n7a, b0, bits(w, 47, 1), false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        setfmt(i, bits(w, 41, 1) ? Fmt::S32 : Fmt::U32);
        i.s1.neg = bits(w, 40, 1);
        i.s2.neg = bits(w, 39, 1);
        for (int& m : i.mult) m = 1;
        i.nsrc = 3;
        break;
    }
    case 28: {
        static const Fmt out[] = {Fmt::U8, Fmt::U8, Fmt::F16, Fmt::F32};
        static const Fmt in[] = {Fmt::F32, Fmt::F16, Fmt::C10, Fmt::F32};
        i.op = Op::Sample;
        i.pred = bits(w, 56, 3);
        i.s0 = src0_op(n7a, b0, bits(w, 50, 1), true, 8, sec);
        i.s1 = src_op(n7b, b1, x1, true, 8, sec);
        i.s2 = src_op(n7c, b2, x2, true, 8, sec);
        i.d.bank = sec ? Bank::Secondary : (bits(w, 39, 1) ? Bank::Primary : Bank::Temp);
        i.d.num = n7d;
        i.d.fmt = out[bits(w, 46, 2)];
        i.s0.fmt = i.s2.fmt = in[bits(w, 35, 2)];
        i.a = bits(w, 42, 2) + 1;
        i.b = bits(w, 40, 2);
        i.c = bits(w, 37, 2);
        i.mask = bits(w, 51, 1) ? 1 : 15; // only as many components as declared
        i.nsrc = 3;
        break;
    }
    case 29: case 30: {
        i.op = top == 29 ? Op::Load : Op::Store;
        i.pred = bits(w, 56, 3);
        static const Fmt f[] = {Fmt::U32, Fmt::U16, Fmt::U8, Fmt::U32};
        i.s0 = src0_op(n7a, b0, bits(w, 50, 1), false, 7, sec);
        i.s1 = src_op(n7b, b1, x1, false, 7, sec);
        i.s2 = src_op(n7c, b2, x2, false, 7, sec);
        setfmt(i, Fmt::U32);
        i.d.bank = sec ? Bank::Secondary : (bits(w, 39, 1) ? Bank::Primary : Bank::Temp);
        i.d.num = n7d;
        i.d.fmt = f[bits(w, 36, 2)];
        i.a = bits(w, 44, 4) + 1;
        i.b = bits(w, 53, 1);
        i.nsrc = 3;
        break;
    }
    case 31: {
        const int cat = bits(w, 52, 2);
        const int sub = bits(w, 56, 3);
        if (sub == 2 && cat == 0 && bits(w, 54, 1)) { i.op = Op::Phase; i.a = bits(w, 40, 3); i.b = bits(w, 45, 1); break; }
        if (cat == 0) {
            if (bits(w, 38, 3) == 5) { i.op = Op::Nop; i.end = bits(w, 50, 1); break; }
            i.op = Op::Branch;
            i.pred = bits(w, 56, 3);
            i.imm = int32_t(bits(w, 0, 20) << 12) >> 12;
            i.a = bits(w, 20, 2);
            i.b = bits(w, 38, 1) | bits(w, 41, 1) << 1;
            break;
        }
        if (sub == 2 && cat == 1) { i.op = Op::Smlsi; break; }
        if (sub == 3 && cat == 1) { i.op = Op::Smbo; break; }
        // The predicate of a kill names the instances that survive.
        if (sub == 1 && cat == 3) { i.op = Op::Kill; i.a = bits(w, 41, 2); break; }
        if (sub == 1 && cat == 2) { i.op = Op::Wait; break; }
        if (sub == 3 && cat == 2) { i.op = Op::Emit; i.end = true; break; }
        if (sub == 4 && cat == 2) {
            i.op = Op::Limm;
            i.end = bits(w, 50, 1);
            i.pred = bits(w, 41, 3);
            i.d = dest_op(n7d, db, dx, false, 7, sec);
            i.d.fmt = Fmt::U32;
            i.imm = int32_t(bits(w, 0, 21) | bits(w, 36, 5) << 21 | bits(w, 44, 6) << 26);
            break;
        }
        if (sub == 3 && cat == 3) {
            i.op = Op::Depth;
            i.end = bits(w, 50, 1);
            i.a = bits(w, 41, 2); // pixels without this predicate are discarded
            i.s0 = src0_op(n7a, b0, dx, false, 7, sec); // measured on the console: counts single registers
            i.s1 = src_op(n7b, b1, x1, false, 7, sec);
            i.s2 = src_op(n7c, b2, x2, false, 7, sec);
            i.nsrc = 3;
        }
        break;
    }
    default: break;
    }
    return i;
}

std::string fmtstr(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}
const char* fmt_name(Fmt f) {
    static const char* const n[] = {"f32", "f16", "c10", "u32", "s32", "u16", "s16", "u8", "s8", "o8"};
    return n[int(f)];
}
std::string show(const Opnd& o, int mask, bool dest) {
    static const char* const banks[] = {"r", "o", "pa", "sa", "i", "c", "g", "#", "idx", "[1]", "[2]", "?"};
    std::string s = banks[int(o.bank)] + std::to_string(o.num);
    if (o.bank == Bank::Constant && !dest) {
        s = "c" + std::to_string(o.num);
        if (o.num < int(const_count)) s += fmtstr("{%g,%g}", as_float(const_lo[o.num]), as_float(const_hi[o.num]));
    }
    if (o.bank == Bank::Indexed1 || o.bank == Bank::Indexed2) {
        static const char* const inner[] = {"r", "o", "pa", "sa"};
        s = fmtstr("%s[idx%d*%d+%d]", inner[o.num >> o.inner & 3], o.bank == Bank::Indexed1 ? 1 : 2, o.scale, o.num & ((1 << o.inner) - 1));
    }
    if (o.bank != Bank::Immediate) {
        s += '.';
        for (int k = 0; k < 4; ++k) s += (mask >> k & 1) ? (dest ? "xyzw"[k] : "xyzw012h"[o.swz.c[k]]) : '_';
    }
    if (o.abs) s = "|" + s + "|";
    if (o.neg) s = "-" + s;
    return s;
}

struct Machine {
    uint32_t temp[128]{}, pa[128]{}, sa[256]{}, out[128]{};
    uint32_t internal[4][4]{};
    int32_t index[2]{};
    bool pred[4]{};
    bool active = true, killed = false, has_depth = false, helper = false;
    float depth = 0;
    size_t pc = 0;
    int inc[4][17]{};
    uint32_t back_face = 0;
    float clip[8]{};         // what dot products gave to the clip planes
    unsigned clip_planes = 0;

    uint32_t* bank(Bank b) {
        switch (b) {
        case Bank::Temp: return temp;
        case Bank::Output: return out;
        case Bank::Primary: return pa;
        case Bank::Secondary: return sa;
        default: return nullptr;
        }
    }
};

struct Runner {
    const Program& program;
    const Inputs& in;
    std::string error;
    std::vector<std::vector<uint8_t>> memory;
    std::map<unsigned, unsigned> sampler_units; // SA register -> unit
    unsigned executed = 0;
    bool each_lane = false, whole_registers = false; // the instruction has a predicate for each lane or register

    void fail(const std::string& s) { if (error.empty()) error = s; }

    void resolve(const Machine& m, Opnd& o, int& offset) {
        if (o.bank == Bank::Indexed1 || o.bank == Bank::Indexed2) {
            const int which = o.bank == Bank::Indexed1 ? 0 : 1;
            static const Bank inner[] = {Bank::Temp, Bank::Output, Bank::Primary, Bank::Secondary};
            const int num = o.num;
            o.bank = inner[num >> o.inner & 3];
            o.num = (num & ((1 << o.inner) - 1)) + m.index[which] * o.scale;
        }
        (void)offset;
    }
    uint32_t raw(Machine& m, Opnd o, int c, int offset) {
        resolve(m, o, offset);
        const int sel = o.swz.c[c];
        if (sel >= 4) {
            static const float fv[] = {0, 1, 2, 0.5f};
            if (o.fmt == Fmt::F16) return float_to_half(fv[sel - 4]);
            return is_float(o.fmt) ? as_bits(fv[sel - 4]) : uint32_t(fv[sel - 4]);
        }
        if (o.bank == Bank::Internal) {
            if ((o.num + offset) > 3) { fail("internal register out of range"); return 0; }
            return m.internal[o.num + offset][sel];
        }
        if (o.bank == Bank::Immediate) {
            // Measured for the short Mad: the number is not converted to a float. The compiler must not use one there.
            if (is_float(o.fmt) && o.num) fail("an immediate number in an instruction with floats");
            return uint32_t(o.num);
        }
        if (o.bank == Bank::Constant) {
            if (o.num >= int(const_count)) { fail("unknown constant"); return 0; }
            if (o.fmt == Fmt::F16) return (sel < 2 ? const_lo : const_hi)[o.num] >> (16 * (sel & 1)) & 0xffff;
            return sel == 1 ? const_hi[o.num] : const_lo[o.num];
        }
        if (o.bank == Bank::Global) {
            if (o.num == 16) return m.back_face;
            fail("unknown global register");
            return 0;
        }
        if (o.bank == Bank::Index) return uint32_t(m.index[(o.num - 1) & 1]);
        uint32_t* r = m.bank(o.bank);
        const int limit = o.bank == Bank::Secondary ? 256 : 128;
        const int size = size_of(o.fmt);
        const int reg = o.num + offset + sel * size / 4;
        if (!r || reg < 0 || reg >= limit) { fail(fmtstr("register out of range (%d)", reg)); return 0; }
        const uint32_t w = r[reg];
        if (size == 4) return w;
        if (size == 2) return w >> (16 * (sel & 1)) & 0xffff;
        return w >> (8 * (sel & 3)) & 0xff;
    }
    float getf(Machine& m, const Opnd& o, int c, int offset = 0) {
        const uint32_t u = raw(m, o, c, offset);
        if (u == 0x7fc0dead || (o.fmt == Fmt::F16 && o.bank != Bank::Internal && (u == 0x7dad || u == 0x7fc0))) unset = true; // 0x7dad: a half without a value
        float f;
        if (o.fmt == Fmt::F16 && o.bank != Bank::Internal) f = half_to_float(uint16_t(u));
        else if (o.fmt == Fmt::F16 && o.bank == Bank::Internal && o.swz.c[c] >= 4) f = half_to_float(uint16_t(u));
        else f = as_float(u);
        if (o.fmt == Fmt::C10) fail("c10 is not modelled");
        if (o.abs) f = std::fabs(f);
        if (o.neg) f = -f;
        return f;
    }
    int64_t geti(Machine& m, const Opnd& o, int c, int offset = 0) {
        uint32_t u = raw(m, o, c, offset);
        int64_t v = u;
        switch (o.fmt) {
        case Fmt::S32: v = int32_t(u); break;
        case Fmt::S16: v = int16_t(u); break;
        case Fmt::S8: v = int8_t(u); break;
        case Fmt::U16: v = u & 0xffff; break;
        case Fmt::U8: v = u & 0xff; break;
        default: break;
        }
        return o.neg ? -v : v;
    }
    void setraw(Machine& m, Opnd o, int c, int offset, uint32_t u) {
        // Measured: every lane has its own predicate. Mad with 16 bits has one bit in its mask for each register, and one predicate, too.
        if (each_lane && !m.pred[whole_registers && o.bank != Bank::Internal ? c & 2 : c]) return;
        resolve(m, o, offset);
        if (o.bank == Bank::Internal) {
            if (o.num + offset > 3) { fail("internal register out of range"); return; }
            m.internal[o.num + offset][c] = u;
            return;
        }
        if (o.bank == Bank::Index) { m.index[(o.num - 1) & 1] = int32_t(u & 0xffff); return; }
        uint32_t* r = m.bank(o.bank);
        const int limit = o.bank == Bank::Secondary ? 256 : 128;
        const int size = size_of(o.fmt);
        const int reg = o.num + offset + c * size / 4;
        if (!r || reg < 0 || reg >= limit) { fail(fmtstr("destination out of range (%d)", reg)); return; }
        if (size == 4) r[reg] = u;
        else if (size == 2) { const int s = 16 * (c & 1); r[reg] = (r[reg] & ~(0xffffu << s)) | (u & 0xffff) << s; }
        else { const int s = 8 * (c & 3); r[reg] = (r[reg] & ~(0xffu << s)) | (u & 0xff) << s; }
    }
    void setf(Machine& m, const Opnd& o, int c, float f, int offset = 0) {
        if (o.fmt == Fmt::F16 && o.bank != Bank::Internal && as_bits(f) == 0x7fc0dead) { setraw(m, o, c, offset, 0x7dad); return; }
        if (std::isnan(f)) special = true;
        if (o.fmt == Fmt::F16 && o.bank != Bank::Internal) setraw(m, o, c, offset, float_to_half(f));
        else setraw(m, o, c, offset, as_bits(f));
    }
    bool passes(const Machine& m, int pred) {
        switch (pred) {
        case 0: return true;
        case 1: case 2: case 3: case 4: return m.pred[pred - 1];
        case 5: return !m.pred[0];
        case 6: return !m.pred[1];
        case 8: return !m.pred[2];
        case 7: return true; // decided for each lane, see setraw
        default: fail("instance predicate is not modelled"); return true;
        }
    }
    int step(const Machine& m, const Ins& i, const Opnd& o, int operand, int k, bool gpi) {
        if (i.repeat_mode == 1 || i.repeat_mode == 2) if (o.bank == Bank::Internal) return k;
        if (gpi) return 0;
        if (i.repeat_mode == 0 || i.repeat_mode == 2) return o.bank == Bank::Internal ? k : k * 4;
        if (i.repeat_mode == 3) {
            const int n = m.inc[operand][k];
            const bool reg = o.bank == Bank::Temp || o.bank == Bank::Output || o.bank == Bank::Primary || o.bank == Bank::Secondary
                || o.bank == Bank::Indexed1 || o.bank == Bank::Indexed2;
            return reg ? n * i.mult[operand] : n;
        }
        return 0;
    }
    float alu(Op op, float a, float b) {
        switch (op) {
        case Op::Mul: return a * b;
        case Op::Add: return a + b;
        case Op::Frc: return a - std::floor(b);
        case Op::Min: return std::fmin(a, b);
        case Op::Max: return std::fmax(a, b);
        case Op::Rcp: return 1.0f / a;
        case Op::Rsq: return 1.0f / std::sqrt(a);
        case Op::Log: return std::log2(a);
        case Op::Exp: return std::isnan(a) ? 1.0f : std::exp2(a);
        default: fail("alu op"); return 0;
        }
    }
    void half_of_dual(Machine& m, Op op, int code, const Opnd* s, int, int mask, int dims, float* r) {
        for (int c = 0; c < 4; ++c) r[c] = 0;
        const bool scalar = code >= 6;
        if (op == Op::Dot) {
            float sum = 0;
            for (int c = 0; c < dims; ++c) sum += getf(m, s[0], c) * getf(m, code == 2 ? s[0] : s[1], c);
            for (float& x : std::initializer_list<std::reference_wrapper<float>>{r[0], r[1], r[2], r[3]}) x = sum;
            return;
        }
        for (int c = 0; c < 4; ++c) {
            if (!scalar && !(mask >> c & 1)) continue;
            const int k = scalar ? 0 : c;
            // Such an instruction always writes whole registers, also words that nobody needs.
            // Without a value they get none; using one is the mistake.
            const bool before = unset;
            struct Mark { bool& u; bool before; float& r; bool vector; ~Mark() { if (vector && u && !before) { u = false; const uint32_t n = 0x7fc0dead; std::memcpy(&r, &n, 4); } } } mark{unset, before, r[c], !scalar};
            const float a = getf(m, s[0], k);
            if (op == Op::Mov) r[c] = a;
            else if (op == Op::Mad) r[c] = a * getf(m, s[1], k) + getf(m, s[2], k);
            else if (op == Op::Mul || op == Op::Add || op == Op::Frc) r[c] = alu(op, a, getf(m, s[1], k));
            else r[c] = alu(op, a, 0);
        }
    }
    double tested = 0;
    bool special = false, unset = false;
    bool compare(Machine& m, const Ins& i, int c) {
        const int zero = i.b & 3, sign = i.b >> 2 & 3, sel = i.a >> 4, code = i.a & 15;
        double v;
        bool negative;
        if (sel == 0) {
            float f;
            if (code == 8) { f = 0; for (int k = 0; k < 4; ++k) f += getf(m, i.s1, k) * getf(m, i.s2, k); }
            else {
                const float a = getf(m, i.s1, c), b = getf(m, i.s2, c);
                switch (code) {
                case 2: f = a + b; break;
                case 0: f = a + b; break;
                case 3: f = a - std::floor(b); break;
                case 4: f = 1 / a; break;
                case 9: f = std::fmin(a, b); break;
                case 10: f = std::fmax(a, b); break;
                case 13: f = a * b; break;
                case 14: f = (std::isinf(a) && a == b) ? 0.0f : a - b; break;
                default: fail("test op"); f = 0;
                }
            }
            v = f;
            negative = std::signbit(f);
        } else {
            const int64_t a = geti(m, i.s1, c), b = geti(m, i.s2, c);
            int64_t r = 0;
            if (sel == 1) {
                switch (code) {
                case 6: case 9: case 12: case 13: r = a + b; break;
                case 7: case 10: case 14: case 15: r = a - b; break;
                case 8: case 11: r = a * b; break;
                default: fail("test op");
                }
            } else if (sel == 3) {
                const uint32_t x = uint32_t(a), y = uint32_t(b);
                uint32_t z = 0;
                switch (code) {
                case 0: z = x & y; break;
                case 1: z = x | y; break;
                case 2: z = x ^ y; break;
                case 3: z = x << (y & 31); break;
                case 4: z = x >> (y & 31); break;
                default: fail("test op");
                }
                r = z;
            } else if (code == 8) r = a - b;
            else fail("test op");
            v = double(r);
            negative = r < 0;
        }
        tested = v;
        // Measured on the console: bit 39 set: both tests must pass, clear: one is enough. A test that is off passes.
        // NaN is not zero, and it is neither negative nor not negative.
        const bool first = zero == 0 || (zero == 1 ? v == 0 : v != 0), second = sign == 0 || (!std::isnan(v) && (sign == 1 ? negative : !negative));
        return i.b >> 4 ? first && second : first || second;
    }
    uint32_t load_word(uint32_t address) {
        const unsigned buffer = address >> 24;
        const uint32_t offset = address & 0xffffff;
        if (buffer < 1 || buffer > memory.size() || offset + 4 > memory[buffer - 1].size()) {
            fail(fmtstr("load outside of the uniform buffers (%08x)", address));
            return 0;
        }
        return rd32(memory[buffer - 1], offset);
    }

    void exec(std::vector<Machine>& quad, unsigned lane, const Ins& i) {
        Machine& m = quad[lane];
        if (!passes(m, i.pred)) return;
        each_lane = i.pred == 7 && i.word >> 59 < 6;
        if (i.pred == 7 && !each_lane) {
            if (i.op != Op::Mov) fail("a predicate for each lane is not modelled here");
            if (!m.pred[0]) return; // measured for a copy of two registers
        }
        whole_registers = i.op == Op::Mad && i.word >> 59 == 0 && i.d.fmt == Fmt::F16;
        if (m.helper && (i.word >> 59) < 30 && (i.word >> 55 & 1)) return; // skipinv
        switch (i.op) {
        case Op::Nop: case Op::Wait: case Op::Emit: case Op::End: return;
        case Op::Phase:
            if (program.phase_count > 1 && program.fragment() && (program.flags & 2) && i.a == 1 && !i.b) { fail("hang: the first phase does not know that pixels run apart"); return; } // seen on the console now and then
            // The compiler does not count on temporaries behind a phase change, so the model destroys them, too. Internal registers do not survive it.
            for (uint32_t& t : m.temp) t = 0x7fc0dead;
            for (auto& r : m.internal) for (uint32_t& t : r) t = 0x7fc0dead;
            return;
        case Op::Kill: m.killed = !passes(m, shortpred(i.a)); return;
        case Op::Branch: return;
        case Op::Limm: setraw(m, i.d, 0, 0, uint32_t(i.imm)); return;
        case Op::Smlsi: {
            const int modes[] = {int(bits(i.word, 34, 1)), int(bits(i.word, 33, 1)), int(bits(i.word, 32, 1)), int(bits(i.word, 35, 1))};
            const int vals[] = {int(bits(i.word, 16, 8)), int(bits(i.word, 8, 8)), int(bits(i.word, 0, 8)), int(bits(i.word, 24, 8))};
            for (int o = 0; o < 4; ++o)
                for (int k = 0; k < 17; ++k)
                    m.inc[o][k] = modes[o] ? (k < 4 ? vals[o] >> (2 * k) & 3 : 0) : k * int(int8_t(vals[o]));
            return;
        }
        case Op::Smbo: fail("smbo"); return;
        case Op::Depth: m.has_depth = true; m.depth = getf(m, i.s0, 0); m.killed = !passes(m, shortpred(i.a)); return;
        case Op::Sample: {
            float coord[3]{}, lod[6]{};
            for (int c = 0; c < i.a; ++c) coord[c] = getf(m, i.s0, c);
            const int extra = i.b == 0 ? 0 : (i.b == 3 ? 2 * i.a : 1);
            for (int c = 0; c < extra && c < 4; ++c) lod[c] = getf(m, i.s2, c);
            if (i.s1.bank != Bank::Secondary || !sampler_units.count(unsigned(i.s1.num))) { fail("unknown sampler register"); return; }
            if (i.c == 1 && i.a == 2 && i.b == 2 && i.d.fmt == Fmt::F32) {
                // Four texels one behind the other, each with all components: (0, 0), (1, 0), (0, 1), (1, 1).
                // Seen on the console, with a linear filter; with a point filter only the first one arrives.
                static const int order[4] = {2, 3, 1, 0};
                for (int k = 0; k < 4; ++k) {
                    const Vec4 t = in.sample(sampler_units[unsigned(i.s1.num)], coord, i.a, 8 + k, lod);
                    for (int p = 0; p < 4; ++p) { Opnd to = i.d; to.num += 4 * order[p]; setf(m, to, k, t.v[p]); }
                }
                return;
            }
            if (i.c) { fail("this form of gather is not modelled"); return; }
            const Vec4 t = in.sample(sampler_units[unsigned(i.s1.num)], coord, i.a, i.b, lod);
            for (int c = 0; c < 4; ++c) {
                if (!(i.mask >> c & 1)) continue;
                if (i.d.fmt == Fmt::U8) setraw(m, i.d, c, 0, uint32_t(std::nearbyint(std::clamp(t.v[c], 0.0f, 1.0f) * 255)));
                else setf(m, i.d, c, t.v[c]);
            }
            return;
        }
        case Op::Load: {
            uint32_t a = raw(m, i.s0, 0, 0);
            const int size = size_of(i.d.fmt);
            if (i.s1.bank == Bank::Immediate) a += uint32_t(i.s1.num * size);
            else a += raw(m, i.s1, 0, 0) - 0x10000;
            if (!i.b) a += 4;
            a += raw(m, i.s2, 0, 0);
            for (int k = 0; k * 4 < i.a * size; ++k) {
                Opnd d = i.d;
                d.fmt = Fmt::U32;
                setraw(m, d, 0, k, load_word(a + uint32_t(4 * k)));
            }
            return;
        }
        case Op::Dual: {
            // Measured: two operations with vectors, two copies or two functions disturb each other.
            const auto unit = [](int code) { return code < 5 ? 0 : code == 5 ? 1 : code == 6 || code == 7 || code >= 12 ? 2 : 3; };
            if (unit(i.a) == unit(i.b) && unit(i.a) != 3) fail("two operations for one unit");
            float a[4], b[4];
            half_of_dual(m, Op(i.c), i.a, i.t, i.n1, i.mask, i.dims, a);
            half_of_dual(m, i.op2, i.b, i.u, i.n2, i.mask2, i.dims, b);
            for (int c = 0; c < 4; ++c) if (i.mask >> c & 1) setf(m, i.d, c, a[c]);
            for (int c = 0; c < 4; ++c) if (i.mask2 >> c & 1) setf(m, i.d2, c, b[c]);
            return;
        }
        case Op::Test:
            if (i.mask && (i.a >> 4) == 0) {
                // Measured: every lane of the pair gets its own result. Not measured: an internal register, where only the tested lane counts.
                const bool inner = i.d2.bank == Bank::Internal;
                const int lanes = inner || i.d2.fmt == Fmt::F16 ? 4 : 2;
                const uint32_t none = 0x7fc0dead;
                float f[4];
                for (int c = 0; c < lanes; ++c) {
                    std::memcpy(&f[c], &none, 4);
                    if (c == (i.c & 3) || inner) continue;
                    // A lane without a value is only a mistake if somebody uses it.
                    const bool before = unset;
                    compare(m, i, c);
                    if (!unset || before) f[c] = float(tested);
                    unset = before;
                }
                m.pred[i.d.num] = compare(m, i, i.c);
                f[i.c & 3] = float(tested);
                for (int c = 0; c < lanes; ++c) if (as_bits(f[c]) == none && inner) setraw(m, i.d2, c, 0, none); else setf(m, i.d2, c, f[c]);
                return;
            }
            m.pred[i.d.num] = compare(m, i, i.c);
            return;
        case Op::TestMask: {
            const int n = i.c == 1 ? 1 : 4;
            bool r[4];
            if (i.c != 2) {
                // Masks of set bits: one byte per channel, or the whole word.
                uint32_t u = 0;
                for (int c = 0; c < n; ++c) if (compare(m, i, c)) u |= i.c == 1 ? 0xffffffffu : 0xffu << (8 * c);
                Opnd d = i.d;
                d.fmt = Fmt::U32;
                setraw(m, d, 0, 0, u);
                return;
            }
            for (int c = 0; c < n; ++c) r[c] = compare(m, i, c);
            for (int c = 0; c < n; ++c) setf(m, i.d, c, r[c] ? 1.0f : 0.0f);
            return;
        }
        default: break;
        }
        int mask = i.mask;
        for (int k = 0; k <= i.repeat; ++k) {
            const bool gpi0 = i.op == Op::Mad && (i.word >> 59) == 3, gpi2 = (i.word >> 59) == 3;
            const int o0 = step(m, i, i.s0, 0, k, gpi0), o1 = step(m, i, i.s1, 1, k, false), o2 = step(m, i, i.s2, 2, k, gpi2);
            const int od = (i.op == Op::Dot) ? 0 : step(m, i, i.d, 3, k, false);
            float f[4]{};
            switch (i.op) {
            case Op::Mad:
                // Measured: this form reads 0 for the third and fourth word of all but internal registers.
                if (bits(i.word, 59, 5) == 0 && i.d.fmt == Fmt::F32) {
                    auto part = [&](const Opnd& o, int c, int at) { return o.bank != Bank::Internal && (o.swz.c[c] == 2 || o.swz.c[c] == 3) ? 0.0f : getf(m, o, c, at); };
                    for (int c = 0; c < 4; ++c) if (mask >> c & 1) f[c] = part(i.s0, c, o0) * part(i.s1, c, o1) + part(i.s2, c, o2);
                    break;
                }
                for (int c = 0; c < 4; ++c) if (mask >> c & 1) {
                    const bool before = unset;
                    f[c] = getf(m, i.s0, c, o0) * getf(m, i.s1, c, o1) + getf(m, i.s2, c, o2);
                    // This form always writes both halves of a word. The other one stays without a value.
                    if (i.d.fmt == Fmt::F16 && i.d.bank != Bank::Internal && unset && !before) { unset = false; f[c] = as_float(0x7fc0dead); }
                }
                break;
            case Op::Mul: case Op::Add: case Op::Frc: case Op::Min: case Op::Max:
                for (int c = 0; c < 4; ++c) if (mask >> c & 1) {
                    // Measured: the second operand has only two words, too, unless it is an internal register.
                    const bool missing = bits(i.word, 59, 5) == 1 && i.s2.fmt == Fmt::F32 && i.s2.bank != Bank::Internal && (i.s2.swz.c[c] == 2 || i.s2.swz.c[c] == 3);
                    f[c] = alu(i.op, getf(m, i.s1, c, o1), missing ? 0.0f : getf(m, i.s2, c, o2));
                }
                break;
            case Op::Dsx: case Op::Dsy: {
                if (quad.size() != 4) { fail("derivative outside of a quad"); return; }
                for (int c = 0; c < 4; ++c) if (mask >> c & 1) {
                    const unsigned lo = i.op == Op::Dsx ? lane & 2u : lane & 1u;
                    const unsigned hi = lo + (i.op == Op::Dsx ? 1 : 2);
                    f[c] = getf(quad[hi], i.s1, c, o1) - getf(quad[lo], i.s1, c, o1);
                }
                break;
            }
            case Op::Dot: {
                float sum = 0;
                for (int c = 0; c < i.dims; ++c) sum += getf(m, i.s1, c, o1) * getf(m, i.s2, c, o2);
                for (float& x : f) x = sum;
                break;
            }
            case Op::Rcp: case Op::Rsq: case Op::Log: case Op::Exp: {
                const float v = alu(i.op, getf(m, i.s1, 0, o1), 0);
                for (float& x : f) x = v;
                break;
            }
            case Op::Mov: case Op::Cmov: case Op::CmovU8: {
                uint32_t u[4]{};
                for (int c = 0; c < 4; ++c) {
                    if (!(mask >> c & 1)) continue;
                    bool take = true;
                    if (i.op != Op::Mov) {
                        double v = is_float(i.s0.fmt) ? double(getf(m, i.s0, c, o0)) : double(geti(m, i.s0, c, o0));
                        take = i.a == 0 ? v == 0 : i.a == 1 ? v != 0 : i.a == 2 ? v < 0 : v <= 0; // measured: -0 is not < 0
                    }
                    const Opnd& s = take ? i.s1 : i.s2;
                    const int off = take ? o1 : o2;
                    if (is_float(i.d.fmt)) {
                        const bool before = unset;
                        f[c] = getf(m, s, c, off);
                        // A copy of a whole word takes a half without a value along. Using it is the mistake.
                        if (i.op == Op::Mov && i.d.fmt == Fmt::F16 && i.d.bank != Bank::Internal && unset && !before) { unset = false; f[c] = as_float(0x7fc0dead); }
                    }
                    else { Opnd t = s; t.fmt = Fmt::U32; u[c] = raw(m, t, c, off); }
                }
                if (!is_float(i.d.fmt)) {
                    Opnd d = i.d;
                    d.fmt = Fmt::U32;
                    setraw(m, d, 0, od, u[0]);
                    continue;
                }
                break;
            }
            case Op::Pack: {
                const Fmt sf = i.s1.fmt, df = i.d.fmt;
                double v[4]{};
                for (int c = 0; c < 4; ++c) {
                    if (!(mask >> c & 1)) continue;
                    if (sf == Fmt::F32) {
                        int sel = i.s1.swz.c[c];
                        const bool second = sel >= 2 && i.s2.bank != Bank::Immediate;
                        Opnd o = second ? i.s2 : i.s1;
                        o.swz = sw("xyzw");
                        v[c] = getf(m, o, second ? sel - 2 : sel, second ? o2 : o1);
                    } else if (is_float(sf)) v[c] = getf(m, i.s1, c, o1);
                    else v[c] = double(geti(m, i.s1, c, o1));
                }
                static const double top[] = {0, 0, 0, 4294967295.0, 2147483647.0, 65535, 32767, 255, 127, 255};
                for (int c = 0; c < 4; ++c) {
                    if (!(mask >> c & 1)) continue;
                    if (is_float(df)) {
                        if (!is_float(sf) && i.a) v[c] /= top[int(sf)];
                        setf(m, i.d, c, float(v[c]), od);
                    } else {
                        double x = v[c];
                        if (is_float(sf)) {
                            const bool s = df == Fmt::S8 || df == Fmt::S16;
                            if (i.a) x = std::nearbyint(std::clamp(x, s ? -1.0 : 0.0, 1.0) * top[int(df)]);
                            else if (x != std::trunc(x)) { fail("a fraction becomes an integer"); return; } // Measured: they are not cut off.
                            else x = std::clamp(x, s ? -top[int(df)] - 1 : 0.0, top[int(df)]);
                        }
                        setraw(m, i.d, c, od, uint32_t(int64_t(x)));
                    }
                }
                // Measured on the console: the other half of a word stays.
                continue;
            }
            case Op::Bit: {
                uint32_t a = raw(m, i.s1, 0, o1), b = raw(m, i.s2, 0, i.s2.bank == Bank::Immediate ? 0 : o2);
                const int rot = i.b >> 1, width = i.c ? 16 : 32;
                if (rot % width) b = b << rot % width | b >> (width - rot % width);
                if (i.b & 1) b = ~b;
                if (i.c) b &= 0xffff;
                uint32_t r = 0;
                switch (i.a) {
                case 0: r = a & b; break;
                case 1: r = a | b; break;
                case 2: case 3: r = a ^ b; break;
                case 4: r = a << (b & 31); break;
                case 6: r = a >> (b & 31); break;
                case 7: r = uint32_t(int32_t(a) >> (b & 31)); break;
                default: fail("bit op");
                }
                setraw(m, i.d, 0, od, r);
                continue;
            }
            case Op::Sop2m:
                // Only the copy form (first source plus zero) is modelled.
                if (i.s2.bank != Bank::Immediate || i.s2.num) { fail("sop2m"); return; }
                for (int c = 0; c < 4; ++c) if (mask >> c & 1) setraw(m, i.d, c, 0, raw(m, i.s1, c, 0));
                continue;
            case Op::Imad16: {
                const int64_t v = geti(m, i.s0, 0, o0) * geti(m, i.s1, 0, o1) + geti(m, i.s2, 0, o2);
                Opnd d = i.d;
                setraw(m, d, 0, od, uint32_t(v));
                continue;
            }
            case Op::Imad:
                setraw(m, i.d, 0, od, uint32_t(geti(m, i.s0, 0, o0) * geti(m, i.s1, 0, o1) + geti(m, i.s2, 0, o2)));
                continue;
            case Op::Imad2: {
                // Measured on the console: one step uses only half of the second factor.
                Opnd factor = i.s1;
                factor.neg = false;
                const uint32_t b = uint32_t(geti(m, factor, 0, o1)), part = i.a ? b & 0xffff0000u : b & 0xffffu;
                const uint32_t product = uint32_t(geti(m, i.s0, 0, o0)) * part;
                setraw(m, i.d, 0, od, (i.s1.neg ? 0u - product : product) + uint32_t(geti(m, i.s2, 0, o2)));
                continue;
            }
            default:
                fail(std::string("instruction is not modelled: ") + disassemble(i.word, false));
                return;
            }
            for (int c = 0; c < 4; ++c) if (mask >> c & 1) setf(m, i.d, c, f[c], od);
            if (i.op == Op::Dot) {
                if (i.a) { m.clip[i.b] = f[0]; m.clip_planes |= 1u << i.b; }
                mask = (mask << 1 | mask >> 3) & 15;
            }
        }
    }

    void execute(std::vector<Machine>& quad, const std::vector<uint64_t>& code, bool secondary) {
        std::vector<Ins> ins;
        std::set<size_t> sampled;
        for (uint64_t w : code) ins.push_back(decode(w, secondary));
        for (Machine& m : quad) {
            m.pc = 0;
            m.active = !code.empty();
            for (auto& o : m.inc) for (int k = 0; k < 17; ++k) o[k] = k;
        }
        for (unsigned guard = 0; guard < 200000 && error.empty(); ++guard) {
            size_t pc = code.size();
            for (Machine& m : quad) if (m.active) pc = std::min(pc, m.pc);
            if (pc >= code.size()) return;
            const Ins& i = ins[pc];
            if (i.op == Op::Unknown) { fail("unknown instruction " + disassemble(i.word, secondary)); return; }
            ++executed;
            // Read everything of a quad before writing (derivatives).
            std::vector<Machine> before;
            const bool derivative = i.op == Op::Dsx || i.op == Op::Dsy;
            if (derivative) before = quad;
            // The hardware waits for all four pixels here.
            if (!secondary && quad.size() == 4 && (derivative || (i.op == Op::Sample && i.b < 2)))
                for (const Machine& m : quad) if (!m.active || m.pc != pc) { fail("hang: not all pixels of a quad reach " + disassemble(i.word, false)); return; }
            if (!secondary && quad.size() == 4 && i.op == Op::Sample && i.b < 2 && (program.flags & 2) && !sampled.insert(pc).second) {
                fail("hang: a loop reads a texture without a level, in a program whose pixels run apart"); // seen on the console
                return;
            }
            bool taken[4]{};
            for (unsigned l = 0; l < quad.size(); ++l) {
                Machine& m = quad[l];
                if (!m.active || m.pc != pc) continue;
                if (derivative) {
                    std::vector<Machine> copy = before;
                    exec(copy, l, i);
                    m = copy[l];
                } else exec(quad, l, i);
                taken[l] = i.op == Op::Branch && passes(m, i.pred);
                m.pc = taken[l] ? size_t(int64_t(pc) + i.imm) : pc + 1;
                if (secondary && i.end) m.active = false;
                if (m.pc >= code.size()) m.active = false;
            }
        }
        fail("program does not end");
    }
};

unsigned type_size(unsigned type) { return type == 0 || type == 3 || type == 4 ? 4 : (type == 7 || type == 8 ? 1 : 2); }

void put_value(std::vector<uint8_t>& mem, size_t offset, unsigned type, float v) {
    if (offset + 4 > mem.size()) mem.resize(offset + 4);
    switch (type) {
    case 0: std::memcpy(&mem[offset], &v, 4); break;
    case 1: { const uint16_t h = float_to_half(v); std::memcpy(&mem[offset], &h, 2); break; }
    case 3: { const uint32_t u = uint32_t(v); std::memcpy(&mem[offset], &u, 4); break; }
    case 4: { const int32_t u = int32_t(v); std::memcpy(&mem[offset], &u, 4); break; }
    case 5: { const uint16_t u = uint16_t(v); std::memcpy(&mem[offset], &u, 2); break; }
    case 6: { const int16_t u = int16_t(v); std::memcpy(&mem[offset], &u, 2); break; }
    case 7: { const uint8_t u = uint8_t(v); mem[offset] = u; break; }
    default: { const int8_t u = int8_t(v); mem[offset] = uint8_t(u); break; }
    }
}

} // namespace

std::string disassemble(uint64_t w, bool secondary) {
    const Ins i = decode(w, secondary);
    static const char* const preds[] = {"", "p0 ", "p1 ", "p2 ", "p3 ", "!p0 ", "!p1 ", "pn ", "!p2 "};
    std::string s = fmtstr("%016llx  %s%s", static_cast<unsigned long long>(w), preds[i.pred], op_names[int(i.op)]);
    const int full = (1 << i.dims) - 1;
    switch (i.op) {
    case Op::Branch: s += fmtstr(" %+d%s%s%s", i.imm, i.a & 1 ? " all" : "", i.a & 2 ? " any" : "", i.b & 2 ? " link" : ""); break;
    case Op::Phase: s += fmtstr(" mode%d wait%d", i.b, i.a); break;
    case Op::Limm: s += " " + show(i.d, 1, true) + fmtstr(" 0x%x (%g)", unsigned(i.imm), as_float(uint32_t(i.imm))); break;
    case Op::Smlsi: s += fmtstr(" modes %x d%d s0 %d s1 %d s2 %d", bits(w, 32, 4), int8_t(bits(w, 24, 8)), int8_t(bits(w, 16, 8)), int8_t(bits(w, 8, 8)), int8_t(bits(w, 0, 8))); break;
    case Op::Depth: s += " " + show(i.s0, 1, false) + " " + show(i.s1, 1, false) + " " + show(i.s2, 1, false); break;
    case Op::Sample: {
        static const char* const lod[] = {"", ".bias", ".lod", ".grad"};
        s += fmtstr("%dd%s.%s.%s drc%u ", i.a, lod[i.b], fmt_name(i.d.fmt), fmt_name(i.s0.fmt), bits(w, 32, 2)) + show(i.d, i.mask, true) + " " + show(i.s0, (1 << i.a) - 1, false) + " " + show(i.s1, 1, false);
        if (i.b) s += " " + show(i.s2, i.b == 3 ? 15 : 1, false);
        break;
    }
    case Op::Load: case Op::Store:
        s += fmtstr(".%s x%d %s", fmt_name(i.d.fmt), i.a, i.b ? "moe " : "") + show(i.d, 1, true) + " [" + show(i.s0, 1, false) + " + " + show(i.s1, 1, false) + " + " + show(i.s2, 1, false) + "]";
        break;
    case Op::Test: {
        static const char* const cmp[4][4] = {{"true", "sign", "nosign", "?"}, {"==0", "<=0", ">=0", "?"}, {"!=0", "<0", ">0", "?"}, {"?", "?", "?", "?"}};
        s += fmtstr(".%s p%d = op%d.%d(", fmt_name(i.s1.fmt), i.d.num, i.a >> 4, i.a & 15) + show(i.s1, 1 << i.c, false) + ", " + show(i.s2, 1 << i.c, false) + ") " + cmp[i.b & 3][i.b >> 2 & 3];
        break;
    }
    case Op::TestMask: s += fmtstr(".%s mode%d op%d.%d z%d s%d ", fmt_name(i.s1.fmt), i.c, i.a >> 4, i.a & 15, i.b & 3, i.b >> 2 & 3) + show(i.d, 15, true) + " " + show(i.s1, 15, false) + " " + show(i.s2, 15, false); break;
    case Op::Dual: {
        auto part = [&](Op op, int code, const Opnd& d, int mask, const Opnd* v, int n) {
            std::string r = std::string(" ") + op_names[int(op)] + (code == 2 ? "(ssq)" : "") + " " + show(d, mask, true);
            for (int k = 0; k < n; ++k) r += " " + show(v[k], code >= 6 ? 1 : (op == Op::Dot ? full : mask), false);
            return r;
        };
        s += std::string(i.t[0].fmt == Fmt::F16 ? ".f16" : ".f32") + part(Op(i.c), i.a, i.d, i.mask, i.t, i.n1) + "  +" + part(i.op2, i.b, i.d2, i.mask2, i.u, i.n2);
        break;
    }
    case Op::Bit: {
        static const char* const n[] = {"and", "or", "xor", "xor", "shl", "rol", "shr", "asr"};
        s += std::string(".") + n[i.a] + (i.c ? "16 " : " ") + show(i.d, 1, true) + " " + show(i.s1, 1, false) + " " + show(i.s2, 1, false) + (i.b & 1 ? " inv" : "") + (i.b >> 1 ? fmtstr(" rot%d", i.b >> 1) : "");
        break;
    }
    case Op::Kill: s += fmtstr(" unless %s sa %u %u", preds[shortpred(i.a)], bits(w, 7, 7), bits(w, 0, 7)); break;
    case Op::Unknown: case Op::Nop: case Op::Emit: case Op::End: case Op::Wait: case Op::Smbo: break;
    default: {
        s += std::string(".") + fmt_name(i.d.fmt);
        if (i.op == Op::Pack) s += std::string(".") + fmt_name(i.s1.fmt) + (i.a ? ".scale" : "");
        const int m = i.op == Op::Dot ? (i.dims == 4 ? 15 : 7) : i.mask;
        s += " " + show(i.d, i.mask, true);
        if (i.op == Op::Cmov || i.op == Op::CmovU8) {
            static const char* const cmp[] = {"==0", "!=0", "<0", "<=0"};
            s += " (" + show(i.s0, m, false) + cmp[i.a] + ") ?";
        } else if (i.nsrc == 3) s += " " + show(i.s0, m, false);
        s += " " + show(i.s1, i.nsrc == 1 && i.op != Op::Pack && i.op != Op::Mov ? 1 : m, false);
        if (i.nsrc >= 2) s += " " + (i.op == Op::Pack ? show(i.s2, 3, false) : show(i.s2, m, false));
        if (i.op == Op::Imad2) s += fmtstr(" sn%d", i.a);
        if (i.a && i.op == Op::Dot) s += fmtstr(" clip%d", i.b);
        break;
    }
    }
    if (i.repeat) s += fmtstr(" rpt%d", i.repeat + 1);
    if (i.repeat && i.repeat_mode != 3) s += fmtstr(" rm%d", i.repeat_mode);
    if (i.end) s += " end";
    if (bits(w, 55, 1) && (w >> 59) < 27) s += " skipinv";
    return s;
}

bool parse(const uint8_t* data, size_t size, Program& p, std::string& error) {
    size_t at = 0;
    while (at + 4 <= size && std::memcmp(data + at, "GXP", 4) != 0) ++at;
    if (at + 0x98 > size) { error = "no GXP program"; return false; }
    p.bytes.assign(data + at, data + size);
    const auto& b = p.bytes;
    p.major = b[4]; p.minor = b[5];
    if (rd32(b, 8) > b.size()) { error = "size field exceeds file"; return false; }
    p.flags = rd32(b, 0x14);
    p.buffer_flags = rd32(b, 0x18);
    p.tex_flags[0] = rd32(b, 0x1c);
    p.tex_flags[1] = rd32(b, 0x20);
    auto rel = [&](size_t f) { return f + rd32(b, f); };
    const unsigned nparam = rd32(b, 0x24);
    const size_t params = rel(0x28), vary = rel(0x2c);
    p.pa_count = rd16(b, 0x30);
    p.sa_count = rd16(b, 0x32);
    p.temp_count = rd16(b, 0x34);
    p.phase_count = rd16(b, 0x3a);
    auto code = [&](size_t offset, unsigned n, std::vector<uint64_t>& out) {
        for (unsigned k = 0; k < n; ++k) out.push_back(rd32(b, offset + 8 * k) | uint64_t(rd32(b, offset + 8 * k + 4)) << 32);
    };
    code(rel(0x40), rd32(b, 0x3c), p.primary);
    code(rel(0x48), rd32(b, 0x44), p.secondary);
    if (vary + 32 <= b.size()) std::memcpy(p.varyings, &b[vary], 32);
    if (p.fragment()) {
        p.output_start = b[vary + 8];
        p.output_type = b[vary + 10];
        p.output_components = b[vary + 11];
        const unsigned n = rd16(b, vary + 12);
        const size_t d = vary + 16 + rd32(b, vary + 16);
        for (unsigned k = 0; k < n; ++k) p.descriptors.push_back({rd32(b, d + 16 * k), rd32(b, d + 16 * k + 4), rd32(b, d + 16 * k + 8), rd32(b, d + 16 * k + 12)});
    } else {
        p.attrib_mask = rd32(b, vary) | uint64_t(rd32(b, vary + 4)) << 32;
        p.vertex_outputs1 = rd32(b, vary + 16);
        p.vertex_outputs2 = rd32(b, vary + 20);
        p.index_offset = int16_t(rd16(b, vary + 28));
        p.instance_offset = int16_t(rd16(b, vary + 30));
    }
    const size_t litbuf = rel(0x68);
    for (unsigned k = 0, n = rd32(b, 0x70); k < n; ++k) { const size_t o = rel(0x74) + 8 * k; p.literals.push_back({rd32(b, o), rd32(b, o + 4)}); }
    for (unsigned k = 0, n = rd32(b, 0x78); k < n; ++k) { const size_t o = rel(0x7c) + 8 * k; p.uniform_buffers.push_back({rd16(b, o), rd16(b, o + 2), rd32(b, o + 4)}); }
    for (unsigned k = 0, n = rd32(b, 0x80); k < n; ++k) { const size_t o = rel(0x84) + 4 * k; p.dependent_samplers.push_back({rd16(b, o), rd16(b, o + 2)}); }
    for (unsigned k = 0, n = rd32(b, 0x90); k < n; ++k) { const size_t o = rel(0x94) + 8 * k; p.containers.push_back({rd16(b, o), rd16(b, o + 2), rd16(b, o + 4), rd16(b, o + 6)}); }
    for (size_t o = litbuf; o + 4 <= size_t(rd32(b, 8)); o += 4) { for (int k = 0; k < 4; ++k) p.literal_buffer.push_back(b[o + k]); }
    for (unsigned k = 0; k < nparam; ++k) {
        const size_t o = params + 16 * k;
        Param q;
        for (size_t c = o + rd32(b, o); c < b.size() && b[c]; ++c) q.name += char(b[c]);
        const unsigned cfg = rd16(b, o + 4);
        q.category = cfg & 15; q.type = cfg >> 4 & 15; q.components = cfg >> 8 & 15; q.container = cfg >> 12;
        q.semantic = b[o + 6]; q.semantic_index = b[o + 7];
        q.array_size = rd32(b, o + 8);
        q.resource = int(rd32(b, o + 12));
        p.params.push_back(q);
    }
    return true;
}

std::string dump(const Program& p) {
    std::string s = fmtstr("gxp %u.%u %s flags %08x buffers %08x tex %08x %08x pa %u sa %u temp %u phases %u\n", p.major, p.minor,
        p.fragment() ? "fragment" : "vertex", p.flags, p.buffer_flags, p.tex_flags[0], p.tex_flags[1], p.pa_count, p.sa_count, p.temp_count, p.phase_count);
    s += "varyings ";
    for (int k = 0; k < 32; ++k) s += fmtstr("%02x%s", p.varyings[k], k % 4 == 3 ? " " : "");
    s += "\n";
    for (auto& d : p.descriptors) s += fmtstr("descriptor %08x %08x %08x %08x\n", d.attribute, d.resource, d.size, d.component);
    for (auto& c : p.containers) s += fmtstr("container %u unknown %u base %u size %u\n", c.index, c.unknown, c.base_sa, c.size);
    for (auto& l : p.literals) s += fmtstr("literal %u %08x (%g)\n", l.reg, l.bits, as_float(l.bits));
    for (auto& u : p.uniform_buffers) s += fmtstr("ubo reside %u base_offset %u base_value %u\n", u.reside, u.base_offset, u.base_value);
    for (auto& d : p.dependent_samplers) s += fmtstr("depsampler %u sa %u\n", d.resource, d.sa);
    for (auto& q : p.params) s += fmtstr("param %s cat %u type %u comps %u container %u sem %u.%u array %u res %d\n", q.name.c_str(), q.category, q.type, q.components, q.container, q.semantic, q.semantic_index, q.array_size, q.resource);
    s += "secondary\n";
    for (uint64_t w : p.secondary) s += "  " + disassemble(w, true) + "\n";
    s += "primary\n";
    int k = 0;
    for (uint64_t w : p.primary) s += fmtstr("%3d ", k++) + disassemble(w, false) + "\n";
    return s;
}

Result run(const Program& p, const Inputs& in) {
    Result result;
    Runner r{p, in, {}, {}, {}, 0};
    const unsigned lanes = p.fragment() ? 4 : 1;
    std::vector<Machine> quad(lanes);
    Machine base;
    for (uint32_t& u : base.sa) u = 0x7fc0dead;
    for (uint32_t& u : base.temp) u = 0x7fc0dead;
    for (uint32_t& u : base.pa) u = 0x7fc0dead;
    for (uint32_t& u : base.out) u = 0x7fc0dead;
    for (auto& g : base.internal) for (uint32_t& u : g) u = 0x7fc0dead;
    base.back_face = in.back_face ? 1 : 0;

    // Uniform memory: buffer n is mapped at (n + 1) << 24; 15 holds literals.
    r.memory.resize(16);
    for (auto& m : r.memory) m.resize(16);
    for (const Param& q : p.params) {
        if (q.category != 1) continue;
        std::vector<uint8_t>& mem = r.memory[q.container];
        const unsigned size = type_size(q.type);
        unsigned stride = q.components * size;
        const unsigned align = q.type <= 1 && q.components > 1 ? 8 : 4;
        if (q.array_size > 1) stride = (stride + align - 1) & ~(align - 1);
        for (unsigned e = 0; e < std::max(1u, q.array_size); ++e)
            for (unsigned c = 0; c < q.components; ++c) put_value(mem, size_t(q.resource) * 4 + e * stride + c * size, q.type, in.value(q, e, c));
    }
    r.memory[15] = p.literal_buffer;
    r.memory[15].resize(r.memory[15].size() + 16);
    unsigned data_base = 0;
    for (const auto& c : p.containers) {
        if (c.index == 19) data_base = c.base_sa;
        if (c.index < 15) {
            const std::vector<uint8_t>& mem = r.memory[c.index];
            for (unsigned k = 0; k < c.size && c.base_sa + k < 256; ++k) base.sa[c.base_sa + k] = rd32(mem, 4 * k);
        }
    }
    for (const auto& l : p.literals) if (data_base + l.reg < 256) base.sa[data_base + l.reg] = l.bits;
    for (const auto& u : p.uniform_buffers) if (data_base + u.base_offset < 256) base.sa[data_base + u.base_offset] = ((u.reside + 1) << 24) + u.base_value;
    for (const auto& d : p.dependent_samplers) if (d.resource % 4 == 0) r.sampler_units[data_base + d.sa] = d.resource / 4;
    for (const Param& q : p.params) if (q.category == 2 && !p.dependent_samplers.empty()) (void)q;

    if (p.fragment()) {
        for (unsigned l = 0; l < lanes; ++l) {
            quad[l] = base;
            unsigned pa = 0;
            for (const auto& d : p.descriptors) {
                const unsigned iterator = d.attribute & 0x40000000 ? 16 : (d.attribute >> 12 & 15);
                const unsigned words = (d.size >> 4 & 3) + 1;
                Vec4 v{};
                const bool has = iterator != 15;
                if (has) {
                    if (words > 1) pa &= ~1u; // measured: only single words may start at an odd register
                    v = in.iterator(iterator, l);
                    const unsigned comps = (d.attribute >> 22 & 3) + 1;
                    Opnd o;
                    o.bank = Bank::Primary;
                    o.num = int(pa);
                    if (d.attribute & 0x20000000) o.fmt = Fmt::F16;
                    else if (d.attribute & 0x10000000) o.fmt = Fmt::U8;
                    for (unsigned c = 0; c < comps; ++c) {
                        if (o.fmt == Fmt::U8) r.setraw(quad[l], o, int(c), 0, uint32_t(std::nearbyint(std::clamp(v.v[c], 0.0f, 1.0f) * 255)));
                        else r.setf(quad[l], o, int(c), v.v[c]);
                    }
                    pa += words;
                }
                if ((d.attribute & 15) != 15) {
                    pa &= ~1u;
                    const Vec4 t0 = in.iterator(d.attribute & 0x400 ? 16 : d.attribute & 15, l);
                    float coord[3] = {t0.v[0], t0.v[1], t0.v[2]};
                    const unsigned mode = d.attribute >> 8 & 3;
                    const int dims = mode == 3 ? 3 : 2;
                    if (mode == 2) { coord[0] /= t0.v[3]; coord[1] /= t0.v[3]; }
                    const Vec4 t = in.sample(d.resource, coord, dims, 0, nullptr);
                    Opnd o;
                    o.bank = Bank::Primary;
                    o.num = int(pa);
                    const unsigned kind = d.component >> 4 & 3;
                    o.fmt = kind == 3 ? Fmt::F32 : kind == 2 ? Fmt::F16 : Fmt::U8;
                    const unsigned texwords = (d.size >> 6 & 3) + 1;
                    for (unsigned c = 0; c < 4 && c * size_of(o.fmt) < texwords * 4; ++c) {
                        if (o.fmt == Fmt::U8) r.setraw(quad[l], o, int(c), 0, uint32_t(std::nearbyint(std::clamp(t.v[c], 0.0f, 1.0f) * 255)));
                        else r.setf(quad[l], o, int(c), t.v[c]);
                    }
                    pa += texwords;
                }
            }
        }
    } else {
        quad[0] = base;
        for (const Param& q : p.params) {
            if (q.category != 0) continue;
            for (unsigned e = 0; e < std::max(1u, q.array_size); ++e)
                for (unsigned c = 0; c < 4; ++c) {
                    const unsigned reg = unsigned(q.resource) + 4 * e + c;
                    if (reg < 128) quad[0].pa[reg] = as_bits(c < q.components ? in.value(q, e, c) : (c == 3 ? 1.0f : 0.0f));
                }
        }
        if (p.flags & 0x20000) quad[0].pa[p.index_offset & 127] = in.index;
        if (p.flags & 0x40000) quad[0].pa[p.instance_offset & 127] = in.instance;
    }

    std::vector<Machine> pre(1, quad[0]);
    r.execute(pre, p.secondary, true);
    for (Machine& m : quad) std::copy(std::begin(pre[0].sa), std::end(pre[0].sa), std::begin(m.sa));
    if (in.helpers)
        for (Machine& m : quad) {
            if (&m == &quad.front()) continue;
            m.helper = true;
            std::fill(std::begin(m.pred), std::end(m.pred), in.helpers == 2);
        }
    r.execute(quad, p.primary, false);
    result.executed = r.executed;
    result.error = r.error;
    Machine& m = quad[0];
    result.killed = m.killed;
    result.has_depth = m.has_depth;
    result.depth = m.depth;
    if (p.fragment()) {
        static const Fmt f[] = {Fmt::F32, Fmt::F16, Fmt::C10, Fmt::U32, Fmt::S32, Fmt::U16, Fmt::S16, Fmt::U8, Fmt::S8};
        Opnd o;
        o.bank = p.flags & 0x40 ? Bank::Output : Bank::Primary;
        o.num = p.flags & 0x40 ? 0 : int(p.output_start);
        o.fmt = f[std::min(8u, p.output_type)];
        std::vector<float> v;
        if (p.output_type == 2) result.error = "c10 output";
        else for (unsigned c = 0; c < p.output_components; ++c) v.push_back(is_float(o.fmt) ? r.getf(m, o, int(c)) : float(r.geti(m, o, int(c))));
        result.values["color"] = v;
    } else {
        unsigned reg = 0;
        auto take = [&](const std::string& name, unsigned n) {
            std::vector<float> v;
            for (unsigned c = 0; c < n; ++c) v.push_back(as_float(m.out[reg++]));
            result.values[name] = v;
        };
        take("position", 4);
        const uint32_t o1 = p.vertex_outputs1;
        if (o1 & 0x800) take("color0", 4);
        if (o1 & 0x400) take("color1", 4);
        if (o1 & 0x200) take("fog", 2);
        for (unsigned t = 0; t < 10; ++t) {
            const unsigned k = p.vertex_outputs2 >> (3 * t) & 7;
            if (!k) continue;
            take("texcoord" + std::to_string(t), k == 7 ? 4 : k == 3 ? 3 : 2);
        }
        if (o1 & 0x100) take("psize", 1);
        // Measured: the hardware clips with the result of a dot product that names the plane, not with the register.
        for (unsigned c = 0; c < 8; ++c) {
            if (!(o1 >> c & 1)) continue;
            const std::string name = "clip" + std::to_string(c);
            take(name, 1);
            if (!(m.clip_planes >> c & 1)) result.error = name + " has no dot product";
            else if (as_bits(result.values[name][0]) != as_bits(m.clip[c])) result.error = name + " is not what the dot product gave";
        }
        if (m.clip_planes & ~(o1 & 255u)) result.error = "a dot product for a clip plane that the program does not have";
        result.values["registers"] = {float(reg)};
    }
    if (result.error.empty()) result.error = r.error;
    result.special = r.special;
    result.unset = r.unset;
    return result;
}

} // namespace vsc::vm
