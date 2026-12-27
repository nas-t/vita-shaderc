// Runs shaders on the GPU of the Vita and saves the pixels.
//
// The PC writes ux0:data/vsc/jobs.bin (see tests/tools/hardware.cpp) and then
// ux0:data/vsc/go. For every job the app names it in progress.txt, draws one
// triangle over a small picture and stores colour and depth in results.bin;
// `done` tells the PC that it can read them. START ends the app.
#include <malloc.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define DIR "ux0:data/vsc/"

namespace {

constexpr unsigned size = 32, buffer_bytes = 16384;
constexpr int screen_w = 960, screen_h = 544;

void write_file(const char* path, const void* data, size_t n, bool append = false) {
    const SceUID f = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | (append ? SCE_O_APPEND : SCE_O_TRUNC), 0777);
    if (f < 0) return;
    sceIoWrite(f, data, n);
    sceIoClose(f);
}
void log(const char* format, ...) {
    char text[512];
    va_list a;
    va_start(a, format);
    const int n = vsnprintf(text, sizeof text, format, a);
    va_end(a);
    write_file(DIR "log.txt", text, size_t(n), true);
}
std::vector<uint8_t> read_file(const char* path) {
    std::vector<uint8_t> d;
    const SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f < 0) return d;
    d.resize(size_t(sceIoLseek(f, 0, SCE_SEEK_END)));
    sceIoLseek(f, 0, SCE_SEEK_SET);
    size_t at = 0;
    while (at < d.size()) { const int n = sceIoRead(f, &d[at], d.size() - at); if (n <= 0) break; at += size_t(n); }
    d.resize(at);
    sceIoClose(f);
    return d;
}

void* gpu_memory(size_t bytes, SceKernelMemBlockType type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE) {
    const size_t align = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? 256 * 1024 : 4096;
    bytes = (bytes + align - 1) & ~(align - 1);
    void* p = nullptr;
    const SceUID id = sceKernelAllocMemBlock("vsc", type, bytes, nullptr);
    if (id < 0 || sceKernelGetMemBlockBase(id, &p) < 0) { log("no memory: %08x\n", id); sceKernelExitProcess(1); }
    const int e = sceGxmMapMemory(p, bytes, SCE_GXM_MEMORY_ATTRIB_RW);
    if (e < 0) { log("sceGxmMapMemory: %08x\n", e); sceKernelExitProcess(1); }
    return p;
}
void* usse_memory(size_t bytes, unsigned& offset, bool vertex) {
    void* p = nullptr;
    const SceUID id = sceKernelAllocMemBlock("usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, nullptr);
    if (id < 0 || sceKernelGetMemBlockBase(id, &p) < 0) { log("no memory: %08x\n", id); sceKernelExitProcess(1); }
    if (vertex) sceGxmMapVertexUsseMemory(p, bytes, &offset); else sceGxmMapFragmentUsseMemory(p, bytes, &offset);
    return p;
}

SceGxmContext* context;
SceGxmShaderPatcher* patcher;
SceGxmRenderTarget *small_target, *screen_target;
SceGxmColorSurface small_color, screen_color;
SceGxmDepthStencilSurface small_depth, screen_depth;
SceGxmSyncObject* sync;
uint16_t* pixels;
float* depths;
void* screen;
uint8_t *vertices, *uniform_memory[2];
uint16_t* indices;
SceGxmTexture textures[SCE_GXM_MAX_TEXTURE_UNITS];

void* host_alloc(void*, unsigned n) { return malloc(n); }
void host_free(void*, void* p) { free(p); }

void start() {
    SceGxmInitializeParams init{};
    init.displayQueueMaxPendingCount = 1;
    init.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    int e = sceGxmInitialize(&init);
    if (e < 0) log("sceGxmInitialize: %08x\n", e);

    SceGxmContextParams c{};
    unsigned usse_offset = 0;
    c.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    c.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    c.vdmRingBufferMem = gpu_memory(c.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE);
    c.vertexRingBufferMem = gpu_memory(c.vertexRingBufferMemSize = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE);
    c.fragmentRingBufferMem = gpu_memory(c.fragmentRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE);
    c.fragmentUsseRingBufferMem = usse_memory(c.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, usse_offset, false);
    c.fragmentUsseRingBufferOffset = usse_offset;
    e = sceGxmCreateContext(&c, &context);
    if (e < 0) log("sceGxmCreateContext: %08x\n", e);

    SceGxmShaderPatcherParams p{};
    p.hostAllocCallback = host_alloc;
    p.hostFreeCallback = host_free;
    p.bufferMem = gpu_memory(p.bufferMemSize = 256 * 1024);
    p.vertexUsseMem = usse_memory(p.vertexUsseMemSize = 256 * 1024, p.vertexUsseOffset, true);
    p.fragmentUsseMem = usse_memory(p.fragmentUsseMemSize = 256 * 1024, p.fragmentUsseOffset, false);
    e = sceGxmShaderPatcherCreate(&p, &patcher);
    if (e < 0) log("sceGxmShaderPatcherCreate: %08x\n", e);
    sceGxmSyncObjectCreate(&sync);

    auto target = [&](unsigned w, unsigned h, SceGxmRenderTarget** t) {
        SceGxmRenderTargetParams r{};
        r.width = uint16_t(w);
        r.height = uint16_t(h);
        r.scenesPerFrame = 1;
        r.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        r.driverMemBlock = -1;
        e = sceGxmCreateRenderTarget(&r, t);
        if (e < 0) log("sceGxmCreateRenderTarget: %08x\n", e);
    };
    target(size, size, &small_target);
    target(screen_w, screen_h, &screen_target);
    pixels = static_cast<uint16_t*>(gpu_memory(size * size * 8));
    e = sceGxmColorSurfaceInit(&small_color, SCE_GXM_COLOR_FORMAT_F16F16F16F16_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_64BIT, size, size, size, pixels);
    if (e < 0) log("sceGxmColorSurfaceInit: %08x\n", e);
    depths = static_cast<float*>(gpu_memory(size * size * 4));
    e = sceGxmDepthStencilSurfaceInit(&small_depth, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32, SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR, size, depths, nullptr);
    if (e < 0) log("sceGxmDepthStencilSurfaceInit: %08x\n", e);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&small_depth, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    screen = gpu_memory(screen_w * screen_h * 4, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW);
    memset(screen, 0x30, screen_w * screen_h * 4);
    sceGxmColorSurfaceInit(&screen_color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, screen_w, screen_h, screen_w, screen);
    sceGxmDepthStencilSurfaceInitDisabled(&screen_depth);
    SceDisplayFrameBuf f{};
    f.size = sizeof f;
    f.base = screen;
    f.pitch = screen_w;
    f.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    f.width = screen_w;
    f.height = screen_h;
    sceDisplaySetFrameBuf(&f, SCE_DISPLAY_SETBUF_NEXTFRAME);

    vertices = static_cast<uint8_t*>(gpu_memory(4096));
    indices = static_cast<uint16_t*>(gpu_memory(4096));
    for (int k = 0; k < 6; ++k) indices[k] = uint16_t(k);
    for (auto& u : uniform_memory) u = static_cast<uint8_t*>(gpu_memory(14 * buffer_bytes));
}

struct Reader {
    const uint8_t *at, *end;
    const uint8_t* bytes(size_t n) { const uint8_t* p = at; at += (n + 3) & ~size_t(3); if (at > end) { log("jobs.bin is cut off\n"); sceKernelExitProcess(1); } return p; }
    uint32_t u32() { uint32_t v; memcpy(&v, bytes(4), 4); return v; }
    std::string name() { const char* p = reinterpret_cast<const char*>(bytes(64)); return std::string(p, std::find(p, p + 64, '\0')); }
};

struct Program {
    SceGxmProgram* gxp = nullptr;
    SceGxmShaderPatcherId id = nullptr;
    int load(const uint8_t* data, size_t n) {
        gxp = static_cast<SceGxmProgram*>(memalign(16, n));
        memcpy(gxp, data, n);
        const int e = sceGxmProgramCheck(gxp);
        return e < 0 ? e : sceGxmShaderPatcherRegisterProgram(patcher, gxp, &id);
    }
    ~Program() { if (id) sceGxmShaderPatcherUnregisterProgram(patcher, id); free(gxp); }
};

// Fills the picture with -5, so that discarded pixels can be seen.
struct Clear {
    Program program[2];
    SceGxmVertexProgram* vertex = nullptr;
    SceGxmFragmentProgram* fragment = nullptr;
    float* corners;
} clear_picture;

int load_clear(const uint8_t* v, size_t vn, const uint8_t* f, size_t fn) {
    Clear& c = clear_picture;
    if (c.vertex) return 0;
    int e = c.program[0].load(v, vn);
    if (e >= 0) e = c.program[1].load(f, fn);
    if (e < 0) return e;
    SceGxmVertexAttribute a{};
    a.format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    a.componentCount = 2;
    a.regIndex = uint16_t(sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(c.program[0].gxp, "corner")));
    SceGxmVertexStream s{};
    s.stride = 8;
    s.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    e = sceGxmShaderPatcherCreateVertexProgram(patcher, c.program[0].id, &a, 1, &s, 1, &c.vertex);
    if (e >= 0) e = sceGxmShaderPatcherCreateFragmentProgram(patcher, c.program[1].id, SCE_GXM_OUTPUT_REGISTER_FORMAT_HALF4, SCE_GXM_MULTISAMPLE_NONE, nullptr, c.program[0].gxp, &c.fragment);
    c.corners = static_cast<float*>(gpu_memory(4096));
    const float corners[] = {-1, 1, 3, 1, -1, -3};
    memcpy(c.corners, corners, sizeof corners);
    return e;
}

struct Attribute { std::string name; uint32_t offset, components, integer; };
struct Uniform { std::string name; uint32_t stage; std::vector<float> data; };

// Returns 0, or the error and in `step` where it happened.
int run(Reader& r, bool& on_screen, const char*& step) {
    on_screen = r.u32();
    const uint32_t vertex_size = r.u32(), fragment_size = r.u32(), attribute_count = r.u32(), uniform_count = r.u32(), stride = r.u32();
    const uint8_t *vertex_data = r.bytes(vertex_size), *fragment_data = r.bytes(fragment_size);
    std::vector<Attribute> attributes(attribute_count);
    for (Attribute& a : attributes) { a.name = r.name(); a.offset = r.u32(); a.components = r.u32(); a.integer = r.u32(); }
    const uint8_t* data = r.bytes(3 * stride);
    std::vector<Uniform> uniforms(uniform_count);
    for (Uniform& u : uniforms) { u.name = r.name(); u.stage = r.u32(); u.data.resize(r.u32()); memcpy(u.data.data(), r.bytes(u.data.size() * 4), u.data.size() * 4); }

    Program program[2];
    step = "vertex program";
    int e = program[0].load(vertex_data, vertex_size);
    if (e < 0) return e;
    step = "fragment program";
    e = program[1].load(fragment_data, fragment_size);
    if (e < 0) return e;

    step = "vertex attributes";
    std::vector<SceGxmVertexAttribute> list;
    for (const Attribute& a : attributes) {
        const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(program[0].gxp, a.name.c_str());
        if (!p) continue; // not used
        if (sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) return -1;
        SceGxmVertexAttribute v{};
        v.offset = uint16_t(a.offset);
        // Whole numbers have 32 bits as well and pass through unchanged.
        v.format = uint8_t(SCE_GXM_ATTRIBUTE_FORMAT_F32);
        v.componentCount = uint8_t(a.components);
        v.regIndex = uint16_t(sceGxmProgramParameterGetResourceIndex(p));
        list.push_back(v);
    }
    SceGxmVertexStream stream{};
    stream.stride = uint16_t(stride);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    memcpy(vertices, data, 3 * stride);
    SceGxmVertexProgram* vertex = nullptr;
    e = sceGxmShaderPatcherCreateVertexProgram(patcher, program[0].id, list.data(), unsigned(list.size()), &stream, 1, &vertex);
    if (e < 0) return e;
    step = "linking";
    SceGxmFragmentProgram* fragment = nullptr;
    e = sceGxmShaderPatcherCreateFragmentProgram(patcher, program[1].id, on_screen ? SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4 : SCE_GXM_OUTPUT_REGISTER_FORMAT_HALF4, SCE_GXM_MULTISAMPLE_NONE, nullptr, program[0].gxp, &fragment);
    if (e < 0) { sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex); return e; }

    step = "drawing";
    for (unsigned k = 0; k < size * size * 4; ++k) pixels[k] = 0xc500; // -5
    for (unsigned k = 0; k < size * size; ++k) depths[k] = -5;
    e = sceGxmBeginScene(context, 0, on_screen ? screen_target : small_target, nullptr, nullptr, sync, on_screen ? &screen_color : &small_color, on_screen ? &screen_depth : &small_depth);
    if (e >= 0) {
        sceGxmSetFrontDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetCullMode(context, SCE_GXM_CULL_NONE);
        if (!on_screen) {
            sceGxmSetFrontDepthWriteEnable(context, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetBackDepthWriteEnable(context, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetVertexProgram(context, clear_picture.vertex);
            sceGxmSetFragmentProgram(context, clear_picture.fragment);
            sceGxmSetVertexStream(context, 0, clear_picture.corners);
            sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 3);
            sceGxmSetFrontDepthWriteEnable(context, SCE_GXM_DEPTH_WRITE_ENABLED);
            sceGxmSetBackDepthWriteEnable(context, SCE_GXM_DEPTH_WRITE_ENABLED);
        }
        sceGxmSetVertexProgram(context, vertex);
        sceGxmSetFragmentProgram(context, fragment);
        for (int s = 0; s < 2; ++s) {
            const SceGxmProgram* gxp = program[s].gxp;
            void* defaults = nullptr;
            memset(uniform_memory[s], 0, 14 * buffer_bytes);
            if (sceGxmProgramGetDefaultUniformBufferSize(gxp)) {
                const int x = s ? sceGxmReserveFragmentDefaultUniformBuffer(context, &defaults) : sceGxmReserveVertexDefaultUniformBuffer(context, &defaults);
                if (x < 0) e = x;
            }
            for (const Uniform& u : uniforms) {
                if (u.stage != uint32_t(s)) continue;
                const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(gxp, u.name.c_str());
                if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM) continue;
                const unsigned container = sceGxmProgramParameterGetContainerIndex(p);
                void* buffer = container >= 14 ? defaults : uniform_memory[s] + container * buffer_bytes;
                if (!buffer) { e = -2; continue; }
                const int x = sceGxmSetUniformDataF(buffer, p, 0, unsigned(u.data.size()), u.data.data());
                if (x < 0) e = x;
            }
            for (unsigned b = 0; b < 14; ++b) {
                if (s) sceGxmSetFragmentUniformBuffer(context, b, uniform_memory[s] + b * buffer_bytes);
                else sceGxmSetVertexUniformBuffer(context, b, uniform_memory[s] + b * buffer_bytes);
            }
            for (unsigned k = 0; k < sceGxmProgramGetParameterCount(gxp); ++k) {
                const SceGxmProgramParameter* p = sceGxmProgramGetParameter(gxp, k);
                if (sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_SAMPLER) continue;
                const unsigned unit = sceGxmProgramParameterGetResourceIndex(p);
                const int x = s ? sceGxmSetFragmentTexture(context, unit, &textures[unit]) : sceGxmSetVertexTexture(context, unit, &textures[unit]);
                if (x < 0) e = x;
            }
        }
        sceGxmSetVertexStream(context, 0, vertices);
        const int x = sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 3);
        if (x < 0) e = x;
        sceGxmEndScene(context, nullptr, nullptr);
        sceGxmFinish(context);
    }
    sceGxmShaderPatcherReleaseFragmentProgram(patcher, fragment);
    sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex);
    return e;
}

// ---- time ----

// Measures how long the GPU needs for a program. The PC writes this file with
// hardware-tests/bench/bench.py. Programs for pixels fill a screen several times, one
// layer on the other; blending keeps the GPU from skipping the hidden ones.
// Programs for vertices get many triangles without an area. Slow programs get fewer
// layers, so that no scene comes near the time limit of the GPU.
constexpr unsigned bench_layers = 8, bench_time = 60000, bench_rounds = 11, bench_vertices = 65532, bench_stride = 48;

void run_bench(Reader r) {
    const uint32_t count = r.u32(), texture_count = r.u32();
    static uint8_t* texture_memory = static_cast<uint8_t*>(gpu_memory(4 * 1024 * 1024, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW));
    static uint32_t* surface_memory = static_cast<uint32_t*>(gpu_memory(screen_w * screen_h * 4, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW));
    static uint8_t* many = static_cast<uint8_t*>(gpu_memory(bench_vertices * bench_stride));
    static uint16_t* order = static_cast<uint16_t*>(gpu_memory(bench_vertices * 2));
    static std::vector<uint32_t> before(size_t(screen_w * screen_h));
    // A usual depth buffer, like that of a game
    SceGxmDepthStencilSurface depth;
    const size_t depth_w = size_t(screen_w + 31) & ~size_t(31), depth_h = size_t(screen_h + 31) & ~size_t(31);
    static void* depth_memory = gpu_memory(depth_w * depth_h * 4);
    sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, unsigned(depth_w), depth_memory, nullptr);
    SceGxmColorSurface surface;
    sceGxmColorSurfaceInit(&surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, screen_w, screen_h, screen_w, surface_memory);
    uint8_t* to = texture_memory;
    for (uint32_t k = 0; k < texture_count; ++k) {
        const uint32_t unit = r.u32(), w = r.u32(), h = r.u32();
        memcpy(to, r.bytes(w * h * 4), w * h * 4);
        SceGxmTexture& t = textures[unit];
        const int e = sceGxmTextureInitLinear(&t, to, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 1);
        if (e < 0) log("texture %u: %08x\n", unit, e);
        sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_REPEAT);
        sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_REPEAT);
        to += w * h * 4;
    }
    for (unsigned k = 0; k < bench_vertices; ++k) order[k] = uint16_t(k);
    std::string report = "clock " + std::to_string(scePowerGetGpuClockFrequency()) + "\n";
    unsigned layers_now = 2;
    for (uint32_t job = 0; job < count; ++job) {
        const std::string name = r.name();
        struct { std::string name; unsigned count; const float* values; } uniforms[16];
        const uint32_t uniform_count = r.u32();
        if (uniform_count > 16) { log("%s: too many uniforms\n", name.c_str()); return; }
        for (uint32_t k = 0; k < uniform_count; ++k) {
            uniforms[k].name = r.name();
            uniforms[k].count = r.u32();
            uniforms[k].values = reinterpret_cast<const float*>(r.bytes(uniforms[k].count * 4));
        }
        const uint32_t kind = r.u32(); // 1: vertices, 2: without blending
        const bool for_vertices = kind == 1, compare = r.u32();
        const uint32_t vertex_size = r.u32(), fragment_size = r.u32();
        const uint8_t *vertex_data = r.bytes(vertex_size), *fragment_data = r.bytes(fragment_size), *corners = r.bytes(3 * bench_stride);
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        char line[160];
        write_file(DIR "progress.txt", line, size_t(snprintf(line, sizeof line, "%u of %u: %s\n", unsigned(job + 1), unsigned(count), name.c_str())));
        Program program[2];
        int e = program[0].load(vertex_data, vertex_size);
        if (e >= 0) e = program[1].load(fragment_data, fragment_size);
        if (e < 0) { log("%s: program: %08x\n", name.c_str(), e); continue; }
        static const struct { const char* name; unsigned offset, components; } inputs[] = {{"aPosition", 0, 4}, {"aUv", 16, 2}, {"aMaskUv", 24, 2}, {"aValues", 32, 4}};
        std::vector<SceGxmVertexAttribute> list;
        for (const auto& i : inputs) {
            const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(program[0].gxp, i.name);
            if (!p) continue;
            SceGxmVertexAttribute a{};
            a.offset = uint16_t(i.offset);
            a.format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
            a.componentCount = uint8_t(std::min(i.components, unsigned(sceGxmProgramParameterGetComponentCount(p))));
            a.regIndex = uint16_t(sceGxmProgramParameterGetResourceIndex(p));
            list.push_back(a);
        }
        SceGxmVertexStream stream{};
        stream.stride = bench_stride;
        stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
        SceGxmBlendInfo blend{};
        blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
        blend.colorFunc = blend.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        blend.colorSrc = blend.alphaSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        blend.colorDst = blend.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        SceGxmVertexProgram* vertex = nullptr;
        SceGxmFragmentProgram* fragment[2] = {};
        e = sceGxmShaderPatcherCreateVertexProgram(patcher, program[0].id, list.data(), unsigned(list.size()), &stream, 1, &vertex);
        for (int k = 0; k < 2 && e >= 0; ++k) e = sceGxmShaderPatcherCreateFragmentProgram(patcher, program[1].id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, k ? &blend : nullptr, program[0].gxp, &fragment[k]);
        if (e < 0) { log("%s: linking: %08x\n", name.c_str(), e); continue; }
        if (for_vertices) for (unsigned k = 0; k < bench_vertices; ++k) memcpy(many + k * bench_stride, corners, bench_stride);
        else memcpy(vertices, corners, 3 * bench_stride);

        auto scene = [&](bool blended, unsigned layers) {
            int x = sceGxmBeginScene(context, 0, screen_target, nullptr, nullptr, sync, &surface, &depth);
            if (x < 0) { e = x; return; }
            sceGxmSetFrontDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetBackDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetCullMode(context, SCE_GXM_CULL_NONE);
            sceGxmSetVertexProgram(context, vertex);
            sceGxmSetFragmentProgram(context, fragment[blended]);
            for (int s = 0; s < 2; ++s) {
                const SceGxmProgram* gxp = program[s].gxp;
                void* defaults = nullptr;
                if (sceGxmProgramGetDefaultUniformBufferSize(gxp)) x = s ? sceGxmReserveFragmentDefaultUniformBuffer(context, &defaults) : sceGxmReserveVertexDefaultUniformBuffer(context, &defaults);
                if (x < 0) e = x;
                for (uint32_t k = 0; k < uniform_count && defaults; ++k) {
                    const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(gxp, uniforms[k].name.c_str());
                    if (!p) continue;
                    const unsigned room = sceGxmProgramParameterGetArraySize(p) * sceGxmProgramParameterGetComponentCount(p);
                    const int f = sceGxmSetUniformDataF(defaults, p, 0, std::min(room, uniforms[k].count), uniforms[k].values);
                    if (f < 0) log("%s: uniform %s: %08x\n", name.c_str(), uniforms[k].name.c_str(), f);
                }
            }
            for (unsigned k = 0; k < sceGxmProgramGetParameterCount(program[1].gxp); ++k) {
                const SceGxmProgramParameter* p = sceGxmProgramGetParameter(program[1].gxp, k);
                if (sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_SAMPLER) continue;
                const unsigned unit = sceGxmProgramParameterGetResourceIndex(p);
                sceGxmSetFragmentTexture(context, unit, &textures[unit]);
            }
            sceGxmSetVertexStream(context, 0, for_vertices ? many : vertices);
            for (unsigned k = 0; k < layers; ++k) {
                x = sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, order, for_vertices ? bench_vertices : 3);
                if (x < 0) e = x;
            }
            sceGxmEndScene(context, nullptr, nullptr);
            sceGxmFinish(context);
        };
        auto measure = [&](unsigned layers) {
            const SceInt64 from = sceKernelGetSystemTimeWide();
            scene(kind != 2, layers);
            return int(sceKernelGetSystemTimeWide() - from);
        };
        const int one = measure(1);
        if (!compare) layers_now = std::clamp(bench_time / unsigned(std::max(one, 1)), 2u, bench_layers); // the same for all of a group
        report += name + " " + std::to_string(layers_now);
        for (unsigned k = 0; k < bench_rounds; ++k) report += " " + std::to_string(measure(layers_now));
        if (!for_vertices) {
            // The same picture as the program before?
            memset(surface_memory, 0, screen_w * screen_h * 4);
            scene(false, 1);
            unsigned other = 0, most = 0;
            for (size_t k = 0; k < before.size(); ++k) {
                const uint32_t now = surface_memory[k];
                unsigned far = 0;
                for (int c = 0; c < 32; c += 8) far = std::max(far, unsigned(abs(int(now >> c & 255) - int(before[k] >> c & 255))));
                most = std::max(most, far);
                other += far > 2;
                before[k] = now;
            }
            if (compare) report += " different " + std::to_string(other) + " most " + std::to_string(most);
        }
        report += "\n";
        write_file(DIR "times.txt", report.data(), report.size()); // what is there if a later program fails
        if (e < 0) log("%s: drawing: %08x\n", name.c_str(), e);
        for (SceGxmFragmentProgram* f : fragment) sceGxmShaderPatcherReleaseFragmentProgram(patcher, f);
        sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex);
    }
    write_file(DIR "results.bin", report.data(), report.size());
    write_file(DIR "done", "ok", 2);
}

void run_jobs() {
    const std::vector<uint8_t> file = read_file(DIR "jobs.bin");
    if (file.size() >= 12 && !memcmp(file.data(), "VSC2", 4)) { run_bench(Reader{file.data() + 4, file.data() + file.size()}); return; }
    if (file.size() < 8 || memcmp(file.data(), "VSCJ", 4)) { log("jobs.bin is no job file\n"); return; }
    Reader r{file.data() + 4, file.data() + file.size()};
    const uint32_t count = r.u32(), texture_count = r.u32();
    static uint8_t* texture_memory = static_cast<uint8_t*>(gpu_memory(1024 * 1024));
    for (uint32_t k = 0; k < texture_count; ++k) {
        const uint32_t unit = r.u32(), is_cube = r.u32(), bytes = r.u32();
        uint8_t* to = texture_memory + k * 65536;
        memcpy(to, r.bytes(bytes), bytes);
        SceGxmTexture& t = textures[unit];
        const int e = is_cube ? sceGxmTextureInitCube(&t, to, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1) : sceGxmTextureInitLinear(&t, to, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 4);
        if (e < 0) log("texture %u: %08x\n", unit, e);
        const SceGxmTextureFilter filter = unit == 5 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT; // unit 5 is for gather
        sceGxmTextureSetMinFilter(&t, filter);
        sceGxmTextureSetMagFilter(&t, filter);
        sceGxmTextureSetMipFilter(&t, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
        if (!is_cube) {
            sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_REPEAT);
            sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_REPEAT);
        }
    }
    const uint32_t clear_vertex = r.u32(), clear_fragment = r.u32();
    const uint8_t *v = r.bytes(clear_vertex), *f = r.bytes(clear_fragment);
    const int cleared = load_clear(v, clear_vertex, f, clear_fragment);
    if (cleared < 0) log("clear program: %08x\n", cleared);
    std::vector<uint8_t> results;
    auto put = [&](const void* p, size_t n) { const uint8_t* b = static_cast<const uint8_t*>(p); results.insert(results.end(), b, b + n); };
    put("VSCR", 4);
    put(&count, 4);
    for (uint32_t k = 0; k < count; ++k) {
        const std::string name = r.name();
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT); // the console must not fall asleep in between
        char line[128];
        write_file(DIR "progress.txt", line, size_t(snprintf(line, sizeof line, "%u of %u: %s\n", unsigned(k + 1), unsigned(count), name.c_str())));
        bool on_screen = false;
        const char* step = "";
        const int e = run(r, on_screen, step);
        if (e < 0) log("%s: %s: %08x\n", name.c_str(), step, e);
        put(&e, 4);
        put(pixels, size * size * 8);
        put(depths, size * size * 4);
        write_file(DIR "results.bin", results.data(), results.size(), k > 0);
        results.clear();
    }
    write_file(DIR "done", "ok", 2);
}

} // namespace

int main() {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DIR, 0777);
    write_file(DIR "log.txt", "start\n", 6);
    start();
    log("ready\n");
    for (;;) {
        SceIoStat s;
        if (sceIoGetstat(DIR "go", &s) >= 0) { sceIoRemove(DIR "go"); run_jobs(); }
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) break;
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        sceKernelDelayThread(100 * 1000);
    }
    sceKernelExitProcess(0);
}
