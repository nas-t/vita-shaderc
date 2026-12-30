// Results of whole programs, compared with the SPIR-V interpreter.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cases.hpp"
#include "check.hpp"
#include "compare.hpp"

using vsc::Stage;

namespace {

// Every shader in four ways: as usual, without optimization, without scheduling, and as on the console
void check(const char* group) {
    bool any = false;
    for (const test::Shader& s : test::shaders()) {
        if (s.group != group) continue;
        any = true;
        for (int mode = 0; mode < 4; ++mode) {
            test::Run r;
            r.tolerance = s.tolerance;
            r.options.relaxed = s.relaxed;
            r.options.optimize = mode != 1;
            r.options.schedule = mode != 2;
            r.options.quick = mode == 3;
            const std::string e = test::compare(s.source, s.stage, r);
            if (e.empty()) continue;
            test::fail(s.name.c_str(), 0, (mode == 1 ? "without optimization: " : mode == 2 ? "without scheduling: " : mode == 3 ? "quick: " : "") + e);
            break;
        }
    }
    CHECK(any);
}

} // namespace

TEST(backend, "arithmetic") { check("arithmetic"); }
TEST(backend, "matrices") { check("matrices"); }
TEST(backend, "functions") { check("functions"); }
TEST(backend, "integers and bits") { check("integers and bits"); }
TEST(backend, "conditions") { check("conditions"); }
TEST(backend, "branches") { check("branches"); }
TEST(backend, "loops") { check("loops"); }
TEST(backend, "arrays") { check("arrays"); }
TEST(backend, "textures") { check("textures"); }
TEST(backend, "derivatives and built-in inputs") { check("derivatives and built-in inputs"); }
TEST(backend, "discard and depth") { check("discard and depth"); }
TEST(backend, "joined steps") { check("joined steps"); }
TEST(backend, "3D") { check("3D"); }
TEST(backend, "chains") { check("chains"); }
TEST(backend, "GLSL ES 1.00") { check("GLSL ES 1.00"); }
TEST(backend, "vertex programs") { check("vertex programs"); }

// Whole files: those of the time measurement and those in the folder that the
// environment variable VSC_MORE_SHADERS names
// "probe" only measures the hardware.
TEST(backend, "every group of shaders has a test") {
    for (const test::Shader& s : test::shaders()) {
        bool any = s.group == "probe";
        for (const test::Case& c : test::cases()) any |= c.group == "backend" && c.name == s.group;
        if (!any) { test::fail(s.group.c_str(), 0, "has no test"); break; }
    }
}

TEST(backend, "whole shaders") {
    // The tests may run on another computer than the one that built them.
    std::vector<std::string> folders;
    if (std::filesystem::is_directory(VSC_BENCH)) folders.push_back(VSC_BENCH);
    if (const char* more = std::getenv("VSC_MORE_SHADERS")) folders.push_back(more);
    for (const std::string& folder : folders)
        for (const auto& f : std::filesystem::directory_iterator(folder)) {
            const std::string kind = f.path().extension().string();
            if (kind != ".frag" && kind != ".vert") continue;
            std::ifstream in(f.path());
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            const std::string problem = test::compare(text, kind == ".frag" ? Stage::Fragment : Stage::Vertex);
            if (!problem.empty()) test::fail("backend", 0, f.path().filename().string() + ": " + problem);
        }
}
