#include "vita_shaderc/gxm/interface.hpp"

#include <algorithm>
#include <functional>

namespace vsc::gxm {
namespace {

using spirv::Type;

// Calls f(location, component, word, scalar type) for every word of a variable.
void words(const spirv::Module& m, Id variable, const std::function<void(int, int, int, const Type&)>& f) {
    const int location = m.decoration(variable, spv::DecorationLocation, -1), first = m.decoration(variable, spv::DecorationComponent, 0);
    int word = 0, at = location;
    std::function<void(Id)> walk = [&](Id type) {
        const Type& t = m.type(type);
        if (t.kind == Type::Array || t.kind == Type::Matrix) { for (int k = 0; k < t.count; ++k) walk(t.element); return; }
        if (t.kind == Type::Struct) { for (Id e : t.members) walk(e); return; }
        const int n = t.kind == Type::Vector ? t.count : 1;
        const Type& s = t.kind == Type::Vector ? m.type(t.element) : t;
        for (int c = 0; c < n; ++c) f(at, first + c, word++, s);
        ++at;
    };
    const Id type = m.pointee(variable);
    if (m.type(type).kind == Type::Struct) {
        for (size_t k = 0; k < m.type(type).members.size(); ++k) {
            const int l = m.member_decoration(type, uint32_t(k), spv::DecorationLocation, -1);
            if (l >= 0) at = l;
            if (at < 0) throw Error("'" + m.name(variable) + "' needs a location");
            walk(m.type(type).members[k]);
        }
        return;
    }
    if (location < 0) throw Error("'" + m.name(variable) + "' needs a location");
    walk(type);
}

template <class T> T& at_location(std::vector<T>& list, int location, const std::string& name) {
    for (T& t : list) if (t.kind == T::Location && t.location == location) return t;
    list.push_back({});
    list.back().location = location;
    list.back().components = 0;
    list.back().name = name;
    return list.back();
}

} // namespace

Interface map_interface(const spirv::Module& m) {
    Interface r;
    const bool vertex = m.stage == Stage::Vertex;
    for (const spirv::Instruction& v : m.variables) {
        const auto storage = spv::StorageClass(v.ops.at(0));
        if (storage != spv::StorageClassInput && storage != spv::StorageClassOutput) continue;
        const Id type = m.pointee(v.id);
        const Type& t = m.type(type);
        const std::string name = m.name(v.id);
        const int builtin = m.decoration(v.id, spv::DecorationBuiltIn, -1);
        auto bad = [&](const std::string& what) { throw Error("not supported: " + what + " ('" + name + "')"); };
        if (storage == spv::StorageClassInput) {
            if (builtin >= 0) {
                Input i;
                i.name = name;
                i.components = m.words(type);
                switch (builtin) {
                case spv::BuiltInVertexIndex: i.kind = Input::VertexIndex; break;
                case spv::BuiltInInstanceIndex: i.kind = Input::InstanceIndex; break;
                case spv::BuiltInFragCoord: i.kind = Input::FragCoord; break;
                case spv::BuiltInFrontFacing: i.kind = Input::FrontFacing; break;
                case spv::BuiltInPointCoord: i.kind = Input::PointCoord; break;
                default: bad("built-in input " + std::to_string(builtin));
                }
                for (int c = 0; c < i.components && c < 4; ++c) { i.variable[c] = v.id; i.word[c] = c; }
                r.inputs.push_back(i);
                continue;
            }
            if (!vertex && m.has(v.id, spv::DecorationNoPerspective)) bad("noperspective inputs");
            if (!vertex && m.has(v.id, spv::DecorationFlat)) bad("flat inputs, the hardware interpolates every value");
            words(m, v.id, [&](int location, int component, int word, const Type& s) {
                if (component > 3) bad("more than four components at one location");
                if (location >= (vertex ? max_attributes : max_varyings))
                    throw Error("'" + name + "': location " + std::to_string(location) + " is too high, the limit is " + std::to_string((vertex ? max_attributes : max_varyings) - 1));
                Input& i = at_location(r.inputs, location, word && (t.kind == Type::Matrix || t.kind == Type::Array) ? name + "[" + std::to_string(location - m.decoration(v.id, spv::DecorationLocation, 0)) + "]" : name);
                if (i.variable[component]) throw Error("two inputs use location " + std::to_string(location) + ", component " + std::to_string(component));
                i.variable[component] = v.id;
                i.word[component] = word;
                i.components = std::max(i.components, component + 1);
                i.integer = s.kind == Type::Int;
                i.is_signed = s.is_signed;
                i.centroid |= m.has(v.id, spv::DecorationCentroid);
            });
            continue;
        }
        auto add = [&](Output::Kind kind, int index, int components, int word) {
            Output o;
            o.kind = kind;
            o.location = index;
            o.components = components;
            o.name = name;
            for (int c = 0; c < components; ++c) { o.variable[c] = v.id; o.word[c] = word + c; }
            r.outputs.push_back(o);
        };
        auto built = [&](int b, Id type_of_it, int word) {
            const int n = m.words(type_of_it);
            if (b == spv::BuiltInPosition) add(Output::Position, 0, 4, word);
            else if (b == spv::BuiltInPointSize) add(Output::PointSize, 0, 1, word);
            else if (b == spv::BuiltInClipDistance) { if (n > 8) bad("more than 8 clip distances"); for (int k = 0; k < n; ++k) add(Output::Clip, k, 1, word + k); }
            else if (b == spv::BuiltInFragDepth) add(Output::Depth, 0, 1, word);
            else if (b == spv::BuiltInCullDistance) { for (int k = 0; k < n; ++k) add(Output::Clip, 100 + k, 1, word + k); } // an error if it is written
            else bad("built-in output " + std::to_string(b));
        };
        if (builtin >= 0) { built(builtin, type, 0); continue; }
        if (t.kind == Type::Struct && m.member_decoration(type, 0, spv::DecorationBuiltIn, -1) >= 0) {
            for (size_t k = 0; k < t.members.size(); ++k) built(m.member_decoration(type, uint32_t(k), spv::DecorationBuiltIn, -1), t.members[k], m.member_word(type, int(k)));
            continue;
        }
        if (vertex && m.has(v.id, spv::DecorationFlat)) bad("flat outputs, the hardware interpolates every value");
        words(m, v.id, [&](int location, int component, int word, const Type& s) {
            if (s.kind != Type::Float) bad(vertex ? "integer outputs" : "integer colours");
            if (component > 3) bad("more than four components at one location");
            if (!vertex && location) throw Error("'" + name + "': only the colour at location 0 is possible");
            if (vertex && location >= max_varyings) throw Error("'" + name + "': location " + std::to_string(location) + " is too high, the limit is " + std::to_string(max_varyings - 1));
            Output& o = at_location(r.outputs, location, name);
            if (o.variable[component]) throw Error("two outputs use location " + std::to_string(location) + ", component " + std::to_string(component));
            o.variable[component] = v.id;
            o.word[component] = word;
            o.components = std::max(o.components, component + 1);
        });
    }
    if (!vertex) for (Output& o : r.outputs) if (o.kind == Output::Location) o.kind = Output::Color;
    auto order = [](const auto& a, const auto& b) { return a.kind != b.kind ? a.kind < b.kind : a.location < b.location; };
    std::stable_sort(r.inputs.begin(), r.inputs.end(), order);
    std::stable_sort(r.outputs.begin(), r.outputs.end(), order);
    return r;
}

} // namespace vsc::gxm
