#!/usr/bin/env python3
"""Builds the compiler as a library for the PS Vita, without cmake: build-vita/libvita_shaderc.a

  python vita/build.py [-j N] [--test] [text]     --test: also the test program build-vita/eboot.bin
                                              text: only files whose path contains it, without the library

VITASDK names the SDK. build-vita/dep holds SPIRV-Headers, SPIRV-Tools and glslang in the versions of CMakeLists.txt,
and in gen the files that their cmake build generates (*.inc and *.h of spirv-tools-build, include of the build folder).
"""
import concurrent.futures as cf, os, re, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = Path(os.environ.get("VSC_VITA_BUILD", ROOT / "build-vita"))
DEP = OUT / "dep"
SDK = Path(os.environ["VITASDK"])
EXE = ".exe" if os.name == "nt" else ""
BASE = "-O2 -DNDEBUG -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -ffunction-sections -fdata-sections -w -D_GNU_SOURCE=1".split()


def tool(name): return str(SDK / "bin" / f"arm-vita-eabi-{name}{EXE}")


def sources():
    tools, glslang = DEP / "SPIRV-Tools", DEP / "glslang"
    inc = lambda *p: [f"-I{x.as_posix()}" for x in p]
    spirv = inc(tools, tools / "include", DEP / "gen", DEP / "SPIRV-Headers/include") + ["-std=c++20", "-fno-exceptions"]
    front = inc(glslang, DEP / "gen/include") + "-std=c++17 -fno-rtti -fno-exceptions -DENABLE_OPT=0 -DENABLE_SPIRV -DGLSLANG_OSINCLUDE_UNIX".split()
    own = inc(ROOT / "include", glslang, DEP / "gen/include", tools / "include", DEP / "SPIRV-Headers/include") + ["-std=c++20"]
    for f in sorted(ROOT.glob("src/**/*.cpp")):
        if f.name != "main.cpp": yield f, own
    yield ROOT / "vita/vsc_vita.cpp", own
    for d in ("", "util", "val", "opt"):
        for f in sorted((tools / "source" / d).glob("*.cpp")):
            if f.name not in ("mimalloc.cpp", "pch_source.cpp", "pch_source_opt.cpp"): yield f, spirv
    for d in ("glslang/MachineIndependent", "glslang/MachineIndependent/preprocessor", "glslang/GenericCodeGen", "glslang/OSDependent/Unix", "glslang/ResourceLimits", "SPIRV"):
        for f in sorted((glslang / d).glob("*.cpp")):
            if f.name not in ("resource_limits_c.cpp",): yield f, front


def one(job):
    f, flags = job
    base = DEP if DEP in f.parents else ROOT
    obj = OUT / "obj" / f.relative_to(base).with_suffix(".o")
    dep, cmd = obj.with_suffix(".d"), [tool("g++"), *BASE, *flags, "-c", str(f)]
    stamp = obj.with_suffix(".cmd")
    if obj.exists() and dep.exists() and stamp.exists() and stamp.read_text() == " ".join(cmd):
        names = re.sub(r"\\\r?\n", " ", dep.read_text()).split(": ", 1)[1].split()
        if all(os.path.exists(n) and os.path.getmtime(n) <= obj.stat().st_mtime for n in names): return obj, ""
    obj.parent.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(cmd + ["-MMD", "-MF", str(dep), "-o", str(obj)], capture_output=True, text=True)
    if r.returncode: return None, r.stderr
    stamp.write_text(" ".join(cmd))
    return obj, ""


def main():
    a = sys.argv[1:]
    test = "--test" in a
    if test: a.remove("--test")
    n = os.cpu_count() // 2
    if "-j" in a: k = a.index("-j"); n = int(a[k + 1]); del a[k:k + 2]
    jobs = [j for j in sources() if not a or a[0] in j[0].as_posix()]
    with cf.ThreadPoolExecutor(n) as pool: done = list(pool.map(one, jobs))
    bad = [text for obj, text in done if obj is None]
    for text in bad[:6]: print("\n".join(text.splitlines()[:12]))
    print(len(done) - len(bad), "of", len(done), "files")
    if bad or a: return bool(bad)
    lib, names = OUT / "libvita_shaderc.a", OUT / "objects.txt"
    names.write_text("\n".join(o.as_posix() for o, _ in done))
    lib.unlink(missing_ok=True)
    subprocess.run([tool("gcc-ar"), "rcs", str(lib), "@" + str(names)], check=True)
    print(lib, lib.stat().st_size)
    if test: program(lib)


def program(lib):
    """The test program: build-vita/eboot.bin"""
    elf, velf = OUT / "test.elf", OUT / "test.velf"
    libs = [f"-l{x}_stub" for x in ("SceLibKernel", "SceIofilemgr", "SceKernelThreadMgr", "SceProcessmgr", "ScePower")]
    for cmd in ([tool("g++"), *BASE, "-std=c++20", "-Wl,-q,--gc-sections", str(ROOT / "vita/test/main.cpp"), str(lib), *libs, "-o", str(elf)],
                [tool("strip"), "-g", str(elf)], [str(SDK / "bin" / ("vita-elf-create" + EXE)), str(elf), str(velf)],
                [str(SDK / "bin" / ("vita-make-fself" + EXE)), "-c", str(velf), str(OUT / "eboot.bin")]):
        subprocess.run(cmd, check=True)
    print(OUT / "eboot.bin", (OUT / "eboot.bin").stat().st_size)


if __name__ == "__main__": sys.exit(main())
