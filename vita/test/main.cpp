// Translates the shaders of ux0:data/vsc/jobs.bin with the library and writes the programs, times and memory to results.bin.
// Started by hardware-tests/run.py.
#include <malloc.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../vsc_vita.h"

int _newlib_heap_size_user = 160 * 1024 * 1024;

namespace {
#define FOLDER "ux0:data/vsc/"
constexpr int Stack = 1024 * 1024;
uint8_t *stack_low, *stack_high; // the part of the stack below this function, filled with a pattern

void put(const char* name, const void* data, size_t size, int how = SCE_O_TRUNC) {
    const SceUID f = sceIoOpen(name, SCE_O_WRONLY | SCE_O_CREAT | how, 0777);
    sceIoWrite(f, data, size);
    sceIoClose(f);
}
void log(const char* format, ...) {
    char text[600];
    va_list a;
    va_start(a, format);
    vsnprintf(text, sizeof text, format, a);
    va_end(a);
    put(FOLDER "log.txt", text, strlen(text), SCE_O_APPEND);
}

int run(SceSize, void*) {
    SceKernelThreadInfo info{};
    info.size = sizeof info;
    sceKernelGetThreadInfo(sceKernelGetThreadId(), &info);
    stack_low = static_cast<uint8_t*>(info.stack) + 4096;
    stack_high = static_cast<uint8_t*>(__builtin_frame_address(0)) - 4096;
    memset(stack_low, 0xa5, size_t(stack_high - stack_low));

    std::vector<uint8_t> jobs;
    const SceUID f = sceIoOpen(FOLDER "jobs.bin", SCE_O_RDONLY, 0);
    jobs.resize(size_t(sceIoLseek(f, 0, SCE_SEEK_END)));
    sceIoLseek(f, 0, SCE_SEEK_SET);
    sceIoRead(f, jobs.data(), jobs.size());
    sceIoClose(f);
    log("ready\n");
    const size_t before = mallinfo().uordblks;
    size_t most = 0;
    std::string results;
    int bad = 0, count = 0;
    for (size_t at = 0; at + 8 <= jobs.size(); ++count) {
        uint32_t head[2]; // flags, length of the source with its zero
        memcpy(head, &jobs[at], 8);
        at += 8;
        char message[400] = "";
        size_t size = 0;
        const uint64_t start = sceKernelGetProcessTimeWide();
        void* gxp = vsc_compile(reinterpret_cast<const char*>(&jobs[at]), int(head[0]), &size, message, sizeof message);
        const uint32_t record[3] = {uint32_t(size), uint32_t(sceKernelGetProcessTimeWide() - start), uint32_t(mallinfo().uordblks - before)};
        at += head[1];
        if (!gxp) { ++bad; log("shader %d: %s\n", count, message); }
        results.append(reinterpret_cast<const char*>(record), sizeof record);
        results.append(static_cast<const char*>(gxp), size);
        free(gxp);
        most = std::max(most, size_t(mallinfo().arena));
        char text[32];
        put(FOLDER "progress.txt", text, size_t(snprintf(text, sizeof text, "shader %d", count)));
    }
    const uint8_t* used = stack_low;
    while (used < stack_high && *used == 0xa5) ++used;
    log("%d shaders, %d refused, heap up to %u KB, stack %u KB\n", count, bad, unsigned(most / 1024), unsigned((static_cast<uint8_t*>(info.stack) + info.stackSize - used) / 1024));
    put(FOLDER "results.bin", results.data(), results.size());
    put(FOLDER "done", "1", 1);
    return 0;
}
} // namespace

int main() {
    scePowerSetArmClockFrequency(444);
    sceIoMkdir("ux0:data/vsc", 0777);
    const SceUID t = sceKernelCreateThread("compiler", run, 0xb0, Stack, 0, 0, nullptr);
    sceKernelStartThread(t, 0, nullptr);
    sceKernelWaitThreadEnd(t, nullptr, nullptr);
    sceKernelExitProcess(0);
}
