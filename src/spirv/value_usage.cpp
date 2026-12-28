#include "vita_shaderc/spirv/value_usage.hpp"

#include <cmath>
#include <algorithm>

namespace vsc::backend {

bool is_compare(spv::Op o) {
    switch (o) {
    case spv::OpIEqual: case spv::OpINotEqual: case spv::OpUGreaterThan: case spv::OpSGreaterThan: case spv::OpUGreaterThanEqual: case spv::OpSGreaterThanEqual:
    case spv::OpULessThan: case spv::OpSLessThan: case spv::OpULessThanEqual: case spv::OpSLessThanEqual: case spv::OpFOrdEqual: case spv::OpFUnordEqual:
    case spv::OpFOrdNotEqual: case spv::OpFUnordNotEqual: case spv::OpFOrdLessThan: case spv::OpFUnordLessThan: case spv::OpFOrdGreaterThan:
    case spv::OpFUnordGreaterThan: case spv::OpFOrdLessThanEqual: case spv::OpFUnordLessThanEqual: case spv::OpFOrdGreaterThanEqual:
    case spv::OpFUnordGreaterThanEqual: case spv::OpLogicalEqual: case spv::OpLogicalNotEqual: return true;
    default: return false;
    }
}

Usage::Usage(const Module& module, ValueMap& values) : m(module), f(module.main()), map(values) {
    int n = 0, at = 0;
    for (const Instruction& v : m.variables)
        if (!in_buffer(spv::StorageClass(v.ops[0])) && v.ops[0] != spv::StorageClassUniformConstant) { base[v.id] = n; n += m.words(m.pointee(v.id)); }
    for (size_t k = 0; k < f.blocks.size(); ++k) {
        begins.push_back(at);
        at += int(f.blocks[k].code.size());
        for (const Instruction& i : f.blocks[k].code) {
            block_of[&i] = int(k);
            if (i.op == spv::OpVariable) { base[i.id] = n; n += m.words(m.pointee(i.id)); }
            else if (i.id && result_words(i)) { base[i.id] = n; n += result_words(i); }
        }
    }
    need.assign(size_t(n), 0);
    joined.assign(size_t(n), 0);
    used_by.resize(size_t(n));
}

int Usage::result_words(const Instruction& i) const {
    if (!i.type) return 0;
    const Type& t = m.type(i.type);
    if (t.kind == Type::Pointer || t.kind == Type::Void) return 0;
    return m.words(i.type);
}
int Usage::slot(Id id, int w) const {
    const auto it = base.find(id);
    return it == base.end() ? -1 : it->second + w;
}
bool Usage::needed(Id id, int w) const { const int s = slot(id, w); return s >= 0 && need[size_t(s)]; }
bool Usage::needed(const Instruction& i) const {
    for (int w = 0, n = result_words(i); w < n; ++w) if (needed(i.id, w)) return true;
    return false;
}
bool Usage::fused(Id id, int w) const { const int s = slot(id, w); return s >= 0 && joined[size_t(s)]; }
Range Usage::range(Id id, int w) const { const int s = slot(id, w); return s < 0 ? Range() : ranges[size_t(s)]; }
bool Usage::leaves(int block, Id id, int w) const { const int s = slot(id, w); return s >= 0 && live_out[size_t(block)][size_t(s)]; }
const std::set<const Instruction*>& Usage::users(Id id, int w) const {
    static const std::set<const Instruction*> none;
    const int s = slot(id, w);
    return s < 0 ? none : used_by[size_t(s)];
}

Words Usage::touched(const Pointer& p, int w) const {
    std::vector<int> at{p.offset + w};
    for (const Index& i : p.dynamic) {
        std::vector<int> more;
        for (int a : at) for (int k = 0; k < i.count; ++k) more.push_back(a + k * i.stride);
        at = std::move(more);
    }
    Words r;
    for (int a : at) r.push_back(Word::value(p.variable, a));
    return r;
}

Words Usage::direct(const Instruction& i, int w) const {
    Words r;
    auto word = [&](Id id, int k) { r.push_back(map.of(id).at(size_t(k))); };
    auto all = [&](Id id) { const Words& x = map.of(id); r.insert(r.end(), x.begin(), x.end()); };
    auto lane = [&](Id id) { const Words& x = map.of(id); if (!x.empty()) r.push_back(x[x.size() == 1 ? 0 : size_t(w)]); };
    auto indices = [&](const Pointer& p) { for (const Index& k : p.dynamic) r.push_back(k.value); };
    switch (i.op) {
    case spv::OpVariable: if (i.ops.size() > 1) all(i.ops[1]); break;
    case spv::OpLoad: {
        const Pointer p = map.pointer(i.ops[0]);
        if (!in_buffer(map.storage(p.variable))) r = touched(p, w);
        indices(p);
        break;
    }
    case spv::OpStore: {
        const Pointer p = map.pointer(i.ops[0]);
        const Words& x = map.of(i.ops[1]);
        for (size_t k = 0; k < x.size(); ++k) if (!deferred.count({&i, int(k)})) r.push_back(x[k]);
        indices(p);
        break;
    }
    case spv::OpAccessChain: case spv::OpInBoundsAccessChain: case spv::OpSampledImage: case spv::OpBranch: case spv::OpKill: case spv::OpUnreachable: break;
    case spv::OpReturn: r = finals; break;
    case spv::OpBranchConditional: case spv::OpSwitch: all(i.ops[0]); break;
    case spv::OpVectorTimesScalar: case spv::OpMatrixTimesScalar: word(i.ops[0], w); word(i.ops[1], 0); break;
    case spv::OpMatrixTimesVector: {
        const int rows = m.words(i.type), columns = int(map.of(i.ops[1]).size());
        for (int c = 0; c < columns; ++c) { word(i.ops[0], c * rows + w); word(i.ops[1], c); }
        break;
    }
    case spv::OpVectorTimesMatrix: {
        const int rows = int(map.of(i.ops[0]).size());
        for (int k = 0; k < rows; ++k) { word(i.ops[0], k); word(i.ops[1], w * rows + k); }
        break;
    }
    case spv::OpMatrixTimesMatrix: {
        const int rows = m.type(m.type(i.type).element).count, inner = m.type_of(i.ops[0]).count;
        for (int k = 0; k < inner; ++k) { word(i.ops[0], k * rows + w % rows); word(i.ops[1], w / rows * inner + k); }
        break;
    }
    case spv::OpOuterProduct: {
        const int rows = int(map.of(i.ops[0]).size());
        word(i.ops[0], w % rows);
        word(i.ops[1], w / rows);
        break;
    }
    case spv::OpDot: all(i.ops[0]); all(i.ops[1]); break;
    case spv::OpAny: case spv::OpAll: all(i.ops[0]); break;
    case spv::OpVectorExtractDynamic: all(i.ops[0]); all(i.ops[1]); break;
    case spv::OpVectorInsertDynamic: word(i.ops[0], w); all(i.ops[1]); all(i.ops[2]); break;
    case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: {
        if (early.count(&i)) break;
        all(i.ops[1]);
        for (size_t k = 3; k < i.ops.size(); ++k) all(i.ops[k]);
        break;
    }
    case spv::OpImageGather: all(i.ops[1]); all(i.ops[2]); break;
    case spv::OpPhi: for (size_t k = 0; k < i.ops.size(); k += 2) word(i.ops[k], w); break;
    case spv::OpExtInst:
        switch (i.ops[1]) {
        case GLSLstd450Length: case GLSLstd450Distance: case GLSLstd450Cross: case GLSLstd450Normalize: case GLSLstd450FaceForward: case GLSLstd450Reflect:
        case GLSLstd450Refract: case GLSLstd450Determinant: case GLSLstd450MatrixInverse: case GLSLstd450PackSnorm4x8: case GLSLstd450PackUnorm4x8:
        case GLSLstd450PackSnorm2x16: case GLSLstd450PackUnorm2x16: case GLSLstd450PackHalf2x16:
            for (size_t k = 2; k < i.ops.size(); ++k) all(i.ops[k]);
            break;
        default: for (size_t k = 2; k < i.ops.size(); ++k) lane(i.ops[k]); break;
        }
        break;
    default: for (Id id : i.ops) lane(id); break;
    }
    return r;
}

Words Usage::operands(const Instruction& i, int w) const {
    Words r;
    for (const Word& x : direct(i, w)) {
        if (x.kind == Word::Value && fused(x.id, x.index)) {
            const Words inner = operands(*map.definition(x.id), x.index);
            r.insert(r.end(), inner.begin(), inner.end());
        } else r.push_back(x);
    }
    return r;
}

void Usage::demand() {
    std::fill(need.begin(), need.end(), 0);
    for (auto& u : used_by) u.clear();
    std::vector<std::pair<Id, int>> work;
    auto use = [&](const Instruction& i, int w) {
        for (const Word& x : operands(i, w)) {
            if (x.kind != Word::Value) continue;
            const int s = slot(x.id, x.index);
            if (s < 0) continue;
            used_by[size_t(s)].insert(&i);
            if (!need[size_t(s)]) { need[size_t(s)] = 1; work.push_back({x.id, x.index}); }
        }
    };
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code)
            if (i.op == spv::OpStore || i.op == spv::OpReturn || i.op == spv::OpBranchConditional || i.op == spv::OpSwitch || i.op == spv::OpVariable) use(i, 0);
    while (!work.empty()) {
        const auto [id, w] = work.back();
        work.pop_back();
        const Instruction* i = map.definition(id);
        if (i && i->op != spv::OpVariable) use(*i, w);
    }
}

// a && b && c decides about a branch or a selection as a list of tests. a || b
// is the opposite of such a list, but a list within its opposite is none.
void Usage::fuse_logic() {
    std::map<const Instruction*, bool> either; // joined ones, and whether their list is inverted
    for (const spirv::Block& b : f.blocks)
        for (size_t k = b.code.size(); k-- > 0;) {
            const Instruction& i = b.code[k];
            if ((i.op != spv::OpLogicalAnd && i.op != spv::OpLogicalOr) || result_words(i) != 1 || !needed(i.id, 0) || users(i.id, 0).size() != 1) continue;
            const Instruction* u = *users(i.id, 0).begin();
            if (block_of.at(u) != block_of.at(&i)) continue;
            const bool is_or = i.op == spv::OpLogicalOr;
            if (u->op == spv::OpBranchConditional || u->op == spv::OpSelect) {
                bool ok = true;
                if (u->op == spv::OpSelect) for (int s = 1; s < 3; ++s) for (const Word& x : map.of(u->ops[size_t(s)])) ok = ok && !(x.kind == Word::Value && x.id == i.id);
                if (ok) either[&i] = is_or;
            } else if (either.count(u)) {
                bool same = true;
                int count = 0;
                for (int s = 0; s < 2; ++s) {
                    const Word x = map.of(u->ops[size_t(s)]).at(0);
                    if (x.kind != Word::Value || x.id != i.id) continue;
                    ++count;
                    same = same && (x.neg != either[u]) == is_or;
                }
                if (same && count == 1) either[&i] = is_or;
            }
        }
    for (const auto& x : either) joined[size_t(slot(x.first->id, 0))] = 1;
    demand();
}

void Usage::fuse() {
    fuse_logic();
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if ((i.op == spv::OpFAdd || i.op == spv::OpFSub) && !m.has(i.id, spv::DecorationNoContraction)) {
                for (int w = 0, n = result_words(i); w < n; ++w) {
                    if (!needed(i.id, w)) continue;
                    for (int k = 1; k >= 0; --k) {
                        const Word x = map.of(i.ops[size_t(k)]).at(size_t(w));
                        if (x.kind != Word::Value || x.abs || users(x.id, x.index).size() != 1) continue;
                        const Instruction* d = map.definition(x.id);
                        if ((d->op != spv::OpFMul && d->op != spv::OpVectorTimesScalar) || block_of.at(d) != block_of.at(&i)) continue;
                        if (m.has(x.id, spv::DecorationNoContraction)) continue;
                        if (uniform.count(d) && !uniform.count(&i)) continue; // better calculated once
                        if (relaxed.count(d) != relaxed.count(&i)) continue;
                        // The same word must not be the other operand or belong to another lane.
                        int count = 0;
                        for (int q = 0; q < n; ++q) if (needed(i.id, q)) for (int o = 0; o < 2; ++o) { const Word y = map.of(i.ops[size_t(o)]).at(size_t(q)); count += y.kind == Word::Value && y.id == x.id && y.index == x.index; }
                        if (count != 1) continue;
                        joined[size_t(slot(x.id, x.index))] = 1;
                        break;
                    }
                }
            } else if (is_compare(i.op)) {
                bool ok = true, any = false;
                for (int w = 0, n = result_words(i); w < n && ok; ++w) {
                    if (!needed(i.id, w)) continue;
                    any = true;
                    ok = users(i.id, w).size() <= 2;
                    for (const Instruction* u : users(i.id, w)) {
                        if (block_of.at(u) != block_of.at(&i) || (u->op != spv::OpSelect && u->op != spv::OpBranchConditional)) { ok = false; break; }
                        // Selected values may be conditions too.
                        if (u->op != spv::OpSelect) continue;
                        for (int k = 1; k < 3; ++k) for (const Word& x : map.of(u->ops[size_t(k)])) ok = ok && !(x.kind == Word::Value && x.id == i.id);
                    }
                }
                if (ok && any) for (int w = 0, n = result_words(i); w < n; ++w) joined[size_t(slot(i.id, w))] = 1;
            }
        }
    demand();
    fuse_scaled_sums();
}

// (x + c) * 2^n with one use of the sum becomes one instruction.
void Usage::fuse_scaled_sums() {
    auto exact = [](float v) { int n; return std::fabs(std::frexp(v, &n)) == 0.5f && n > -20 && n < 20; };
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if ((i.op != spv::OpFMul && i.op != spv::OpVectorTimesScalar && i.op != spv::OpFDiv) || m.has(i.id, spv::DecorationNoContraction) || relaxed.count(&i)) continue;
            for (int o = 0; o < (i.op == spv::OpFMul ? 2 : 1); ++o) {
                std::vector<int> sums;
                bool ok = true, any = false;
                for (int w = 0, n = result_words(i); w < n && ok; ++w) {
                    if (!needed(i.id, w)) continue;
                    any = true;
                    if (fused(i.id, w)) { ok = false; break; }
                    const Word x = map.of(i.ops[size_t(o)]).at(size_t(w)), k = map.of(i.ops[size_t(1 - o)]).at(i.op == spv::OpVectorTimesScalar ? 0 : size_t(w));
                    ok = x.kind == Word::Value && !x.abs && k.kind == Word::Constant && exact(as_float(k.bits)) && users(x.id, x.index).size() == 1 && !fused(x.id, x.index);
                    const Instruction* d = ok ? map.definition(x.id) : nullptr;
                    ok = ok && d && (d->op == spv::OpFAdd || d->op == spv::OpFSub) && !relaxed.count(d) && block_of.at(d) == block_of.at(&i) && !m.has(x.id, spv::DecorationNoContraction);
                    if (!ok) break;
                    const Word p = map.of(d->ops[0]).at(size_t(x.index)), q = map.of(d->ops[1]).at(size_t(x.index));
                    ok = (p.kind == Word::Constant) != (q.kind == Word::Constant) && p.kind != Word::Undefined && q.kind != Word::Undefined;
                    if (!ok) break;
                    const Word &c = p.kind == Word::Constant ? p : q, &v = p.kind == Word::Constant ? q : p;
                    const float size = std::fabs(as_float(c.bits));
                    ok = !fused(v.id, v.index) && size > 1e-20f && size < 1e20f;
                    sums.push_back(slot(x.id, x.index));
                }
                std::vector<int> once = sums;
                std::sort(once.begin(), once.end());
                if (!ok || !any || std::adjacent_find(once.begin(), once.end()) != once.end()) continue;
                for (int s : sums) joined[size_t(s)] = 1;
                break;
            }
        }
    demand();
}

bool Usage::enters(int block, Id id, int w) const {
    const int s = slot(id, w);
    return s >= 0 && live_in[size_t(block)][size_t(s)];
}
bool Usage::used_from(int block, int position, Id id, int w) const {
    const int s = slot(id, w);
    if (s < 0) return false;
    if (live_out[size_t(block)][size_t(s)]) return true;
    for (int at : reads[size_t(s)]) if (at >= position && at <= end(block)) return true;
    return false;
}
int Usage::home(Id id) const {
    const Instruction* d = map.definition(id);
    const auto b = d ? block_of.find(d) : block_of.end();
    return b == block_of.end() ? -1 : b->second;
}

void Usage::find_ranges(const std::set<const Instruction*>& skip) {
    const size_t n = need.size(), blocks = f.blocks.size();
    ranges.assign(n, {});
    reads.assign(n, {});
    std::vector<std::vector<char>> in(blocks, std::vector<char>(n)), generated = in, defined = in;
    live_out = in;
    auto extend = [&](size_t s, int at) {
        Range& r = ranges[s];
        if (r.first < 0 || at < r.first) r.first = at;
        r.last = std::max(r.last, at);
    };
    auto variable = [&](Id id) { const Instruction* d = map.definition(id); return d && d->op == spv::OpVariable && !map.stable[id]; };
    std::vector<std::pair<size_t, int>> accesses; // of variables that change
    for (size_t b = 0; b < blocks; ++b) {
        int at = begins[b];
        for (const Instruction& i : f.blocks[b].code) {
            const int here = at++;
            if (i.op == spv::OpStore || i.op == spv::OpVariable) {
                const Pointer p = map.pointer(i.op == spv::OpStore ? i.ops[0] : i.id);
                if (!in_buffer(map.storage(p.variable)))
                    for (int w = 0, c = m.words(p.type); w < c; ++w) for (const Word& x : touched(p, w)) if (needed(x.id, x.index)) accesses.push_back({size_t(slot(x.id, x.index)), here});
            }
            if (skip.count(&i)) continue;
            const int results = result_words(i);
            if (i.op == spv::OpPhi) {
                // The moves happen at the end of the blocks in front of it.
                for (int w = 0; w < results; ++w) {
                    if (!needed(i.id, w)) continue;
                    const size_t s = size_t(slot(i.id, w));
                    defined[b][s] = 1;
                    extend(s, begins[b]);
                    for (size_t k = 0; k < i.ops.size(); k += 2) {
                        const auto p = f.index.find(i.ops[k + 1]);
                        if (p == f.index.end() || !f.blocks[size_t(p->second)].reachable) continue;
                        extend(s, end(p->second));
                    }
                }
                continue;
            }
            for (int w = 0; w < std::max(results, 1); ++w) {
                if (results && !needed(i.id, w)) continue;
                if (results && fused(i.id, w)) continue;
                for (const Word& x : operands(i, w)) {
                    if (x.kind != Word::Value) continue;
                    const int s = slot(x.id, x.index);
                    if (s < 0) continue;
                    if (variable(x.id)) { accesses.push_back({size_t(s), here}); continue; }
                    extend(size_t(s), here);
                    reads[size_t(s)].push_back(here);
                    if (!defined[b][size_t(s)]) generated[b][size_t(s)] = 1;
                }
            }
            for (int w = 0; w < results; ++w)
                if (needed(i.id, w) && !fused(i.id, w)) {
                    const size_t s = size_t(slot(i.id, w));
                    if (!early.count(&i)) defined[b][s] = 1; // else the value is there from the start
                    extend(s, here);
                }
        }
    }
    // Phi operands are read at the end of the block they come from.
    std::vector<std::vector<char>> edge(blocks, std::vector<char>(n));
    for (size_t b = 0; b < blocks; ++b)
        for (const Instruction& i : f.blocks[b].code) {
            if (i.op != spv::OpPhi) break;
            for (int w = 0, c = result_words(i); w < c; ++w) {
                if (!needed(i.id, w)) continue;
                for (size_t k = 0; k < i.ops.size(); k += 2) {
                    const auto p = f.index.find(i.ops[k + 1]);
                    const Word x = map.of(i.ops[k]).at(size_t(w));
                    if (p == f.index.end() || x.kind != Word::Value) continue;
                    const int s = slot(x.id, x.index);
                    if (s >= 0) { edge[size_t(p->second)][size_t(s)] = 1; extend(size_t(s), end(p->second)); }
                }
            }
        }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = blocks; b-- > 0;) {
            std::vector<char>& out = live_out[b];
            out = edge[b];
            for (int s : f.blocks[b].next) for (size_t k = 0; k < n; ++k) out[k] = char(out[k] | in[size_t(s)][k]);
            for (size_t k = 0; k < n; ++k) {
                const char v = char(generated[b][k] || (out[k] && !defined[b][k]));
                if (v != in[b][k]) { in[b][k] = v; changed = true; }
            }
        }
    }
    for (size_t b = 0; b < blocks; ++b)
        for (size_t k = 0; k < n; ++k) {
            if (in[b][k]) extend(k, begins[b]);
            if (live_out[b][k]) extend(k, end(int(b)));
        }
    live_in = in;
    // Variables live from their first to their last access, and through every
    // loop that contains one of them.
    const std::vector<spirv::Loop> loops = spirv::loops(f);
    for (const auto& [s, at] : accesses) {
        extend(s, at);
        for (const spirv::Loop& l : loops) {
            const int from = begins[size_t(l.header)], to = end(l.last);
            if (at >= from && at <= to) { extend(s, from); extend(s, to); }
        }
    }
}

} // namespace vsc::backend
