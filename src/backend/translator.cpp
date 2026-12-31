#include "vita_shaderc/backend/translator.hpp"

#include <algorithm>
#include <cmath>

#include "vita_shaderc/backend/generator.hpp"
#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"
#include "vita_shaderc/usse/scheduler.hpp"

namespace vsc::backend {

using usse::Lanes;

Generator::Generator(const Module& module, const Options& o, const Layout& l) : m(module), options(o), layout(l), f(module.main()), map(module, l.fold), use(module, map) {
    fragment = m.stage == Stage::Fragment;
    loops = spirv::loops(f);
}

// ---- uniforms ----

void Generator::place_uniforms() {
    out.uniforms = gxm::map_uniforms(m);
    const gxm::Buffer* main = nullptr;
    for (const gxm::Buffer& b : out.uniforms.buffers) if (b.number == gxm::default_buffer) main = &b;
    int bytes = 0;
    if (main) {
        // The start of the buffer lies in registers, up to the first word that
        // is read with a variable index.
        ValueMap probe(m);
        std::vector<std::pair<int, int>> reads;
        bytes = std::min(layout.uniform_words, main->words) * 4;
        int used = 0;
        for (const spirv::Block& b : f.blocks)
            for (const Instruction& i : b.code) {
                if (i.op != spv::OpLoad) continue;
                const Type& t = m.type(i.type);
                if (t.kind == Type::SampledImage || t.kind == Type::Image || t.kind == Type::Sampler) continue;
                const Pointer p = probe.pointer(i.ops[0]);
                if (p.variable != main->variable) continue;
                const std::vector<int> at = probe.layout(p);
                const int low = *std::min_element(at.begin(), at.end()), high = *std::max_element(at.begin(), at.end()) + 4;
                if (!p.dynamic.empty()) bytes = std::min(bytes, low);
                else reads.push_back({low, high});
                used = std::max(used, high);
            }
        bytes = std::min(bytes, used);
        for (bool changed = true; changed;) {
            changed = false;
            for (const auto& r : reads) if (r.first < bytes && r.second > bytes) { bytes = r.first; changed = true; }
        }
        map.default_buffer = main->variable;
        map.register_bytes = bytes;
    }
    out.register_words = bytes / 4;
}

// ---- outputs ----

void Generator::plan_outputs() {
    int at = 4, returns = -1;
    out.output_register.assign(out.interface.outputs.size(), -1);
    out.output_used.assign(out.interface.outputs.size(), 0);
    struct Store { const Instruction* i; int block, word; };
    std::map<std::pair<Id, int>, std::vector<Store>> stores;
    std::set<Id> complicated;
    for (size_t b = 0; b < f.blocks.size(); ++b)
        for (const Instruction& i : f.blocks[b].code) {
            if (i.op == spv::OpReturn) returns = int(b);
            if (i.op != spv::OpStore && i.op != spv::OpLoad) continue;
            const Type& t = m.type_of(i.ops[0]);
            if (t.kind == Type::Pointer && t.storage != spv::StorageClassOutput) continue;
            const Pointer p = map.pointer(i.ops[0]);
            if (i.op == spv::OpLoad || !p.dynamic.empty()) complicated.insert(p.variable);
            if (i.op == spv::OpStore) for (int k = 0, n = m.words(p.type); k < n; ++k) for (const Word& w : use.touched(p, k)) stores[{w.id, w.index}].push_back({&i, int(b), k});
        }
    for (const Instruction& v : m.variables) if (v.ops.size() > 1) complicated.insert(v.id);
    for (size_t k = 0; k < out.interface.outputs.size(); ++k) {
        const gxm::Output& o = out.interface.outputs[k];
        bool used = o.kind == gxm::Output::Position;
        for (int c = 0; c < o.components; ++c) {
            const Instruction* v = o.variable[c] ? map.definition(o.variable[c]) : nullptr;
            used = used || (v && (v->ops.size() > 1 || stores.count({o.variable[c], o.word[c]})));
        }
        out.output_used[k] = used;
        if (!used) continue;
        if (o.kind == gxm::Output::Clip && o.location >= 100) throw Error("not supported: gl_CullDistance");
        if (o.kind == gxm::Output::Depth) out.writes_depth = true;
        int reg = -1;
        if (!fragment) {
            if (o.kind == gxm::Output::Position) reg = 0;
            else { reg = at; at += o.kind == gxm::Output::Location ? std::max(o.components, 2) : 1; }
            out.output_register[k] = reg;
        }
        for (int c = 0; c < o.components; ++c) {
            const std::pair<Id, int> key{o.variable[c], o.word[c]};
            Final x{k, c, {}};
            if (key.first && (stores.count(key) || complicated.count(key.first))) {
                const std::vector<Store>& s = stores[key];
                if (s.size() == 1 && !complicated.count(key.first) && returns >= 0 && spirv::dominates(f, s[0].block, returns)) {
                    // The result is written at the end.
                    x.value = map.of(s[0].i->ops[1]).at(size_t(s[0].word));
                    use.deferred.insert({s[0].i, s[0].word});
                } else if (!fragment && o.kind != gxm::Output::Clip && !complicated.count(key.first)) in_place[key] = {Bank::Output, reg + c};
                else x.value = Word::value(key.first, key.second);
            }
            finals.push_back(x);
        }
    }
    if (at > 60) throw Error("the program has too many outputs");
    out.output_words = fragment ? 0 : at;
    for (const Final& x : finals) use.finals.push_back(x.value);
}

int Generator::clip_plane(Reg r) const {
    if (fragment || r.bank != Bank::Output) return 0;
    for (size_t k = 0; k < out.interface.outputs.size(); ++k)
        if (out.output_used[k] && out.interface.outputs[k].kind == gxm::Output::Clip && out.output_register[k] == r.n) return out.interface.outputs[k].location + 1;
    return 0;
}

// The hardware would clip with the distance of an earlier program otherwise.
void Generator::check_clip_planes() const {
    if (fragment) return;
    std::set<int> missing;
    for (size_t k = 0; k < out.interface.outputs.size(); ++k)
        if (out.output_used[k] && out.interface.outputs[k].kind == gxm::Output::Clip) missing.insert(out.output_register[k]);
    for (const usse::Instruction& i : body)
        for (int u : usse::effects(i).writes)
            if (const int plane = u / 256 == int(Bank::Output) ? clip_plane({Bank::Output, u % 256}) : 0) {
                if (i.op != Opcode::Dot || i.clip != plane || i.predicate) throw Error("internal error: distance to a clip plane");
                missing.erase(u % 256);
            }
    if (!missing.empty()) throw Error("internal error: no distance to a clip plane");
}

void Generator::write_outputs() {
    if (out.writes_depth) {
        depth = e.file.take(Bank::Temp, 1, 0);
        if (!depth.valid()) throw usse::OutOfRegisters{"registers"};
    }
    if (!fragment) {
        for (size_t k = 0; k < finals.size();) {
            const size_t output = finals[k].output;
            const gxm::Output& o = out.interface.outputs[output];
            std::vector<std::pair<Reg, Src>> list;
            for (; k < finals.size() && finals[k].output == output; ++k) {
                const Reg d{Bank::Output, out.output_register[output] + finals[k].component};
                if (in_place.count({o.variable[finals[k].component], o.word[finals[k].component]})) continue;
                if (finals[k].value.kind != Word::Undefined) list.push_back({d, source(finals[k].value, Kind::Float)});
                else if (o.kind == gxm::Output::Position) list.push_back({d, Src::number(0)});
            }
            if (o.kind == gxm::Output::Clip) {
                // A dot product stands here already, everything else becomes one: x / 4 + x / 4 + x / 2
                if (!out.output_used[output]) continue;
                const Reg d{Bank::Output, out.output_register[output]};
                const Src x = list.empty() ? Src::number(0) : list[0].second;
                if (x.constant || x.r != d) e.dot(Vec(3, x), {Src::number(0.25f), Src::number(0.25f), Src::number(0.5f)}, &d, clip_plane(d));
                continue;
            }
            e.parallel_move(list);
        }
        return;
    }
    Vec c{Src::number(0), Src::number(0), Src::number(0), Src::number(1)};
    if (!color_in_place && write_half_color()) {
        for (const Final& x : finals) if (out.interface.outputs[x.output].kind != gxm::Output::Color && x.value.kind != Word::Undefined) e.move({depth}, {source(x.value, Kind::Float)});
        return;
    }
    for (const Final& x : finals) {
        const gxm::Output& o = out.interface.outputs[x.output];
        if (x.value.kind == Word::Undefined) continue;
        if (o.kind == gxm::Output::Color) { if (!color_in_place) c[size_t(x.component)] = source(x.value, Kind::Float); }
        else e.move({depth}, {source(x.value, Kind::Float)});
    }
    if (color_in_place) return;
    if (out.phases == 1) { e.pack_half({Bank::Primary, 0}, c); return; }
    // Temporary registers do not survive the change of the phase.
    Regs to;
    Vec from;
    std::vector<size_t> moved;
    for (size_t k = 0; k < 4; ++k) {
        if (c[k].constant || (c[k].plain() && (c[k].r.bank == Bank::Primary || c[k].r.bank == Bank::Secondary))) continue;
        moved.push_back(k);
        from.push_back(c[k]);
    }
    if (!moved.empty()) {
        const Reg r = e.file.take(Bank::Primary, int(moved.size()) > 2 ? 4 : 2);
        if (!r.valid()) throw usse::OutOfRegisters{"registers"};
        for (size_t k = 0; k < moved.size(); ++k) { to.push_back({r.bank, r.n + int(k)}); c[moved[k]] = Src::reg(to.back()); }
        e.move(to, from);
    }
    color = c;
}

// ---- inputs ----

int Generator::input_of(const Words& w, int dims) const {
    if (int(w.size()) < dims) return -1;
    for (size_t k = 0; k < out.interface.inputs.size(); ++k) {
        const gxm::Input& i = out.interface.inputs[k];
        if (i.kind != gxm::Input::Location && i.kind != gxm::Input::PointCoord) continue;
        bool ok = true;
        for (int c = 0; c < dims && ok; ++c)
            ok = w[size_t(c)].kind == Word::Value && !w[size_t(c)].neg && !w[size_t(c)].abs && w[size_t(c)].id == i.variable[c] && w[size_t(c)].index == i.word[c];
        if (ok) return int(k);
    }
    return -1;
}

void Generator::warn(const std::string& s) {
    if (std::find(out.warnings.begin(), out.warnings.end(), s) == out.warnings.end()) out.warnings.push_back(s);
}

void Generator::find_early_textures() {
    if (!fragment) return;
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if (i.op != spv::OpImageSampleImplicitLod || i.ops.size() > 2) continue;
            const int unit = unit_of(i.ops[0]);
            bool cube = false;
            for (const gxm::Texture& t : out.uniforms.textures) if (t.unit == unit) cube = t.cube;
            const int coordinates = input_of(map.of(i.ops[1]), cube ? 3 : 2);
            if (coordinates < 0) continue;
            EarlyTexture* found = nullptr;
            for (EarlyTexture& t : early_textures) if (t.unit == unit && t.coordinates == coordinates) found = &t;
            if (!found) {
                if (int(early_textures.size()) * 4 + 4 > layout.early_textures) continue;
                early_textures.push_back({unit, coordinates, cube, {}});
                found = &early_textures.back();
            }
            found->users.push_back(&i);
            use.early.insert(&i);
        }
}

// A colour that comes straight from the only texture needs no instruction:
// the hardware can write it to the output register with 16 bits.
void Generator::find_color_in_place() {
    if (!options.optimize || !options.half || early_textures.size() != 1 || out.writes_depth) return;
    for (const spirv::Block& b : f.blocks) for (const Instruction& i : b.code) if (i.op == spv::OpKill) return;
    int same = 0;
    for (const Final& x : finals) {
        const Word& w = x.value;
        if (out.interface.outputs[x.output].kind != gxm::Output::Color || w.kind != Word::Value || w.neg || w.abs || w.index != x.component) return;
        const std::vector<const Instruction*>& u = early_textures[0].users;
        if (std::none_of(u.begin(), u.end(), [&](const Instruction* i) { return i->id == w.id; }) || use.users(w.id, w.index).size() != 1) return;
        ++same;
    }
    color_in_place = same == 4;
}

void Generator::place_inputs() {
    const std::vector<gxm::Input>& in = out.interface.inputs;
    out.input_register.assign(in.size(), -1);
    out.input_components.assign(in.size(), 0);
    int reg = 0;
    std::vector<std::pair<Reg, int>> ends;
    auto last = [&](size_t k, int c) { return in[k].variable[c] ? use.range(in[k].variable[c], in[k].word[c]).last : -1; };
    auto place = [&](size_t k, int count) {
        out.input_register[k] = reg;
        for (int c = 0; c < count; ++c) {
            const Reg r{Bank::Primary, reg + c};
            const int end = c < in[k].components ? last(k, c) : -1;
            if (end >= 0) places[{in[k].variable[c], in[k].word[c]}] = r;
            ends.push_back({r, end});
        }
        reg += count;
    };
    for (size_t k = 0; k < in.size(); ++k)
        for (int c = 0; c < in[k].components; ++c) if (last(k, c) >= 0) out.input_components[k] = c + 1;
    if (!fragment) {
        for (size_t k = 0; k < in.size(); ++k) if (out.input_components[k]) place(k, in[k].kind == gxm::Input::Location ? 4 : 1);
    } else {
        std::vector<char> done(early_textures.size());
        auto relaxed_early = [&](size_t t) { for (const Instruction* i : early_textures[t].users) if (use.needed(*i)) return relaxed_texels.count(i->id) != 0; return false; };
        auto texture = [&](size_t t) {
            if (relaxed_early(t)) {
                int end = -1;
                for (const Instruction* i : early_textures[t].users) if (use.needed(*i)) { half_places[i->id] = {Bank::Primary, reg}; end = std::max(end, last_use(i->id)); }
                for (int c = 0; c < 2; ++c) ends.push_back({{Bank::Primary, reg + c}, end});
                reg += 2;
                return;
            }
            for (int c = 0; c < 4; ++c) {
                const Reg r{Bank::Primary, reg + c};
                int end = -1;
                if (int(t) == half_early) {
                    for (const Instruction* i : early_textures[t].users) if (halves.count(i->id)) { half_places[i->id] = {Bank::Primary, reg}; if (c < 2) end = std::max(end, last_use(i->id)); }
                    ends.push_back({r, end});
                    continue;
                }
                for (const Instruction* i : early_textures[t].users) {
                    if (!use.needed(i->id, c)) continue;
                    places[{i->id, c}] = r;
                    end = std::max(end, use.range(i->id, c).last);
                }
                ends.push_back({r, end});
            }
            reg += 4;
        };
        auto needed = [&](const EarlyTexture& t) { for (const Instruction* i : t.users) if (use.needed(*i)) return true; return false; };
        for (size_t t = 0; t < early_textures.size(); ++t) if (!needed(early_textures[t])) done[t] = 1;
        for (size_t k = 0; k < in.size(); ++k) color_in_place = color_in_place && !out.input_components[k];
        // Which texture each input reads in the same entry: first one with these coordinates
        std::vector<size_t> inputs;
        std::vector<int> with(in.size(), -1);
        for (size_t k = 0; k < in.size(); ++k) {
            if (!out.input_components[k] || in[k].kind == gxm::Input::FrontFacing) continue;
            if (in[k].kind == gxm::Input::Location && in[k].integer) throw Error("not supported: integer inputs of fragment shaders ('" + in[k].name + "')");
            inputs.push_back(k);
            for (size_t t = 0; t < early_textures.size() && with[k] < 0; ++t)
                if (!done[t] && early_textures[t].coordinates == int(k) && int(t) != half_early) { with[k] = int(t); done[t] = 1; }
        }
        // The others go to the inputs that are free. The last one must stay the last in
        // the registers: only there it can still change to 16 bits (usse::half_sums).
        auto special = [&](size_t k) { return in[k].centroid || in[k].kind == gxm::Input::PointCoord; }; // not measured next to another input
        std::vector<size_t> free;
        for (size_t k : inputs) if (with[k] < 0 && !special(k)) free.push_back(k);
        std::vector<int> rest, alone;
        for (size_t t = 0; t < early_textures.size(); ++t)
            if (!done[t] && int(t) != half_early) (special(size_t(early_textures[t].coordinates)) ? alone : rest).push_back(int(t));
        if (half_early >= 0 && !done[size_t(half_early)]) {
            const bool at_end = alone.empty() && free.size() > rest.size() && free.back() == inputs.back() && !special(size_t(early_textures[size_t(half_early)].coordinates));
            (at_end ? rest : alone).push_back(half_early);
        }
        size_t pairs = std::min(free.size(), rest.size());
        // One texture with the last input keeps the inputs together, in front of the textures.
        const bool at_last = !free.empty() && free.back() == inputs.back();
        spread = pairs > 1 || (pairs && !at_last);
        if (spread && !layout.spread) pairs = at_last;
        for (size_t n = 0; n < pairs; ++n) with[free[free.size() - pairs + n]] = rest[n];
        rest.erase(rest.begin(), rest.begin() + long(pairs));
        rest.insert(rest.end(), alone.begin(), alone.end());
        auto attach = [&](gxm::Iterator& it, size_t t) {
            it.unit = early_textures[t].unit;
            it.coordinates = early_textures[t].coordinates;
            it.cube = early_textures[t].cube;
            it.half = color_in_place || int(t) == half_early || relaxed_early(t);
            texture(t);
        };
        for (size_t n = 0; n < inputs.size(); ++n) {
            const size_t k = inputs[n];
            gxm::Iterator it;
            it.input = int(k);
            // Two and more words start at an even register, else the hardware
            // overwrites the one in front of them. So odd sizes only stay at the end.
            it.components = out.input_components[k];
            if (n + 1 < inputs.size() || with[k] >= 0 || !rest.empty()) it.components = (it.components + 1) & ~1;
            place(k, it.components);
            if (with[k] >= 0) attach(it, size_t(with[k]));
            out.iterators.push_back(it);
        }
        for (int t : rest) {
            out.iterators.push_back({});
            attach(out.iterators.back(), size_t(t));
        }
    }
    if (!out.iterators.empty() && out.iterators.back().unit >= 0 && !out.iterators.back().half) last_texture = reg - 4;
    e.file.reserve(Bank::Primary, 0, reg);
    for (const auto& [r, end] : ends) e.file.expire_at(r, end);
    e.file.expire(-1);
    for (const EarlyTexture& t : early_textures) for (const Instruction* i : t.users) if (use.needed(*i) && relaxed_texels.count(i->id)) { unpack_for_others(*i); e.release_scratch(); }

    // Values that need instructions at the start
    for (size_t k = 0; k < in.size(); ++k) {
        if (in[k].kind != gxm::Input::FrontFacing || !out.input_components[k]) continue;
        const Regs d = e.scratch(1);
        e.release_scratch();
        e.file.reserve(d[0].bank, d[0].n, 1);
        e.file.expire_at(d[0], last(k, 0));
        places[{in[k].variable[0], 0}] = d[0];
        usse::Instruction t;
        t.op = Opcode::TestFace;
        t.d = {Bank::Predicate, 0};
        t.s[0].r = e.literal(0);
        e.emit(t);
        e.move(d, {Src::number(0)});
        e.move(d, {Src::number(1)}, 1);
    }
}

// ---- which program ----

void Generator::find_constant_code() {
    if (!layout.hoist) return;
    for (size_t b = 0; b < f.blocks.size(); ++b)
        for (const Instruction& i : f.blocks[b].code) {
            if (!i.id || !use.needed(i) || use.early.count(&i)) continue;
            switch (i.op) {
            case spv::OpVariable: case spv::OpPhi: case spv::OpDPdx: case spv::OpDPdy: case spv::OpFwidth: case spv::OpImageSampleImplicitLod:
            case spv::OpImageSampleExplicitLod: case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: case spv::OpImageGather: continue;
            case spv::OpLoad: {
                const Pointer p = map.pointer(i.ops[0]);
                if (!in_buffer(map.storage(p.variable)) || !layout.hoist_loads || (!p.dynamic.empty() && b)) continue;
                break;
            }
            default: break;
            }
            bool ok = true;
            for (int w : needed_lanes(i))
                for (const Word& x : use.operands(i, w)) {
                    if (x.kind != Word::Value || (map.default_buffer && x.id == map.default_buffer)) continue;
                    const Instruction* d = map.definition(x.id);
                    ok = ok && d && constant_code.count(d);
                }
            if (ok) constant_code.insert(&i);
        }
}

// The number in a register that holds a constant
bool Generator::known(Reg r, float& v) const {
    if (r.bank == Bank::Constant) for (const usse::ConstantPair& p : usse::constant_bank) if (p.entry == r.n / 2) { v = p.value[r.n & 1]; return true; }
    if (r.bank == Bank::Secondary) for (const auto& l : e.data.literals) if (e.data.base + l.first == r.n) { v = as_float(l.second); return true; }
    return false;
}

// A constant next to a result x * a + b comes from the same instruction, as
// x * 0 + constant in its second lane. Often the coordinate of a palette.
void Generator::merge_constants(std::vector<usse::Instruction>& c) {
    auto number = [&](const usse::Operand& o, int lane, float& v) {
        const int n = (o.r.n & ~1) + (o.lanes == Lanes::YY || (o.lanes == Lanes::XY && lane) || (o.lanes == Lanes::YX && !lane));
        const bool found = known({o.r.bank, n}, v);
        if (o.abs) v = std::fabs(v);
        if (o.neg) v = -v;
        return found && std::isfinite(v);
    };
    for (size_t at_move = 0; at_move < c.size(); ++at_move) {
        usse::Instruction move = c[at_move];
        if (move.op == Opcode::Mov) { // the same for a single register
            move.op = Opcode::MovPair;
            move.mask = move.d.n & 1 ? 2 : 1;
            move.s[0].lanes = move.s[0].r.n & 1 ? Lanes::YY : Lanes::XX;
        }
        if (move.op != Opcode::MovPair || move.predicate || move.half || (move.mask != 1 && move.mask != 2) || (move.d.bank != Bank::Temp && move.d.bank != Bank::Primary)) continue;
        const int lane = move.mask == 2;
        float k = 0, factor = 0, sum = 0;
        if (!number(move.s[0], lane, k)) continue;
        const Reg word{move.d.bank, (move.d.n & ~1) + lane};
        for (int way = -1; way <= 1; way += 2) {
            size_t at = c.size();
            for (size_t q = at_move + size_t(way); q < c.size() && !usse::ends_block(c[q].op); q += size_t(way)) {
                const usse::Effects x = usse::effects(c[q]);
                if (std::count(x.writes.begin(), x.writes.end(), usse::unit({word.bank, word.n ^ 1}))) { at = q; break; }
                if (std::count(x.reads.begin(), x.reads.end(), usse::unit(word)) || std::count(x.writes.begin(), x.writes.end(), usse::unit(word))) break;
            }
            if (at == c.size()) continue;
            usse::Instruction i = c[at];
            const usse::Effects x = usse::effects(i);
            if (i.predicate || i.wide || i.mask != 3 - move.mask || i.helpers != move.helpers || std::count(x.reads.begin(), x.reads.end(), usse::unit(word))) continue;
            if (i.op == Opcode::Mul || i.op == Opcode::Add) {
                float other;
                if (number(i.s[0], 1 - lane, other)) std::swap(i.s[0], i.s[1]);
                if (!number(i.s[1], 1 - lane, other)) continue;
                factor = i.op == Opcode::Mul ? other : 1;
                sum = i.op == Opcode::Mul ? 0 : other;
            } else if (i.op != Opcode::Mad || !number(i.s[1], 1 - lane, factor) || !number(i.s[2], 1 - lane, sum)) continue;
            usse::Operand& a = i.s[0];
            if (a.r.bank != Bank::Temp && a.r.bank != Bank::Primary) continue;
            if (a.neg) { a.neg = false; factor = -factor; }
            const bool second = a.lanes == Lanes::YY || (a.lanes == Lanes::XY && !lane) || (a.lanes == Lanes::YX && lane);
            a.lanes = second ? Lanes::YY : Lanes::XX;
            if (e.data.base + e.data.used + 6 > usse::max_secondary) return;
            Emitter::Pair p;
            bool ok = true;
            for (int s = 1; s < 3 && ok; ++s) {
                const float own = s == 1 ? factor : sum, extra = s == 1 ? 0 : k;
                const Src both[2] = {Src::number(lane ? own : extra), Src::number(lane ? extra : own)};
                ok = e.pair(both, 2, p, true) && p.lanes != Lanes::YX;
                i.s[s] = {};
                i.s[s].r = p.r;
                i.s[s].lanes = p.lanes;
                i.s[s].neg = p.neg;
                i.s[s].abs = p.abs;
            }
            if (!ok) continue;
            i.op = Opcode::Mad;
            i.mask = 3;
            c[at] = i;
            c.erase(c.begin() + long(at_move));
            --at_move;
            break;
        }
    }
}

// Divisions by something that is the same for all: its reciprocal is, too.
void Generator::find_reciprocals() {
    if (!options.optimize || !layout.hoist) return;
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if (i.op != spv::OpFDiv || constant_code.count(&i) || !use.needed(i)) continue;
            std::vector<std::pair<Id, int>> words;
            Vec v;
            for (int w : needed_lanes(i)) {
                const Word x = map.of(i.ops[1]).at(size_t(w));
                const Instruction* d = x.kind == Word::Value ? map.definition(x.id) : nullptr;
                const bool uniform = x.kind == Word::Value && ((map.default_buffer && x.id == map.default_buffer) || (d && constant_code.count(d)));
                if (!uniform || x.neg || x.abs || reciprocals.count({x.id, x.index}) || std::count(words.begin(), words.end(), std::make_pair(x.id, x.index))) continue;
                words.push_back({x.id, x.index});
                v.push_back(source(x, Kind::Float));
            }
            for (size_t k = 0; k < words.size(); k += 4) {
                const size_t n = std::min<size_t>(4, words.size() - k);
                const Regs r = e.scratch(int(n));
                rcp({v.begin() + long(k), v.begin() + long(k + n)}, &r);
                e.release_scratch();
                for (size_t q = 0; q < n; ++q) { e.file.reserve(r[q].bank, r[q].n, 1); reciprocals[words[k + q]] = r[q]; }
            }
        }
}

// ---- registers of results ----

// Two numbers that are calculated one after the other and form a vector later
void Generator::find_partners() {
    if (!options.optimize || !options.wide || !layout.partners) return;
    auto fits = [&](const Word& w) {
        if (w.kind != Word::Value || partners.count(w.id)) return false;
        const Instruction* d = map.definition(w.id);
        if (!d || (d->op != spv::OpDot && d->op != spv::OpFAdd && d->op != spv::OpFSub && d->op != spv::OpFMul && d->op != spv::OpFDiv && d->op != spv::OpExtInst)) return false;
        return m.words(d->type) == 1 && use.needed(*d) && !map.is_alias(*d) && !use.fused(w.id, 0) && !constant_code.count(d) && !relaxed.count(d) && !halves.count(w.id) && !wanted.count({w.id, 0});
    };
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if (i.op != spv::OpCompositeConstruct || m.type(i.type).kind != Type::Vector || m.type(m.type(i.type).element).kind != Type::Float) continue;
            const Words& w = map.of(i.id);
            for (size_t k = 0; k + 1 < w.size(); k += 2) {
                if (!fits(w[k]) || !fits(w[k + 1]) || w[k].id == w[k + 1].id || use.block(map.definition(w[k].id)) != use.block(map.definition(w[k + 1].id))) continue;
                partners[w[k].id] = {w[k + 1].id, 0};
                partners[w[k + 1].id] = {w[k].id, 1};
            }
        }
}

Regs Generator::allocate(const Instruction& i, const std::vector<int>& lanes) {
    const Type& t = m.type(i.type);
    const int group = t.kind == Type::Vector ? t.count : t.kind == Type::Matrix ? m.type(t.element).count : 4;
    Regs r;
    if (into_phi(i, lanes, r)) return r;
    if (const auto p = partners.find(i.id); p != partners.end() && !e.secondary && !wanted.count({i.id, 0})) {
        const auto place = places.find({i.id, 0});
        if (place != places.end()) return {place->second}; // the partner came first
        const Regs s = e.scratch(2);
        e.release_scratch();
        const auto& [other, word] = p->second;
        for (int k = 0; k < 2; ++k) {
            const Id id = k == word ? i.id : other;
            e.file.reserve(s[size_t(k)].bank, s[size_t(k)].n, 1);
            e.file.expire_at(s[size_t(k)], use.range(id, 0).last);
            places[{id, 0}] = s[size_t(k)];
        }
        return {s[size_t(word)]};
    }
    for (size_t k = 0; k < lanes.size();) {
        size_t end = k;
        while (end < lanes.size() && lanes[end] / group == lanes[k] / group) ++end;
        bool direct = !e.secondary;
        for (size_t q = k; q < end; ++q) direct = direct && wanted.count({i.id, lanes[q]});
        if (direct) {
            for (size_t q = k; q < end; ++q) r.push_back(places[{i.id, lanes[q]}] = wanted.at({i.id, lanes[q]}));
            k = end;
            continue;
        }
        const int first = lanes[k] % group & ~1, count = lanes[end - 1] % group - first + 1;
        const bool one = end - k == 1;
        const Regs s = e.scratch(one ? 1 : count);
        e.release_scratch();
        for (size_t q = k; q < end; ++q) {
            const Reg x = one ? s[0] : s[size_t(lanes[q] % group - first)];
            e.file.reserve(x.bank, x.n, 1);
            if (!e.secondary) e.file.expire_at(x, use.range(i.id, lanes[q]).last);
            places[{i.id, lanes[q]}] = x;
            r.push_back(x);
        }
        k = end;
    }
    return r;
}

void Generator::allocate_variables() {
    for (const auto& [first, id] : variables) {
        if (first != position) continue;
        const Type* t = &m.type(m.pointee(id));
        while (t->kind == Type::Array) t = &m.type(t->element);
        const int group = t->kind == Type::Vector ? t->count : t->kind == Type::Matrix ? m.type(t->element).count : t->kind == Type::Struct ? 4 : 1;
        for (int w = 0, n = m.words(m.pointee(id)); w < n; w += group) {
            const int count = std::min(group, n - w);
            bool any = false;
            for (int c = 0; c < count; ++c) any = any || !use.range(id, w + c).empty();
            if (!any) continue;
            const Regs s = e.scratch(count);
            e.release_scratch();
            for (int c = 0; c < count; ++c) {
                const usse::Reg x = s[size_t(c)];
                const Range r = use.range(id, w + c);
                if (r.empty()) continue;
                e.file.reserve(x.bank, x.n, 1);
                e.file.expire_at(x, r.last);
                places[{id, w + c}] = x;
            }
        }
        const Instruction* v = map.definition(id);
        if (v->ops.size() > 1) {
            const Words& x = map.of(v->ops[1]);
            for (size_t w = 0; w < x.size(); ++w) {
                const auto p = places.find({id, int(w)});
                if (p != places.end() && x[w].kind == Word::Constant) e.move({p->second}, {Src::raw(x[w].bits)});
            }
        }
    }
}

// ---- the whole program ----

void Generator::run() {
    out.stage = m.stage;
    out.interface = gxm::map_interface(m);
    for (const Instruction& v : m.variables) {
        const auto s = spv::StorageClass(v.ops[0]);
        if (s == spv::StorageClassInput) map.stable[v.id] = true;
        else if (s != spv::StorageClassOutput && s != spv::StorageClassUniformConstant && s != spv::StorageClassPrivate && !in_buffer(s))
            throw Error("not supported: the storage class of '" + m.name(v.id) + "'");
    }
    place_uniforms();
    plan_outputs();
    divergent = spirv::divergent_blocks(m, f);
    find_early_textures();
    use.demand();
    find_constant_code();
    use.uniform = std::move(constant_code);
    constant_code.clear();
    find_relaxed_values();
    use.fuse();
    if (relaxed.empty() && relaxed_texels.empty()) find_half_values();
    find_constant_code();
    use.find_ranges(constant_code);
    find_color_in_place();
    plan_relaxed_values();
    find_partners();

    std::set<int> buffers;
    for (const spirv::Block& b : f.blocks)
        for (const Instruction& i : b.code) {
            if (i.op == spv::OpKill) out.discards = true;
            if (i.op == spv::OpDPdx || i.op == spv::OpDPdy || i.op == spv::OpFwidth) e.helpers = true;
            if ((i.op == spv::OpImageSampleImplicitLod || i.op == spv::OpImageSampleProjImplicitLod) && !use.early.count(&i) && fragment) e.helpers = true;
            if (i.op == spv::OpLoad && use.needed(i) && !map.is_alias(i)) {
                const Pointer p = map.pointer(i.ops[0]);
                if (in_buffer(map.storage(p.variable))) buffers.insert(out.uniforms.buffer(p.variable)->number);
            }
        }
    out.buffers.assign(buffers.begin(), buffers.end());
    e.data.base = (out.register_words + 1) & ~1;
    e.data.used = int(out.buffers.size());
    out.phases = out.discards || out.writes_depth ? 2 : 1;
    e.file.reserve(Bank::Secondary, 0, e.data.base + layout.data_words);

    // Work that is the same for all vertices or pixels
    if (layout.join_loads) find_neighbours();
    std::vector<const Instruction*> order;
    std::map<const Instruction*, int> number;
    for (const spirv::Block& b : f.blocks) for (const Instruction& i : b.code) if (constant_code.count(&i)) { number[&i] = int(order.size()); order.push_back(&i); }
    e.code = &constant_body;
    e.secondary = true;
    for (size_t k = 0; k < order.size(); ++k) {
        e.file.expire(int(k) - 1);
        operation(*order[k]);
        e.release_scratch();
        for (int w : needed_lanes(*order[k])) {
            const Reg x = places.at({order[k]->id, w});
            if (e.file.end_of(x) >= 0) continue; // a word that two loads share
            int last = int(k);
            for (const auto& [key, place] : places) {
                const Instruction* d = place == x ? map.definition(key.first) : nullptr;
                if (!d || !number.count(d) || number[d] < int(k)) continue;
                for (const Instruction* u : use.users(key.first, key.second)) last = std::max(last, number.count(u) ? number[u] : 1 << 30);
            }
            e.file.expire_at(x, last);
        }
    }
    find_reciprocals();
    e.file.forget_ends();
    e.secondary = false;
    e.code = &body;
    e.forget_internal();
    if (options.optimize && layout.hoist) e.uniform_code = &constant_body;

    // Results of vertex programs that are computed in place
    if (!fragment) {
        std::map<std::pair<Id, int>, int> count;
        for (const Final& x : finals) if (x.value.kind == Word::Value) ++count[{x.value.id, x.value.index}];
        for (const Final& x : finals) {
            const Word& w = x.value;
            if (w.kind != Word::Value || w.neg || w.abs || count[{w.id, w.index}] != 1 || use.users(w.id, w.index).size() != 1) continue;
            const Instruction* d = map.definition(w.id);
            if (!d || d->op == spv::OpVariable || d->op == spv::OpPhi || d->op == spv::OpLoad || constant_code.count(d) || use.early.count(d)) continue;
            if (d->op >= spv::OpImageSampleImplicitLod && d->op <= spv::OpImageSampleProjDrefExplicitLod) continue;
            if (out.interface.outputs[x.output].kind == gxm::Output::Clip && (d->op != spv::OpDot || map.of(d->ops[0]).size() < 3)) continue;
            wanted[{w.id, w.index}] = {Bank::Output, out.output_register[x.output] + x.component};
        }
    }
    for (size_t b = 0; b < f.blocks.size(); ++b) labels.push_back(e.new_label());
    end_label = e.new_label();
    auto variable = [&](const Instruction& v) {
        int first = -1;
        for (int w = 0, n = m.words(m.pointee(v.id)); w < n; ++w) {
            const Range r = use.range(v.id, w);
            if (!r.empty()) first = first < 0 ? r.first : std::min(first, r.first);
        }
        if (first < 0) return;
        if (&v >= m.variables.data() && &v < m.variables.data() + m.variables.size() && v.ops.size() > 1) first = 0;
        variables.push_back({first, v.id});
    };
    for (const Instruction& v : m.variables) if (!map.stable[v.id] && !in_buffer(spv::StorageClass(v.ops[0])) && v.ops[0] != spv::StorageClassUniformConstant) variable(v);
    for (const spirv::Block& b : f.blocks) for (const Instruction& i : b.code) if (i.op == spv::OpVariable) variable(i);

    place_inputs();
    if (out.discards) { Condition yes; yes.value = true; e.predicate(1, yes); } // p1: the pixel stays
    for (block = 0; block < int(f.blocks.size()); ++block) {
        const std::vector<int>& next = f.blocks[size_t(block)].next;
        e.apart = divergent[size_t(block)] || std::any_of(next.begin(), next.end(), [&](int n) { return divergent[size_t(n)]; });
        if (skipped.count(block)) continue;
        if (block) e.label(labels[size_t(block)]);
        position = use.begin(block);
        for (const Instruction& i : f.blocks[size_t(block)].code) {
            e.file.expire(position - 1);
            allocate_variables();
            if (&i == &f.blocks[size_t(block)].code.back()) terminator(i);
            else if (!constant_code.count(&i)) operation(i);
            e.release_scratch();
            ++position;
        }
    }
    finish();
}

void Generator::finish() {
    auto simple = [](Opcode o) { usse::Instruction i; i.op = o; return i; };
    if (end_used) e.label(end_label);
    if (out.phases == 2) {
        if (color.empty() && !color_half.valid()) write_outputs(); // every pixel is discarded
        // The instruction ignores the lowest bit of this register's number.
        const Reg mask{Bank::Secondary, e.data.base + e.data_word(1, 2)};
        e.data.literals.push_back({mask.n - e.data.base, 0xe000});
        usse::Instruction i = simple(out.writes_depth ? Opcode::Depth : Opcode::Kill);
        if (out.writes_depth) { i.s[0].r = depth; i.s[1].r = mask; i.imm = out.discards; }
        else i.s[0].r = mask;
        e.emit(i);
        e.emit(simple(Opcode::NopEnd));
        e.emit(simple(Opcode::PhaseLast));
        e.helpers = false;
        if (color_half.valid()) finish_half_color(color_half);
        else e.pack_half({Bank::Primary, 0}, color.empty() ? Vec(4, Src::number(0)) : color);
        body.insert(body.begin(), simple(Opcode::PhaseFirst));
    } else body.insert(body.begin(), simple(Opcode::PhaseLast));
    if (!fragment) e.emit(simple(Opcode::Emit));
    // A branch over a branch becomes one, and branches to the next instruction go.
    std::set<int> targets;
    for (bool again = true; again;) {
        again = false;
        // Labels that nothing jumps to only stand in the way.
        targets.clear();
        for (const usse::Instruction& i : body) if (i.op == Opcode::Branch) targets.insert(i.imm);
        body.erase(std::remove_if(body.begin(), body.end(), [&](const usse::Instruction& i) { return i.op == Opcode::Label && !targets.count(i.imm); }), body.end());
        auto label_follows = [&](size_t k, int label) {
            for (; k < body.size() && body[k].op == Opcode::Label; ++k) if (body[k].imm == label) return true;
            return false;
        };
        for (size_t k = 0; k < body.size() && !again; ++k) {
            if (body[k].op != Opcode::Branch) continue;
            const int p = body[k].predicate;
            if (label_follows(k + 1, body[k].imm)) again = true;
            else if ((p == 1 || p == 2 || p == 5 || p == 6) && k + 1 < body.size() && body[k + 1].op == Opcode::Branch && !body[k + 1].predicate && label_follows(k + 2, body[k].imm)) {
                body[k + 1].predicate = p < 4 ? p + 4 : p - 4;
                again = true;
            }
            if (again) body.erase(body.begin() + long(k));
        }
    }
    if (fragment) usse::release_helpers(body);
    if (options.optimize) {
        usse::simplify(body);
        const size_t before = body.size();
        usse::remove_short_branches(body);
        if (body.size() != before) usse::simplify(body); // longer straight pieces
        if (fragment && options.half) usse::texture_to_output(body);
        usse::join_tests(body);
        if (out.phases == 2) usse::discard_early(body);
        merge_constants(body);
        targets.clear();
        for (const usse::Instruction& i : body) if (i.op == Opcode::Branch) targets.insert(i.imm);
    }
    if (fragment) usse::release_helpers(body); // some branches are gone
    // Only programs whose pixels or vertices take different ways need the mark.
    // It must not stand in others: a texture in a loop hangs the GPU then.
    out.branches = std::any_of(body.begin(), body.end(), [](const usse::Instruction& i) { return i.op == Opcode::Branch && i.apart; });
    if (body.front().op == Opcode::PhaseFirst) body.front().imm = out.branches;
    if (out.branches && out.phases == 2) {
        bool jumped = false;
        for (const usse::Instruction& i : body) {
            jumped = jumped || i.op == Opcode::Branch;
            if (jumped && i.op == Opcode::Sample && !i.lod) warn("a texture is read with automatic level behind a branch, in a program that discards pixels or writes the depth; this has stopped the GPU, textureLod is safer");
        }
    }
    const std::function<bool(Reg, float&)> value = [&](Reg r, float& v) { return known(r, v); };
    auto complete = [&](std::vector<usse::Instruction>& c) {
        if (&c != &constant_body && fragment) usse::guide_helpers(c);
        if (options.optimize) { usse::fold_unpacks(c); usse::half_dots(c); usse::join_tests(c); }
        if (&c != &constant_body && options.optimize && options.half && options.wide && fragment) usse::join_alpha(c, value);
        if (&c != &constant_body && options.optimize && options.wide) usse::shorten_transforms(c);
        if (&c != &constant_body && options.optimize && options.half && options.wide) usse::through_internal(c);
        if (options.schedule) usse::schedule(c);
        if (&c != &constant_body && options.optimize && options.wide) { usse::pair_up(c); usse::join_copies(c); }
        usse::finish(c);
    };
    if (data_words() > layout.data_words) return; // this translation is repeated with more room
    // Several versions of the program; the one that ends up shortest is taken.
    using Code = std::vector<usse::Instruction>;
    // Many orders only if this translation is not repeated
    const int effort = options.schedule && options.optimize && options.wide && data_words() <= layout.data_words ? options.quick ? 20 : 200 : 0;
    Code half = body, best;
    bool texel_half = false;
    auto finished = [&](const Code& c, bool texel) {
        if (!best.empty() && std::pair(usse::expense(c), c.size()) >= std::pair(usse::expense(best), best.size())) return;
        best = c;
        texel_half = texel;
    };
    auto search = [&](Code raw, bool texel) { // raw: in front of the scheduler
        if (fragment) usse::guide_helpers(raw);
        usse::fold_unpacks(raw);
        usse::half_dots(raw);
        usse::join_tests(raw);
        if (options.half && fragment) usse::join_alpha(raw, value);
        auto ordered = [&](Code c) {
            if (options.half) usse::through_internal(c);
            usse::arrange(c, effort);
            usse::join_copies(c);
            usse::finish(c);
            finished(c, texel);
        };
        ordered(raw);
        // What shortens the chains may stand in the way of joining instructions.
        usse::shorten_transforms(raw);
        ordered(raw);
    };
    std::vector<std::tuple<size_t, Code, bool>> versions; // steps without the search
    auto consider = [&](const Code& raw, bool texel) {
        Code c = raw;
        complete(c);
        finished(c, texel);
        versions.push_back({usse::expense(c), raw, texel});
    };
    auto version = [&](const Code& raw) {
        consider(raw, false);
        Code direct = raw;
        bool texel = false;
        if (options.optimize && options.wide && options.half && fragment && usse::output_steps(direct, last_texture, texel)) consider(direct, texel);
    };
    version(body);
    complete(constant_body);
    if (options.optimize && options.wide) {
        // The length behind the scheduler, which joins two instructions where it can
        auto steps = [](const Code& piece) {
            Code c = piece;
            usse::square_inside(c);
            usse::schedule(c);
            usse::pair_up(c);
            return c.size();
        };
        Code early = body;
        const bool textures = std::count_if(early.begin(), early.end(), [](const usse::Instruction& i) { return i.op == Opcode::Sample; }) > 1 && usse::early_textures(early, 100);
        std::vector<Code> orders{body};
        if (textures) orders.push_back(early);
        Code late = body;
        if (usse::late_textures(late)) orders.push_back(late);
        Code ways = body;
        if (fragment && options.half && out.phases == 1 && usse::split_end(ways, e.new_label())) { version(ways); orders.push_back(ways); }
        for (const Code& from : orders) {
            Code wide = from;
            usse::widen(wide, {}, options.quick ? 16 : 400);
            version(wide);
            if (!effort || options.quick) continue;
            wide = from;
            usse::widen(wide, steps);
            version(wide);
        }
    }
    if (effort) {
        const size_t shortest = usse::expense(best);
        for (const auto& [length, raw, texel] : versions) {
            if (length >= shortest + (options.quick ? 1 : 16)) continue;
            search(raw, texel);
            if (options.quick) break;
        }
    }
    body = best;
    if (options.optimize && options.half && fragment && out.phases == 1) {
        auto constant = [&](float v) { const uint32_t h = half_bits(v); return e.literal(h | h << 16); };
        bool early_half = false;
        if (e.data.base + e.data.used + 8 <= usse::max_secondary && usse::half_sums(half, constant, value, last_texture, early_half)) {
            complete(half);
            // Waiting costs less than reading texels with 32 bits.
            if (usse::work(half) <= usse::work(body)) {
                body = half;
                texel_half = early_half;
            }
        }
    }
    if (texel_half) out.iterators.back().half = true;
    int primary = e.file.top(Bank::Primary);
    if (options.optimize) {
        primary = usse::share_places(body, primary);
        usse::close_gaps(body);
        usse::drop_needless(body);
    }
    check_clip_planes();
    for (std::vector<usse::Instruction>* c : {&constant_body, &body}) {
        const std::string problem = usse::validate(*c);
        if (!problem.empty()) throw Error("internal error: " + problem);
    }
    if (!constant_body.empty()) { constant_body.push_back(simple(Opcode::NopEnd)); constant_body.back().secondary = true; }
    // An operand without a use must not name a register that the program does not have.
    for (std::vector<usse::Instruction>* c : {&constant_body, &body})
        for (usse::Instruction& i : *c) {
            if ((i.op != Opcode::PackHalf && i.op != Opcode::LoadInternal) || i.s[0].r.bank == Bank::Internal) continue;
            bool used[2] = {};
            for (int l = 0; l < 4; ++l) if (i.mask >> l & 1) used[i.sel[l] >> 1] = true;
            for (int s = 0; s < 2; ++s) if (!used[s]) i.s[s].r = i.s[1 - s].r;
        }
    // Some registers may have lost their use, and usse::widen may need others.
    out.temporaries = 0;
    for (const usse::Instruction& i : body) {
        const usse::Effects x = usse::effects(i);
        for (const std::vector<int>* l : {&x.reads, &x.writes}) for (int u : *l) if (u < 256) out.temporaries = std::max(out.temporaries, u + 1);
        // Pairs count as a whole.
        if (i.op < Opcode::Mov || i.op == Opcode::PackHalf || i.op == Opcode::LoadInternal || i.op == Opcode::Dual || i.op == Opcode::Test) out.temporaries = (out.temporaries + 1) & ~1;
    }
    for (const usse::Instruction& i : body)
        for (const Reg& r : {i.d, i.s[0].r, i.s[1].r, i.s[2].r}) if (r.valid() && r.bank == Bank::Temp && r.n >= out.temporaries) throw Error("internal error: temporary " + std::to_string(r.n) + " of " + std::to_string(out.temporaries));
    out.secondary = usse::encode(constant_body);
    out.primary = usse::encode(body);
    out.expense = usse::expense(body);
    out.primary_attributes = std::max(primary, fragment ? 2 : 0);
    for (const usse::Instruction& i : body) if (i.larger.bank == Bank::Primary && i.larger.valid()) out.primary_attributes = std::max(out.primary_attributes, (i.larger.n | 1) + 1); // a whole pair
    out.data_base = e.data.base;
    out.data_words = e.data.used;
    out.secondary_attributes = std::max(e.data.used ? e.data.base + e.data.used : out.register_words, e.file.top(Bank::Secondary) > e.data.base + layout.data_words ? e.file.top(Bank::Secondary) : 0);
    out.literals = e.data.literals;
    out.samplers = e.data.samplers;
}

gxm::Metadata translate(const Module& m, const Options& o, bool fold, bool* folds, bool* partners, bool* spread) {
    const std::vector<std::string> bad = spirv::unsupported(m);
    if (!bad.empty()) {
        std::string all;
        for (const std::string& s : bad) all += (all.empty() ? "" : "; ") + s;
        throw Error(all);
    }
    const char* reason = "registers";
    for (int attempt = 0; attempt < 4; ++attempt)
        for (int words : {100, 84, 68, 52, 36, 20, 8, 0}) {
            Layout l;
            l.uniform_words = words;
            l.fold = fold;
            l.hoist = attempt < 2;
            l.hoist_loads = attempt < 1;
            l.join_loads = attempt < 1;
            l.half_values = attempt < 1;
            l.partners = attempt < 1 && (!partners || *partners);
            l.spread = !spread || *spread;
            if (attempt == 3) l.early_textures = 0;
            for (int round = 0; round < 12; ++round) {
                Generator g(m, o, l);
                try {
                    g.run();
                    if (folds) *folds = g.folds();
                    if (partners) *partners = g.has_partners();
                    if (spread) *spread = g.has_spread();
                    if (g.data_words() <= l.data_words) return std::move(g.out);
                } catch (const usse::OutOfRegisters& e) {
                    reason = e.what;
                    if (g.data_words() <= l.data_words) break;
                }
                l.data_words = g.data_words(); // known only now
                if (l.data_words >= usse::max_secondary) break;
            }
        }
    throw Error(std::string("the program needs too many ") + reason);
}

} // namespace vsc::backend
