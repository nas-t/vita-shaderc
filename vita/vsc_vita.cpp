#include "vsc_vita.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "vita_shaderc/compiler.hpp"

void* vsc_compile(const char* source, int flags, size_t* size, char* message, size_t message_size) {
    vsc::Options o;
    o.stage = flags & VSC_FRAGMENT ? vsc::Stage::Fragment : vsc::Stage::Vertex;
    o.half = !(flags & VSC_NO_HALF);
    o.quick = !(flags & VSC_FULL);
    const vsc::Result r = vsc::compile_glsl(source, o);
    if (message && message_size) {
        std::string all;
        for (const std::string& s : r.messages) all += s + '\n';
        std::snprintf(message, message_size, "%s", all.c_str());
    }
    void* out = r.ok ? std::malloc(r.gxp.size()) : nullptr;
    if (!out) return nullptr;
    std::memcpy(out, r.gxp.data(), r.gxp.size());
    *size = r.gxp.size();
    return out;
}
