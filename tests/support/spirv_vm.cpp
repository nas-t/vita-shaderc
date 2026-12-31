#include "spirv_vm.hpp"

#include <cmath>
#include <cstring>

namespace vsc::vm {
namespace {

using namespace spirv;

float f32(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
uint32_t u32(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

struct Suspend {};
struct Killed {};

struct Lane {
    const Module& m;
    const SpirvInputs& in;
    unsigned pixel;
    std::vector<std::array<Words, 4>>& events; // operands of derivatives
    size_t event = 0;
    long steps = 0;

    struct Pointer { Id variable = 0; int offset = 0; Id type = 0; int stride = 0; bool row = false, row_element = false; };
    std::map<Id, Words> memory;
    using Values = std::map<Id, Words>;
    using Pointers = std::map<Id, Pointer>;

    static bool buffer(spv::StorageClass s) { return s == spv::StorageClassUniform || s == spv::StorageClassPushConstant; }
    spv::StorageClass storage(Id v) const { return m.type_of(v).storage; }

    Words constant(Id id) {
        const Instruction& i = m.constants.at(id);
        const size_t n = size_t(m.words(i.type));
        switch (i.op) {
        case spv::OpConstantTrue: return {1};
        case spv::OpConstant: case spv::OpSpecConstant: return {i.ops[0]};
        case spv::OpConstantComposite: { Words r; for (Id c : i.ops) { const Words w = constant(c); r.insert(r.end(), w.begin(), w.end()); } return r; }
        case spv::OpConstantFalse: case spv::OpConstantNull: case spv::OpUndef: return Words(n);
        default: throw Error("interpreter: constant");
        }
    }

    void layout(Id type, int at, int stride, bool row, std::vector<int>& r) {
        const Type& t = m.type(type);
        if (t.kind == Type::Struct)
            for (size_t k = 0; k < t.members.size(); ++k)
                layout(t.members[k], at + m.member_decoration(type, uint32_t(k), spv::DecorationOffset, 0), m.member_decoration(type, uint32_t(k), spv::DecorationMatrixStride, 0),
                       m.member_decoration(type, uint32_t(k), spv::DecorationRowMajor, 0) != 0, r);
        else if (t.kind == Type::Array) for (int k = 0; k < t.count; ++k) layout(t.element, at + k * m.decoration(type, spv::DecorationArrayStride, 0), stride, row, r);
        else if (t.kind == Type::Matrix) for (int c = 0; c < t.count; ++c) for (int k = 0; k < m.type(t.element).count; ++k) r.push_back(at + (row ? k * stride + c * 4 : c * stride + k * 4));
        else if (t.kind == Type::Vector) for (int k = 0; k < t.count; ++k) r.push_back(at + 4 * k);
        else r.push_back(at);
    }

    Words load(const Pointer& p) {
        Words r;
        if (buffer(storage(p.variable))) {
            std::vector<int> at;
            if (p.row_element && m.type(p.type).kind == Type::Vector) for (int k = 0; k < m.type(p.type).count; ++k) at.push_back(p.offset + k * p.stride);
            else layout(p.type, p.offset, p.stride, p.row, at);
            // Plain uniforms already have binding 14.
            const int number = storage(p.variable) == spv::StorageClassPushConstant ? 14 : m.decoration(p.variable, spv::DecorationBinding, 0);
            for (int a : at) r.push_back(in.uniform(number, a));
            return r;
        }
        Words& w = memory[p.variable];
        for (int k = 0, n = m.words(p.type); k < n; ++k) r.push_back(w.at(size_t(p.offset + k)));
        return r;
    }

    // Values of all pixels at a derivative; they run until all have come here.
    const std::array<Words, 4>& quad(const Words& w) {
        if (event < events.size() && !events[event][3].empty()) return events[event++];
        if (event >= events.size()) events.resize(event + 1);
        events[event][pixel] = w;
        throw Suspend{};
    }

    Words call(const Function& f, const std::vector<Words>& arguments, const std::vector<Pointer>& pointer_arguments) {
        Values v;
        Pointers p;
        for (size_t k = 0; k < f.parameters.size(); ++k) { v[f.parameters[k]] = arguments[k]; p[f.parameters[k]] = pointer_arguments[k]; }
        int block = 0, from = -1;
        for (;;) {
            const Block& b = f.blocks[size_t(block)];
            Values phi;
            for (const Instruction& i : b.code) {
                if (i.op != spv::OpPhi) break;
                for (size_t k = 0; k < i.ops.size(); k += 2) if (i.ops[k + 1] == f.blocks[size_t(from)].label) phi[i.id] = get(v, i.ops[k]);
            }
            for (auto& x : phi) v[x.first] = x.second;
            Id next = 0;
            for (const Instruction& i : b.code) {
                if (++steps > 2000000) throw Error("interpreter: endless loop");
                switch (i.op) {
                case spv::OpPhi: continue;
                case spv::OpBranch: next = i.ops[0]; break;
                case spv::OpBranchConditional: next = get(v, i.ops[0])[0] ? i.ops[1] : i.ops[2]; break;
                case spv::OpSwitch: {
                    const uint32_t s = get(v, i.ops[0])[0];
                    next = i.ops[1];
                    for (size_t k = 2; k < i.ops.size(); k += 2) if (i.ops[k] == s) { next = i.ops[k + 1]; break; }
                    break;
                }
                case spv::OpReturn: return {};
                case spv::OpReturnValue: return get(v, i.ops[0]);
                case spv::OpKill: throw Killed{};
                case spv::OpUnreachable: throw Error("interpreter: unreachable");
                case spv::OpFunctionCall: {
                    const Function* g = nullptr;
                    for (const Function& x : m.functions) if (x.id == i.ops[0]) g = &x;
                    std::vector<Words> a;
                    std::vector<Pointer> q;
                    for (size_t k = 1; k < i.ops.size(); ++k) {
                        const bool ptr = m.type_of(i.ops[k]).kind == Type::Pointer;
                        a.push_back(ptr ? Words() : get(v, i.ops[k]));
                        q.push_back(ptr ? address(p, i.ops[k]) : Pointer());
                    }
                    v[i.id] = call(*g, a, q);
                    break;
                }
                default: step(i, v, p); break;
                }
            }
            from = block;
            for (size_t k = 0; k < f.blocks.size(); ++k) if (f.blocks[k].label == next) block = int(k);
        }
    }

    Words get(const Values& v, Id id) {
        if (m.is_constant(id)) return constant(id);
        const auto it = v.find(id);
        if (it == v.end()) throw Error("interpreter: %" + std::to_string(id) + " has no value");
        return it->second;
    }
    Pointer address(const Pointers& p, Id id) {
        const auto it = p.find(id);
        if (it != p.end() && it->second.variable) return it->second;
        Pointer r;
        r.variable = id;
        r.type = m.pointee(id);
        return r;
    }

    int unit(const Values& v, Id id) { return int(get(v, id).at(0)); }

    void step(const Instruction& i, Values& v, Pointers& p) {
        const std::vector<uint32_t>& o = i.ops;
        auto a = [&](size_t k) { return get(v, o[k]); };
        auto each = [&](auto g) { // per component
            std::vector<Words> x;
            for (Id id : o) x.push_back(get(v, id));
            Words r;
            for (size_t k = 0; k < size_t(m.words(i.type)); ++k) r.push_back(g([&](size_t q) { return x[q][x[q].size() == 1 ? 0 : k]; }));
            v[i.id] = r;
        };
#define F(k) f32(x(k))
#define S(k) int32_t(x(k))
#define REAL(e) each([&](auto x) { return u32(float(e)); }); break
#define WHOLE(e) each([&](auto x) { return uint32_t(e); }); break
        switch (i.op) {
        case spv::OpVariable:
            memory[i.id] = o.size() > 1 ? constant(o[1]) : Words(size_t(m.words(m.pointee(i.id))));
            break;
        case spv::OpAccessChain: case spv::OpInBoundsAccessChain: {
            Pointer q = address(p, o[0]);
            const bool uniform = buffer(storage(q.variable));
            for (size_t k = 1; k < o.size(); ++k) {
                const int n = int(a(k)[0]);
                const Type& t = m.type(q.type);
                if (t.kind == Type::Struct) {
                    q.offset += uniform ? m.member_decoration(q.type, uint32_t(n), spv::DecorationOffset, 0) : m.member_word(q.type, n);
                    q.stride = m.member_decoration(q.type, uint32_t(n), spv::DecorationMatrixStride, 0);
                    q.row = m.member_decoration(q.type, uint32_t(n), spv::DecorationRowMajor, 0) != 0;
                    q.type = t.members[size_t(n)];
                    continue;
                }
                if (n < 0 || n >= t.count) throw Error("interpreter: index");
                if (!uniform) q.offset += n * m.words(t.element);
                else if (t.kind == Type::Array) q.offset += n * m.decoration(q.type, spv::DecorationArrayStride, 0);
                else if (t.kind == Type::Matrix) { q.offset += n * (q.row ? 4 : q.stride); q.row_element = q.row; }
                else q.offset += n * (q.row_element ? q.stride : 4);
                q.type = t.element;
            }
            p[i.id] = q;
            break;
        }
        case spv::OpLoad: {
            const Pointer q = address(p, o[0]);
            const Type::Kind k = m.type(i.type).kind;
            if (k == Type::SampledImage || k == Type::Image || k == Type::Sampler) v[i.id] = {uint32_t(m.decoration(q.variable, spv::DecorationBinding, 0))};
            else v[i.id] = load(q);
            break;
        }
        case spv::OpStore: {
            const Pointer q = address(p, o[0]);
            const Words w = a(1);
            std::copy(w.begin(), w.end(), memory[q.variable].begin() + q.offset);
            break;
        }
        case spv::OpCopyObject: case spv::OpBitcast: case spv::OpSampledImage: v[i.id] = a(0); break;
        case spv::OpCompositeConstruct: { Words r; for (Id c : o) { const Words w = get(v, c); r.insert(r.end(), w.begin(), w.end()); } v[i.id] = r; break; }
        case spv::OpCompositeExtract: case spv::OpCompositeInsert: {
            const bool insert = i.op == spv::OpCompositeInsert;
            Words w = a(insert ? 1 : 0);
            Id t = m.value_type.at(o[insert ? 1 : 0]);
            int at = 0;
            for (size_t k = insert ? 2 : 1; k < o.size(); ++k) { at += m.member_word(t, int(o[k])); t = m.type(t).kind == Type::Struct ? m.type(t).members[o[k]] : m.type(t).element; }
            if (insert) { const Words x = a(0); std::copy(x.begin(), x.end(), w.begin() + at); v[i.id] = w; }
            else v[i.id] = Words(w.begin() + at, w.begin() + at + m.words(t));
            break;
        }
        case spv::OpVectorShuffle: { Words w = a(0); const Words x = a(1); w.insert(w.end(), x.begin(), x.end()); Words r; for (size_t k = 2; k < o.size(); ++k) r.push_back(o[k] == ~0u ? 0 : w[o[k]]); v[i.id] = r; break; }
        case spv::OpVectorExtractDynamic: v[i.id] = {a(0).at(a(1)[0])}; break;
        case spv::OpVectorInsertDynamic: { Words w = a(0); w.at(a(2)[0]) = a(1)[0]; v[i.id] = w; break; }
        case spv::OpTranspose: {
            const Words w = a(0);
            const int columns = m.type(i.type).count, rows = m.type(m.type(i.type).element).count;
            Words r;
            for (int c = 0; c < columns; ++c) for (int k = 0; k < rows; ++k) r.push_back(w[size_t(k * columns + c)]);
            v[i.id] = r;
            break;
        }
        case spv::OpFNegate: REAL(-F(0));
        case spv::OpFAdd: REAL(F(0) + F(1));
        case spv::OpFSub: REAL(F(0) - F(1));
        case spv::OpFMul: case spv::OpVectorTimesScalar: case spv::OpMatrixTimesScalar: REAL(F(0) * F(1));
        case spv::OpFDiv: REAL(F(0) / F(1));
        case spv::OpFMod: REAL(F(0) - F(1) * std::floor(F(0) / F(1)));
        case spv::OpFRem: REAL(std::fmod(F(0), F(1)));
        case spv::OpSNegate: WHOLE(0 - x(0));
        case spv::OpIAdd: WHOLE(x(0) + x(1));
        case spv::OpISub: WHOLE(x(0) - x(1));
        case spv::OpIMul: WHOLE(x(0) * x(1));
        case spv::OpUDiv: WHOLE(x(0) / x(1));
        case spv::OpUMod: WHOLE(x(0) % x(1));
        case spv::OpSDiv: WHOLE(S(0) / S(1));
        case spv::OpSRem: WHOLE(S(0) % S(1));
        case spv::OpSMod: WHOLE(((S(0) % S(1)) + S(1)) % S(1));
        case spv::OpShiftLeftLogical: WHOLE(x(0) << x(1));
        case spv::OpShiftRightLogical: WHOLE(x(0) >> x(1));
        case spv::OpShiftRightArithmetic: WHOLE(S(0) >> x(1));
        case spv::OpBitwiseAnd: WHOLE(x(0) & x(1));
        case spv::OpBitwiseOr: WHOLE(x(0) | x(1));
        case spv::OpBitwiseXor: WHOLE(x(0) ^ x(1));
        case spv::OpNot: WHOLE(~x(0));
        case spv::OpBitFieldUExtract: WHOLE(x(0) >> x(1) & uint32_t((uint64_t(1) << x(2)) - 1));
        case spv::OpBitFieldSExtract: WHOLE(x(2) ? int32_t(x(0) << (32 - x(1) - x(2))) >> (32 - x(2)) : 0);
        case spv::OpBitFieldInsert: each([&](auto x) { const uint32_t k = uint32_t((uint64_t(1) << x(3)) - 1) << x(2); return (x(0) & ~k) | (x(1) << x(2) & k); }); break;
        case spv::OpConvertSToF: REAL(S(0));
        case spv::OpConvertUToF: REAL(x(0));
        case spv::OpConvertFToS: WHOLE(int32_t(F(0)));
        case spv::OpConvertFToU: WHOLE(F(0));
        case spv::OpSelect: WHOLE(x(0) ? x(1) : x(2));
        case spv::OpLogicalAnd: WHOLE(x(0) && x(1));
        case spv::OpLogicalOr: WHOLE(x(0) || x(1));
        case spv::OpLogicalNot: WHOLE(!x(0));
        case spv::OpLogicalEqual: case spv::OpIEqual: WHOLE(x(0) == x(1));
        case spv::OpLogicalNotEqual: case spv::OpINotEqual: WHOLE(x(0) != x(1));
        case spv::OpULessThan: WHOLE(x(0) < x(1));
        case spv::OpSLessThan: WHOLE(S(0) < S(1));
        case spv::OpUGreaterThan: WHOLE(x(0) > x(1));
        case spv::OpSGreaterThan: WHOLE(S(0) > S(1));
        case spv::OpULessThanEqual: WHOLE(x(0) <= x(1));
        case spv::OpSLessThanEqual: WHOLE(S(0) <= S(1));
        case spv::OpUGreaterThanEqual: WHOLE(x(0) >= x(1));
        case spv::OpSGreaterThanEqual: WHOLE(S(0) >= S(1));
        case spv::OpFOrdEqual: case spv::OpFUnordEqual: WHOLE(F(0) == F(1));
        case spv::OpFOrdNotEqual: case spv::OpFUnordNotEqual: WHOLE(F(0) != F(1));
        case spv::OpFOrdLessThan: case spv::OpFUnordLessThan: WHOLE(F(0) < F(1));
        case spv::OpFOrdGreaterThan: case spv::OpFUnordGreaterThan: WHOLE(F(0) > F(1));
        case spv::OpFOrdLessThanEqual: case spv::OpFUnordLessThanEqual: WHOLE(F(0) <= F(1));
        case spv::OpFOrdGreaterThanEqual: case spv::OpFUnordGreaterThanEqual: WHOLE(F(0) >= F(1));
        case spv::OpIsNan: WHOLE(std::isnan(F(0)));
        case spv::OpIsInf: WHOLE(std::isinf(F(0)));
        case spv::OpAny: case spv::OpAll: { bool any = false, all = true; for (uint32_t w : a(0)) { any |= w != 0; all &= w != 0; } v[i.id] = {i.op == spv::OpAny ? any : all}; break; }
        case spv::OpDot: v[i.id] = {u32(dot(a(0), a(1)))}; break;
        case spv::OpMatrixTimesVector: {
            const Words x = a(0), y = a(1);
            const size_t n = size_t(m.words(i.type));
            Words r;
            for (size_t k = 0; k < n; ++k) { float s = 0; for (size_t c = 0; c < y.size(); ++c) s += f32(x[c * n + k]) * f32(y[c]); r.push_back(u32(s)); }
            v[i.id] = r;
            break;
        }
        case spv::OpVectorTimesMatrix: {
            const Words x = a(0), y = a(1);
            Words r;
            for (size_t k = 0; k < size_t(m.words(i.type)); ++k) r.push_back(u32(dot(x, Words(y.begin() + long(k * x.size()), y.begin() + long((k + 1) * x.size())))));
            v[i.id] = r;
            break;
        }
        case spv::OpMatrixTimesMatrix: {
            const Words x = a(0), y = a(1);
            const size_t inner = size_t(m.type_of(o[0]).count), rows = x.size() / inner, columns = y.size() / inner;
            Words r;
            for (size_t c = 0; c < columns; ++c) for (size_t k = 0; k < rows; ++k) { float s = 0; for (size_t q = 0; q < inner; ++q) s += f32(x[q * rows + k]) * f32(y[c * inner + q]); r.push_back(u32(s)); }
            v[i.id] = r;
            break;
        }
        case spv::OpOuterProduct: { Words r; for (uint32_t y : a(1)) for (uint32_t x : a(0)) r.push_back(u32(f32(x) * f32(y))); v[i.id] = r; break; }
        case spv::OpDPdx: case spv::OpDPdy: case spv::OpFwidth: {
            const std::array<Words, 4> q = quad(a(0));
            Words r;
            for (size_t k = 0; k < q[0].size(); ++k) {
                const float dx = f32(q[(pixel & 2) + 1][k]) - f32(q[pixel & 2][k]), dy = f32(q[(pixel & 1) + 2][k]) - f32(q[pixel & 1][k]);
                r.push_back(u32(i.op == spv::OpDPdx ? dx : i.op == spv::OpDPdy ? dy : std::fabs(dx) + std::fabs(dy)));
            }
            v[i.id] = r;
            break;
        }
        case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: {
            const Type& t = m.type_of(o[0]);
            const int dims = m.type(t.kind == Type::Image ? m.value_type.at(o[0]) : t.element).dimension == int(spv::DimCube) ? 3 : 2;
            const Words c = a(1);
            float coord[3] = {0, 0, 0};
            const bool proj = i.op == spv::OpImageSampleProjImplicitLod || i.op == spv::OpImageSampleProjExplicitLod;
            for (int k = 0; k < dims; ++k) coord[k] = proj ? f32(c[size_t(k)]) / f32(c[size_t(dims)]) : f32(c[size_t(k)]);
            int mode = o.size() > 2 ? int(o[2]) : 0;
            float lod[4]{};
            if (mode == 4) { mode = 3; for (size_t k = 0; k < 4; ++k) lod[k] = f32(a(3 + k / 2)[k % 2]); }
            else if (mode) lod[0] = f32(a(3)[0]);
            if (m.stage == Stage::Vertex && mode < 2) { mode = 2; lod[0] = 0; }
            Words r;
            for (float x : in.sample(unit(v, o[0]), coord, dims, mode, lod)) r.push_back(u32(x));
            v[i.id] = r;
            break;
        }
        case spv::OpImageGather: {
            const Words c = a(1);
            const float coord[2] = {f32(c[0]), f32(c[1])}, lod = 0;
            Words r;
            for (float x : in.sample(unit(v, o[0]), coord, 2, 8 + int(a(2)[0]), &lod)) r.push_back(u32(x));
            v[i.id] = r;
            break;
        }
        case spv::OpExtInst: function(i, v); break;
        default: throw Error(std::string("interpreter: ") + op_name(i.op));
        }
    }
    static float dot(const Words& x, const Words& y) { float s = 0; for (size_t k = 0; k < x.size(); ++k) s += f32(x[k]) * f32(y[k]); return s; }

    void function(const Instruction& i, Values& v) {
        std::vector<Words> args;
        for (size_t k = 2; k < i.ops.size(); ++k) args.push_back(get(v, i.ops[k]));
        const size_t n = size_t(m.words(i.type));
        auto each = [&](auto g) {
            Words r;
            for (size_t k = 0; k < n; ++k) r.push_back(g([&](size_t q) { return args[q][args[q].size() == 1 ? 0 : k]; }));
            v[i.id] = r;
        };
        auto vec = [&](size_t q) { std::vector<float> r; for (uint32_t w : args[q]) r.push_back(f32(w)); return r; };
        auto put = [&](const std::vector<float>& f) { Words r; for (float x : f) r.push_back(u32(x)); v[i.id] = r; };
        const float pi = 3.14159265358979f;
        switch (i.ops[1]) {
        case GLSLstd450Round: REAL(std::floor(F(0) + 0.5f));
        case GLSLstd450RoundEven: REAL(std::nearbyint(F(0)));
        case GLSLstd450Trunc: REAL(std::trunc(F(0)));
        case GLSLstd450FAbs: REAL(std::fabs(F(0)));
        case GLSLstd450SAbs: WHOLE(std::abs(S(0)));
        case GLSLstd450FSign: REAL(F(0) > 0 ? 1 : F(0) < 0 ? -1 : 0);
        case GLSLstd450SSign: WHOLE(S(0) > 0 ? 1 : S(0) < 0 ? -1 : 0);
        case GLSLstd450Floor: REAL(std::floor(F(0)));
        case GLSLstd450Ceil: REAL(std::ceil(F(0)));
        case GLSLstd450Fract: REAL(F(0) - std::floor(F(0)));
        case GLSLstd450Radians: REAL(F(0) * pi / 180);
        case GLSLstd450Degrees: REAL(F(0) * 180 / pi);
        case GLSLstd450Sin: REAL(std::sin(F(0)));
        case GLSLstd450Cos: REAL(std::cos(F(0)));
        case GLSLstd450Tan: REAL(std::tan(F(0)));
        case GLSLstd450Asin: REAL(std::asin(F(0)));
        case GLSLstd450Acos: REAL(std::acos(F(0)));
        case GLSLstd450Atan: REAL(std::atan(F(0)));
        case GLSLstd450Sinh: REAL(std::sinh(F(0)));
        case GLSLstd450Cosh: REAL(std::cosh(F(0)));
        case GLSLstd450Tanh: REAL(std::tanh(F(0)));
        case GLSLstd450Asinh: REAL(std::asinh(F(0)));
        case GLSLstd450Acosh: REAL(std::acosh(F(0)));
        case GLSLstd450Atanh: REAL(std::atanh(F(0)));
        case GLSLstd450Atan2: REAL(std::atan2(F(0), F(1)));
        case GLSLstd450Pow: REAL(std::pow(F(0), F(1)));
        case GLSLstd450Exp: REAL(std::exp(F(0)));
        case GLSLstd450Log: REAL(std::log(F(0)));
        case GLSLstd450Exp2: REAL(std::exp2(F(0)));
        case GLSLstd450Log2: REAL(std::log2(F(0)));
        case GLSLstd450Sqrt: REAL(std::sqrt(F(0)));
        case GLSLstd450InverseSqrt: REAL(1 / std::sqrt(F(0)));
        case GLSLstd450FMin: REAL(std::fmin(F(0), F(1)));
        case GLSLstd450FMax: REAL(std::fmax(F(0), F(1)));
        case GLSLstd450UMin: WHOLE(std::min(x(0), x(1)));
        case GLSLstd450UMax: WHOLE(std::max(x(0), x(1)));
        case GLSLstd450SMin: WHOLE(std::min(S(0), S(1)));
        case GLSLstd450SMax: WHOLE(std::max(S(0), S(1)));
        case GLSLstd450FClamp: REAL(std::fmin(std::fmax(F(0), F(1)), F(2)));
        case GLSLstd450UClamp: WHOLE(std::min(std::max(x(0), x(1)), x(2)));
        case GLSLstd450SClamp: WHOLE(std::min(std::max(S(0), S(1)), S(2)));
        case GLSLstd450FMix: REAL(F(0) + (F(1) - F(0)) * F(2));
        case GLSLstd450Step: REAL(F(1) < F(0) ? 0 : 1);
        case GLSLstd450SmoothStep: each([&](auto x) { const float t = std::fmin(std::fmax((F(2) - F(0)) / (F(1) - F(0)), 0.0f), 1.0f); return u32(t * t * (3 - 2 * t)); }); break;
        case GLSLstd450Fma: REAL(F(0) * F(1) + F(2));
        case GLSLstd450Ldexp: REAL(std::ldexp(F(0), S(1)));
        case GLSLstd450Length: v[i.id] = {u32(std::sqrt(dot(args[0], args[0])))}; break;
        case GLSLstd450Distance: { float s = 0; for (size_t k = 0; k < args[0].size(); ++k) { const float d = f32(args[0][k]) - f32(args[1][k]); s += d * d; } v[i.id] = {u32(std::sqrt(s))}; break; }
        case GLSLstd450Normalize: { const float l = std::sqrt(dot(args[0], args[0])); REAL(F(0) / l); }
        case GLSLstd450Cross: { const auto x = vec(0), y = vec(1); put({x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]}); break; }
        case GLSLstd450FaceForward: { const float d = dot(args[2], args[1]); REAL(d < 0 ? F(0) : -F(0)); }
        case GLSLstd450Reflect: { const float d = dot(args[0], args[1]); REAL(F(0) - 2 * d * F(1)); }
        case GLSLstd450Refract: {
            const float eta = f32(args[2][0]), d = dot(args[0], args[1]), k = 1 - eta * eta * (1 - d * d);
            args.pop_back();
            REAL(k < 0 ? 0 : eta * F(0) - (eta * d + std::sqrt(k)) * F(1));
        }
        case GLSLstd450Determinant: case GLSLstd450MatrixInverse: {
            // Gauss with pivots
            const size_t c = size_t(m.type_of(i.ops[2]).count);
            std::vector<double> x, y(c * c);
            for (uint32_t w : args[0]) x.push_back(double(f32(w)));
            for (size_t k = 0; k < c; ++k) y[k * c + k] = 1;
            double det = 1;
            for (size_t k = 0; k < c; ++k) {
                size_t q = k;
                for (size_t r = k; r < c; ++r) if (std::fabs(x[r * c + k]) > std::fabs(x[q * c + k])) q = r;
                if (q != k) { det = -det; for (size_t e = 0; e < c; ++e) { std::swap(x[k * c + e], x[q * c + e]); std::swap(y[k * c + e], y[q * c + e]); } }
                const double d = x[k * c + k];
                det *= d;
                for (size_t e = 0; e < c; ++e) { x[k * c + e] /= d; y[k * c + e] /= d; }
                for (size_t r = 0; r < c; ++r) {
                    if (r == k) continue;
                    const double g = x[r * c + k];
                    for (size_t e = 0; e < c; ++e) { x[r * c + e] -= g * x[k * c + e]; y[r * c + e] -= g * y[k * c + e]; }
                }
            }
            if (i.ops[1] == GLSLstd450Determinant) put({float(det)});
            else { std::vector<float> r; for (double e : y) r.push_back(float(e)); put(r); }
            break;
        }
        case GLSLstd450PackUnorm4x8: case GLSLstd450PackSnorm4x8: case GLSLstd450PackUnorm2x16: case GLSLstd450PackSnorm2x16: {
            const bool four = args[0].size() == 4, sign = i.ops[1] == GLSLstd450PackSnorm4x8 || i.ops[1] == GLSLstd450PackSnorm2x16;
            const float top = four ? (sign ? 127.f : 255.f) : sign ? 32767.f : 65535.f;
            uint32_t r = 0;
            for (size_t k = 0; k < args[0].size(); ++k)
                r |= (uint32_t(int32_t(std::floor(std::fmin(std::fmax(f32(args[0][k]), sign ? -1.f : 0.f), 1.f) * top + 0.5f))) & (four ? 255u : 65535u)) << (k * (four ? 8 : 16));
            v[i.id] = {r};
            break;
        }
        case GLSLstd450UnpackUnorm4x8: put({float(args[0][0] & 255) / 255, float(args[0][0] >> 8 & 255) / 255, float(args[0][0] >> 16 & 255) / 255, float(args[0][0] >> 24) / 255}); break;
        case GLSLstd450UnpackSnorm4x8: { std::vector<float> r; for (int k = 0; k < 4; ++k) r.push_back(std::fmax(float(int8_t(args[0][0] >> (8 * k))) / 127, -1.f)); put(r); break; }
        case GLSLstd450UnpackUnorm2x16: put({float(args[0][0] & 65535) / 65535, float(args[0][0] >> 16) / 65535}); break;
        case GLSLstd450UnpackSnorm2x16: put({std::fmax(float(int16_t(args[0][0])) / 32767, -1.f), std::fmax(float(int16_t(args[0][0] >> 16)) / 32767, -1.f)}); break;
        default: throw Error("interpreter: function " + std::to_string(i.ops[1]));
        }
    }
#undef F
#undef S
#undef REAL
#undef WHOLE
};

} // namespace

SpirvResult run(const Module& m, const SpirvInputs& in) {
    SpirvResult result;
    std::vector<std::array<Words, 4>> events;
    const unsigned lanes = m.stage == Stage::Fragment ? 4 : 1;
    try {
        for (;;) {
            unsigned waiting = 0;
            for (unsigned l = 0; l < lanes; ++l) {
                Lane lane{m, in, l, events, 0, 0, {}};
                for (const Instruction& v : m.variables) {
                    const auto s = spv::StorageClass(v.ops[0]);
                    if (Lane::buffer(s) || s == spv::StorageClassUniformConstant) continue;
                    lane.memory[v.id] = s == spv::StorageClassInput ? in.input(m, v.id, l) : v.ops.size() > 1 ? lane.constant(v.ops[1]) : Words(size_t(m.words(m.pointee(v.id))));
                }
                bool killed = false;
                try { lane.call(m.main(), {}, {}); } catch (const Suspend&) { ++waiting; continue; } catch (const Killed&) { killed = true; }
                if (l == 0) {
                    result.killed = killed;
                    for (const Instruction& v : m.variables) if (v.ops[0] == spv::StorageClassOutput) result.outputs[v.id] = lane.memory[v.id];
                    if (lanes == 1) return result;
                }
            }
            if (!waiting) return result;
            if (waiting != lanes) {
                // Not all pixels come here: nothing defines the derivative.
                for (Words& w : events.back()) if (w.empty()) { for (const Words& x : events.back()) if (!x.empty()) { w = x; break; } }
            }
        }
    } catch (const std::exception& e) { result.error = e.what(); }
    return result;
}

} // namespace vsc::vm
