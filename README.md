# vita-shaderc

**How far can vibe coding go?** This project is an experiment to find out. The PlayStation Vita has a wonderful homebrew scene, but one
piece of its open source toolbox was still missing: a finished shader compiler. Games that compile shaders on the console had to rely on
Sony's own.

So we tried to fill the gap. A human brought the idea, the console and a lot of patience for restarting it. An AI wrote the code. And the
GPU, a chip from 2011 with strong opinions, had the last word on every instruction. We got further than we expected, and only because
others had explored this machine long before us. They are named in the [Credits](#credits).

vita-shaderc is a native shader compiler for the PlayStation Vita. It translates GLSL 450 (or SPIR-V 1.0) into GXP
files that `sceGxm` loads directly. It runs on the PC and, as a library, on the console itself. It needs
no part of the official SDK, also not `libshacccg.suprx`.

    GLSL 450 -> glslang -> SPIR-V 1.0 -> validation -> analysis -> USSE instructions
             -> registers -> scheduling -> encoder -> GXP

SPIR-V is the only intermediate form.

## Performance

How fast are the shaders on the real console, compared with Sony's own compiler? 33 typical pixel shaders need 7 % less GPU time on
average. The best one needs 35 % less, the worst one 10 % more.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/performance-dark.svg">
  <img alt="Bar chart: GPU time of 33 pixel shaders compared with Sony's compiler, from 35 % less to 10 % more, 7 % less on average" src="docs/performance-light.svg">
</picture>

| Group | Shaders | GPU time, Sony = 100 % | Faster / same / slower |
|---|---:|---:|---:|
| 3D and effects, pixel (the chart) | 33 | 93 % | 21 / 6 / 6 |
| 2D of OpenRCT2, pixel | 8 | 90 % | 6 / 2 / 0 |
| Small tests, pixel | 6 | 88 % | 5 / 1 / 0 |
| Vertex | 12 | 94 % | 7 / 5 / 0 |

Sony's compiler ran with its highest optimization level, and the faster of its builds with and without `half` counts. All values, the
method and its limits are in [performance](docs/performance.md).

## Build

CMake 3.24, Ninja and a C++20 compiler are needed. CMake fetches glslang, SPIRV-Tools and
SPIRV-Headers in fixed versions.

    cmake -B build -G Ninja
    cmake --build build
    ctest --test-dir build

Options: `-DVSC_TESTS=OFF`, `-DVSC_SANITIZE=ON`, `-DVSC_STATIC=ON`.

## Use

    vita-shaderc shader.vert -o shader_v.gxp
    vita-shaderc shader.frag -o shader_f.gxp
    vita-shaderc --check shader_v.gxp shader_f.gxp

In fragment shaders `mediump` arithmetic has 16 bits, `--no-mediump` gives it 32. `vita-shaderc --help` lists all options. The library has the same functions, see
`include/vita_shaderc/compiler.hpp`.

How GLSL maps to GXM:

| GLSL | GXM |
|---|---|
| `layout(location = n) in` of a vertex shader | attribute with the name of the variable |
| `layout(location = n) out` / `in` between the stages | TEXCOORDn, n up to 9 |
| `layout(push_constant) uniform` | default uniform buffer |
| `layout(binding = b) uniform` block | uniform buffer b, 0 to 13 |
| `layout(binding = b) uniform sampler2D` / `samplerCube` | texture unit b |
| `layout(location = 0) out vec4` of a fragment shader | colour, four 16-bit floats |

Shaders for OpenGL ES 2.0 and WebGL (GLSL ES 1.00) work with the option `--es100`, see [GLSL ES 1.00](docs/glsl-es.md).

Everything that the compiler cannot translate is an error with a message. A construct that is translated
with a different meaning gives a warning (see `docs/spirv-support.md`).

## On the console

`vita/` builds the compiler as a library for the PS Vita, so that a program can translate shaders while it runs. See
[vita/README.md](vita/README.md).

Games can use it in place of Sony's compiler, but it reads GLSL and not Cg. vitaGL2, a continuation of vitaGL, has it built in for
GLSL sources and for the fixed function pipeline. [AGENTS.md](AGENTS.md) describes all ways step by step.

## Documentation

- [building, using and putting it into games in place of Sony's compiler](AGENTS.md), written for coding agents
- [architecture](docs/architecture.md)
- [GLSL ES 1.00](docs/glsl-es.md)
- [supported SPIR-V](docs/spirv-support.md)
- [USSE instructions](docs/usse-instructions.md)
- [GXP format](docs/gxp-format.md)
- [performance compared with Sony's compiler](docs/performance.md)
- [open items](docs/open-items.md)

## Tests

`tests/` holds unit tests and more than 500 shaders. Each shader is executed twice: its SPIR-V by an
interpreter, its GXP by a software model of the USSE. The results must agree.

`hardware-tests/` runs the same shaders on a real console and compares the pixels:

    build/tests/vsc-hardware jobs jobs.bin
    VITA_HOST=... python hardware-tests/run.py jobs.bin results.bin
    build/tests/vsc-hardware check results.bin

`build/tests/vsc-hardware show results.bin` prints one pixel of each job. The environment variable
`VSC_PROBES` names a file with other fragment shaders, one body in each line, for experiments. The test
app needs VitaSDK (`hardware-tests/vita-gxm-test/build.sh`) and vitacompanion on the console. A wrong
program can hang the GPU; the console then has to be restarted by hand. `run.py` stops
at the first sign of that and refuses further runs until `run.py --unlock`. Therefore `jobs` first runs every pixel in the software model and refuses
programs that fail there.

## State

All test shaders give the right pixels on a real console (firmware 3.60), among them textures, branches, loops and
discard. Clip planes are tested there with vitaGL2. Not supported yet: shaders that read the colour already in the picture. Long branches together with `discard`
and a texture behind them can hang the GPU; the compiler warns about them.

## Third-party software

glslang (BSD and others), SPIRV-Tools (Apache 2.0), SPIRV-Headers (MIT).
vita-shaderc itself is under the MIT licence, see `LICENSE`.

## GPU time

`hardware-tests/bench/bench.py pack JOBS LIST` writes a job file that compares
the GPU time of finished programs, for example of two compilers. It runs like
the tests (`hardware-tests/run.py JOBS RESULTS`), and `bench.py show LIST RESULTS`
prints the times and whether the pictures are the same. The head of the script
describes the list.

With VitaDbg (branch gpu-debugging, firmware 3.60) a program that hangs the GPU ends only the app: set `VITADBG` to its
folder and `VITASDK` to an SDK with GDB before `run.py`.

## Credits

The most important first:

1. The [Vita3K](https://github.com/Vita3K/Vita3K) team. Their emulator is the best open description of GXP files and USSE instructions.
   Only facts were taken from it, no code.
2. The Khronos Group and the authors of [glslang](https://github.com/KhronosGroup/glslang),
   [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) and [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers). They
   are the front end of this compiler.
3. The authors of the [HENkaku wiki](https://wiki.henkaku.xyz/vita/SGX543) and motoharu-gosuto with
   [psvgxp](https://github.com/motoharu-gosuto/psvgxp), who took the instructions of the GPU apart and wrote down what they found.
4. The [VitaSDK](https://vitasdk.org) team for the toolchain and the headers. Without them nothing here would run on the console.
5. Francisco José García García (frangarcj) for [open-shacccg](https://github.com/frangarcj/open-shacccg), an open compiler for Cg. The work
   on this project began with it.
6. Rinnegatamante for [vitaGL](https://github.com/Rinnegatamante/vitaGL) and [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK), which
   showed what games need from a shader compiler.
7. devnoname120 for [vitacompanion](https://github.com/devnoname120/vitacompanion), which lets the PC run the tests on the console.
8. 1whatleytay for [psp2spvc](https://github.com/1whatleytay/psp2spvc) and mironante for [gxputils](https://github.com/mironante/gxputils),
   who took on the same problem in their own ways.

Thank you!
