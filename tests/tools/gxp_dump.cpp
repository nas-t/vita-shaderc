// Prints the contents of a GXP file with the disassembled programs.
#include <cstdio>
#include <fstream>
#include <iterator>

#include "../support/usse_vm.hpp"

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: gxp-dump FILE\n"); return 2; }
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    vsc::vm::Program p;
    std::string error;
    if (!vsc::vm::parse(d.data(), d.size(), p, error)) { std::fprintf(stderr, "%s: %s\n", argv[1], error.c_str()); return 1; }
    std::fputs(vsc::vm::dump(p).c_str(), stdout);
    return 0;
}
