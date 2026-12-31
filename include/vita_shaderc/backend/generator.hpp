// The state of one translation. translator.cpp places inputs, outputs and
// uniforms, operations.cpp and functions.cpp translate instructions, and
// control_flow.cpp branches, phi instructions and discard.
#pragma once

#include <set>
#include <tuple>

#include "vita_shaderc/backend/instruction_selection.hpp"
#include "vita_shaderc/backend/value_mapping.hpp"
#include "vita_shaderc/gxm/metadata.hpp"
#include "vita_shaderc/spirv/analyzer.hpp"
#include "vita_shaderc/spirv/value_usage.hpp"

namespace vsc::backend {

// Choices that are made again if the registers do not suffice
struct Layout {
    int uniform_words = 100;   // of the default buffer in secondary attributes
    bool fold = false;           // see ValueMap
    bool half_values = true;     // filters with 16 bits, see half_values.cpp
    bool partners = true;        // numbers that form a vector later lie side by side
    bool join_loads = true;      // neighbours in a uniform buffer arrive together
    bool spread = true;          // early textures between the inputs, if that saves iterators
    int data_words = 0;        // constants, addresses and samplers
    bool hoist = true;         // work on uniforms goes to the secondary program
    bool hoist_loads = true;
    int early_textures = 40;   // words of textures that the hardware reads in advance
};

class Generator {
public:
    Generator(const spirv::Module&, const Options&, const Layout&);
    void run();
    gxm::Metadata out;
    int data_words() const { return e.data.used; }
    bool folds() const { return map.folds; }
    bool has_partners() const { return !partners.empty(); }
    bool has_spread() const { return spread; }

private:
    enum class Kind : uint8_t { Float, Int, Bool };

    const spirv::Module& m;
    const Options& options;
    Layout layout;
    const spirv::Function& f;
    ValueMap map;
    Usage use;
    Emitter e;
    std::vector<usse::Instruction> body, constant_body;
    std::map<std::pair<Id, int>, Reg> places;
    std::set<const Instruction*> constant_code;  // goes to the secondary program
    std::map<std::pair<Id, int>, Reg> reciprocals; // of words that are the same for all
    void find_reciprocals();
    std::vector<spirv::Loop> loops;
    std::vector<char> divergent;                 // blocks that not all pixels of a quad run
    void warn(const std::string&);
    bool fragment = false;
    int position = 0, block = 0;

    // ---- translator.cpp ----
    struct Final { size_t output; int component; Word value; };
    std::vector<Final> finals;
    std::map<std::pair<Id, int>, Reg> in_place;  // words of outputs that are written directly
    std::map<std::pair<Id, int>, Reg> wanted;    // results that belong into an output
    std::vector<std::pair<int, Id>> variables;   // that change, and where they start
    Vec color;                                   // while the last phase is not reached
    bool spread = false;                         // see Layout
    bool color_in_place = false;                 // the texture unit writes the output
    Reg depth;
    int end_label = 0;
    bool end_used = false;
    std::vector<int> labels;
    void place_uniforms();
    void plan_outputs();
    void find_early_textures();
    void find_color_in_place();
    void find_constant_code();
    void place_inputs();
    void allocate_variables();
    Regs allocate(const Instruction&, const std::vector<int>& lanes);
    void write_outputs();
    int clip_plane(Reg) const; // 1 + number of the plane whose distance goes to this register, 0: none
    void check_clip_planes() const;
    void finish();
    struct EarlyTexture { int unit; int coordinates; bool cube; std::vector<const Instruction*> users; };
    std::vector<EarlyTexture> early_textures;
    struct HalfValue { spv::Op op = spv::OpNop; Id a = 0, b = 0; float k = 0; }; // a * k + b; without a: a texel
    std::map<Id, HalfValue> halves;
    std::map<Id, Reg> half_places;
    int half_early = -1;         // number of the early texture with 16 bits
    void find_partners();
    std::map<spirv::Id, std::pair<spirv::Id, int>> partners; // the other number, and the word of the pair for this one
    void find_half_values();
    bool half_operation(const Instruction&);
    int last_use(Id) const;

    // ---- relaxed_values.cpp: mediump with 16 bits ----
    std::set<const Instruction*> relaxed;        // calculate with 16 bits
    std::set<Id> relaxed_texels;                 // arrive with 16 bits
    std::map<Id, int> half_lane;                 // of single numbers, if not the first one
    std::set<Id> color_parts;                    // calculated in color_pair
    Reg color_pair, color_half;                  // color_half: the finished colour, until the last phase
    struct Half { Reg r; int pick[4] = {-1, -1, -1, -1}; bool neg = false, abs = false; }; // pick -1: any
    struct Copy { int lanes = 0, last = -1; Reg r; };
    std::map<std::tuple<int, Id, int>, Copy> copies; // of 32-bit values: block, value, group of four words
    std::map<std::vector<uint64_t>, Reg> uniform_halves;
    void find_relaxed_values();
    void plan_relaxed_values();
    bool is_uniform(const Word&) const;
    bool is_half(Id id) const { const Instruction* d = map.definition(id); return relaxed_texels.count(id) || (d && relaxed.count(d)); }
    int lane_of(Id id) const { const auto l = half_lane.find(id); return l == half_lane.end() ? 0 : l->second; }
    int color_lane(Id, int w) const;
    bool reads_half(const Instruction* user, Id, int w);
    bool half_test(const Instruction* compare); // tests a number with 16 bits for a choice between uniforms
    bool uniform_choice(const Instruction&);
    bool only_tested(const Instruction&);
    std::map<const Instruction*, spirv::Id> half_tests; // choices and the numbers they test
    std::set<const Instruction*> tested;                // numbers for nothing but such tests
    bool ends_with_mad(const Instruction&);
    Words color_words() const;
    std::vector<Words> half_operands(const Instruction&);
    Half half_source(const Words&);
    Half uniform_half(const Words&, const Words* minus = nullptr);
    Reg packed_uniforms(const Words&, const Words* minus);
    void assemble(Reg d, const Words&, int written);
    void half_copy(Reg d, int mask, const Half&, bool keep);
    void half_emit(Opcode, Reg d, int mask, bool keep, std::vector<Half>);
    Reg free_pair();
    Reg half_target(const Instruction&, bool& keep);
    bool relaxed_operation(const Instruction&);
    void unpack_for_others(const Instruction&);
    bool write_half_color();
    void finish_half_color(Reg from);
    int input_of(const Words&, int dims) const;

    // ---- control_flow.cpp ----
    std::set<int> skipped;                       // blocks that only discard
    std::vector<std::pair<Reg, Src>> moves(int from, int to);
    void allocate_phis();
    bool may_share(Reg, const Instruction&, int w, int home) const;
    bool into_phi(const Instruction&, const std::vector<int>& lanes, Regs&);
    void edge(int to, bool last);
    void jump(int to);
    void terminator(const Instruction&);
    void discard();
    int following() const;
    bool in_loop(int b) const;

    // ---- operations.cpp ----
    Kind kind(Id type) const;
    Kind kind_of(Id value) const { return kind(m.value_type.at(value)); }
    Src source(const Word&, Kind);
    Src source(Id value, int word) { return source(map.of(value).at(size_t(word)), kind_of(value)); }
    Vec sources(Id value, const std::vector<int>& lanes);  // scalars count for every lane
    Vec sources(Id value);
    Condition condition(const Word&);
    Condition compare(const Instruction&, int lane);
    std::vector<int> needed_lanes(const Instruction&) const;
    void operation(const Instruction&);
    void arithmetic(const Instruction&, const std::vector<int>&, const Regs&);
    int last_texture = -1; // the primary attributes end with these four words of a texel
    bool known(Reg, float&) const;
    void merge_constants(std::vector<usse::Instruction>&);
    int scaled_sum(const Instruction&);
    void sample(const Instruction&, const Regs&);
    void gather(const Instruction&, const std::vector<int>& lanes, const Regs&);
    void load(const Instruction&, const std::vector<int>&, const Regs&);
    void fetch(const Pointer&, const std::vector<int>&, const Regs&);
    void fetch(const Pointer&, int word, int count, Reg);
    struct Neighbours { std::vector<const Instruction*> loads; int first = 0, words = 0; };
    std::map<const Instruction*, Neighbours> neighbours;
    std::set<const Instruction*> joined;         // already read together with another one
    void find_neighbours();
    bool load_neighbours(const Instruction&);
    void store(const Instruction&);
    std::vector<int> positions(const Pointer&, Src& index); // all places the pointer may have
    Src integer_divide(const Src& a, const Src& b, Src* rest);
    void integer_divide(const Instruction&, const std::vector<int>&, const Regs&);
    int unit_of(Id image);

    // ---- functions.cpp ----
    void function(const Instruction&, const std::vector<int>&, const Regs&);
    void small_function(const Instruction&, const std::vector<int>&, const Regs&);
    void inverse(const Vec&, int n, const std::vector<int>&, const Regs&);
    Src determinant(const Vec&, int n);
    Vec polynomial(const Vec& x, std::initializer_list<float> highest_first);
    Vec cos_turns(const Vec&, const Regs* d = nullptr);
    Vec sine(const Vec&, const Regs* d = nullptr);
    Vec cosine(const Vec&, const Regs* d = nullptr);
    Vec atan_unit(const Vec&);
    Vec acos_abs(const Vec&);
    Vec truncate(const Vec&, const Regs* d = nullptr);
    Vec log2(const Vec& x, const Regs* d = nullptr) { return e.scalar(Opcode::Log, x, d); }
    Vec exp2(const Vec& x, const Regs* d = nullptr) { return e.scalar(Opcode::Exp, x, d); }
    Vec rcp(const Vec& x, const Regs* d = nullptr) { return e.scalar(Opcode::Rcp, x, d); }
};

} // namespace vsc::backend
