// The functions of GLSL.std.450.
#include <algorithm>

#include "vita_shaderc/backend/generator.hpp"

namespace vsc::backend {

Vec Generator::polynomial(const Vec& x, std::initializer_list<float> c) {
    Vec r;
    for (float k : c) r = r.empty() ? e.splat(k, x.size()) : e.mad(r, x, e.splat(k, x.size()));
    return r;
}
// cos(2 pi t)
Vec Generator::cos_turns(const Vec& t, const Regs* d) {
    const size_t n = t.size();
    const Vec part = e.alu(Opcode::Frc, t, e.add(t, e.splat(0.5f, n))); // -0.5 to 0.5
    const Vec z = e.sub(e.splat(0.25f, n), magnitude(part));
    return e.mul(z, polynomial(e.mul(z, z), {-15.0946426f, 42.0586939f, -76.7058597f, 81.6052493f, -41.3417022f, 6.28318531f}), d);
}
Vec Generator::cosine(const Vec& x, const Regs* d) { return cos_turns(e.mul(x, e.splat(0.15915494309f, x.size())), d); }
Vec Generator::sine(const Vec& x, const Regs* d) { return cos_turns(e.mad(x, e.splat(0.15915494309f, x.size()), e.splat(-0.25f, x.size())), d); }
// atan(z) for 0 <= z <= 1
Vec Generator::atan_unit(const Vec& z) {
    return e.mul(z, polynomial(e.mul(z, z), {-0.01172120f, 0.05265332f, -0.11643287f, 0.19354346f, -0.33262347f, 0.99997726f}));
}
// acos(|x|)
Vec Generator::acos_abs(const Vec& x) {
    const Vec ax = magnitude(x);
    const Vec p = polynomial(ax, {-0.0187293f, 0.0742610f, -0.2121144f, 1.5707288f});
    // sqrt(1 - |x|); a tiny number keeps the reciprocal of 0 away
    const Vec s = e.alu(Opcode::Max, e.sub(e.splat(1, x.size()), ax), e.splat(1e-20f, x.size()));
    return e.mul(e.sqrt(s), p);
}
Vec Generator::truncate(const Vec& x, const Regs* d) {
    const Vec v = e.floor(magnitude(x));
    return e.select(Test::Lt, x, negate(v), v, d);
}

Src Generator::determinant(const Vec& a, int n) {
    auto two = [&](const Src& p, const Src& q, const Src& r, const Src& s) { return e.mad({p}, {q}, negate(e.mul({r}, {s})))[0]; }; // pq - rs
    if (n == 2) return two(a[0], a[3], a[2], a[1]);
    if (n == 3) {
        const Vec c{two(a[4], a[8], a[5], a[7]), two(a[5], a[6], a[3], a[8]), two(a[3], a[7], a[4], a[6])};
        return e.dot({a[0], a[1], a[2]}, c);
    }
    const Src s0 = two(a[0], a[5], a[4], a[1]), s1 = two(a[0], a[6], a[4], a[2]), s2 = two(a[0], a[7], a[4], a[3]), s3 = two(a[1], a[6], a[5], a[2]),
              s4 = two(a[1], a[7], a[5], a[3]), s5 = two(a[2], a[7], a[6], a[3]);
    const Src c5 = two(a[10], a[15], a[14], a[11]), c4 = two(a[9], a[15], a[13], a[11]), c3 = two(a[9], a[14], a[13], a[10]), c2 = two(a[8], a[15], a[12], a[11]),
              c1 = two(a[8], a[14], a[12], a[10]), c0 = two(a[8], a[13], a[12], a[9]);
    return e.dot({two(s0, c5, s1, c4), s2, s3, two(s5, c0, s4, c1)}, {Src::number(1), c3, c2, Src::number(1)});
}

void Generator::inverse(const Vec& a, int n, const std::vector<int>& lanes, const Regs& d) {
    auto two = [&](const Src& p, const Src& q, const Src& r, const Src& s) { return e.mad({p}, {q}, negate(e.mul({r}, {s})))[0]; };
    auto minus = [](const Src& s) { return negate({s})[0]; };
    Vec adjugate(size_t(n * n));
    auto put = [&](auto g) { for (int l : lanes) adjugate[size_t(l)] = g(l); };
    Src det;
    if (n == 2) {
        det = determinant(a, 2);
        adjugate = {a[3], minus(a[1]), minus(a[2]), a[0]};
    } else if (n == 3) {
        // Rows of the result are cross products of the columns.
        auto cofactor = [&](int k) {
            const int c = k / 3, r = k % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3, r1 = (c + 1) % 3, r2 = (c + 2) % 3;
            return two(a[size_t(c1 * 3 + r1)], a[size_t(c2 * 3 + r2)], a[size_t(c1 * 3 + r2)], a[size_t(c2 * 3 + r1)]);
        };
        for (int k = 0; k < 9; ++k) adjugate[size_t(k)] = cofactor(k);
        det = e.dot({a[0], a[1], a[2]}, {adjugate[0], adjugate[3], adjugate[6]});
    } else {
        const Src s0 = two(a[0], a[5], a[4], a[1]), s1 = two(a[0], a[6], a[4], a[2]), s2 = two(a[0], a[7], a[4], a[3]), s3 = two(a[1], a[6], a[5], a[2]),
                  s4 = two(a[1], a[7], a[5], a[3]), s5 = two(a[2], a[7], a[6], a[3]);
        const Src c5 = two(a[10], a[15], a[14], a[11]), c4 = two(a[9], a[15], a[13], a[11]), c3 = two(a[9], a[14], a[13], a[10]), c2 = two(a[8], a[15], a[12], a[11]),
                  c1 = two(a[8], a[14], a[12], a[10]), c0 = two(a[8], a[13], a[12], a[9]);
        det = e.dot({two(s0, c5, s1, c4), s2, s3, two(s5, c0, s4, c1)}, {Src::number(1), c3, c2, Src::number(1)});
        put([&](int l) {
            // a row of the other half of the matrix and three products of two rows
            const int row = l / 4, from = l % 4;
            const int source = from == 0 ? 4 : from == 1 ? 0 : from == 2 ? 12 : 8;
            const Src* p[4][3] = {{&c5, &c4, &c3}, {&c5, &c2, &c1}, {&c4, &c2, &c0}, {&c3, &c1, &c0}};
            const Src* q[4][3] = {{&s5, &s4, &s3}, {&s5, &s2, &s1}, {&s4, &s2, &s0}, {&s3, &s1, &s0}};
            const auto& t = from < 2 ? p[row] : q[row];
            int k[3], c = 0;
            for (int x = 0; x < 4; ++x) if (x != row) k[c++] = source + x;
            const bool negative = (row + from) & 1;
            // t0 * a0 - t1 * a1 + t2 * a2
            const Src first = two(*t[0], a[size_t(k[0])], *t[1], a[size_t(k[1])]);
            const Src all = e.mad({*t[2]}, {a[size_t(k[2])]}, {first})[0];
            return negative ? minus(all) : all;
        });
    }
    const Src over = rcp({det})[0];
    Vec v;
    for (int l : lanes) v.push_back(adjugate[size_t(l)]);
    e.mul(v, Vec(lanes.size(), over), &d);
}

void Generator::function(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const uint32_t k = i.ops[1];
    auto scale = [&](const Vec& v, const Src& s) { return e.mul(v, Vec(v.size(), s)); };
    auto lanes_of = [&](const Vec& v) { Vec r; for (int l : lanes) r.push_back(v[size_t(l)]); return r; };
    switch (k) {
    case GLSLstd450Length: case GLSLstd450Distance: {
        Vec v = sources(i.ops[2]);
        if (k == GLSLstd450Distance) v = e.sub(v, sources(i.ops[3]));
        if (v.size() == 1) { e.move(d, magnitude(v)); return; }
        const Src s = e.dot(v, v);
        // The square root is 1 / (1 / sqrt(s)), which also works for 0.
        e.sqrt({s}, &d);
        return;
    }
    case GLSLstd450Normalize: {
        const Vec v = sources(i.ops[2]);
        const Src s = e.scalar(Opcode::Rsq, {e.dot(v, v)})[0];
        e.mul(lanes_of(v), Vec(lanes.size(), s), &d);
        return;
    }
    case GLSLstd450Cross: {
        const Vec x = sources(i.ops[2]), y = sources(i.ops[3]);
        Vec a, b, c, g;
        for (int l : lanes) {
            const size_t p = size_t(l + 1) % 3, q = size_t(l + 2) % 3;
            a.push_back(x[p]); b.push_back(y[q]); c.push_back(x[q]); g.push_back(y[p]);
        }
        e.mad(a, b, negate(e.mul(c, g)), &d);
        return;
    }
    case GLSLstd450FaceForward: {
        const Src t = e.dot(sources(i.ops[4]), sources(i.ops[3]));
        const Vec n = sources(i.ops[2], lanes);
        e.select(Test::Lt, Vec(lanes.size(), t), n, negate(n), &d);
        return;
    }
    case GLSLstd450Reflect: {
        const Vec v = sources(i.ops[2]), n = sources(i.ops[3]);
        const Src t = e.mul({e.dot(n, v)}, {Src::number(-2)})[0];
        e.mad(lanes_of(n), Vec(lanes.size(), t), lanes_of(v), &d);
        return;
    }
    case GLSLstd450Refract: {
        const Vec v = sources(i.ops[2]), n = sources(i.ops[3]);
        const Src eta = source(i.ops[4], 0), one = Src::number(1);
        const Src c = e.dot(n, v);
        const Src t = e.mad(negate(e.mul({eta}, {eta})), e.mad(negate({c}), {c}, {one}), {one})[0];
        const Src s = e.mad({eta}, {c}, e.sqrt(magnitude({t})))[0];
        const Vec r = e.mad(lanes_of(n), Vec(lanes.size(), negate({s})[0]), scale(lanes_of(v), eta));
        e.select(Test::Lt, Vec(lanes.size(), t), e.splat(0, lanes.size()), r, &d);
        return;
    }
    case GLSLstd450Determinant: e.move(d, {determinant(sources(i.ops[2]), m.type_of(i.ops[2]).count)}); return;
    case GLSLstd450MatrixInverse: inverse(sources(i.ops[2]), m.type(i.type).count, lanes, d); return;
    case GLSLstd450PackSnorm4x8: case GLSLstd450PackUnorm4x8: case GLSLstd450PackSnorm2x16: case GLSLstd450PackUnorm2x16: case GLSLstd450PackHalf2x16: {
        const bool sign = k == GLSLstd450PackSnorm4x8 || k == GLSLstd450PackSnorm2x16, four = k == GLSLstd450PackSnorm4x8 || k == GLSLstd450PackUnorm4x8;
        const size_t n = four ? 4 : 2;
        Vec v = sources(i.ops[2]);
        if (k != GLSLstd450PackHalf2x16) {
            const float top = four ? (sign ? 127.0f : 255.0f) : (sign ? 32767.0f : 65535.0f);
            v = e.alu(Opcode::Max, e.alu(Opcode::Min, v, e.splat(1, n)), e.splat(sign ? -1.0f : 0.0f, n));
            v = e.floor(e.mad(v, e.splat(top, n), e.splat(0.5f, n)));
        }
        v = e.plain(v);
        const Regs t = e.scratch(1);
        const Part p = k == GLSLstd450PackHalf2x16 ? Part::F16 : four ? (sign ? Part::S8 : Part::U8) : sign ? Part::S16 : Part::U16;
        for (size_t c = 0; c < n; ++c) e.pack(t[0], v[c], p, int(c));
        e.move(d, registers(t));
        return;
    }
    default: break;
    }
    // Functions per component, two at a time to save registers
    for (size_t at = 0; at < lanes.size(); at += 2) {
        const size_t end = std::min(at + 2, lanes.size());
        small_function(i, {lanes.begin() + long(at), lanes.begin() + long(end)}, {d.begin() + long(at), d.begin() + long(end)});
        e.release_scratch();
    }
}

void Generator::small_function(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const size_t n = lanes.size();
    auto a = [&](size_t k) { return sources(i.ops[k + 2], lanes); };
    auto num = [&](float v) { return e.splat(v, n); };
    auto integers = [&](const Vec& x, const Vec& y, bool is_signed, bool smaller, const Regs* to) {
        std::vector<Condition> c;
        for (size_t k = 0; k < n; ++k) {
            Condition t;
            t.kind = Condition::Less;
            t.is_signed = is_signed;
            t.a = x[k];
            t.b = y[k];
            if (x[k].constant && y[k].constant) { t.kind = Condition::Fixed; t.value = is_signed ? int32_t(x[k].bits) < int32_t(y[k].bits) : x[k].bits < y[k].bits; }
            c.push_back(t);
        }
        return smaller ? e.select(c, x, y, to) : e.select(c, y, x, to);
    };
    const Vec x = a(0);
    switch (i.ops[1]) {
    case GLSLstd450Round: e.move(d, e.floor(e.add(x, num(0.5f)))); break;
    case GLSLstd450RoundEven: {
        const Vec t = e.add(x, num(0.5f)), r = e.floor(t), half = e.mul(r, num(0.5f)), odd = e.alu(Opcode::Frc, half, half); // 0 or 0.5
        e.select(Test::Eq, e.sub(t, r), e.mad(odd, num(-2), r), r, &d);
        break;
    }
    case GLSLstd450Trunc: truncate(x, &d); break;
    case GLSLstd450FAbs: e.move(d, magnitude(x)); break;
    case GLSLstd450Floor: e.move(d, e.floor(x)); break;
    case GLSLstd450Ceil: e.alu(Opcode::Frc, num(0), negate(x), &d); break;
    case GLSLstd450Fract: {
        // x - floor(x), as GLSL and SPIR-V define it: 1 for tiny negative numbers
        e.alu(Opcode::Frc, x, e.plain(x), &d);
        break;
    }
    case GLSLstd450FSign: e.select(Test::Lt, x, num(-1), e.select(Test::Lt, negate(x), num(1), num(0)), &d); break;
    case GLSLstd450SSign: case GLSLstd450SAbs:
        for (size_t k = 0; k < n; ++k) {
            const Src s = x[k].constant ? Src::raw(uint32_t(int32_t(x[k].bits) >> 31)) : e.bits(Opcode::Asr, x[k], Src::raw(31));
            if (i.ops[1] == GLSLstd450SAbs) { e.integer_sub(e.bits(Opcode::Xor, x[k], s), s, &d[k]); continue; }
            // -1 for negative numbers, else the sign of -x as a number without sign
            const Src minus = e.integer_sub(Src::raw(0), x[k]);
            e.bits(Opcode::Or, s, e.bits(Opcode::Shr, minus, Src::raw(31)), &d[k]);
        }
        break;
    case GLSLstd450Radians: e.mul(x, num(0.01745329252f), &d); break;
    case GLSLstd450Degrees: e.mul(x, num(57.2957795131f), &d); break;
    case GLSLstd450Sin: sine(x, &d); break;
    case GLSLstd450Cos: cosine(x, &d); break;
    case GLSLstd450Tan: { const Vec c = rcp(cosine(x)); e.mul(sine(x), c, &d); break; }
    case GLSLstd450Asin: { const Vec p = e.sub(num(1.57079632679f), acos_abs(x)); e.select(Test::Lt, x, negate(p), p, &d); break; }
    case GLSLstd450Acos: { const Vec p = acos_abs(x); e.select(Test::Lt, x, e.sub(num(3.14159265359f), p), p, &d); break; }
    case GLSLstd450Atan: {
        const Vec ax = magnitude(x), hi = e.alu(Opcode::Max, ax, num(1)), lo = e.alu(Opcode::Min, ax, num(1));
        Vec r = atan_unit(e.mul(lo, rcp(hi)));
        r = e.select(Test::Lt, e.sub(num(1), ax), e.sub(num(1.57079632679f), r), r);
        e.select(Test::Lt, x, negate(r), r, &d);
        break;
    }
    case GLSLstd450Atan2: {
        const Vec& y = x;
        const Vec z = a(1), az = magnitude(z), ay = magnitude(y);
        const Vec hi = e.alu(Opcode::Max, e.alu(Opcode::Max, az, ay), num(1e-30f)), lo = e.alu(Opcode::Min, az, ay);
        Vec r = atan_unit(e.mul(lo, rcp(hi)));
        r = e.select(Test::Lt, e.sub(az, ay), e.sub(num(1.57079632679f), r), r);
        r = e.select(Test::Lt, z, e.sub(num(3.14159265359f), r), r);
        e.select(Test::Lt, y, negate(r), r, &d);
        break;
    }
    case GLSLstd450Sinh: case GLSLstd450Cosh: case GLSLstd450Tanh: {
        const Vec p = exp2(e.mul(x, num(1.44269504089f))), q = rcp(p);
        if (i.ops[1] == GLSLstd450Cosh) e.mul(e.add(p, q), num(0.5f), &d);
        else if (i.ops[1] == GLSLstd450Sinh) e.mul(e.sub(p, q), num(0.5f), &d);
        else {
            // (1 - r) / (1 + r) with r = exp(-2 |x|) stays in range.
            const Vec r = exp2(e.mul(magnitude(x), num(-2.88539008178f)));
            const Vec t = e.mul(e.sub(num(1), r), rcp(e.add(num(1), r)));
            e.select(Test::Lt, x, negate(t), t, &d);
        }
        break;
    }
    case GLSLstd450Asinh: {
        const Vec ax = magnitude(x), r = e.mul(log2(e.add(ax, e.sqrt(e.mad(x, x, num(1))))), num(0.69314718056f));
        e.select(Test::Lt, x, negate(r), r, &d);
        break;
    }
    case GLSLstd450Acosh: e.mul(log2(e.add(x, e.sqrt(e.mad(x, x, num(-1))))), num(0.69314718056f), &d); break;
    case GLSLstd450Atanh: e.mul(log2(e.mul(e.add(num(1), x), rcp(e.sub(num(1), x)))), num(0.34657359028f), &d); break;
    case GLSLstd450Pow: exp2(e.mul(log2(magnitude(x)), a(1)), &d); break;
    case GLSLstd450Exp: exp2(e.mul(x, num(1.44269504089f)), &d); break;
    case GLSLstd450Log: e.mul(log2(x), num(0.69314718056f), &d); break;
    case GLSLstd450Exp2: exp2(x, &d); break;
    case GLSLstd450Log2: log2(x, &d); break;
    case GLSLstd450Sqrt: e.sqrt(x, &d); break;
    case GLSLstd450InverseSqrt: e.scalar(Opcode::Rsq, x, &d); break;
    case GLSLstd450FMin: case GLSLstd450NMin: e.alu(Opcode::Min, x, a(1), &d); break;
    case GLSLstd450FMax: case GLSLstd450NMax: e.alu(Opcode::Max, x, a(1), &d); break;
    case GLSLstd450FClamp: case GLSLstd450NClamp: e.alu(Opcode::Min, e.alu(Opcode::Max, x, a(1)), a(2), &d); break;
    case GLSLstd450UMin: integers(x, a(1), false, true, &d); break;
    case GLSLstd450SMin: integers(x, a(1), true, true, &d); break;
    case GLSLstd450UMax: integers(x, a(1), false, false, &d); break;
    case GLSLstd450SMax: integers(x, a(1), true, false, &d); break;
    case GLSLstd450UClamp: integers(integers(x, a(1), false, false, nullptr), a(2), false, true, &d); break;
    case GLSLstd450SClamp: integers(integers(x, a(1), true, false, nullptr), a(2), true, true, &d); break;
    case GLSLstd450FMix: { const Vec y = a(1), s = a(2); e.mad(e.sub(y, x), s, x, &d); break; }
    case GLSLstd450Step:
        // The smallest number above 0 as the edge: the test is y <= 0.
        if (std::all_of(x.begin(), x.end(), [](const Src& s) { return s.constant && s.plain() && s.bits == 1; })) { e.select(Test::Le, a(1), num(0), num(1), &d); break; }
        e.select(Test::Le, e.sub(x, a(1)), num(1), num(0), &d); break;
    case GLSLstd450SmoothStep: {
        const Vec y = a(1), z = a(2);
        Vec t = e.mul(e.sub(z, x), rcp(e.sub(y, x)));
        t = e.alu(Opcode::Min, e.alu(Opcode::Max, t, num(0)), num(1));
        e.mul(e.mul(t, t), e.mad(t, num(-2), num(3)), &d);
        break;
    }
    case GLSLstd450Fma: e.mad(x, a(1), a(2), &d); break;
    case GLSLstd450Ldexp: {
        const Vec y = a(1);
        Vec p;
        for (const Src& s : y) p.push_back(e.to_float(s, true));
        e.mul(x, exp2(p), &d);
        break;
    }
    case GLSLstd450UnpackUnorm4x8: case GLSLstd450UnpackSnorm4x8: case GLSLstd450UnpackUnorm2x16: case GLSLstd450UnpackSnorm2x16: case GLSLstd450UnpackHalf2x16: {
        const uint32_t k = i.ops[1];
        const Part p = k == GLSLstd450UnpackUnorm4x8 ? Part::U8 : k == GLSLstd450UnpackSnorm4x8 ? Part::S8 : k == GLSLstd450UnpackUnorm2x16 ? Part::U16
                     : k == GLSLstd450UnpackSnorm2x16 ? Part::S16 : Part::F16;
        const float top = p == Part::U8 ? 255.0f : p == Part::S8 ? 127.0f : p == Part::U16 ? 65535.0f : 32767.0f;
        for (size_t c = 0; c < n; ++c) {
            const Regs one{d[c]};
            if (p == Part::F16) { e.unpack(x[c], p, lanes[c], &d[c]); continue; }
            const Vec v{e.unpack(x[c], p, lanes[c])};
            if (p == Part::U8 || p == Part::U16) e.mul(v, {Src::number(1 / top)}, &one);
            else e.alu(Opcode::Max, e.mul(v, {Src::number(1 / top)}), {Src::number(-1)}, &one);
        }
        break;
    }
    default: throw Error("not supported: function " + std::to_string(i.ops[1]) + " of GLSL.std.450");
    }
}

} // namespace vsc::backend
