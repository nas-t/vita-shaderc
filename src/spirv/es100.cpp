// The rules of the old language are checked by glslang, which also expands all
// macros. What is left differs from GLSL 450 only in single words and in the
// declarations of the interface, so it is rewritten as text.
#include "vita_shaderc/spirv/es100.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include <glslang/MachineIndependent/localintermediate.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include "vita_shaderc/spirv/frontend.hpp"

namespace vsc::spirv {
namespace {

const std::string prefix = "vsc_es_"; // for all names that are added

struct Varying { std::string type; int locations; };
struct Checked {
    std::string text;                        // without macros and comments
    std::map<std::string, Varying> varyings; // sorted by name, which decides about the locations
    std::map<std::string, int> attributes;   // name, number of locations
    std::set<std::string> functions;         // of the shader itself
};

int locations(const glslang::TType& t) { return (t.isMatrix() ? t.getMatrixCols() : 1) * (t.isArray() ? t.getCumulativeArraySize() : 1); }

Checked check(const std::string& source, const std::string& name, Stage s, const Options& o, std::vector<std::string>& messages) {
    const EShLanguage stage = s == Stage::Vertex ? EShLangVertex : EShLangFragment;
    const char* text = source.c_str();
    const int length = int(source.size());
    const char* file = name.c_str();
    const std::string preamble = macros(o);
    Checked r;
    auto prepare_shader = [&](glslang::TShader& shader) {
        shader.setStringsWithLengthsAndNames(&text, &length, &file, 1);
        shader.setPreamble(preamble.c_str());
    };
    glslang::TShader first(stage), second(stage);
    prepare_shader(first);
    prepare_shader(second);
    glslang::TShader::ForbidIncluder none;
    const bool expanded = first.preprocess(GetDefaultResources(), 100, EEsProfile, false, false, EShMsgDefault, &r.text, none);
    if (!expanded) { split_messages(first.getInfoLog(), messages); throw Error("GLSL ES: the shader has errors"); }
    const bool parsed = second.parse(GetDefaultResources(), 100, EEsProfile, false, false, EShMsgDefault);
    split_messages(second.getInfoLog(), messages);
    if (!parsed) throw Error("GLSL ES: the shader has errors");
    const glslang::TIntermediate& tree = *second.getIntermediate();
    if (tree.getVersion() != 100) throw Error("GLSL ES: only version 1.00 can be translated with this option, not " + std::to_string(tree.getVersion()));
    const glslang::TIntermAggregate* root = tree.getTreeRoot() ? tree.getTreeRoot()->getAsAggregate() : nullptr;
    if (!root) throw Error("GLSL ES: the shader is empty");
    for (TIntermNode* node : root->getSequence()) {
        const glslang::TIntermAggregate* list = node->getAsAggregate();
        if (list && list->getOp() == glslang::EOpFunction) {
            const std::string id = list->getName().c_str(); // like round(f1;
            r.functions.insert(id.substr(0, id.find('(')));
        }
        if (!list || list->getOp() != glslang::EOpLinkerObjects) continue;
        for (TIntermNode* n : list->getSequence()) {
            const glslang::TIntermSymbol* v = n->getAsSymbolNode();
            if (!v || v->getName().compare(0, 3, "gl_") == 0) continue;
            const glslang::TType& t = v->getType();
            const auto storage = t.getQualifier().storage;
            const std::string id = v->getName().c_str();
            if (storage == glslang::EvqVaryingIn && s == Stage::Vertex) r.attributes[id] = locations(t);
            else if (storage == glslang::EvqVaryingIn || storage == glslang::EvqVaryingOut) {
                std::string type = t.isMatrix() ? "mat" + std::to_string(t.getMatrixCols()) : t.getVectorSize() > 1 ? "vec" + std::to_string(t.getVectorSize()) : "float";
                if (t.isArray()) type += "[" + std::to_string(t.getCumulativeArraySize()) + "]";
                r.varyings[id] = {type, locations(t)};
            }
        }
    }
    return r;
}

// Words that mean something in GLSL 450 for Vulkan, but are plain names in GLSL ES 1.00
bool is_new_keyword(const std::string& w) {
    static const std::set<std::string> list = {
        "active", "atomic_uint", "buffer", "case", "centroid", "coherent", "common", "demote", "filter", "layout", "noperspective", "partition", "patch", "precise",
        "readonly", "resource", "restrict", "sample", "sampler", "samplerShadow", "shared", "smooth", "subroutine", "terminateInvocation", "uint", "writeonly",
        "mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4", "mat4x2", "mat4x3", "mat4x4", "uvec2", "uvec3", "uvec4"};
    if (list.count(w)) return true;
    auto starts = [&](const char* s) { return w.rfind(s, 0) == 0; };
    // Types like isampler2D, samplerCubeArray, texture2DMS, uimage3D, subpassInput, dmat2x3, f16vec2
    const size_t sign = !w.empty() && (w[0] == 'i' || w[0] == 'u') ? 1 : 0;
    const std::string kind = w.substr(sign);
    static const std::set<std::string> shapes = {"1D", "2D", "3D", "Cube", "Buffer", "2DRect", "1DArray", "2DArray", "CubeArray", "2DMS", "2DMSArray", "1DShadow", "2DShadow", "CubeShadow",
                                                 "2DRectShadow", "1DArrayShadow", "2DArrayShadow", "CubeArrayShadow"};
    for (const char* k : {"sampler", "texture", "image"})
        if (kind.rfind(k, 0) == 0 && shapes.count(kind.substr(std::string(k).size()))) return w != "sampler2D" && w != "samplerCube";
    if (kind == "subpassInput" || kind == "subpassInputMS") return true;
    return starts("dmat") && w.size() > 4 && std::isdigit(static_cast<unsigned char>(w[4]));
}

// Functions with other names. They are written as functions of their own, because
// a shader may use `texture` as a name.
const std::map<std::string, std::string>& functions(Stage s) {
    static const std::map<std::string, std::string> both = {
        {"texture2D", "vec4 N(sampler2D s, vec2 p) { return texture(s, p); }"},
        {"texture2DProj", "vec4 N(sampler2D s, vec3 p) { return textureProj(s, p); } vec4 N(sampler2D s, vec4 p) { return textureProj(s, p); }"},
        {"textureCube", "vec4 N(samplerCube s, vec3 p) { return texture(s, p); }"},
    };
    static const std::string lod2 = "vec4 N(sampler2D s, vec2 p, float l) { return textureLod(s, p, l); }", lodc = "vec4 N(samplerCube s, vec3 p, float l) { return textureLod(s, p, l); }",
                             lodp = "vec4 N(sampler2D s, vec3 p, float l) { return textureProjLod(s, p, l); } vec4 N(sampler2D s, vec4 p, float l) { return textureProjLod(s, p, l); }";
    static const std::map<std::string, std::string> vertex = [] {
        std::map<std::string, std::string> r = both;
        r["texture2DLod"] = lod2;
        r["texture2DProjLod"] = lodp;
        r["textureCubeLod"] = lodc;
        return r;
    }();
    static const std::map<std::string, std::string> fragment = [] {
        std::map<std::string, std::string> r = both;
        r["texture2D"] += " vec4 N(sampler2D s, vec2 p, float b) { return texture(s, p, b); }";
        r["texture2DProj"] += " vec4 N(sampler2D s, vec3 p, float b) { return textureProj(s, p, b); } vec4 N(sampler2D s, vec4 p, float b) { return textureProj(s, p, b); }";
        r["textureCube"] += " vec4 N(samplerCube s, vec3 p, float b) { return texture(s, p, b); }";
        // GL_EXT_shader_texture_lod
        r["texture2DLodEXT"] = lod2;
        r["texture2DProjLodEXT"] = lodp;
        r["textureCubeLodEXT"] = lodc;
        r["texture2DGradEXT"] = "vec4 N(sampler2D s, vec2 p, vec2 x, vec2 y) { return textureGrad(s, p, x, y); }";
        r["texture2DProjGradEXT"] = "vec4 N(sampler2D s, vec3 p, vec2 x, vec2 y) { return textureProjGrad(s, p, x, y); } vec4 N(sampler2D s, vec4 p, vec2 x, vec2 y) { return textureProjGrad(s, p, x, y); }";
        r["textureCubeGradEXT"] = "vec4 N(samplerCube s, vec3 p, vec3 x, vec3 y) { return textureGrad(s, p, x, y); }";
        return r;
    }();
    return s == Stage::Vertex ? vertex : fragment;
}

class Rewriter {
public:
    Rewriter(const Checked& c, const std::map<std::string, int>& places, const Options& o, std::vector<std::string>& m) : checked(c), varyings(places), options(o), messages(m) {}

    std::string run() {
        read();
        find_functions();
        int depth = 0;
        for (size_t k = 0; k < words.size(); ++k) {
            const std::string w = words[k];
            if (w == "{" || w == "(" || w == "[") ++depth;
            else if (w == "}" || w == ")" || w == "]") --depth;
            if (w == "precision") { // the hardware has 32 bits everywhere
                for (; k < words.size() && words[k] != ";"; ++k) if (words[k] == "\n") body += "\n";
                continue;
            }
            if (!depth && (w == "attribute" || w == "varying" || w == "uniform")) { k = declaration(k); start = body.size(); continue; }
            body += w[0] == '#' ? directive(w) : own.count(k) ? prefix + w : word(w);
            if (!depth && (w == ";" || w == "}" || w[0] == '#')) start = body.size();
        }
        std::string head = "#version 450\n";
        for (const std::string& f : used) {
            std::string t = functions(options.stage).at(f);
            for (size_t at = 0; (at = t.find("N(", at)) != std::string::npos; at += prefix.size() + f.size()) t.replace(at, 1, prefix + f);
            head += t + "\n";
        }
        if (color) head += "layout(location = 0) out vec4 " + prefix + "FragColor;\n";
        if (data) head += "layout(location = 0) out vec4 " + prefix + "FragData[1];\n";
        return head + "#line 1\n" + body;
    }

private:
    const Checked& checked;
    const std::map<std::string, int>& varyings;
    const Options& options;
    std::vector<std::string>& messages;
    std::vector<std::string> words; // also spaces and whole lines with directives
    std::string body;
    size_t start = 0;               // of the declaration at hand, in `body`
    std::set<size_t> own; // words that name a function of the shader
    std::set<std::string> used, told;
    int attribute = 0, unit = 0;
    bool color = false, data = false;

    static bool letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
    static bool is_precision(const std::string& w) { return w == "lowp" || w == "mediump" || w == "highp"; }
    static bool space(const std::string& w) { return std::isspace(static_cast<unsigned char>(w[0])); }

    void read() {
        const std::string& t = checked.text;
        bool line = true; // nothing but spaces in this line up to here
        for (size_t k = 0; k < t.size();) {
            size_t e = k + 1;
            if (t[k] == '#' && line) { while (e < t.size() && t[e] != '\n') ++e; }
            else if (letter(t[k])) while (e < t.size() && (letter(t[e]) || (std::isdigit(static_cast<unsigned char>(t[k])) && t[e] == '.'))) ++e;
            if (t[k] == '\n') line = true; else if (!std::isspace(static_cast<unsigned char>(t[k]))) line = false;
            words.push_back(t.substr(k, e - k));
            k = e;
        }
    }
    // Functions of the shader get names of their own: GLSL 450 has more of them, and some rules
    // against a second one with the same name. Members of structures with such a name stay.
    void find_functions() {
        std::string before;
        int structure = 0; // 1: behind the word, 2: between the braces
        for (size_t k = 0; k < words.size(); ++k) {
            const std::string& w = words[k];
            if (space(w)) continue;
            if (w == "struct") structure = 1;
            else if (structure == 1 && w == "{") structure = 2;
            else if (w == "}") structure = 0;
            else if (structure != 2 && before != "." && w != "main" && checked.functions.count(w)) own.insert(k);
            before = w;
        }
    }
    void warn(const std::string& key, const std::string& text) { if (told.insert(key).second) messages.push_back("warning: " + options.name + ": " + text); }

    // Extensions were checked before, their functions have other names now.
    std::string directive(const std::string& w) {
        size_t k = 1;
        while (k < w.size() && std::isspace(static_cast<unsigned char>(w[k]))) ++k;
        if (w.compare(k, 4, "line") == 0) return w;
        return w.compare(k, 6, "pragma") == 0 && options.stage == Stage::Vertex ? w : "";
    }
    std::string word(const std::string& w) {
        if (!letter(w[0]) || std::isdigit(static_cast<unsigned char>(w[0]))) return w;
        if (functions(options.stage).count(w)) { used.insert(w); return prefix + w; }
        if (w == "gl_FragColor") { color = true; return prefix + "FragColor"; }
        if (w == "gl_FragData") { data = true; return prefix + "FragData"; }
        if (is_precision(w)) return "";
        if (w == "gl_FragDepthEXT") return "gl_FragDepth";
        if (w == "gl_MaxDrawBuffers") return "1";
        if (w == "gl_FragCoord") warn(w, "gl_FragCoord.y counts from the top of the picture, in OpenGL ES from the bottom");
        if (w == "gl_DepthRange") throw Error("GLSL ES: gl_DepthRange is not supported");
        if (w == "invariant" && options.stage == Stage::Fragment) return ""; // only results can have it now
        if (is_new_keyword(w)) {
            warn(w, "'" + w + "' is a keyword of GLSL 450 and gets the name '" + prefix + w + "', also in the GXP file");
            return prefix + w;
        }
        return w;
    }

    // An attribute, a varying or a sampler: every name becomes a declaration with a place.
    size_t declaration(size_t at) {
        const std::string kind = words[at];
        size_t end = at;
        for (int depth = 0; end < words.size(); ++end) {
            const std::string& w = words[end];
            if (w == "{" || w == "[" || w == "(") ++depth;
            if (w == "}" || w == "]" || w == ")") --depth;
            if (w == ";" && !depth) break;
        }
        size_t k = at + 1;
        std::string type, lines;
        for (; k < end && type.empty(); ++k) {
            const std::string& w = words[k];
            if (space(w)) { if (w == "\n") lines += w; continue; }
            if (!is_precision(w) && w != "invariant") type = w;
        }
        if (kind == "uniform" && type != "sampler2D" && type != "samplerCube") {
            for (size_t n = at; n <= end && n < words.size(); ++n) body += word(words[n]);
            return end;
        }
        // Words in front of it, like invariant
        const std::string front = body.substr(start);
        body.erase(start);
        for (char c : front) if (c == '\n') body += c;
        const bool invariant = options.stage == Stage::Vertex && kind == "varying" && front.find("invariant") != std::string::npos;
        while (k < end) {
            std::string name, array;
            int depth = 0;
            for (; k < end; ++k) {
                const std::string& w = words[k];
                if (w == "\n") { lines += w; continue; }
                if (w == "," && !depth) { ++k; break; }
                if (w == "[") ++depth;
                if (depth) array += word(w);
                else if (!space(w)) name = w;
                if (w == "]") --depth;
            }
            if (name.empty()) continue;
            std::string place;
            if (kind == "uniform") place = "layout(binding = " + std::to_string(unit++) + ") uniform ";
            else if (kind == "attribute") {
                place = "layout(location = " + std::to_string(attribute) + ") in ";
                attribute += checked.attributes.at(name);
            } else place = "layout(location = " + std::to_string(varyings.at(name)) + ") " + (invariant ? "invariant " : "") + (options.stage == Stage::Vertex ? "out " : "in ");
            body += place + type + " " + word(name) + array + "; ";
        }
        body += lines;
        return end;
    }
};

} // namespace

std::string translate_es100(const std::string& source, const Options& o, std::vector<std::string>& messages) {
    if (o.stage == Stage::Unknown) throw Error("the shader stage is not known");
    const Checked mine = check(source, o.name, o.stage, o, messages);
    std::map<std::string, Varying> all = mine.varyings;
    if (!o.es100_pair.empty()) {
        const Stage other = o.stage == Stage::Vertex ? Stage::Fragment : Stage::Vertex;
        for (const auto& v : check(o.es100_pair, "the other shader", other, o, messages).varyings) {
            const auto known = all.emplace(v).first;
            if (known->second.type != v.second.type) throw Error("GLSL ES: varying '" + v.first + "' is " + known->second.type + " here and " + v.second.type + " in the other shader");
        }
    } else if (!all.empty()) {
        messages.push_back("warning: " + o.name + ": the varyings get their places by name; this only fits if the other shader declares the same ones. Name it to be sure (--pair)");
    }
    std::map<std::string, int> places;
    int next = 0;
    for (const auto& v : all) { places[v.first] = next; next += v.second.locations; }
    return Rewriter(mine, places, o, messages).run();
}

} // namespace vsc::spirv
