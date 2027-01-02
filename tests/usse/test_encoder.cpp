// Every instruction form is encoded, decoded again by the software model and
// executed there on random numbers; the result is compared with plain C++.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <random>
#include <set>

#include "check.hpp"
#include "scene.hpp"
#include "usse_vm.hpp"
#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"
#include "vita_shaderc/usse/scheduler.hpp"

using namespace vsc;
using namespace vsc::usse;
using test::as_bits;
using test::as_float;

namespace {

Reg pa(int n) { return {Bank::Primary, n}; }
Reg temp(int n) { return {Bank::Temp, n}; }
Reg out(int n) { return {Bank::Output, n}; }

Instruction make(Opcode op, Reg d, std::initializer_list<Operand> s, int mask = 1) {
    Instruction i;
    i.op = op;
    i.d = d;
    i.mask = uint8_t(mask);
    int k = 0;
    for (const Operand& o : s) i.s[k++] = o;
    return i;
}

struct Machine {
    vm::Program program;
    std::mt19937 random{7};
    uint32_t in[12];
    Machine() {
        Options vertex;
        vertex.stage = Stage::Vertex;
        const Result r = compile_glsl("#version 450\nlayout(location=0) in vec4 a; layout(location=1) in vec4 b; layout(location=2) in vec4 c;\n"
                                      "void main() { gl_Position = a + b * c; }", vertex);
        std::string e;
        CHECK(r.ok);
        CHECK(vm::parse(r.gxp.data(), r.gxp.size(), program, e));
        program.temp_count = 32;
    }
    void reals() { for (uint32_t& v : in) v = as_bits(float(int(random() % 4001) - 2000) / 256); }
    void words() { for (uint32_t& v : in) v = random() & 0x7fbfffffu; } // no numbers that a float would change
    // Runs the instructions behind o0..o3 = pa0..pa3 and returns the outputs.
    std::vector<uint32_t> run(std::vector<Instruction> body, const std::function<uint64_t(uint64_t)>& change = {}) {
        std::vector<Instruction> c;
        c.push_back(make(Opcode::PhaseLast, {}, {}));
        for (int k = 0; k < 4; ++k) c.push_back(make(Opcode::Mov, out(k), {{pa(k)}}));
        c.insert(c.end(), body.begin(), body.end());
        c.push_back(make(Opcode::Emit, {}, {}));
        finish(c);
        program.primary = encode(c);
        if (change) for (uint64_t& w : program.primary) w = change(w);
        vm::Inputs i;
        i.value = [&](const vm::Param& p, unsigned, unsigned k) { return as_float(in[size_t(p.resource) + k]); };
        const vm::Result r = vm::run(program, i);
        if (!r.error.empty()) test::fail("usse", 0, r.error);
        std::vector<uint32_t> v;
        for (const auto& x : r.values) for (float f : x.second) v.push_back(as_bits(f));
        v.resize(4);
        return v;
    }
};

float apply(const Operand& o, float v) { if (o.abs) v = std::fabs(v); return o.neg ? -v : v; }
int lane(Lanes l, int k) { return l == Lanes::XX ? 0 : l == Lanes::YY ? 1 : l == Lanes::XY ? k : 1 - k; }
void near(const std::string& what, float is, float want) {
    if (std::fabs(is - want) > 1e-5f * std::fmax(1.0f, std::fabs(want))) test::fail("usse", 0, what + ": " + std::to_string(is) + " instead of " + std::to_string(want));
}

} // namespace

TEST(usse, "real numbers in pairs") {
    Machine m;
    const Lanes all[] = {Lanes::XX, Lanes::YY, Lanes::XY, Lanes::YX};
    for (Opcode op : {Opcode::Mad, Opcode::Mul, Opcode::Add, Opcode::Frc, Opcode::Min, Opcode::Max, Opcode::MovPair})
        for (int mask = 1; mask < 4; ++mask)
            for (Lanes la : all) for (Lanes lb : {Lanes::XX, Lanes::YY, Lanes::XY})
                for (int signs = 0; signs < 16; ++signs) {
                    Operand a{pa(4), la}, b{pa(6), lb}, c{pa(10), lb};
                    if (op == Opcode::Mad) { if (la == Lanes::YX) continue; a.abs = signs & 1; b.neg = signs & 2; b.abs = signs & 4; c.neg = signs & 8; }
                    else if (op == Opcode::MovPair) { if (la == Lanes::YX || signs) continue; }
                    else { if (signs & 8) continue; a.neg = signs & 1; a.abs = signs & 2; b.abs = signs & 4; }
                    m.reals();
                    const Instruction i = make(op, out(2), {a, b, c}, mask);
                    const auto r = m.run({i});
                    for (int k = 0; k < 2; ++k) {
                        CHECK_EQUAL(r[size_t(k)], m.in[k]);
                        if (!(mask >> k & 1)) { CHECK_EQUAL(r[size_t(k + 2)], m.in[k + 2]); continue; }
                        const float x = apply(a, as_float(m.in[4 + lane(la, k)])), y = apply(b, as_float(m.in[6 + lane(lb, k)])), z = apply(c, as_float(m.in[10 + lane(lb, k)]));
                        const float want = op == Opcode::Mad ? x * y + z : op == Opcode::Mul ? x * y : op == Opcode::Add ? x + y : op == Opcode::Frc ? x - std::floor(y)
                                         : op == Opcode::Min ? std::fmin(x, y) : op == Opcode::Max ? std::fmax(x, y) : x;
                        near(vm::disassemble(encode(i), false), as_float(r[size_t(k + 2)]), want);
                    }
                }
}

TEST(usse, "one real number") {
    Machine m;
    for (int s = 4; s < 6; ++s) for (int d = 0; d < 4; ++d) for (int neg = 0; neg < 2; ++neg) {
        m.reals();
        m.in[s] &= 0x7fffffff;
        m.in[s] = as_bits(as_float(m.in[s]) + 0.25f);
        const float v = as_float(m.in[s]);
        Operand a{pa(s)};
        near("rsq", as_float(m.run({make(Opcode::Rsq, out(d), {a})})[size_t(d)]), 1 / std::sqrt(v));
        near("log", as_float(m.run({make(Opcode::Log, out(d), {a})})[size_t(d)]), std::log2(v));
        a.neg = neg;
        near("rcp", as_float(m.run({make(Opcode::Rcp, out(d), {a})})[size_t(d)]), 1 / apply(a, v));
        near("exp", as_float(m.run({make(Opcode::Exp, out(d), {a})})[size_t(d)]), std::exp2(apply(a, v)));
    }
}

TEST(usse, "bits and whole numbers") {
    Machine m;
    for (int round = 0; round < 40; ++round) {
        m.words();
        const int d = round & 3, x = 4 + round % 4, y = 8 + round / 4 % 4;
        const uint32_t a = m.in[x], b = m.in[y], c = m.in[9];
        for (Opcode op : {Opcode::And, Opcode::Or, Opcode::Xor, Opcode::Shl, Opcode::Shr, Opcode::Asr}) {
            const bool shift = op >= Opcode::Shl;
            const uint32_t n = uint32_t(round * 1777) & (shift ? 31 : 65535);
            auto want = [&](uint32_t v) {
                return op == Opcode::And ? a & v : op == Opcode::Or ? a | v : op == Opcode::Xor ? a ^ v : op == Opcode::Shl ? a << v : op == Opcode::Shr ? a >> v : uint32_t(int32_t(a) >> v);
            };
            Instruction i = make(op, out(d), {{pa(x)}, {{Bank::Immediate, 0}}});
            i.imm = int(n);
            // The outputs pass through a float, which changes some bit patterns.
            auto same = [&](uint32_t is, uint32_t w) { return is == w || (std::isnan(as_float(w)) && std::isnan(as_float(is))); };
            CHECK(same(m.run({i})[size_t(d)], want(n)));
            if (!shift) CHECK(same(m.run({make(op, out(d), {{pa(x)}, {pa(y)}})})[size_t(d)], want(b)));
        }
        for (int neg = 0; neg < 4; ++neg) {
            Operand p{pa(y)}, q{pa(9)};
            p.neg = neg & 1;
            q.neg = neg & 2;
            const uint32_t low = a * (b & 0xffffu), want = (p.neg ? 0u - low : low) + (q.neg ? 0u - c : c), is = m.run({make(Opcode::Imad, out(d), {{pa(x)}, p, q})})[size_t(d)];
            if (!p.neg) { // both halves
                Instruction first = make(Opcode::Imad, {Bank::Internal, 2}, {{pa(x)}, p, q}), second = make(Opcode::Imad, out(d), {{pa(x)}, p, {{Bank::Internal, 2}}});
                second.imm = 1;
                const uint32_t all = a * b + (q.neg ? 0u - c : c), both = m.run({first, second})[size_t(d)];
                CHECK(both == all || std::isnan(as_float(all)));
            }
            CHECK(is == want || std::isnan(as_float(want)));
        }
        const uint32_t want = (a & 65535) * (b & 65535) + c, is = m.run({make(Opcode::Imad16, out(d), {{pa(x)}, {pa(y)}, {pa(9)}})})[size_t(d)];
        CHECK(is == want || std::isnan(as_float(want)));
    }
}

TEST(usse, "parts of words") {
    Machine m;
    for (int round = 0; round < 60; ++round) {
        m.words();
        const int s = 4 + round % 6, d = round & 3;
        for (Part p : {Part::U8, Part::S8, Part::U16, Part::S16})
            for (int part = 0; part < (p <= Part::S8 ? 4 : 2); ++part) {
                Instruction i = make(Opcode::Unpack, out(d), {{pa(s)}});
                i.part = p;
                i.imm = part;
                const uint32_t w = m.in[s] >> (part * (p <= Part::S8 ? 8 : 16));
                const float want = p == Part::U8 ? float(uint8_t(w)) : p == Part::S8 ? float(int8_t(w)) : p == Part::U16 ? float(uint16_t(w)) : float(int16_t(w));
                CHECK_EQUAL(as_float(m.run({i})[size_t(d)]), want);
            }
    }
}

TEST(usse, "dot products and conditions") {
    Machine m;
    for (int round = 0; round < 60; ++round) {
        m.reals();
        if (round % 5 == 0) m.in[8] = 0;
        for (int dims = 3; dims < 5; ++dims) {
            Instruction load = make(Opcode::LoadInternal, {Bank::Internal, 0}, {{pa(4)}, {pa(6)}}, 15), dot = make(Opcode::Dot, out(round & 3), {{pa(8)}, {{Bank::Internal, 0}}});
            for (int k = 0; k < 4; ++k) load.sel[k] = dot.sel[k] = uint8_t(k);
            dot.dims = dims;
            float want = 0;
            for (int k = 0; k < dims; ++k) want += as_float(m.in[4 + k]) * as_float(m.in[8 + k]);
            near("dot", as_float(m.run({load, dot})[size_t(round & 3)]), want);
        }
        const float v = as_float(m.in[8]);
        for (Test t : {Test::Eq, Test::Ne, Test::Lt, Test::Le}) {
            const bool yes = t == Test::Eq ? v == 0 : t == Test::Ne ? v != 0 : t == Test::Lt ? v < 0 : v <= 0;
            Instruction c = make(Opcode::Cmov, out(2), {{pa(8)}, {pa(4), Lanes::XY}, {pa(6), Lanes::XY}}, 1);
            c.test = t;
            CHECK_EQUAL(m.run({c})[2], m.in[yes ? 4 : 6]);
            // Four numbers with 16 bits, each with a test of its own: 0, -0, a positive and a negative one
            Instruction four = make(Opcode::Cmov, out(2), {{pa(8)}, {pa(4), Lanes::XY}, {pa(6), Lanes::XY}}, 3);
            four.half = true;
            four.test = t;
            Machine n = m;
            n.in[8] = 0x80000000u;
            n.in[9] = 0xbc003c00u;
            const auto pick = [&](int lane) { static const bool taken[4][4] = {{true, true, false, false}, {false, false, true, true}, {false, false, false, true}, {true, true, false, true}}; return taken[int(t)][lane]; };
            const std::vector<uint32_t> got = n.run({four});
            for (int l = 0; l < 4; ++l) CHECK_EQUAL(got[size_t(2 + l / 2)] >> 16 * (l % 2) & 0xffff, n.in[(pick(l) ? 4 : 6) + l / 2] >> 16 * (l % 2) & 0xffff);
            for (int inverted = 0; inverted < 2; ++inverted) for (int predicate : {1, 5}) {
                Instruction q = make(Opcode::Test, {Bank::Predicate, 0}, {{pa(8)}}), mov = make(Opcode::Mov, out(1), {{pa(5)}});
                q.test = t;
                q.inverted = inverted;
                mov.predicate = predicate;
                CHECK_EQUAL(m.run({q, mov})[1], m.in[(yes != bool(inverted)) == (predicate == 1) ? 5 : 1]);
            }
        }
    }
}

// The numbers come from the console.
TEST(usse, "a test writes the whole pair") {
    Machine m;
    const auto is_test = [](uint64_t w) { return w >> 59 == 9 && (w >> 20 & 1); };
    const auto set = [](uint64_t w, int lsb, int count, uint64_t v) { return (w & ~(((uint64_t(1) << count) - 1) << lsb)) | v << lsb; };
    const auto run = [&](int tested, bool half, int operation, bool zero, bool write) {
        for (int k = 0; k < 4; ++k) m.in[k] = 0xfd037e01u;
        Instruction t = make(Opcode::Test, {Bank::Predicate, 0}, {{pa(4)}, {zero ? Reg{Bank::Constant, 0} : pa(4)}}), yes = make(Opcode::Mov, out(3), {{pa(8)}});
        t.test = Test::Ne;
        t.larger = temp(0);
        yes.predicate = 1;
        return m.run({make(Opcode::MovPair, temp(0), {{pa(0), Lanes::XY}}, 3), t, make(Opcode::MovPair, out(0), {{temp(0), Lanes::XY}}, 3), yes}, [&](uint64_t w) {
            if (!is_test(w)) return w;
            w = set(w, 36, 3, uint64_t(tested));
            w = set(w, 14, 4, uint64_t(operation));
            if (!zero) w = set(w, 46, 1, 0); // both operands with all their lanes
            if (half) w = set(w, 47, 1, 0);
            return write ? w : set(w, 20, 1, 0);
        });
    };
    m.in[8] = as_bits(7.0f);
    // With 32 bits: maximum and sum for two lanes, a dot product for both
    m.in[4] = as_bits(1.5f);
    m.in[5] = as_bits(3.5f);
    m.in[6] = m.in[7] = 0;
    for (int tested = 0; tested < 2; ++tested) {
        auto r = run(tested, false, 10, true, true);
        CHECK_EQUAL(as_float(r[0]), 1.5f);
        CHECK_EQUAL(as_float(r[1]), 3.5f);
        CHECK_EQUAL(as_float(r[3]), 7.0f);
        r = run(tested, false, 2, false, true);
        CHECK_EQUAL(as_float(r[0]), 3.0f);
        CHECK_EQUAL(as_float(r[1]), 7.0f);
        r = run(tested, false, 8, false, true);
        CHECK_EQUAL(as_float(r[0]), 14.5f);
        CHECK_EQUAL(as_float(r[1]), 14.5f);
        r = run(tested, false, 10, true, false);
        CHECK(r[0] == 0xfd037e01u && r[1] == 0xfd037e01u);
    }
    // Only the tested lane decides about the predicate.
    m.in[5] = 0;
    CHECK_EQUAL(as_float(run(0, false, 10, true, true)[3]), 7.0f);
    CHECK_EQUAL(run(1, false, 10, true, true)[3], 0xfd037e01u);
    // With 16 bits: 1, 2, 3 and 4
    m.in[4] = 0x40003c00u;
    m.in[5] = 0x44004200u;
    for (int tested = 0; tested < 4; ++tested) {
        auto r = run(tested, true, 10, true, true);
        CHECK(r[0] == 0x40003c00u && r[1] == 0x44004200u);
        r = run(tested, true, 2, false, true);
        CHECK(r[0] == 0x44004000u && r[1] == 0x48004600u);
        r = run(tested, true, 8, false, true);
        CHECK(r[0] == 0x4f804f80u && r[1] == 0x4f804f80u);
    }
}

TEST(usse, "dot products into one lane, and with 1 as the fourth word") {
    Machine m;
    for (int round = 0; round < 60; ++round) {
        m.reals();
        for (int lane = 0; lane < 4; ++lane) for (int one = 0; one < 2; ++one) {
            const int n = round % 3;
            Instruction load = make(Opcode::LoadInternal, {Bank::Internal, n}, {{pa(4)}, {pa(6)}}, 15), dot = make(Opcode::Dot, {Bank::Internal, n}, {{pa(8)}, {{Bank::Internal, n}}}, 1 << lane);
            for (int k = 0; k < 4; ++k) load.sel[k] = dot.sel[k] = uint8_t(k);
            dot.dims = 4;
            dot.one = one;
            float want = 0;
            for (int k = 0; k < 4; ++k) want += (one && k == 3 ? 1.0f : as_float(m.in[4 + k])) * as_float(m.in[8 + k]);
            std::vector<Instruction> c{load, dot};
            for (int k = 0; k < 4; k += 2) {
                c.push_back(make(Opcode::Mul, out(k), {{{Bank::Internal, n}}, {{Bank::Constant, 2}}}, 3));
                c.back().wide = 1;
                for (int l = 0; l < 2; ++l) { c.back().s[0].pick[l] = uint8_t(k + l); c.back().s[1].pick[l] = 1; }
            }
            const std::vector<uint32_t> r = m.run(c);
            for (int k = 0; k < 4; ++k) near("dot into a lane", as_float(r[size_t(k)]), k == lane ? want : as_float(m.in[4 + k])); // the other lanes stay
        }
    }
}

TEST(usse, "shorter chains of dot products have the same results") {
    Machine m;
    size_t before = 0, behind = 0, ones = 0, direct = 0;
    for (int round = 0; round < 1500; ++round) {
        std::vector<Instruction> c;
        for (int k = 0; k < 12; k += 2) c.push_back(make(Opcode::MovPair, temp(k), {{pa(k), Lanes::XY}}, 3));
        auto any = [&] { return temp(int(m.random() % 12)); };
        auto even = [&] { return temp(2 * int(m.random() % 6)); };
        int target = 0;
        for (int k = 0; k < 5; ++k) {
            // A point is loaded, mostly with 1, and some products of it are made.
            const int n = int(m.random() % 3), first = 2 * int(m.random() % 6);
            Instruction load = make(Opcode::LoadInternal, {Bank::Internal, n}, {{temp(first)}, {m.random() % 4 ? Reg{Bank::Constant, 2} : even()}}, 15);
            const uint8_t sel[] = {uint8_t(m.random() % 2), uint8_t(m.random() % 2), uint8_t(m.random() % 4), 3};
            for (int l = 0; l < 4; ++l) load.sel[l] = sel[l];
            if (m.random() % 3 == 0) load.mask = 7;
            c.push_back(load);
            if (load.mask == 15 && m.random() % 2) {
                // Its first three words go to the next point only.
                const int next = int(m.random() % 3);
                for (int p = 0; p < 3; ++p) {
                    Instruction dot = make(Opcode::Dot, temp(12 + p), {{temp(4 * int(m.random() % 3))}, {{Bank::Internal, n}}});
                    for (int l = 0; l < 4; ++l) dot.sel[l] = uint8_t(l);
                    dot.dims = 4;
                    if (p == 2 && m.random() % 3 == 0) { dot = make(Opcode::Mul, temp(14), {{even(), Lanes::XX}, {even(), Lanes::YY}}, 1); }
                    c.push_back(dot);
                }
                load = make(Opcode::LoadInternal, {Bank::Internal, next}, {{temp(12)}, {temp(14)}}, 7);
                for (int l = 0; l < 4; ++l) load.sel[l] = uint8_t(l);
                c.push_back(load);
                Instruction dot = make(Opcode::Dot, any(), {{temp(4 * int(m.random() % 3))}, {{Bank::Internal, next}}});
                for (int l = 0; l < 4; ++l) dot.sel[l] = uint8_t(l);
                dot.dims = 3;
                c.push_back(dot);
                continue;
            }
            const int products = 1 + int(m.random() % 4);
            for (int p = 0; p < products; ++p) {
                Instruction dot = make(Opcode::Dot, any(), {{temp(4 * int(m.random() % 3))}, {{Bank::Internal, n}}});
                for (int l = 0; l < 4; ++l) dot.sel[l] = uint8_t(m.random() % 4);
                dot.dims = load.mask == 7 ? 3 : 3 + int(m.random() % 2);
                c.push_back(dot);
                const unsigned kind = m.random() % 4;
                if (kind == 0 && target < 4) c.push_back(make(Opcode::Or, out(target++), {{dot.d}, {{Bank::Immediate, 0}}}));
                if (kind == 1) c.push_back(make(Opcode::Mad, even(), {{even(), Lanes::XY}, {{dot.d.bank, dot.d.n & ~1}, dot.d.n & 1 ? Lanes::YY : Lanes::XX}, {even(), Lanes::XY}}, 3));
                if (kind == 2) c.push_back(make(Opcode::Mul, even(), {{even(), Lanes::YY}, {even(), Lanes::XX}}, 1 + int(m.random() % 2)));
            }
        }
        while (target < 4) c.push_back(make(Opcode::Or, out(target++), {{any()}, {{Bank::Immediate, 0}}}));
        m.reals();
        std::vector<Instruction> s = c;
        shorten_transforms(s);
        CHECK(s.size() <= c.size());
        before += c.size();
        behind += s.size();
        for (const Instruction& i : s) { ones += i.one; direct += i.op == Opcode::Dot && i.d.bank == Bank::Internal; }
        const std::vector<uint32_t> want = m.run(c), is = m.run(s);
        for (size_t k = 0; k < 4; ++k) CHECK(is[k] == want[k] || as_float(is[k]) == as_float(want[k]) || (std::isnan(as_float(is[k])) && std::isnan(as_float(want[k]))));
        std::vector<Instruction> done = s;
        finish(done);
        CHECK_EQUAL(validate(done), std::string());
    }
    if (behind >= before || ones < 500 || direct < 20) test::fail("usse", 0, std::to_string(before) + " to " + std::to_string(behind) + ", " + std::to_string(ones) + " with 1, " + std::to_string(direct) + " direct");
}

TEST(usse, "every instruction under a condition") {
    Machine m;
    const Operand a{pa(4)}, b{pa(6)}, c{pa(8)};
    std::vector<Instruction> all;
    for (Opcode o : {Opcode::Mul, Opcode::Add, Opcode::Frc, Opcode::Min, Opcode::Max}) all.push_back(make(o, out(0), {a, b}, 3));
    for (Opcode o : {Opcode::Mad, Opcode::Cmov}) all.push_back(make(o, out(0), {a, b, c}, 3));
    all.push_back(all.back());
    all.back().half = true;
    all.back().s[1].lanes = all.back().s[2].lanes = Lanes::XY;
    for (Opcode o : {Opcode::Rcp, Opcode::Rsq, Opcode::Log, Opcode::Exp, Opcode::Mov, Opcode::MovPair}) all.push_back(make(o, out(0), {a}));
    for (Opcode o : {Opcode::And, Opcode::Or, Opcode::Xor, Opcode::Shl, Opcode::Shr, Opcode::Asr}) all.push_back(make(o, out(0), {a, b}));
    for (Opcode o : {Opcode::Imad, Opcode::Imad16}) all.push_back(make(o, out(0), {a, b, c}));
    all.push_back(make(Opcode::Unpack, out(0), {a}));
    all.push_back(make(Opcode::Pack, out(0), {a, b}, 3));
    all.push_back(make(Opcode::PackHalf, out(0), {a, b}, 15));
    for (const Instruction& i : all) {
        m.reals();
        for (int k = 4; k < 10; ++k) m.in[k] = as_bits(std::fabs(as_float(m.in[k])) + 1.0f);
        if (i.op == Opcode::Pack) for (int k = 4; k < 10; ++k) m.in[k] = as_bits(std::floor(as_float(m.in[k]))); // no fractions
        const std::vector<uint32_t> old = m.run({}), now = m.run({i});
        CHECK(old != now);
        for (int yes = 0; yes < 2; ++yes) for (int p : {1, 5}) {
            Instruction t = make(Opcode::TestBits, {Bank::Predicate, 0}, {{{Bank::Immediate, 0}}, {{Bank::Immediate, 0}}}), x = i;
            t.test = Test::Eq;
            t.inverted = !yes;
            x.predicate = p;
            if (p == 5 && i.op == Opcode::Imad16) {
                bool refused = false;
                try { encode(std::vector<Instruction>{x}); } catch (const Error&) { refused = true; }
                CHECK(refused);
                continue;
            }
            CHECK(m.run({t, x}) == ((p == 1) == (yes == 1) ? now : old));
        }
    }
}

TEST(usse, "branches") {
    Machine m;
    m.reals();
    Instruction go = make(Opcode::Branch, {}, {}), label = make(Opcode::Label, {}, {});
    go.imm = label.imm = 3;
    CHECK_EQUAL(m.run({go, make(Opcode::Mov, out(0), {{pa(7)}}), label, make(Opcode::Mov, out(1), {{pa(7)}})})[0], m.in[0]);
    CHECK_EQUAL(m.run({go, make(Opcode::Mov, out(0), {{pa(7)}}), label, make(Opcode::Mov, out(1), {{pa(7)}})})[1], m.in[7]);
    bool refused = false;
    try { encode(std::vector<Instruction>{go}); } catch (const Error&) { refused = true; }
    CHECK(refused);
}

TEST(usse, "operands that do not fit are refused") {
    auto refused = [](const Instruction& i) { try { encode(i); return false; } catch (const Error&) { return true; } };
    CHECK(refused(make(Opcode::Mov, {Bank::Constant, 0}, {{pa(0)}})));
    CHECK(refused(make(Opcode::Mov, out(0), {{pa(200)}})));
    Operand n{pa(4)};
    n.neg = true;
    CHECK(refused(make(Opcode::Mad, out(0), {n, {pa(4)}, {pa(4)}})));
    CHECK(refused(make(Opcode::Mad, out(0), {{{Bank::Secondary, 0}}, {pa(4)}, {pa(4)}})));
    CHECK(refused(make(Opcode::Mad, out(0), {{pa(4)}, {{Bank::Immediate, 5}}, {pa(6)}})));
    for (Opcode o : {Opcode::Mul, Opcode::Add, Opcode::Frc, Opcode::Min, Opcode::Max}) CHECK(refused(make(o, out(0), {{pa(4)}, {{Bank::Immediate, 5}}})));
}

// Random straight programs must give the same result in every allowed order.
TEST(usse, "scheduling keeps the results") {
    Machine m;
    for (int round = 0; round < 200; ++round) {
        std::vector<Instruction> c;
        for (int k = 0; k < 8; k += 2) c.push_back(make(Opcode::MovPair, temp(k), {{pa(4 + k), Lanes::XY}}, 3));
        auto any = [&] { return temp(2 * int(m.random() % 6)); };
        c.push_back(make(Opcode::MovPair, temp(8), {{pa(4), Lanes::XY}}, 3));
        c.push_back(make(Opcode::MovPair, temp(10), {{pa(6), Lanes::XY}}, 3));
        for (int k = 0; k < 25; ++k) {
            const unsigned kind = m.random() % 5;
            if (kind == 4) c.push_back(make(Opcode::Test, {Bank::Predicate, 0}, {{any()}}));
            else {
                c.push_back(make(kind == 0 ? Opcode::Min : kind == 1 ? Opcode::Max : kind == 2 ? Opcode::Add : Opcode::MovPair, any(), {{any(), Lanes::XY}, {any(), Lanes::YY}}, int(1 + m.random() % 3)));
                if (k > 5 && m.random() % 3 == 0) c.back().predicate = 1;
            }
        }
        c.insert(c.begin(), make(Opcode::Test, {Bank::Predicate, 0}, {{pa(8)}}));
        c.push_back(make(Opcode::MovPair, out(0), {{any(), Lanes::XY}}, 3));
        c.push_back(make(Opcode::MovPair, out(2), {{any(), Lanes::XY}}, 3));
        m.reals();
        std::vector<Instruction> s = c;
        schedule(s);
        CHECK_EQUAL(s.size(), c.size());
        CHECK(m.run(s) == m.run(c));
    }
}

TEST(usse, "code without copies has the same results") {
    Machine m;
    size_t before = 0, behind = 0, copies = 0, saved = 0;
    for (int round = 0; round < 3000; ++round) {
        std::vector<Instruction> c;
        for (int k = 0; k < 12; k += 2) c.push_back(make(Opcode::MovPair, temp(k), {{pa(k), Lanes::XY}}, 3));
        auto any = [&] { return temp(int(m.random() % 12)); };
        auto even = [&] { return temp(2 * int(m.random() % 6)); };
        c.push_back(make(Opcode::Test, {Bank::Predicate, 0}, {{pa(8)}}));
        for (int k = 0; k < 20; ++k) {
            switch (m.random() % 8) {
            case 6: c.push_back(make(Opcode::Or, any(), {{any()}, {{Bank::Immediate, 0}}})); break;
            case 7: // only a sign
                c.push_back(make(Opcode::Mul, even(), {{even(), Lanes(m.random() % 3)}, {{Bank::Constant, 2}, Lanes::YY}}, int(1 + m.random() % 3)));
                c.back().s[0].neg = true;
                break;
            case 0: c.push_back(make(Opcode::Add, even(), {{even(), Lanes::XY}, {even(), Lanes::YY}}, int(1 + m.random() % 3))); break;
            case 1: c.push_back(make(Opcode::Max, even(), {{even(), Lanes::XY}, {even(), Lanes::XY}}, 3)); break;
            case 2: c.push_back(make(Opcode::MovPair, even(), {{even(), Lanes(m.random() % 3)}}, int(1 + m.random() % 3))); break;
            case 3: c.push_back(make(Opcode::Mov, any(), {{any()}})); break;
            case 4: c.push_back(make(Opcode::Cmov, even(), {{even()}, {even(), Lanes::XY}, {even(), Lanes::XY}}, int(1 + m.random() % 3))); c.back().test = Test::Lt; break;
            default: c.push_back(make(Opcode::Xor, any(), {{any()}, {any()}})); break;
            }
            if (m.random() % 6 == 0) c.back().predicate = m.random() % 2 ? 1 : 5;
        }
        c.push_back(make(Opcode::MovPair, out(0), {{even(), Lanes::XY}}, 3));
        c.push_back(make(Opcode::MovPair, out(2), {{even(), Lanes::XY}}, 3));
        m.words();
        std::vector<Instruction> s = c;
        simplify(s);
        before += c.size();
        behind += s.size();
        const std::vector<uint32_t> x = m.run(s), y = m.run(c);
        for (size_t k = 0; k < 4; ++k) CHECK(x[k] == y[k] || (std::isnan(as_float(x[k])) && std::isnan(as_float(y[k]))));
        // Two copies or two equal operations for one pair
        c.erase(std::remove_if(c.begin(), c.end(), [](const Instruction& i) { return i.op == Opcode::Xor; }), c.end()); // it makes numbers that are none
        m.reals();
        std::vector<Instruction> pairs = c;
        join_copies(pairs);
        for (const Instruction& i : pairs) { copies += i.op == Opcode::LoadInternal; }
        saved += c.size() - pairs.size();
        CHECK(m.run(pairs) == m.run(c));
    }
    CHECK(behind < before);
    CHECK(copies > 100 && saved > copies + 10);
}

TEST(usse, "alpha from the last step of the colour") {
    Machine m;
    size_t joined = 0;
    std::set<Opcode> seen;
    for (int round = 0; round < 4000; ++round) {
        std::vector<Instruction> c;
        for (int n = 0; n < 3; ++n) {
            c.push_back(make(Opcode::LoadInternal, {Bank::Internal, n}, {{pa(4 * n)}, {pa(4 * n + 2)}}, 7));
            for (int k = 0; k < 4; ++k) c.back().sel[k] = uint8_t(k);
        }
        int last = 0;
        const int steps = 1 + int(m.random() % 4);
        for (int k = 0; k < steps; ++k) {
            const Opcode ops[] = {Opcode::Mad, Opcode::Mul, Opcode::Add, Opcode::Min, Opcode::Max};
            Instruction i = make(ops[m.random() % 5], {Bank::Internal, int(m.random() % 3)}, {}, 7);
            i.wide = 1;
            bool fits = true;
            for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) {
                Operand& o = i.s[s];
                const unsigned kind = m.random() % 4;
                o.r = kind == 3 ? Reg{Bank::Constant, 2} : Reg{Bank::Internal, int(m.random() % 3)};
                for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(kind == 3 ? int(m.random() % 1) + (i.op == Opcode::Min) : kind ? l : 1);
                o.neg = m.random() % 5 == 0;
                o.abs = m.random() % 5 == 0;
                fits = fits && wide_operand(i.op, 1, s, o, 3);
            }
            if (!fits) { --k; continue; }
            c.push_back(i);
            last = i.d.n;
        }
        const int one = int(m.random() % 2), front = int(m.random() % 2);
        Instruction color = make(Opcode::PackHalf, out(0), {{{Bank::Internal, last}}, {{Bank::Immediate, 0}}}, 7), alpha = make(Opcode::PackHalf, out(0), {{{Bank::Constant, 2}}, {{Bank::Constant, 2}}}, 8);
        for (int k = 0; k < 4; ++k) color.sel[k] = uint8_t(std::min(k, 2));
        for (uint8_t& k : alpha.sel) k = uint8_t(one);
        c.push_back(front ? alpha : color);
        c.push_back(front ? color : alpha);
        m.reals();
        std::vector<Instruction> s = c;
        join_alpha(s, [](Reg, float&) { return false; });
        CHECK(s.size() == c.size() || s.size() + 1 == c.size());
        if (s.size() < c.size()) { ++joined; seen.insert(c[c.size() - 3].op); }
        const std::vector<uint32_t> x = m.run(s), y = m.run(c);
        CHECK(x[0] == y[0] && (x[1] & 0x7fffffffu) == (y[1] & 0x7fffffffu)); // the sign of 0 is free
        CHECK_EQUAL(int(x[1] >> 16 & 0x7fff), one ? 0x3c00 : 0);
    }
    CHECK(joined > 500);
    CHECK_EQUAL(seen.size(), size_t(5));
}

TEST(usse, "real numbers with up to four lanes") {
    Machine m;
    std::set<Opcode> seen;
    int fitting = 0;
    for (int round = 0; round < 6000; ++round) {
        const Opcode ops[] = {Opcode::Mad, Opcode::Mul, Opcode::Add, Opcode::Frc, Opcode::Min, Opcode::Max};
        const Opcode op = ops[m.random() % 6];
        const int count = op == Opcode::Mad ? 3 : 2, lanes = 3 + int(m.random() % 2);
        // i1 and i2 hold pa4..pa7 and pa8..pa11
        std::vector<Instruction> c;
        for (int n = 1; n < 3; ++n) {
            c.push_back(make(Opcode::LoadInternal, {Bank::Internal, n}, {{pa(4 * n)}, {pa(4 * n + 2)}}, 15));
            for (int k = 0; k < 4; ++k) c.back().sel[k] = uint8_t(k);
        }
        Instruction i = make(op, {Bank::Internal, 0}, {}, (1 << lanes) - 1);
        i.wide = op == Opcode::Mad ? 1 + int(m.random() % 2) : 1;
        int base[3] = {};
        bool fits = true;
        for (int s = 0; s < count; ++s) {
            Operand& o = i.s[s];
            const int n = 1 + int(m.random() % 2);
            base[s] = 4 * n;
            o.r = m.random() % 2 ? Reg{Bank::Internal, n} : pa(4 * n);
            const unsigned kind = m.random() % 3;
            for (int l = 0; l < 4; ++l) o.pick[l] = uint8_t(kind == 0 ? l : kind == 1 ? n : m.random() % 4);
            o.neg = m.random() % 4 == 0;
            o.abs = m.random() % 4 == 0;
            fits = fits && wide_operand(op, i.wide, s, o, lanes);
        }
        if (!fits) {
            bool refused = false;
            try { encode(i); } catch (const Error&) { refused = true; }
            CHECK(refused);
            continue;
        }
        ++fitting;
        seen.insert(op);
        c.push_back(i);
        for (int k = 0; k < 2; ++k) {
            c.push_back(make(Opcode::Mul, out(2 * k), {{{Bank::Internal, 0}}, {{Bank::Constant, 2}}}, k && lanes == 3 ? 1 : 3));
            c.back().wide = 1;
            for (int l = 0; l < 2; ++l) { c.back().s[0].pick[l] = uint8_t(2 * k + l); c.back().s[1].pick[l] = 1; }
        }
        m.reals();
        const std::vector<uint32_t> r = m.run(c);
        for (int l = 0; l < lanes; ++l) {
            float v[3] = {};
            for (int s = 0; s < count; ++s) v[s] = apply(i.s[s], as_float(m.in[base[s] + i.s[s].pick[l]]));
            const float want = op == Opcode::Mad ? v[0] * v[1] + v[2] : op == Opcode::Mul ? v[0] * v[1] : op == Opcode::Add ? v[0] + v[1] : op == Opcode::Frc ? v[0] - std::floor(v[1])
                             : op == Opcode::Min ? std::fmin(v[0], v[1]) : std::fmax(v[0], v[1]);
            near(vm::disassemble(encode(i), false), as_float(r[size_t(l)]), want);
        }
    }
    CHECK_EQUAL(seen.size(), size_t(6));
    CHECK(fitting > 500);
}

TEST(usse, "joined instructions have the same results") {
    Machine m;
    size_t before = 0, behind = 0, wide = 0;
    for (int round = 0; round < 1500; ++round) {
        std::vector<Instruction> c;
        for (int k = 0; k < 12; k += 2) c.push_back(make(Opcode::MovPair, temp(k), {{pa(k), Lanes::XY}}, 3));
        auto even = [&] { return temp(2 * int(m.random() % 6)); };
        const Opcode ops[] = {Opcode::Mad, Opcode::Mul, Opcode::Add, Opcode::Min, Opcode::Max, Opcode::Frc};
        Reg last = temp(0); // chains are where the pass pays
        for (int k = 0; k < 12; ++k) {
            const unsigned kind = m.random() % (round % 2 ? 12 : 40);
            if (kind == 0) c.push_back(make(Opcode::Test, {Bank::Predicate, 0}, {{even()}}));
            else if (kind == 1) c.push_back(make(Opcode::Mov, even(), {{even()}}));
            else if (kind == 2) {
                c.push_back(make(Opcode::PackHalf, even(), {{even()}, {even()}}, 15));
                for (int l = 0; l < 4; ++l) c.back().sel[l] = uint8_t(m.random() % 4);
            } else if (kind == 5 && round % 3 == 0) {
                c.push_back(make(Opcode::Rsq, even(), {{even()}}));
            } else if (kind < 5) {
                Instruction load = make(Opcode::LoadInternal, {Bank::Internal, 0}, {{even()}, {even()}}, 15), dot = make(Opcode::Dot, even(), {{temp(4 * int(m.random() % 3))}, {{Bank::Internal, 0}}});
                for (int l = 0; l < 4; ++l) { load.sel[l] = uint8_t(m.random() % 4); dot.sel[l] = uint8_t(m.random() % 4); }
                dot.dims = 3 + int(m.random() % 2);
                c.push_back(load);
                c.push_back(dot);
            } else {
                // Two halves of a vector with four numbers, mostly in order
                const Opcode op = ops[m.random() % 6];
                const bool neg = m.random() % 4 == 0, tidy = m.random() % 4 != 0;
                const Reg to = temp(4 * int(m.random() % 3)), from[3] = {m.random() % 5 ? last : temp(4 * int(m.random() % 3)), temp(4 * int(m.random() % 3)), temp(4 * int(m.random() % 3))};
                last = to;
                for (int half = 0; half < 2; ++half) {
                    Instruction i = make(op, tidy ? temp(to.n + 2 * half) : even(), {}, half && m.random() % 8 == 0 ? 1 : 3);
                    for (int s = 0; s < (op == Opcode::Mad ? 3 : 2); ++s) i.s[s] = {tidy ? temp(from[s].n + 2 * half) : even(), m.random() % 8 ? Lanes::XY : Lanes::YY};
                    // Numbers in some lanes
                    if (round % 3 && m.random() % 4 == 0) {
                        const int entry[] = {0, 1, 2, 4, 12};
                        i.s[1] = {{Bank::Constant, 2 * entry[m.random() % 5]}, Lanes(m.random() % 3)};
                    }
                    i.s[op == Opcode::Mad ? 1 : 0].neg = neg;
                    c.push_back(i);
                }
            }
            if (kind == 1 && m.random() % 2) c.back().predicate = 1;
        }
        c.insert(c.begin(), make(Opcode::Test, {Bank::Predicate, 0}, {{pa(8)}}));
        c.push_back(make(Opcode::MovPair, out(0), {{even(), Lanes::XY}}, 3));
        c.push_back(make(Opcode::MovPair, out(2), {{even(), Lanes::XY}}, 3));
        m.reals();
        std::vector<Instruction> s = c;
        widen(s);
        CHECK(s.size() <= c.size());
        before += c.size();
        behind += s.size();
        for (const Instruction& i : s) wide += i.wide && i.d.bank == Bank::Internal;
        const std::vector<uint32_t> want = m.run(c);
        for (int order = 0; order < 2; ++order) {
            if (order) schedule(s);
            std::vector<Instruction> done = s;
            finish(done);
            CHECK_EQUAL(validate(done), std::string());
            const std::vector<uint32_t> is = m.run(s);
            // b - a in place of a - b may give 0 another sign.
            for (size_t k = 0; k < 4; ++k) CHECK(as_float(is[k]) == as_float(want[k]) || (std::isnan(as_float(is[k])) && std::isnan(as_float(want[k]))));
        }
    }
    CHECK(behind < before);
    if (wide < 500) test::fail("usse", 0, "only " + std::to_string(wide) + " wide instructions, " + std::to_string(before) + " to " + std::to_string(behind));
}

TEST(usse, "a second + 0 goes, the first one stays") {
    const Operand zero{{Bank::Constant, 0}, Lanes::XX};
    Operand minus{pa(0), Lanes::XY};
    minus.neg = true;
    const Instruction first = make(Opcode::Add, temp(0), {minus, zero}, 3), second = make(Opcode::Add, temp(2), {{temp(0), Lanes::XY}, zero}, 3);
    const Instruction show = make(Opcode::MovPair, out(0), {{temp(2), Lanes::XY}}, 3);
    std::vector<Instruction> c{first, second, show};
    simplify(c);
    CHECK_EQUAL(c.size(), size_t(2));
    CHECK(c[0].op == Opcode::Add && c[0].d == temp(2) && c[0].s[0].neg);
    Machine m;
    for (uint32_t& v : m.in) v = 0;
    CHECK_EQUAL(m.run(c)[0], 0u); // not -0
    std::vector<Instruction> maybe{first, second, show};
    maybe[0].predicate = 1; // may not have run
    simplify(maybe);
    CHECK_EQUAL(maybe.size(), size_t(3));
}

TEST(usse, "helper pixels run what decides about branches") {
    Instruction label = make(Opcode::Label, {}, {}), branch = make(Opcode::Branch, {}, {});
    label.imm = branch.imm = 1;
    branch.predicate = 1;
    std::vector<Instruction> c{label, make(Opcode::Mov, temp(0), {{pa(0)}}), make(Opcode::Mov, temp(1), {{pa(1)}}), make(Opcode::Mov, temp(2), {{temp(1)}}),
                               make(Opcode::Test, {Bank::Predicate, 0}, {{temp(2)}}), branch, make(Opcode::Mov, temp(2), {{pa(3)}})};
    for (Instruction& i : c) i.helpers = false;
    guide_helpers(c);
    CHECK(!c[1].helpers);
    CHECK(c[2].helpers && c[3].helpers && c[4].helpers);
    CHECK(!c[6].helpers);
}

TEST(usse, "results from memory are waited for") {
    Instruction s = make(Opcode::Sample, temp(0), {{pa(0)}, {{Bank::Secondary, 0}}});
    s.dims = 2;
    std::vector<Instruction> c{make(Opcode::PhaseLast, {}, {}), s, make(Opcode::Mov, pa(0), {{temp(0)}}), make(Opcode::NopEnd, {}, {})};
    finish(c);
    CHECK_EQUAL(c.size(), size_t(5));
    CHECK(c[2].op == Opcode::Wait);
    CHECK_EQUAL(validate(c), std::string());
    c.erase(c.begin() + 2);
    CHECK(!validate(c).empty());
}
