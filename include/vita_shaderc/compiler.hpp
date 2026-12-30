// Interface of the compiler: GLSL or SPIR-V in, GXP out.
#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace vsc {

enum class Stage : uint8_t { Unknown, Vertex, Fragment };

// Every problem that ends the translation. It never leaves compile().
struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Options {
    std::string name = "shader";           // for messages
    Stage stage = Stage::Unknown;
    std::vector<std::string> defines;      // NAME or NAME=VALUE
    bool relaxed = false;                  // plain uniforms outside of blocks are allowed
    bool es100 = false;                    // the source is GLSL ES 1.00, see docs/glsl-es.md
    std::string es100_pair;                // source of the other stage, so that both number the varyings alike
    bool optimize = true;                  // SPIRV-Tools passes that are not required
    bool wide = true;                      // arithmetic with up to four numbers at once
    bool half = true;                      // textures write 16-bit colours straight to the output
    bool mediump = true;                   // mediump arithmetic with 16 bits
    bool schedule = true;                  // reorder instructions
    bool quick = false;                    // one translation with a short search, for compiling on the console
};

struct Result {
    bool ok = false;
    std::vector<std::string> messages;     // errors and warnings
    std::vector<uint32_t> spirv;           // validated output of the front end
    std::vector<uint32_t> optimized;       // what the backend translates
    std::string report;                    // interfaces and operations
    std::vector<uint8_t> gxp;
};

enum class Target : uint8_t { Spirv, Analysis, Gxp };

// How far to go: SPIR-V only, the analysis report, or the whole way.
Result compile_glsl(const std::string& source, const Options&, Target = Target::Gxp);
Result compile_spirv(const std::vector<uint32_t>& words, const Options&, Target = Target::Gxp);

// Checks that a fragment program only reads what a vertex program writes.
// Returns one message per problem.
std::vector<std::string> check_pair(const std::vector<uint8_t>& vertex, const std::vector<uint8_t>& fragment);

std::string disassemble_spirv(const std::vector<uint32_t>& words);

} // namespace vsc
