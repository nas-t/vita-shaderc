#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "vita_shaderc/compiler.hpp"

namespace {

const char* const usage =
    "vita-shaderc: translates GLSL 450 or SPIR-V 1.0 into shaders for the PlayStation Vita\n"
    "\n"
    "  vita-shaderc shader.vert -o shader.gxp\n"
    "\n"
    "  -o FILE          output; without it the name of the input with .gxp or .spv\n"
    "  -S vert|frag     shader stage, otherwise it comes from the file name\n"
    "  -D NAME[=VALUE]  define a macro\n"
    "  --relaxed        allow uniforms outside of blocks; they go to the default uniform buffer\n"
    "  --es100          the source is GLSL ES 1.00 (OpenGL ES 2.0, WebGL)\n"
    "  --pair FILE      with --es100: source of the other stage, so that the varyings fit\n"
    "  --emit-spirv     write SPIR-V and stop\n"
    "  --analyze        print interfaces and operations and stop\n"
    "  --dump-spirv     print the SPIR-V that the backend translates\n"
    "  --no-opt         leave out the optional optimizations\n"
    "  --no-half        texels always have 32 bits, never 16\n"
    "  --no-mediump     mediump is calculated with 32 bits\n"
    "  --no-wide        no arithmetic with more than two numbers at once\n"
    "  --no-schedule    keep the order of the instructions\n"
    "  --quick          one translation with a short search, as the library for the console does it\n"
    "  --check A B      check if a vertex and a fragment program (.gxp) fit together\n";

bool ends(const std::string& s, const char* e) {
    const size_t n = std::strlen(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}
bool read(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "%s: cannot be read\n", path.c_str()); return false; }
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}
bool write(const std::string& path, const void* data, size_t size) {
    std::ofstream f(path, std::ios::binary);
    f.write(static_cast<const char*>(data), std::streamsize(size));
    f.close();
    if (!f) std::fprintf(stderr, "%s: cannot be written\n", path.c_str());
    return bool(f);
}

} // namespace

int main(int argc, char** argv) {
    vsc::Options options;
    std::string input, output, first, pair;
    bool spirv = false, analyze = false, dump = false, check = false;
    for (int k = 1; k < argc; ++k) {
        const std::string a = argv[k];
        auto value = [&]() -> std::string {
            if (++k < argc) return argv[k];
            std::fprintf(stderr, "%s needs a value\n", a.c_str());
            std::exit(2);
        };
        if (a == "-h" || a == "--help") { std::fputs(usage, stdout); return 0; }
        else if (a == "-o") output = value();
        else if (a == "-S") {
            const std::string s = value();
            if (s != "vert" && s != "frag") { std::fprintf(stderr, "-S needs vert or frag\n"); return 2; }
            options.stage = s == "vert" ? vsc::Stage::Vertex : vsc::Stage::Fragment;
        } else if (a == "-D") options.defines.push_back(value());
        else if (a.compare(0, 2, "-D") == 0) options.defines.push_back(a.substr(2));
        else if (a == "--relaxed") options.relaxed = true;
        else if (a == "--es100") options.es100 = true;
        else if (a == "--pair") pair = value();
        else if (a == "--emit-spirv") spirv = true;
        else if (a == "--analyze") analyze = true;
        else if (a == "--dump-spirv") dump = true;
        else if (a == "--no-opt") options.optimize = false;
        else if (a == "--no-half") options.half = false;
        else if (a == "--no-mediump") options.mediump = false;
        else if (a == "--no-wide") options.wide = false;
        else if (a == "--no-schedule") options.schedule = false;
        else if (a == "--quick") options.quick = true;
        else if (a == "--check") check = true;
        else if (a[0] == '-' && a.size() > 1) { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
        else if (check && first.empty()) first = a;
        else if (input.empty()) input = a;
        else { std::fprintf(stderr, "only one input file is possible\n"); return 2; }
    }
    if (input.empty()) { std::fputs(usage, stderr); return 2; }
    std::string data;
    if (check) {
        std::string other;
        if (!read(first, data) || !read(input, other)) return 1;
        const auto problems = vsc::check_pair({data.begin(), data.end()}, {other.begin(), other.end()});
        for (const std::string& p : problems) std::fprintf(stderr, "error: %s\n", p.c_str());
        return problems.empty() ? 0 : 1;
    }
    if (!read(input, data)) return 1;
    if (!pair.empty() && !options.es100) { std::fprintf(stderr, "--pair needs --es100\n"); return 2; }
    if (!pair.empty() && !read(pair, options.es100_pair)) return 1;
    options.name = input;
    const vsc::Target target = spirv ? vsc::Target::Spirv : analyze ? vsc::Target::Analysis : vsc::Target::Gxp;
    vsc::Result r;
    if (data.size() >= 4 && std::memcmp(data.data(), "\x03\x02\x23\x07", 4) == 0) {
        if (data.size() % 4) { std::fprintf(stderr, "%s: this SPIR-V file is cut off\n", input.c_str()); return 1; }
        std::vector<uint32_t> words(data.size() / 4);
        std::memcpy(words.data(), data.data(), data.size());
        r = vsc::compile_spirv(words, options, target);
    } else {
        if (options.stage == vsc::Stage::Unknown) {
            if (ends(input, ".vert") || ends(input, ".vert.glsl") || ends(input, ".vs")) options.stage = vsc::Stage::Vertex;
            else if (ends(input, ".frag") || ends(input, ".frag.glsl") || ends(input, ".fs")) options.stage = vsc::Stage::Fragment;
            else { std::fprintf(stderr, "%s: the stage is not clear, use -S vert or -S frag\n", input.c_str()); return 2; }
        }
        r = vsc::compile_glsl(data, options, target);
    }
    for (const std::string& m : r.messages) std::fprintf(stderr, "%s\n", m.c_str());
    if (dump && !r.optimized.empty()) std::fputs(vsc::disassemble_spirv(r.optimized).c_str(), stdout);
    if (!r.ok) return 1;
    if (analyze) { std::fputs(r.report.c_str(), stdout); return 0; }
    if (output.empty()) output = input + (spirv ? ".spv" : ".gxp");
    if (spirv) return write(output, r.spirv.data(), r.spirv.size() * 4) ? 0 : 1;
    return write(output, r.gxp.data(), r.gxp.size()) ? 0 : 1;
}
