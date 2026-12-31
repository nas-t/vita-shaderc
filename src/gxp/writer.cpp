#include "vita_shaderc/gxp/writer.hpp"

#include <algorithm>
#include <cstring>

#include "vita_shaderc/gxp/header.hpp"
#include "vita_shaderc/usse/encoder.hpp"

namespace vsc::gxp {
namespace {

using namespace gxm;

struct Bytes {
    std::vector<uint8_t> data;
    size_t size() const { return data.size(); }
    void u8(uint32_t v) { data.push_back(uint8_t(v)); }
    void u16(uint32_t v) { u8(v & 255); u8(v >> 8 & 255); }
    void u32(uint32_t v) { u16(v & 65535); u16(v >> 16); }
    void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
    void set32(size_t at, uint32_t v) { for (size_t k = 0; k < 4; ++k) data[at + k] = uint8_t(v >> (8 * k)); }
    void set16(size_t at, uint32_t v) { for (size_t k = 0; k < 2; ++k) data[at + k] = uint8_t(v >> (8 * k)); }
    void link(size_t at) { set32(at, uint32_t(size() - at)); } // the field points to what follows now
};

struct Parameter {
    std::string name;
    uint32_t category, type, components, container, semantic, semantic_index, elements;
    int32_t resource;
};

bool is_used(const Metadata& m, const Buffer& b) {
    return (b.number == default_buffer && m.register_words > 0) || std::count(m.buffers.begin(), m.buffers.end(), b.number) != 0;
}

std::vector<Parameter> parameters(const Metadata& m) {
    std::vector<Parameter> r;
    if (m.stage == Stage::Vertex)
        for (size_t k = 0; k < m.interface.inputs.size(); ++k) {
            const Input& i = m.interface.inputs[k];
            if (i.kind == Input::Location && m.input_register[k] >= 0)
                r.push_back({i.name, Attribute, i.integer ? (i.is_signed ? S32 : U32) : F32, 4, 0, 0, 0, 1, m.input_register[k]});
        }
    uint32_t blocks = 0;
    for (const Buffer& b : m.uniforms.buffers) {
        if (!is_used(m, b)) continue;
        for (const Uniform& u : m.uniforms.members)
            if (u.buffer == b.number) r.push_back({u.name, UniformValue, uint32_t(u.type), uint32_t(u.components), uint32_t(u.buffer), 0, 0, uint32_t(u.elements), u.word});
        // A buffer follows its members.
        if (b.number != default_buffer) r.push_back({b.name, UniformBuffer, Aggregate, 0, 0, blocks++, 0, uint32_t(b.words * 4), b.number});
    }
    auto reads = [&](int unit) {
        for (const Iterator& i : m.iterators) if (i.unit == unit) return true;
        for (const auto& s : m.samplers) if (s.first == unit) return true;
        return false;
    };
    for (const Texture& t : m.uniforms.textures)
        if (reads(t.unit)) r.push_back({t.name, SamplerValue, F32, 4, 0, 1, t.cube ? 16u : 0u, 1, t.unit});
    return r;
}

void vertex_interface(Bytes& w, const Metadata& m) {
    uint64_t mask = 0;
    int vertex = 0, instance = 0;
    for (size_t k = 0; k < m.interface.inputs.size(); ++k) {
        const int reg = m.input_register[k];
        if (reg < 0) continue;
        const Input& i = m.interface.inputs[k];
        if (i.kind == Input::Location) mask |= uint64_t((1 << m.input_components[k]) - 1) << reg;
        else if (i.kind == Input::VertexIndex) vertex = reg;
        else instance = reg;
    }
    w.u64(mask);
    w.u64(0);
    uint32_t one = 0x1000 | uint32_t(m.output_words) << 24, two = 0;
    for (size_t k = 0; k < m.interface.outputs.size(); ++k) {
        const Output& o = m.interface.outputs[k];
        if (!m.output_used[k]) continue;
        if (o.kind == Output::PointSize) one |= 0x100;
        else if (o.kind == Output::Clip) one |= uint32_t(1) << o.location;
        else if (o.kind == Output::Location) two |= uint32_t(o.components == 4 ? 7 : o.components == 3 ? 3 : 1) << (3 * o.location);
    }
    w.u32(one);
    w.u32(two);
    w.u32(0); // varyings with half precision
    w.u16(uint32_t(vertex));
    w.u16(uint32_t(instance));
}

uint32_t iterator_number(const Input& i) { return i.kind == Input::FragCoord ? 13 : i.kind == Input::PointCoord ? 0 : uint32_t(i.location); }

void fragment_interface(Bytes& w, const Metadata& m) {
    int last_input = -1, last_texture = -1, textures = 0;
    for (size_t k = 0; k < m.iterators.size(); ++k) {
        if (m.iterators[k].input >= 0) last_input = int(k);
        if (m.iterators[k].unit >= 0) { last_texture = int(k); ++textures; }
    }
    w.u64(0);
    w.u8(0); // the colour starts in pa0
    w.u8(0);
    w.u8(F16);
    w.u8(4);
    w.u16(uint32_t(m.iterators.size()));
    w.u16(uint32_t(textures));
    w.u32(4);
    for (size_t k = 0; k < m.iterators.size(); ++k) {
        const Iterator& i = m.iterators[k];
        uint32_t attribute = 0xf000, size = 0;
        if (i.input >= 0) {
            const Input& in = m.interface.inputs[size_t(i.input)];
            attribute = 0x0c000000 | iterator_number(in) << 12 | uint32_t(i.components - 1) << 22;
            if (in.kind == Input::PointCoord) attribute |= 0x40000000;
            if (in.centroid) attribute |= 0x10000;
            if (int(k) == last_input) attribute |= 0x02000000;
            size = uint32_t(i.components - 1) << 4;
        }
        if (i.unit >= 0) {
            const Input& in = m.interface.inputs[size_t(i.coordinates)];
            attribute |= iterator_number(in) | (i.cube ? 0x300 : 0x100);
            if (in.kind == Input::PointCoord) attribute |= 0x400;
            if (int(k) == last_texture) attribute |= 0x800;
            size |= (i.half ? 1 : 3) << 6;
        } else attribute |= 15;
        w.u32(attribute);
        w.u32(uint32_t(std::max(i.unit, 0)));
        w.u32(size);
        w.u32(i.unit < 0 ? 0 : i.half ? 0x20 : 0x30);
    }
}

uint32_t flags(const Metadata& m) {
    uint32_t f = m.stage == Stage::Fragment ? AlwaysFragment | Fragment : uint32_t(AlwaysVertex);
    if (m.branches) f |= Branches;
    for (size_t k = 0; k < m.interface.inputs.size(); ++k) {
        if (m.input_register[k] < 0) continue;
        if (m.interface.inputs[k].kind == Input::VertexIndex) f |= UsesVertexIndex;
        if (m.interface.inputs[k].kind == Input::InstanceIndex) f |= UsesInstanceIndex;
    }
    if (m.discards) f |= Discards;
    if (m.writes_depth) f |= WritesDepth;
    for (const Iterator& i : m.iterators) {
        if (i.input >= 0) f |= ReadsInputs;
        if (i.unit >= 0) f |= ReadsTextures;
        if (m.interface.inputs[size_t(i.input >= 0 ? i.input : i.coordinates)].kind == Input::PointCoord) f |= UsesPointCoord;
    }
    return f;
}

} // namespace

std::vector<uint8_t> write(const Metadata& m) {
    Bytes w;
    const std::vector<Parameter> params = parameters(m);
    w.data.assign(HeaderSize, 0);
    w.set32(Magic, magic);
    w.set32(Version, version);
    w.set32(Flags, flags(m));
    uint32_t buffers = 0;
    if (m.register_words) buffers |= 0x10000000;
    for (int b : m.buffers) buffers |= b == default_buffer ? 0x20000000 : uint32_t(1) << (2 * b + 1);
    w.set32(BufferFlags, buffers);
    uint32_t units[2] = {0, 0};
    for (const Iterator& i : m.iterators) if (i.unit >= 0) units[i.unit / 8] |= uint32_t(1) << (4 * (i.unit % 8));
    for (const auto& s : m.samplers) units[s.first / 8] |= uint32_t(2) << (4 * (s.first % 8));
    w.set32(TextureFlags, units[0]);
    w.set32(TextureFlags + 4, units[1]);
    w.set32(ParameterCount, uint32_t(params.size()));
    w.set16(PrimaryAttributes, uint32_t(m.primary_attributes));
    w.set16(SecondaryAttributes, uint32_t(m.secondary_attributes));
    w.set16(Temporaries, uint32_t(m.temporaries));
    w.set16(Phases, uint32_t(m.phases));
    w.set32(DataWords, uint32_t(m.data_words));
    // GXM reserves this much memory. It has room for all uniforms in the table, also
    // for those that the program does not read; the container says what goes to registers.
    uint32_t default_words = 0;
    for (const Buffer& b : m.uniforms.buffers) if (b.number == default_buffer && is_used(m, b)) default_words = uint32_t(b.words);
    w.set32(DefaultWords, default_words);
    w.set32(CompilerVersion, 0x33a90);

    w.link(Varyings);
    if (m.stage == Stage::Fragment) fragment_interface(w, m);
    else vertex_interface(w, m);

    w.set32(SecondaryCount, uint32_t(m.secondary.size()));
    w.link(SecondaryCode);
    for (uint64_t i : m.secondary) w.u64(i);
    w.link(SecondaryEnd);
    w.u32(0);
    if (m.phases > 1) // where the last phase starts
        for (size_t k = 1; k < m.primary.size(); ++k) if (m.primary[k] == usse::phase_last_word) w.u32(uint32_t(k));
    w.set32(PrimaryCount, uint32_t(m.primary.size()));
    w.link(PrimaryCode);
    for (uint64_t i : m.primary) w.u64(i);

    w.set32(LiteralCount, uint32_t(m.literals.size()));
    w.link(Literals);
    for (const auto& l : m.literals) { w.u32(uint32_t(l.first)); w.u32(l.second); }
    w.set32(SamplerCount, uint32_t(m.samplers.size() * 4));
    w.link(Samplers);
    for (const auto& s : m.samplers) for (int c = 0; c < 4; ++c) { w.u16(uint32_t(s.first * 4 + c)); w.u16(uint32_t(s.second + c)); }
    w.link(LiteralBuffer);
    w.link(Unused8c);
    w.link(Containers);
    uint32_t containers = 0;
    auto container = [&](uint32_t index, int base, int size) {
        if (!size) return;
        w.u16(index);
        w.u16(0);
        w.u16(uint32_t(base));
        w.u16(uint32_t(size));
        ++containers;
    };
    container(default_buffer, 0, m.register_words);
    container(data_container, m.data_base, m.data_words);
    w.set32(ContainerCount, containers);
    w.set32(BufferCount, uint32_t(m.buffers.size()));
    w.link(Buffers);
    for (size_t k = 0; k < m.buffers.size(); ++k) {
        // Loads add four bytes to every address.
        w.u16(uint32_t(m.buffers[k]));
        w.u16(uint32_t(k));
        w.u32(m.buffers[k] == default_buffer ? uint32_t(4 * m.register_words - 4) : uint32_t(-4));
    }

    const size_t table = w.size();
    w.link(Parameters);
    for (const Parameter& p : params) {
        w.u32(0);
        w.u16(p.category | p.type << 4 | p.components << 8 | p.container << 12);
        w.u8(p.semantic);
        w.u8(p.semantic_index);
        w.u32(p.elements);
        w.u32(uint32_t(p.resource));
    }
    if (units[0] || units[1]) {
        w.link(TextureQuery);
        uint32_t query[max_textures] = {};
        for (const Texture& t : m.uniforms.textures) if (units[t.unit / 8] >> (4 * (t.unit % 8)) & 3) query[t.unit] = t.cube ? 0xb01 : 0x301;
        for (uint32_t q : query) w.u16(q);
    }
    for (size_t k = 0; k < params.size(); ++k) {
        w.link(table + parameter_size * k);
        w.data.insert(w.data.end(), params[k].name.begin(), params[k].name.end());
        w.u8(0);
    }
    w.set32(Size, uint32_t(w.size()));
    while (w.size() % 4) w.u8(0);
    return std::move(w.data);
}

std::string validate(const std::vector<uint8_t>& d) {
    auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= d.size()) std::memcpy(&v, &d[at], 4); return v; };
    auto u16 = [&](size_t at) { return u32(at) & 0xffff; };
    if (d.size() < HeaderSize || u32(Magic) != magic) return "this is no GXP file";
    if (u32(Size) > d.size()) return "the file is cut off";
    const struct { const char* what; size_t count, offset, size; } tables[] = {
        {"parameters", ParameterCount, Parameters, parameter_size}, {"primary program", PrimaryCount, PrimaryCode, 8}, {"secondary program", SecondaryCount, SecondaryCode, 8},
        {"literals", LiteralCount, Literals, 8}, {"uniform buffers", BufferCount, Buffers, 8}, {"samplers", SamplerCount, Samplers, 4}, {"containers", ContainerCount, Containers, 8}};
    for (const auto& t : tables) {
        const size_t n = u32(t.count), at = t.offset + u32(t.offset);
        if (n && (at < HeaderSize || at + n * t.size > d.size())) return std::string("the table of the ") + t.what + " is outside of the file";
        if (at % 4) return std::string("the table of the ") + t.what + " is not aligned";
    }
    if (!u32(PrimaryCount)) return "there is no code";
    const size_t varyings = Varyings + u32(Varyings), head = u32(Flags) & Fragment ? 20 : 32;
    if (varyings < HeaderSize || varyings + head > d.size() || (u32(Flags) & Fragment && varyings + head + 16 * u16(varyings + 12) > d.size())) return "the table of the varyings is outside of the file";
    if (varyings % 4) return "the table of the varyings is not aligned";
    for (size_t k = 0; k < u32(ParameterCount); ++k) {
        const size_t at = Parameters + u32(Parameters) + k * parameter_size, name = at + u32(at);
        if (name >= d.size() || std::find(d.begin() + long(name), d.end(), 0) == d.end()) return "the name of a parameter is outside of the file";
    }
    if (u16(SecondaryAttributes) > 128 || u16(PrimaryAttributes) > 128 || u16(Temporaries) > 128) return "too many registers";
    for (size_t k = 0; k < u32(ContainerCount); ++k) {
        const size_t at = Containers + u32(Containers) + 8 * k;
        if (u16(at + 4) + u16(at + 6) > u16(SecondaryAttributes)) return "a container does not fit into the secondary attributes";
    }
    return "";
}

std::vector<std::string> check_pair(const std::vector<uint8_t>& vertex, const std::vector<uint8_t>& fragment) {
    auto u32 = [](const std::vector<uint8_t>& d, size_t at) { uint32_t v = 0; if (at + 4 <= d.size()) std::memcpy(&v, &d[at], 4); return v; };
    std::vector<std::string> r;
    for (const auto* d : {&vertex, &fragment}) {
        const std::string e = validate(*d);
        if (!e.empty()) r.push_back(std::string(d == &vertex ? "first" : "second") + " file: " + e);
    }
    if (!r.empty()) return r;
    if (u32(vertex, Flags) & Fragment) r.push_back("the first file is no vertex program");
    if (!(u32(fragment, Flags) & Fragment)) r.push_back("the second file is no fragment program");
    if (!r.empty()) return r;
    const uint32_t written = u32(vertex, Varyings + u32(vertex, Varyings) + 20);
    const size_t table = Varyings + u32(fragment, Varyings);
    const uint32_t count = u32(fragment, table + 12) & 0xffff;
    auto check = [&](uint32_t location, int components) {
        if (location >= uint32_t(max_varyings)) return;
        const uint32_t kind = written >> (3 * location) & 7;
        const int have = kind == 7 ? 4 : kind == 3 ? 3 : kind == 1 ? 2 : 0;
        if (((have + 1) & ~1) < components) // the program may read one more than it needs
            r.push_back("the fragment program reads " + std::to_string(components) + " components of location " + std::to_string(location) + ", the vertex program writes "
                        + (have ? std::to_string(have) : "nothing"));
    };
    for (size_t k = 0; k < count; ++k) {
        const uint32_t a = u32(fragment, table + 20 + 16 * k);
        if ((a >> 12 & 15) != 15 && !(a & 0x40000000)) check(a >> 12 & 15, int(a >> 22 & 3) + 1);
        if ((a & 15) != 15 && !(a & 0x400)) check(a & 15, (a & 0x300) == 0x300 ? 3 : 2);
    }
    return r;
}

} // namespace vsc::gxp
