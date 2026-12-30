#include <algorithm>

#include "vita_shaderc/backend/generator.hpp"

namespace vsc::backend {

Generator::Kind Generator::kind(Id type) const {
    const Type* t = &m.type(type);
    while (t->kind == Type::Vector || t->kind == Type::Matrix || t->kind == Type::Array) t = &m.type(t->element);
    return t->kind == Type::Bool ? Kind::Bool : t->kind == Type::Int ? Kind::Int : Kind::Float;
}

// The place of a word. Float operands may keep their sign.
Src Generator::source(const Word& w, Kind k) {
    if (w.kind == Word::Undefined) return Src::raw(0);
    if (w.kind == Word::Constant) return Src::raw(w.bits);
    Src s;
    if (map.default_buffer && w.id == map.default_buffer) s = Src::reg({Bank::Secondary, w.index});
    else {
        const auto p = places.find({w.id, w.index});
        if (p == places.end()) throw Error("internal error: %" + std::to_string(w.id) + " word " + std::to_string(w.index) + " has no register");
        s = Src::reg(p->second);
    }
    if (k == Kind::Bool) return w.neg ? e.sub({Src::number(1)}, {s})[0] : s;
    s.neg = w.neg;
    s.abs = w.abs;
    return k == Kind::Int && !s.plain() ? e.plain({s})[0] : s;
}
Vec Generator::sources(Id value, const std::vector<int>& lanes) {
    const Words w = map.of(value);
    const Kind k = kind_of(value);
    Vec r;
    for (int l : lanes) r.push_back(w.size() == 1 && !r.empty() ? r[0] : source(w[w.size() == 1 ? 0 : size_t(l)], k));
    return r;
}
Vec Generator::sources(Id value) {
    Vec r;
    const Words w = map.of(value);
    for (const Word& x : w) r.push_back(source(x, kind_of(value)));
    return r;
}

std::vector<int> Generator::needed_lanes(const Instruction& i) const {
    std::vector<int> r;
    for (int w = 0, n = m.words(i.type); w < n; ++w) if (use.needed(i.id, w) && !use.fused(i.id, w)) r.push_back(w);
    return r;
}

// ---- conditions ----

Condition Generator::condition(const Word& w) {
    Condition c;
    if (w.kind != Word::Value) { c.value = w.kind == Word::Constant && w.bits != 0; return c; }
    if (use.fused(w.id, w.index)) {
        const Instruction& d = *map.definition(w.id);
        if (d.op == spv::OpLogicalAnd || d.op == spv::OpLogicalOr) {
            // a || b is not (not a and not b).
            const bool either = d.op == spv::OpLogicalOr;
            c.kind = Condition::All;
            c.inverted = either != w.neg;
            for (int k = 0; k < 2; ++k) {
                Word x = map.of(d.ops[size_t(k)]).at(size_t(w.index));
                if (x.kind == Word::Constant) { x.bits = (x.bits != 0) != either; }
                else x.neg = x.neg != either;
                const Condition t = condition(x);
                if (t.kind == Condition::All) c.list.insert(c.list.end(), t.list.begin(), t.list.end());
                else c.list.push_back(t);
            }
            return c;
        }
        c = compare(*map.definition(w.id), w.index);
        c.inverted = c.inverted != w.neg;
        return c;
    }
    Word plain = w;
    plain.neg = false;
    c.kind = Condition::Float;
    c.test = Test::Ne;
    c.a = source(plain, Kind::Bool);
    c.inverted = w.neg;
    return c;
}

Condition Generator::compare(const Instruction& i, int lane) {
    Condition c;
    const Word x = map.of(i.ops[0]).at(size_t(lane)), y = map.of(i.ops[1]).at(size_t(lane));
    const Kind k = kind_of(i.ops[0]);
    Src a = source(x, k), b = source(y, k);
    auto real = [&](Test t, bool swap, bool inverted) {
        if (swap) std::swap(a, b);
        c.kind = Condition::Float;
        c.test = t;
        c.inverted = inverted;
        if (a.constant && b.constant) {
            const float p = as_float(a.bits), q = as_float(b.bits);
            c.kind = Condition::Fixed;
            c.value = t == Test::Eq ? p == q : t == Test::Ne ? p != q : t == Test::Lt ? p < q : p <= q;
        } else if (b.constant && (b.bits & 0x7fffffffu) == 0) c.a = a;
        else if (options.optimize && a.plain() && b.plain()) { c.a = a; c.b = b; c.two = true; }
        else c.a = e.sub({a}, {b})[0];
    };
    auto whole = [&](Condition::Kind kind_, bool swap, bool inverted, bool is_signed) {
        if (swap) std::swap(a, b);
        c.kind = kind_;
        c.inverted = inverted;
        c.is_signed = is_signed;
        c.a = a;
        c.b = b;
        if (a.constant && b.constant) {
            c.kind = Condition::Fixed;
            c.value = kind_ == Condition::Equal ? a.bits == b.bits : is_signed ? int32_t(a.bits) < int32_t(b.bits) : a.bits < b.bits;
        }
    };
    switch (i.op) {
    case spv::OpFOrdEqual: case spv::OpFUnordEqual: case spv::OpLogicalEqual: real(Test::Eq, false, false); break;
    case spv::OpFOrdNotEqual: case spv::OpFUnordNotEqual: case spv::OpLogicalNotEqual: real(Test::Ne, false, false); break;
    case spv::OpFOrdLessThan: real(Test::Lt, false, false); break;
    case spv::OpFOrdGreaterThan: real(Test::Lt, true, false); break;
    case spv::OpFOrdLessThanEqual: real(Test::Le, false, false); break;
    case spv::OpFOrdGreaterThanEqual: real(Test::Le, true, false); break;
    // These are also true for NaN: the opposite test, inverted.
    case spv::OpFUnordLessThan: real(Test::Le, true, true); break;
    case spv::OpFUnordGreaterThan: real(Test::Le, false, true); break;
    case spv::OpFUnordLessThanEqual: real(Test::Lt, true, true); break;
    case spv::OpFUnordGreaterThanEqual: real(Test::Lt, false, true); break;
    case spv::OpIEqual: whole(Condition::Equal, false, false, false); break;
    case spv::OpINotEqual: whole(Condition::Equal, false, true, false); break;
    case spv::OpSLessThan: whole(Condition::Less, false, false, true); break;
    case spv::OpULessThan: whole(Condition::Less, false, false, false); break;
    case spv::OpSGreaterThan: whole(Condition::Less, true, false, true); break;
    case spv::OpUGreaterThan: whole(Condition::Less, true, false, false); break;
    case spv::OpSLessThanEqual: whole(Condition::Less, true, true, true); break;
    case spv::OpULessThanEqual: whole(Condition::Less, true, true, false); break;
    case spv::OpSGreaterThanEqual: whole(Condition::Less, false, true, true); break;
    case spv::OpUGreaterThanEqual: whole(Condition::Less, false, true, false); break;
    default: throw Error("internal error: this is no comparison");
    }
    return c;
}

// ---- memory and textures ----

int Generator::unit_of(Id image) {
    const Instruction* i = map.definition(image);
    while (i && (i->op == spv::OpSampledImage || i->op == spv::OpCopyObject || i->op == spv::OpImage)) i = map.definition(i->ops[0]);
    if (!i || i->op != spv::OpLoad) throw Error("not supported: a texture that does not come from a variable");
    const gxm::Texture* t = out.uniforms.texture(map.pointer(i->ops[0]).variable);
    if (!t) throw Error("not supported: a texture that does not come from a variable");
    return t->unit;
}

void Generator::sample(const Instruction& i, const Regs& d) {
    const int unit = unit_of(i.ops[0]);
    bool cube = false;
    for (const gxm::Texture& t : out.uniforms.textures) if (t.unit == unit) cube = t.cube;
    const int dims = cube ? 3 : 2;
    Vec c = sources(i.ops[1]);
    const bool projected = i.op == spv::OpImageSampleProjImplicitLod || i.op == spv::OpImageSampleProjExplicitLod;
    if (projected) {
        const Src q = rcp({c.at(size_t(dims))})[0];
        c = e.mul({c.begin(), c.begin() + dims}, Vec(size_t(dims), q));
    }
    c.resize(size_t(dims));
    usse::Instruction t;
    t.op = Opcode::Sample;
    t.dims = dims;
    t.half = halves.count(i.id) || relaxed_texels.count(i.id);
    Src lod;
    const uint32_t mask = i.ops.size() > 2 ? i.ops[2] : 0;
    if (mask & ~uint32_t(spv::ImageOperandsBiasMask | spv::ImageOperandsLodMask | spv::ImageOperandsGradMask))
        throw Error("not supported: textureOffset and similar functions");
    if ((mask & spv::ImageOperandsGradMask) && cube) throw Error("not supported: textureGrad with a cube");
    if (mask & spv::ImageOperandsBiasMask) { t.lod = 1; lod = source(i.ops[3], 0); }
    if (mask & spv::ImageOperandsLodMask) { t.lod = 2; lod = source(i.ops[3], 0); }
    if (mask & spv::ImageOperandsGradMask) t.lod = 3;
    if (!fragment && t.lod < 2) { t.lod = 2; lod = Src::number(0); } // no derivatives
    const bool apart = std::count(divergent.begin(), divergent.end(), 1) != 0;
    if (t.lod < 2 && (divergent[size_t(block)] || (apart && in_loop(block)))) {
        t.lod = 2;
        lod = Src::number(0);
        warn("a texture behind a condition that differs between pixels is read at level 0; read it in front of the condition to use its other levels");
    }
    bool ok = c[0].plain() && !c[0].constant && !(c[0].r.n & 1) && c[0].r.bank <= Bank::Secondary;
    for (int k = 0; k < dims; ++k) ok = ok && c[size_t(k)] == Src::reg({c[0].r.bank, c[0].r.n + k});
    if (!ok) {
        const Regs r = e.scratch(dims);
        e.move(r, c);
        c = registers(r);
    }
    t.s[0].r = c[0].r;
    t.s[1].r = e.sampler(unit);
    if (t.lod == 3) {
        const Regs r = e.scratch(4);
        e.move(r, {source(i.ops[3], 0), source(i.ops[3], 1), source(i.ops[4], 0), source(i.ops[4], 1)});
        t.s[2].r = r[0];
    } else if (t.lod) {
        if (lod.constant || !lod.plain() || lod.r.bank > Bank::Secondary || (lod.r.n & 1)) { const Regs r = e.scratch(1, 0); e.move(r, {lod}); lod = Src::reg(r[0]); }
        t.s[2].r = lod.r;
    }
    t.d = d[0];
    e.emit(t);
}

// One component of the four texels around a place, at level 0
void Generator::gather(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const int unit = unit_of(i.ops[0]);
    for (const gxm::Texture& t : out.uniforms.textures) if (t.unit == unit && t.cube) throw Error("not supported: textureGather with a cube");
    if (i.ops.size() > 3) throw Error("not supported: textureGatherOffset and similar functions");
    const Src component = source(i.ops[2], 0);
    if (!component.constant) throw Error("textureGather needs a constant component");
    usse::Instruction t;
    t.op = Opcode::Sample;
    t.dims = 2;
    t.lod = 2;
    t.gather = true;
    const Regs place = e.scratch(2), level = e.scratch(1, 0), texels = e.row(16);
    e.move(place, sources(i.ops[1]));
    e.move(level, {Src::number(0)});
    t.s[0].r = place[0];
    t.s[1].r = e.sampler(unit);
    t.s[2].r = level[0];
    t.d = texels[0];
    e.emit(t);
    Vec v;
    // GLSL wants (0, 1), (1, 1), (1, 0), (0, 0), the hardware writes one line behind the other.
    static const size_t order[4] = {2, 3, 1, 0};
    for (int l : lanes) v.push_back(Src::reg(texels.at(4 * order[l] + (component.bits & 3))));
    warn("textureGather needs a texture with a linear filter; with a point filter the hardware reads only one texel");
    e.move(d, v);
}

// Reads of uniforms in one block that lie side by side and have the same variable
// indices. One instruction can read 16 words.
void Generator::find_neighbours() {
    struct Part { const Instruction* load; int first, last; };
    for (const spirv::Block& b : f.blocks) {
        std::vector<std::pair<Pointer, std::vector<Part>>> groups[2];
        for (const Instruction& i : b.code) {
            if (i.op != spv::OpLoad || !use.needed(i) || map.is_alias(i)) continue;
            const Pointer p = map.pointer(i.ops[0]);
            const std::vector<int> lanes = needed_lanes(i);
            if (!in_buffer(map.storage(p.variable)) || lanes.empty()) continue;
            const std::vector<int> at = map.layout(p);
            Part part{&i, 1 << 30, 0};
            for (int l : lanes) { part.first = std::min(part.first, at[size_t(l)] / 4); part.last = std::max(part.last, at[size_t(l)] / 4); }
            auto& list = groups[constant_code.count(&i)];
            auto g = std::find_if(list.begin(), list.end(), [&](const auto& x) {
                bool same = x.first.variable == p.variable && x.first.dynamic.size() == p.dynamic.size();
                for (size_t k = 0; same && k < p.dynamic.size(); ++k) same = x.first.dynamic[k].value == p.dynamic[k].value && x.first.dynamic[k].stride == p.dynamic[k].stride;
                return same;
            });
            if (g == list.end()) { list.push_back({p, {}}); g = list.end() - 1; }
            g->second.push_back(part);
        }
        for (auto& list : groups) for (auto& g : list) {
            std::vector<Part>& parts = g.second;
            std::stable_sort(parts.begin(), parts.end(), [](const Part& x, const Part& y) { return x.first < y.first; });
            for (size_t k = 0; k < parts.size();) {
                const int first = parts[k].first & ~1;
                int last = parts[k].last;
                size_t end = k + 1;
                while (end < parts.size() && parts[end].first <= last + 3 && std::max(last, parts[end].last) - first < 16) last = std::max(last, parts[end++].last);
                if (end - k > 1) {
                    std::vector<const Instruction*> loads;
                    for (size_t q = k; q < end; ++q) loads.push_back(parts[q].load);
                    for (const Instruction* l : loads) neighbours[l] = {loads, first, last - first + 1};
                }
                k = end;
            }
        }
    }
}

// The first one of such a group reads the words of all.
bool Generator::load_neighbours(const Instruction& i) {
    const auto n = neighbours.find(&i);
    if (n == neighbours.end()) return false;
    if (joined.count(&i)) return true;
    const Regs s = e.row(n->second.words);
    e.release_scratch();
    std::map<int, int> last;
    for (const Instruction* l : n->second.loads) {
        joined.insert(l);
        const std::vector<int> at = map.layout(map.pointer(l->ops[0]));
        for (int w : needed_lanes(*l)) {
            const Reg x = s[size_t(at[size_t(w)] / 4 - n->second.first)];
            const int end = e.secondary ? 0 : use.range(l->id, w).last;
            const auto known = last.emplace(x.n, end); // two loads may want the same word
            if (known.second) {
                e.file.reserve(x.bank, x.n, 1);
                if (!e.secondary) e.file.expire_at(x, end);
            } else if (!e.secondary) e.file.extend(x, end);
            places[{l->id, w}] = x;
        }
    }
    fetch(map.pointer(i.ops[0]), n->second.first, n->second.words, s[0]);
    return true;
}

// Reads words of a uniform buffer.
void Generator::fetch(const Pointer& p, const std::vector<int>& lanes, const Regs& d) {
    const std::vector<int> at = map.layout(p);
    for (size_t k = 0; k < lanes.size();) {
        size_t n = 1;
        while (k + n < lanes.size() && n < 16 && at[size_t(lanes[k + n])] == at[size_t(lanes[k])] + 4 * int(n) && d[k + n] == Reg{d[k].bank, d[k].n + int(n)}) ++n;
        fetch(p, at[size_t(lanes[k])] / 4, int(n), d[k]);
        k += n;
    }
}
void Generator::fetch(const Pointer& p, int word, int n, Reg d) {
    const int number = out.uniforms.buffer(p.variable)->number;
    const int slot = int(std::find(out.buffers.begin(), out.buffers.end(), number) - out.buffers.begin());
    {
        if (number == gxm::default_buffer) word -= out.register_words;
        if (word > 16383) throw Error("not supported: uniform buffers with more than 64 KiB");
        usse::Instruction i;
        i.op = Opcode::Fetch;
        i.d = d;
        i.imm = n;
        i.s[0].r = {Bank::Secondary, e.data.base + slot};
        if (p.dynamic.empty() && word < 128) i.s[1].r = {Bank::Immediate, word};
        else {
            Reg offset = e.literal(uint32_t(0x10000 + 4 * word));
            for (const Index& x : p.dynamic) {
                usse::Instruction t;
                t.op = Opcode::Imad16;
                t.d = e.scratch(1)[0];
                t.s[0].r = e.placed(source(x.value, Kind::Int)).r;
                t.s[1].r = x.stride < 128 ? Reg{Bank::Immediate, x.stride} : e.literal(uint32_t(x.stride));
                t.s[2].r = offset;
                e.emit(t);
                offset = t.d;
            }
            i.s[1].r = offset;
        }
        e.emit(i);
    }
}

std::vector<int> Generator::positions(const Pointer& p, Src& index) {
    std::vector<int> r{0};
    bool first = true;
    for (const Index& i : p.dynamic) {
        std::vector<int> more;
        for (int a : r) for (int k = 0; k < i.count; ++k) more.push_back(a + k * i.stride);
        r = std::move(more);
        if (r.size() > 256) throw Error("not supported: a variable index into an array with more than 256 elements outside of uniform buffers");
        const Src x = source(i.value, Kind::Int);
        const Src step = Src::raw(uint32_t(i.stride));
        if (first) index = i.stride == 1 ? x : e.integer_mad(x, step, Src::raw(0));
        else index = e.integer_mad(x, step, index);
        first = false;
    }
    return r;
}

void Generator::load(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const Pointer p = map.pointer(i.ops[0]);
    if (in_buffer(map.storage(p.variable))) { fetch(p, lanes, d); return; }
    auto words = [&](int at) { Vec v; for (int l : lanes) v.push_back(source(Word::value(p.variable, p.offset + at + l), Kind::Float)); return v; };
    Src index;
    const std::vector<int> all = positions(p, index);
    e.move(d, words(all[0]));
    for (size_t k = 1; k < all.size(); ++k) {
        Condition c;
        c.kind = Condition::Equal;
        c.a = index;
        c.b = Src::raw(uint32_t(all[k]));
        e.predicate(0, c);
        e.move(d, words(all[k]), 1);
    }
}

void Generator::store(const Instruction& i) {
    const Pointer p = map.pointer(i.ops[0]);
    const Words& w = map.of(i.ops[1]);
    const Kind k = kind_of(i.ops[1]);
    std::vector<int> lanes;
    Vec v;
    for (size_t l = 0; l < w.size(); ++l) {
        if (use.deferred.count({&i, int(l)}) || w[l].kind == Word::Undefined) continue;
        lanes.push_back(int(l));
        v.push_back(source(w[l], k));
    }
    if (lanes.empty()) return;
    Src index;
    const std::vector<int> all = positions(p, index);
    for (int at : all) {
        Regs d;
        Vec s;
        for (size_t l = 0; l < lanes.size(); ++l) {
            const std::pair<Id, int> key{p.variable, p.offset + at + lanes[l]};
            const auto direct = in_place.find(key);
            const auto place = places.find(key);
            if (direct != in_place.end()) d.push_back(direct->second);
            else if (place != places.end()) d.push_back(place->second);
            else continue; // nothing reads it
            s.push_back(v[l]);
        }
        if (d.empty()) continue;
        if (all.size() > 1) {
            Condition c;
            c.kind = Condition::Equal;
            c.a = index;
            c.b = Src::raw(uint32_t(at));
            e.predicate(0, c);
        }
        e.move(d, s, all.size() > 1 ? 1 : 0);
    }
}

// ---- operations ----

void Generator::operation(const Instruction& i) {
    switch (i.op) {
    case spv::OpStore: store(i); return;
    case spv::OpPhi: case spv::OpVariable: case spv::OpAccessChain: case spv::OpInBoundsAccessChain: return;
    default: break;
    }
    if (!i.id || use.early.count(&i) || !use.needed(i)) return;
    if (map.is_alias(i)) return;
    std::vector<int> lanes = needed_lanes(i);
    if (lanes.empty()) return;
    if (half_operation(i) || relaxed_operation(i)) return;
    if (i.op >= spv::OpImageSampleImplicitLod && i.op <= spv::OpImageSampleProjExplicitLod) {
        // All four words arrive, also those that nobody reads.
        const Regs s = e.scratch(4);
        e.release_scratch();
        for (int k = 0; k < 4; ++k) {
            e.file.reserve(s[size_t(k)].bank, s[size_t(k)].n, 1);
            e.file.expire_at(s[size_t(k)], std::max(use.needed(i.id, k) ? use.range(i.id, k).last : 0, position));
            places[{i.id, k}] = s[size_t(k)];
        }
        sample(i, s);
        return;
    }
    if (i.op == spv::OpLoad && load_neighbours(i)) return;
    const Regs d = allocate(i, lanes);
    if (i.op == spv::OpLoad) load(i, lanes, d);
    else if (i.op == spv::OpImageGather) gather(i, lanes, d);
    else if (i.op == spv::OpExtInst) function(i, lanes, d);
    else arithmetic(i, lanes, d);
}

// The operand of a product with powers of two that is a sum with constants and
// was joined with it, or -1
int Generator::scaled_sum(const Instruction& i) {
    for (int o = 0; o < (i.op == spv::OpFDiv ? 1 : 2); ++o) {
        const std::vector<int> l = needed_lanes(i);
        const Words w = map.of(i.ops[size_t(o)]);
        if (l.empty() || size_t(l[0]) >= w.size()) continue;
        const Word& x = w[size_t(l[0])];
        if (x.kind != Word::Value || !use.fused(x.id, x.index)) continue;
        const Instruction* d = map.definition(x.id);
        if (d->op == spv::OpFAdd || d->op == spv::OpFSub) return o;
    }
    return -1;
}

void Generator::arithmetic(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const size_t n = lanes.size();
    auto a = [&](size_t k) { return sources(i.ops[k], lanes); };
    auto per_lane = [&](auto g) { const Vec x = a(0), y = i.ops.size() > 1 ? a(1) : Vec(n); for (size_t k = 0; k < n; ++k) g(x[k], y[k], &d[k]); };
    // Sums that start with a product: d = a * b + d
    auto accumulate = [&](int count, auto left, auto right) {
        const Regs t = d[0].bank == Bank::Output ? e.like(d) : d;
        for (int k = 0; k < count; ++k) {
            const Regs& to = k + 1 == count ? d : t;
            if (k == 0) e.mul(left(k), right(k), &to);
            else e.mad(left(k), right(k), registers(t), &to);
        }
    };
    auto column = [&](Id matrix, int first) { const Words w = map.of(matrix); Vec v; for (int l : lanes) v.push_back(source(w[size_t(first + l)], Kind::Float)); return v; };
    switch (i.op) {
    case spv::OpFAdd: case spv::OpFSub: {
        // Products that only this sum uses become part of it.
        std::vector<int> plain;
        Vec x, y, z;
        Regs dm, ds;
        Vec p, q;
        for (size_t k = 0; k < n; ++k) {
            const size_t l = size_t(lanes[k]);
            Word s[2] = {map.of(i.ops[0]).at(l), map.of(i.ops[1]).at(l)};
            if (i.op == spv::OpFSub) { if (s[1].kind == Word::Constant) s[1].bits ^= 0x80000000u; else s[1].neg = !s[1].neg; }
            int product = -1;
            for (int o = 0; o < 2; ++o) if (s[o].kind == Word::Value && use.fused(s[o].id, s[o].index)) product = o;
            if (product < 0) {
                p.push_back(source(s[0], Kind::Float));
                q.push_back(source(s[1], Kind::Float));
                ds.push_back(d[k]);
                continue;
            }
            const Instruction& mul = *map.definition(s[product].id);
            const size_t w = size_t(s[product].index);
            Src u = source(map.of(mul.ops[0]).at(w), Kind::Float), v = source(map.of(mul.ops[1]).at(mul.op == spv::OpVectorTimesScalar ? 0 : w), Kind::Float);
            if (s[product].neg) u = negate({u})[0];
            x.push_back(u);
            y.push_back(v);
            z.push_back(source(s[1 - product], Kind::Float));
            dm.push_back(d[k]);
        }
        if (!dm.empty()) e.mad(x, y, z, &dm);
        if (!ds.empty()) e.add(p, q, &ds);
        break;
    }
    case spv::OpFMul: case spv::OpVectorTimesScalar: case spv::OpMatrixTimesScalar: case spv::OpFDiv: {
        // (x + c) * 2^n = x * 2^n + c * 2^n, without another rounding
        const int o = scaled_sum(i);
        if (o >= 0) {
            Vec x, y, z;
            for (int l : lanes) {
                const Word s = map.of(i.ops[size_t(o)]).at(size_t(l));
                const Word k = map.of(i.ops[size_t(1 - o)]).at(i.op == spv::OpVectorTimesScalar ? 0 : size_t(l));
                const Instruction& sum = *map.definition(s.id);
                const float factor = (i.op == spv::OpFDiv ? 1 / as_float(k.bits) : as_float(k.bits)) * (s.neg ? -1.0f : 1.0f);
                Word u = map.of(sum.ops[0]).at(size_t(s.index)), c = map.of(sum.ops[1]).at(size_t(s.index));
                float first = factor, second = sum.op == spv::OpFSub ? -factor : factor;
                if (u.kind == Word::Constant) { std::swap(u, c); std::swap(first, second); }
                x.push_back(source(u, Kind::Float));
                y.push_back(Src::number(first));
                z.push_back(Src::number(as_float(c.bits) * second));
            }
            e.mad(x, y, z, &d);
            break;
        }
        if (i.op != spv::OpFDiv) { e.mul(a(0), a(1), &d); break; }
        const Vec x = a(0);
        Vec y = a(1);
        bool constant = true, one = true;
        for (const Src& s : y) constant = constant && s.constant && as_float(s.bits) != 0;
        for (const Src& s : x) one = one && s.constant && s.bits == as_bits(1.0f);
        if (constant) { for (Src& s : y) s = Src::number(1 / as_float(s.bits)); e.mul(x, y, &d); break; }
        if (!e.secondary && i.op == spv::OpFDiv && !reciprocals.empty()) {
            Vec r;
            for (int l : lanes) {
                const Word w = map.of(i.ops[1]).at(size_t(l));
                const auto p = w.kind == Word::Value && !w.neg && !w.abs ? reciprocals.find({w.id, w.index}) : reciprocals.end();
                if (p != reciprocals.end()) r.push_back(Src::reg(p->second));
            }
            if (r.size() == n) { if (one) e.move(d, r); else e.mul(x, r, &d); break; }
        }
        if (one) { rcp(y, &d); break; }
        bool same = true;
        for (const Src& s : y) same = same && s == y[0];
        e.mul(x, same ? Vec(n, rcp({y[0]})[0]) : rcp(y), &d);
        break;
    }
    case spv::OpFMod: case spv::OpFRem: {
        const Vec x = a(0), y = a(1), t = e.mul(x, rcp(y));
        e.mad(y, negate(i.op == spv::OpFMod ? e.floor(t) : truncate(t)), x, &d);
        break;
    }
    case spv::OpDot: { const Vec x = sources(i.ops[0]), y = sources(i.ops[1]); e.dot(x, y, &d[0], clip_plane(d[0])); break; }
    case spv::OpMatrixTimesVector: {
        const int rows = m.words(i.type);
        const Vec v = sources(i.ops[1]);
        // A column that is only added comes first and needs no product.
        size_t alone = 0;
        while (alone < v.size() && !(v[alone].constant && v[alone].bits == as_bits(1.0f))) ++alone;
        if (alone < v.size() && v.size() > 1) {
            const Regs t = d[0].bank == Bank::Output ? e.like(d) : d;
            Vec sum = column(i.ops[0], int(alone) * rows);
            size_t left = v.size() - 1;
            for (size_t k = v.size(); k-- > 0;) {
                if (k == alone) continue;
                const Regs& to = --left ? t : d;
                e.mad(column(i.ops[0], int(k) * rows), Vec(n, v[k]), sum, &to);
                sum = registers(t);
            }
            break;
        }
        accumulate(int(v.size()), [&](int k) { return column(i.ops[0], k * rows); }, [&](int k) { return Vec(n, v[size_t(k)]); });
        break;
    }
    case spv::OpVectorTimesMatrix: {
        const Vec v = sources(i.ops[0]), t = sources(i.ops[1]);
        for (size_t k = 0; k < n; ++k) { const auto c = t.begin() + long(size_t(lanes[k]) * v.size()); e.dot(v, {c, c + long(v.size())}, &d[k]); }
        break;
    }
    case spv::OpMatrixTimesMatrix: {
        const int rows = m.type(m.type(i.type).element).count, inner = m.type_of(i.ops[0]).count;
        const Vec x = sources(i.ops[0]), y = sources(i.ops[1]);
        for (size_t k = 0; k < n;) {
            const int c = lanes[k] / rows;
            size_t end = k;
            while (end < n && lanes[end] / rows == c) ++end;
            const Regs part(d.begin() + long(k), d.begin() + long(end));
            for (int q = 0; q < inner; ++q) {
                Vec u;
                for (size_t w = k; w < end; ++w) u.push_back(x[size_t(q * rows + lanes[w] % rows)]);
                const Vec v(end - k, y[size_t(c * inner + q)]);
                if (q) e.mad(u, v, registers(part), &part); else e.mul(u, v, &part);
            }
            k = end;
        }
        break;
    }
    case spv::OpOuterProduct: {
        const Vec x = sources(i.ops[0]), y = sources(i.ops[1]);
        Vec u, v;
        for (int l : lanes) { u.push_back(x[size_t(l) % x.size()]); v.push_back(y[size_t(l) / x.size()]); }
        e.mul(u, v, &d);
        break;
    }
    case spv::OpDPdx: case spv::OpDPdy: case spv::OpFwidth:
        if (divergent[size_t(block)]) {
            warn("a derivative behind a condition that differs between pixels is 0; calculate it in front of the condition");
            e.move(d, Vec(d.size(), Src::number(0)));
            break;
        }
        if (i.op == spv::OpFwidth) {
            const Vec x = e.plain(a(0));
            e.add(magnitude(e.alu(Opcode::Dsx, x, x)), magnitude(e.alu(Opcode::Dsy, x, x)), &d);
        } else {
            const Vec x = e.plain(a(0));
            e.alu(i.op == spv::OpDPdx ? Opcode::Dsx : Opcode::Dsy, x, x, &d);
        }
        break;
    case spv::OpSelect: {
        const Words c = map.of(i.ops[0]);
        std::vector<Condition> t;
        for (int l : lanes) t.push_back(c.size() == 1 && !t.empty() ? t[0] : condition(c[c.size() == 1 ? 0 : size_t(l)]));
        e.select(t, a(1), a(2), &d);
        break;
    }
    case spv::OpLogicalAnd: e.alu(Opcode::Min, a(0), a(1), &d); break;
    case spv::OpLogicalOr: e.alu(Opcode::Max, a(0), a(1), &d); break;
    case spv::OpAny: case spv::OpAll: {
        const Vec v = sources(i.ops[0]);
        Vec r{v[0]};
        const Opcode o = i.op == spv::OpAny ? Opcode::Max : Opcode::Min;
        for (size_t k = 1; k < v.size(); ++k) r = e.alu(o, r, {v[k]}, k + 1 == v.size() ? &d : nullptr);
        break;
    }
    case spv::OpIsNan: case spv::OpIsInf: {
        std::vector<Condition> t;
        for (int l : lanes) {
            Condition c;
            c.kind = i.op == spv::OpIsNan ? Condition::Less : Condition::Equal;
            c.is_signed = true;
            Word w = map.of(i.ops[0]).at(size_t(l));
            w.neg = w.abs = false;
            c.a = Src::raw(0x7f800000u);
            c.b = e.bits(Opcode::And, source(w, Kind::Int), Src::raw(0x7fffffffu));
            t.push_back(c);
        }
        e.select(t, e.splat(1, n), e.splat(0, n), &d);
        break;
    }
    case spv::OpVectorExtractDynamic: {
        const Vec v = sources(i.ops[0]);
        const Src index = source(i.ops[1], 0);
        e.move(d, {v[0]});
        for (size_t k = 1; k < v.size(); ++k) {
            Condition c;
            c.kind = Condition::Equal;
            c.a = index;
            c.b = Src::raw(uint32_t(k));
            e.predicate(0, c);
            e.move(d, {v[k]}, 1);
        }
        break;
    }
    case spv::OpVectorInsertDynamic: {
        e.move(d, a(0));
        const Src x = source(i.ops[1], 0), index = source(i.ops[2], 0);
        for (size_t k = 0; k < n; ++k) {
            Condition c;
            c.kind = Condition::Equal;
            c.a = index;
            c.b = Src::raw(uint32_t(lanes[k]));
            if (index.constant) { c.kind = Condition::Fixed; c.value = index.bits == uint32_t(lanes[k]); }
            e.predicate(0, c);
            e.move({d[k]}, {x}, 1);
        }
        break;
    }
    case spv::OpConvertSToF: per_lane([&](Src x, Src, const Reg* r) { e.to_float(x, true, r); }); break;
    case spv::OpConvertUToF: per_lane([&](Src x, Src, const Reg* r) { e.to_float(x, false, r); }); break;
    case spv::OpConvertFToS: case spv::OpConvertFToU: {
        // Array indices need only 16 bits, and one instruction makes them. Measured: it does not cut
        // fractions off. Below zero only numbers above -1 are allowed, and they become 0.
        const Vec x = a(0);
        for (size_t k = 0; k < n; ++k) {
            const auto& users = use.users(i.id, lanes[k]);
            const bool index = !users.empty() && std::all_of(users.begin(), users.end(), [&](const Instruction* u) { return u->op == spv::OpLoad && in_buffer(map.storage(map.pointer(u->ops[0]).variable)); });
            if (index) e.pack(d[k], e.floor(magnitude({x[k]}))[0], Part::S16, 0);
            else e.to_integer((i.op == spv::OpConvertFToS ? truncate({x[k]}) : e.floor({x[k]}))[0], &d[k]);
        }
        break;
    }
    case spv::OpIAdd: per_lane([&](Src x, Src y, const Reg* r) { e.integer_add(x, y, r); }); break;
    case spv::OpISub: per_lane([&](Src x, Src y, const Reg* r) { e.integer_sub(x, y, r); }); break;
    case spv::OpSNegate: per_lane([&](Src x, Src, const Reg* r) { e.integer_sub(Src::raw(0), x, r); }); break;
    case spv::OpIMul:
        per_lane([&](Src x, Src y, const Reg* r) {
            if (x.constant) std::swap(x, y);
            if (y.constant && y.bits && !(y.bits & (y.bits - 1))) e.bits(Opcode::Shl, x, Src::raw(uint32_t(__builtin_ctz(y.bits))), r);
            else e.integer_mad(x, y, Src::raw(0), false, false, r);
        });
        break;
    case spv::OpUDiv: case spv::OpSDiv: case spv::OpUMod: case spv::OpSRem: case spv::OpSMod: integer_divide(i, lanes, d); break;
    case spv::OpShiftLeftLogical: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::Shl, x, y, r); }); break;
    case spv::OpShiftRightLogical: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::Shr, x, y, r); }); break;
    case spv::OpShiftRightArithmetic: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::Asr, x, y, r); }); break;
    case spv::OpBitwiseAnd: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::And, x, y, r); }); break;
    case spv::OpBitwiseOr: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::Or, x, y, r); }); break;
    case spv::OpBitwiseXor: per_lane([&](Src x, Src y, const Reg* r) { e.bits(Opcode::Xor, x, y, r); }); break;
    case spv::OpNot: per_lane([&](Src x, Src, const Reg* r) { e.bits(Opcode::Xor, x, Src::raw(0xffffffffu), r); }); break;
    case spv::OpBitFieldUExtract: case spv::OpBitFieldSExtract: case spv::OpBitFieldInsert: {
        const bool insert = i.op == spv::OpBitFieldInsert, sign = i.op == spv::OpBitFieldSExtract;
        const Src offset = source(i.ops[insert ? 2 : 1], 0), count = source(i.ops[insert ? 3 : 2], 0);
        // count ones; a shift by 32 is not possible, so in two steps
        Src mask;
        if (count.constant) mask = Src::raw(count.bits >= 32 ? 0xffffffffu : (1u << count.bits) - 1);
        else {
            const Src half = e.bits(Opcode::Shr, count, Src::raw(1)), rest = e.integer_sub(count, half);
            mask = e.bits(Opcode::Xor, e.bits(Opcode::Shl, e.bits(Opcode::Shl, Src::raw(0xffffffffu), half), rest), Src::raw(0xffffffffu));
        }
        for (size_t k = 0; k < n; ++k) {
            const Src x = source(i.ops[0], lanes[k]);
            if (insert) {
                const Src y = e.bits(Opcode::Shl, e.bits(Opcode::And, source(i.ops[1], lanes[k]), mask), offset);
                const Src keep = e.bits(Opcode::Xor, e.bits(Opcode::Shl, mask, offset), Src::raw(0xffffffffu));
                e.bits(Opcode::Or, e.bits(Opcode::And, x, keep), y, &d[k]);
                continue;
            }
            const Src y = e.bits(Opcode::And, e.bits(Opcode::Shr, x, offset), mask, sign ? nullptr : &d[k]);
            if (!sign) continue;
            // (y ^ top) - top with the highest bit of the field
            const Src top = e.bits(Opcode::Xor, mask, e.bits(Opcode::Shr, mask, Src::raw(1)));
            e.integer_sub(e.bits(Opcode::Xor, y, top), top, &d[k]);
        }
        break;
    }
    default:
        if (is_compare(i.op)) {
            std::vector<Condition> t;
            for (int l : lanes) t.push_back(compare(i, l));
            e.select(t, e.splat(1, n), e.splat(0, n), &d);
            break;
        }
        throw Error(std::string("not supported: ") + spirv::op_name(i.op));
    }
}

// Unsigned division with float numbers: two estimates that are never too
// high, and one correction.
Src Generator::integer_divide(const Src& a, const Src& b, Src* rest) {
    const Src less = Src::number(1 - 1.0f / (1 << 20));
    const Src inverse = e.mul(rcp({e.to_float(b, false)}), {less})[0];
    auto estimate = [&](const Src& x) { return e.to_integer(e.floor(e.mul({e.to_float(x, false)}, {inverse}))[0]); };
    auto remains = [&](const Src& x, const Src& q) { return e.integer_mad(q, b, x, true); };
    const Src q1 = estimate(a), r1 = remains(a, q1);
    const Src q2 = estimate(r1), r2 = remains(r1, q2);
    const Regs q = e.scratch(1), r = e.scratch(1);
    e.integer_add(q1, q2, &q[0]);
    e.move(r, {r2});
    Condition more;
    more.kind = Condition::Less;
    more.a = r2;
    more.b = b;
    e.predicate(0, more, true);
    const Src next = e.integer_add(Src::reg(q[0]), Src::raw(1)), smaller = e.integer_sub(r2, b);
    e.move(q, {next}, 1);
    e.move(r, {smaller}, 1);
    *rest = Src::reg(r[0]);
    return Src::reg(q[0]);
}

void Generator::integer_divide(const Instruction& i, const std::vector<int>& lanes, const Regs& d) {
    const bool is_signed = i.op == spv::OpSDiv || i.op == spv::OpSRem || i.op == spv::OpSMod, quotient = i.op == spv::OpUDiv || i.op == spv::OpSDiv;
    for (size_t k = 0; k < lanes.size(); ++k) {
        const Src a = source(i.ops[0], lanes[k]), b = source(i.ops[1], lanes[k]);
        if (!is_signed && b.constant && b.bits && !(b.bits & (b.bits - 1))) {
            if (quotient) e.bits(Opcode::Shr, a, Src::raw(uint32_t(__builtin_ctz(b.bits))), &d[k]);
            else e.bits(Opcode::And, a, Src::raw(b.bits - 1), &d[k]);
            continue;
        }
        Src rest;
        if (!is_signed) {
            const Src q = integer_divide(a, b, &rest);
            e.move({d[k]}, {quotient ? q : rest});
            e.release_scratch();
            continue;
        }
        // With absolute values; the shift by 31 gives -1 for negative numbers.
        auto sign = [&](const Src& x) { return x.constant ? Src::raw(uint32_t(int32_t(x.bits) >> 31)) : e.bits(Opcode::Asr, x, Src::raw(31)); };
        auto flip = [&](const Src& x, const Src& s, const Reg* to) { return e.integer_sub(e.bits(Opcode::Xor, x, s), s, to); };
        const Src sa = sign(a), sb = sign(b);
        const Src q = integer_divide(flip(a, sa, nullptr), flip(b, sb, nullptr), &rest);
        if (quotient) flip(q, e.bits(Opcode::Xor, sa, sb), &d[k]);
        else if (i.op == spv::OpSRem) flip(rest, sa, &d[k]);
        else {
            // The result has the sign of b.
            const Src r = flip(rest, sa, nullptr);
            e.move({d[k]}, {r});
            Condition c;
            c.kind = Condition::Equal;
            c.a = r;
            c.b = Src::raw(0);
            const Src other = e.bits(Opcode::Xor, sa, sb), sum = e.integer_add(r, b);
            e.predicate(0, c, true);
            usse::Instruction t; // p0 = p0 and the signs differ
            t.op = Opcode::TestBits;
            t.d = {Bank::Predicate, 0};
            t.predicate = 1;
            t.s[0].r = other.r;
            t.s[1].r = {Bank::Immediate, 0};
            t.test = Test::Eq;
            t.inverted = true;
            e.emit(t);
            e.move({d[k]}, {sum}, 1);
        }
        e.release_scratch();
    }
}

} // namespace vsc::backend
