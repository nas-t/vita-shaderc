# vita-shaderc for coding agents

How to build the compiler, use it, and put it into a PS Vita game in place of Sony's `libshacccg.suprx`. Background for people is in
[README.md](README.md).

## What it is, and what it is not

- Input: GLSL 450, GLSL ES 1.00 (`--es100`) or SPIR-V 1.0. Output: a GXP program for `sceGxm`.
- **It does not read Cg.** It is no binary replacement for `libshacccg.suprx` or vitaShaRK: shaders in Cg have to be ported to GLSL
  first (table below).
- It runs on the PC (command line, library) and on the Vita (static library). Neither needs a file from Sony's SDK.
- Not supported: reading the colour already in the picture (`__nativecolor`, `FRAGCOLOR`), more than one colour output, arrays of
  samplers, 3D and shadow textures, GLSL ES 3.00. Full list: [docs/spirv-support.md](docs/spirv-support.md).

## Choose a way

| The game | Do this |
|---|---|
| has a fixed set of shaders | Compile on the PC, ship the `.gxp` files. Always prefer this: better code, no waiting, nothing to link |
| generates shaders while it runs, and most of them can be collected | Ship the collected ones from the PC, compile only unknown ones on the Vita |
| gets shaders that nobody can know before | Compile on the Vita, in a thread, with a cache on the memory card |
| uses vitaGL with GLSL sources or fixed functions | Link vitaGL2 instead, which has this compiler built in ([below](#with-vitagl2)) |

## Build for the PC

Needs CMake 3.24, Ninja, git, Python 3 and a C++20 compiler. CMake downloads glslang, SPIRV-Tools and SPIRV-Headers in fixed versions.

```sh
cmake -B build -G Ninja -DVSC_TESTS=OFF        # with the tests: leave the option out
cmake --build build
build/vita-shaderc --help
```

With tests: `ctest --test-dir build -j 8` (group `3D` alone takes minutes). `-DVSC_STATIC=ON` links statically.

GCC on Linux and MinGW-w64 GCC are tested, Visual Studio is not. A program for Windows, built on Linux:

```sh
cmake -B build-win -G Ninja -DVSC_TESTS=OFF -DVSC_STATIC=ON -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++
cmake --build build-win
```

## Build for the Vita

Needs VitaSDK (`VITASDK`) and a finished PC build in `build/`, because that one downloads the sources and generates some files.
Collect them once, in the root of the repository:

```sh
D=build-vita/dep
mkdir -p $D/gen
cp -r build/_deps/glslang-src       $D/glslang
cp -r build/_deps/spirv-tools-src   $D/SPIRV-Tools
cp -r build/_deps/spirv-headers-src $D/SPIRV-Headers
cp build/_deps/spirv-tools-build/*.inc build/_deps/spirv-tools-build/*.h $D/gen/
cp -r build/include $D/gen/include
```

Then:

```sh
python3 vita/build.py -j 8      # build-vita/libvita_shaderc.a
```

`build-vita/` is ignored by git. `VSC_VITA_BUILD` names another folder. Run the script again after every change; it only compiles what
changed.

## Use on the PC

```sh
vita-shaderc shader.vert -o shader_v.gxp
vita-shaderc shader.frag -o shader_f.gxp
vita-shaderc --check shader_v.gxp shader_f.gxp         # do both stages fit together?

vita-shaderc --es100 --pair a.frag a.vert -o a_v.gxp   # GLSL ES 1.00: always name the other stage
vita-shaderc --es100 --pair a.vert a.frag -o a_f.gxp
```

- The stage comes from the file name (`.vert`, `.vs`, `.frag`, `.fs`, also `.vert.glsl`) or from `-S vert|frag`.
- Exit code 0 is success, 1 a refused shader or a file error, 2 a wrong call. Messages go to stderr. **Read them on success too.**
- `--analyze` prints inputs, outputs, uniforms and their offsets.
- `VITA` is defined as 1. `-D NAME=VALUE` defines more.
- `WARNING: ... all default precisions are highp` comes from glslang and is harmless. These two lines behind `#version 450` in a fragment
  shader avoid it: `precision highp float;` and `precision highp int;`. Warnings of the compiler itself start with `warning:`.

### Treat this warning as an error

`a texture is read with automatic level behind a branch, in a program that discards pixels or writes the depth ...`

Such a program can hang the GPU, and the console then has to be restarted by hand. Read the texture before the branch, or use
`textureLod`. Do not start such a program on somebody's console.

### Write shaders for speed

- `mediump` gives 16-bit arithmetic, which is much faster in fragment shaders. Without it everything has 32 bits.
- Write it on the sampler too: `uniform mediump sampler2D t;`. `precision mediump float;` does not reach samplers in GLSL 450.
- Keep texture coordinates and positions `highp`.
- Textures that hold depths need all 32 bits: do not write `mediump` there, and compile with `--no-half` (`VSC_NO_HALF`).
- With `--es100` precision words have no effect.
- Prefer varyings that go straight into `texture()`; calculated coordinates cost more.

## Interface of a program

| GLSL 450 | What the game sees |
|---|---|
| `layout(location = 0) in vec3 aPos;` in the vertex shader | attribute `aPos`, found by name |
| `layout(location = n) out` / `in` between the stages | TEXCOORDn, n up to 9. Same n in both stages |
| `layout(push_constant) uniform U { mat4 mvp; vec4 tint; };` | default uniform buffer, parameters `mvp` and `tint`, without the name of the block |
| plain `uniform vec4 tint;`, only with `--relaxed` | the same. Packages for vitaGL2 need this form |
| `layout(binding = b) uniform B { ... };` | uniform buffer b, 0 to 13 |
| `layout(binding = b) uniform sampler2D t;` | sampler `t` in texture unit b |
| `layout(location = 0) out vec4 color;` | the colour |

- A vertex shader needs `gl_Position`. Declare it with `out gl_PerVertex { vec4 gl_Position; };` or not at all.
- `gl_ClipDistance` clips in the hardware since `a25ccd1`. Earlier versions clipped with wrong distances. Declare it in the same block:
  `out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[1]; };`.
- Unused attributes are missing in the GXP. Unused uniforms are still listed, but can lie **behind** the size that
  `sceGxmProgramGetDefaultUniformBufferSize` gives: do not write them into a buffer of that size.
- Matrices lie in columns, as OpenGL passes them. `--analyze` prints the offset of every uniform; do not guess offsets.
- Prefer arrays of `vec4`. Arrays of `float` and `vec2` lie close together in a `push_constant` block, but 16 bytes apart in the other
  uniform blocks, with `--relaxed` and with `--es100`.
- Compile both stages of a pair with this compiler. Mixing with programs of other compilers is not tested.

## Port Cg to GLSL 450

These macros take care of most of the text:

```glsl
#version 450
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define float4x4 mat4
#define lerp mix
#define frac fract
#define saturate(x) clamp(x, 0.0, 1.0)
#define tex2D texture
#define tex2Dproj textureProj
#define ddx dFdx
#define ddy dFdy
#define fmod(x, y) ((x) - (y) * trunc((x) / (y)))
```

| Cg | GLSL 450 |
|---|---|
| parameters of `main` | global `in` and `out` variables |
| `out float4 p : POSITION` | `gl_Position` |
| `out float s : PSIZE` | `gl_PointSize` |
| `out float d : CLP0` | `gl_ClipDistance[0]` |
| `: TEXCOORDn` | `layout(location = n)` |
| `: COLOR0`, `: COLOR1`, `: FOG` between the stages | free locations, the same in both stages |
| `: COLOR` of the fragment shader | `layout(location = 0) out vec4` |
| `: WPOS`, `: FACE`, `: INDEX`, `: INSTANCE` | `gl_FragCoord`, `gl_FrontFacing`, `gl_VertexIndex`, `gl_InstanceIndex` |
| `sampler2D t : TEXUNIT3` | `layout(binding = 3) uniform sampler2D t` |
| `uniform float4 c` | member of the `push_constant` block |
| `: BUFFER[3]` | `layout(binding = 3) uniform` block |
| `mul(v, M)` | `M * v`, with the same bytes in the uniform |
| `mul(M, v)` | `v * M`, with the same bytes in the uniform |
| `M[i]` | a column in GLSL, a row in Cg. The two lines above keep it right: the same bytes |
| `half`, `half4` | `mediump float`, `mediump vec4` |
| `tex2D<float>(t, uv)` | `texture(t, uv).x`, with `--no-half` |
| `tex2Dlod(t, float4(uv, 0, l))` | `textureLod(t, uv, l)` |
| `atan2(y, x)`, `rsqrt(x)` | `atan(y, x)`, `inversesqrt(x)` |
| `clip(x)` | `if (x < 0.0) discard;` |
| `float4(1)`, `(float3)x` | `vec4(1.0)`, `vec3(x)`. GLSL does not cut vectors by itself: write `.xyz` |

A `mediump` uniform still takes 32 bits for each number in the buffer: pass floats.

## Load a program

### With sceGxm

As with any other GXP:

```c
sceGxmProgramCheck(gxp);                                         /* must be 0 */
sceGxmShaderPatcherRegisterProgram(patcher, gxp, &id);           /* gxp has to stay in memory */
const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(gxp, "aPos");
attribute.regIndex = sceGxmProgramParameterGetResourceIndex(p);  /* unused attributes are missing: p can be NULL */
```

### With vitaGL

```c
GLuint make_shader(GLenum type, const void *gxp, GLsizei size) {
    GLuint s = glCreateShader(type);
    vglShaderGxpBinary(1, &s, gxp, size);  /* takes the place of glShaderSource and glCompileShader; copies the data */
    return s;
}
```

Then `glAttachShader`, `glLinkProgram` and uniforms by name as always. `glShaderBinary` is something else: it wants what
`vglGetShaderBinary` writes.

- `glUniformMatrix4fv` with `GL_FALSE` fits `M * v`.
- In the original vitaGL, arrays of `float` and `vec2`, `mat2` and uniform blocks go wrong with plain GXP files. Use `vec4` arrays.
- **The fixed function pipeline of vitaGL** (`glBegin`, `glEnableClientState`, `glMatrixMode`, drawing without a program) compiles Cg
  with Sony's library itself. The game must draw everything with programs of its own, or it still needs that library.
- `glShaderSource` with `glCompileShader` needs Sony's library as well, for Cg and for GLSL.
- vitaGL2 has none of these three limits.

### With vitaGL2

[vitaGL2](https://github.com/nas-t/vitaGL2) (may be private) continues vitaGL with the same header and library name. Since `58036e8` this
compiler is its only one: `glShaderSource` with GLSL, the fixed function pipeline and its built-in shaders work without
`libshacccg.suprx` and vitaShaRK. **For a game that uses OpenGL this is the shortest way.** It needs vita-shaderc `a25ccd1` or newer.

Build it with the library from "Build for the Vita", in the folder of vitaGL2:

```sh
export VITA_SHADERC_DIR=/path/to/vita-shaderc      # the folder, for the headers
python3 tools/build.py                             # build/default/libvitaGL.a
```

Link the game with `-lvitaGL -L$VITA_SHADERC_DIR/build-vita -lvita_shaderc -lstdc++`, in this order. `no_shark.c` (below) is not needed.

| Shaders of the game | What happens |
|---|---|
| GLSL ES 1.00 or GLSL 450 in `glShaderSource` | compiled on the console in `glLinkProgram`, which waits: 0.24 to 0.38 s for a small program |
| fixed functions (`glBegin`, `glMatrixMode`, ...) | compiled at the first draw with a new state: 0.1 to 0.4 s, with lighting 0.8 to 2.1 s |
| packages and GXP files from the PC | loaded, nothing is compiled |
| Cg, GLSL ES 3.00, desktop GLSL 1.10 to 3.30 where it differs from GLSL ES 1.00 | refused with a message: port them |

- `GL_COMPILE_STATUS` of GLSL is true until the link. **Check `GL_LINK_STATUS`** and read `glGetProgramInfoLog`: errors appear in
  `glLinkProgram`.
- `gl_FragCoord` counts from the bottom in GLSL ES 1.00, and from the top in GLSL 450.
- Memory is needed as in "Compile on the Vita": up to 31 MB of heap. vitaGL2 brings its own thread and stack.
- Build vitaGL2 with `HAVE_SHADER_CACHE=1` to keep compiled shaders of the game in files.
- Write `uniform highp sampler2D t;` for textures that hold depths.
- It refuses programs that may hang the GPU (see "Treat this warning as an error").
- If all shaders come from the PC and no fixed functions are used, build it with `python3 tools/build.py NO_RUNTIME_COMPILER=1` and link
  only `-lvitaGL`. That saves 3 MB in the program and the heap of the compiler.

Compile on the PC what is known before. Best are packages: one file with both stages, the types and the names of the source.

```sh
export VITA_SHADERC=/path/to/vita-shaderc/build/vita-shaderc   # the program, not the folder
python3 tools/vglpack.py water.vert water.frag -o water.vglp   # in the folder of vitaGL2
python3 tools/vglpack.py --show water.vglp
```

```c
GLuint p = glCreateProgram();
glBindAttribLocation(p, 0, "position");  /* optional */
glProgramBinary(p, GL_PROGRAM_PACKAGE_VGL, data, size);  /* no glLinkProgram behind it */
GLint ok;
glGetProgramiv(p, GL_LINK_STATUS, &ok);  /* if 0: glGetProgramInfoLog tells the reason */
```

- Sources that start with `#version 450` are compiled with `--relaxed`, all others as GLSL ES 1.00. Write plain
  `uniform vec4 tint;` there: `vglpack.py` refuses `push_constant` blocks (`the GXP has parameters that are not in the SPIR-V`).
- With a package, `glGetActiveUniform` tells the real types, and names like `sample` stay as they were.
- `vglShaderGxpBinary` works as in vitaGL, and arrays of `float` and `vec2`, `mat2` and uniform blocks are right here.

## Compile on the Vita

A game with vitaGL2 can leave this to `glLinkProgram`. For all others `vita/vsc_vita.h` has one function:

```c
#include <vsc_vita.h>

char message[1024];
size_t size = 0;
void *gxp = vsc_compile(source, VSC_FRAGMENT, &size, message, sizeof(message));  /* 0 instead for a vertex shader */
if (!gxp) log_error(message, source);        /* refused */
else if (message[0]) log_warning(message);  /* see "Treat this warning as an error" */
/* ... use it ... */
free(gxp);
```

Flags: `VSC_FRAGMENT`, `VSC_NO_HALF` for depth textures, `VSC_FULL` for the search of the PC version, which can take minutes.

Link `build-vita/libvita_shaderc.a` with `arm-vita-eabi-g++`, and use `-Wl,--gc-sections`. In CMake:

```cmake
target_include_directories(game PRIVATE ${VITA_SHADERC}/vita)
target_link_libraries(game ${VITA_SHADERC}/build-vita/libvita_shaderc.a)
```

What it costs (444 MHz): 0.2 s for a usual shader, up to about 1 s, a multiple of that beside a running game; 2 s more for the first
one. Up to 31 MB of heap, of which 14 MB stay, 65 KB of stack, 3 MB in the `eboot.bin`. So:

1. Make room in the heap: `int _newlib_heap_size_user = ...;`
2. Give the thread 512 KB of stack.
3. **One call at a time.** The compiler is not thread-safe: one thread, or a mutex.
4. Do not call it in the thread that draws. Queue the source, leave the object out or draw it with a simpler program, and create the
   program in the drawing thread when the compiler is done.
5. Save every result on the memory card. Key: hash of source, stage, flags and a version number of your own that changes with the
   compiler. Read all of them at the start.
6. Remember refused shaders, so that they are not tried in every frame. There is no other compiler to fall back to: log message and
   source.
7. Write sources that were unknown into a file. Compile them on the PC and ship the result with the next version.

`vsc_compile` only takes GLSL 450. For GLSL ES 1.00 or other options, use the C++ interface `include/vita_shaderc/compiler.hpp`, which is
in the same library:

```cpp
#include <vita_shaderc/compiler.hpp>

vsc::Options o;
o.stage = vsc::Stage::Vertex;
o.es100 = true;
o.es100_pair = fragment_source;  // the other stage, so that the varyings fit
o.quick = true;                  // needed on the Vita
vsc::Result r = vsc::compile_glsl(vertex_source, o);  // r.ok, r.gxp, r.messages
```

A game for OpenGL ES 2.0 needs both sources for this, so compile in `glLinkProgram`, not in `glCompileShader`.

## Take Sony's compiler out of a game

With vitaGL2: port the shaders that are in Cg, link as described [above](#with-vitagl2), then do steps 3, 5 and 6. With the original vitaGL
or sceGxm:

1. Find every use: `grep -rnE "shark_|sceShaccCg|SceShaccCg|vitashark|shacccg|glShaderSource|glCompileShader|glBegin|glMatrixMode|glEnableClientState"`.
2. Port the shaders, compile them on the PC, then load GXP files in all those places. Compile on the Vita only what has to be.
3. Remove `vitashark`, `SceShaccCgExt`, `SceShaccCg_stub`, and `taihen_stub` if nothing else needs it, from the linker options, and
   `vglSetupRuntimeShaderCompiler` from the code.
4. The original vitaGL, and vitaGL2 before `58036e8`, still refer to these functions. If the linker misses them, add this file; nothing gets loaded then:

```c
/* no_shark.c: takes the place of vitaShaRK and SceShaccCg for vitaGL. All programs of this game are GXP files. */
#include <stddef.h>

int shark_init(const char *path) { return 0; }
void shark_end(void) {}
void shark_set_allocators(void *(*allocate)(size_t), void (*release)(void *)) {}
void shark_install_log_cb(void *callback) {}
void shark_set_warnings_level(int level) {}
void shark_set_shader_association_path(const char *path) {}
void *shark_compile_shader_extended(const char *source, unsigned *size, int type, int opt, int math, int precision, int ints) { return NULL; }
const void *shark_get_internal_compile_output(void) { return NULL; }
void shark_clear_output(void) {}
const void *sceShaccCgGetFirstParameter(const void *program) { return NULL; }
const void *sceShaccCgGetNextParameter(const void *parameter) { return NULL; }
unsigned sceShaccCgGetParameterBufferIndex(const void *parameter) { return 0; }
int sceShaccCgGetParameterClass(const void *parameter) { return 0; }
const char *sceShaccCgGetParameterName(const void *parameter) { return ""; }
const char *sceShaccCgGetParameterUserType(const void *parameter) { return ""; }
```

   With it, a forgotten `glCompileShader` fails, and a forgotten draw with the fixed functions crashes. Do step 1 with care.
5. Delete caches of programs that the old compiler made, or use another file name.
6. Test with the caches deleted and with `libshacccg.suprx` renamed on the console, if its owner agrees.

Example: [Dusklight for the PS Vita](https://github.com/nas-t/dusklight-vita) (may be private), folder `platforms/vita`: `src/shader_cg.cpp`
has the thread, the cache and the list of unknown shaders. It uses vitaGL2, so it does not need the file above.

## When something is wrong

| What you see | Look here |
|---|---|
| `this looks like GLSL ES 1.00` | add `--es100 --pair OTHER` |
| `non-opaque uniforms outside a block` | put them into a `push_constant` block, or `--relaxed` |
| The vertex and fragment program do not fit | `--check`; the locations have to agree, with `--es100` also `--pair` for both |
| An attribute is not found | It is unused and was removed |
| The heap breaks after setting uniforms | An unused uniform lies behind the size of the buffer, see "Interface of a program" |
| vitaGL2 draws nothing with a GLSL source | `GL_LINK_STATUS` and `glGetProgramInfoLog`; the compile status alone says nothing |
| The linker misses `vsc::...` | `-lvita_shaderc -lstdc++` behind `-lvitaGL` |
| Everything is distorted | order of the matrix: `M * v` or `v * M` |
| Picture upside down with `gl_FragCoord` | on the Vita it counts from the top |
| Stripes or steps in shadows or depth effects | `--no-half`, no `mediump` for depths |
| Banding in colours | leave out `mediump` for a test, or `--no-mediump` |
| Every shader is refused on the Vita, or it crashes there | heap, stack, or two calls at the same time |
| Wrong picture, good on the PC with OpenGL | try `--no-opt`, `--no-schedule`, `--no-wide` one by one. If one helps, it is a bug of the compiler: keep the shader for a report |

## Rules for changes to the compiler

What belongs here: everything between GLSL or SPIR-V and the finished GXP file, for every game and library.

| Change | Place |
|---|---|
| A shader is refused, wrong or slow, although its source is right | here, not as a workaround in the game or in vitaGL2 |
| OpenGL functions, state and drawing | [vitaGL2](https://github.com/nas-t/vitaGL2) |
| How one game writes its shaders | in that game |

- **Correct first.** An optimisation is only allowed where the result stays the same for all inputs, or where the source permits the difference
  (`mediump`, the documented options). If the compiler cannot prove it, it leaves the code as it is.
- No names or hashes of shaders and no special case for one game. Reduce the shader to the smallest one that shows the problem and find the
  general rule behind it.
- What cannot be translated is an error with a message, never a silent guess. What is translated with another meaning is a
  warning. Update `docs/spirv-support.md` with it.
- The place of a change follows `docs/architecture.md`: arithmetic in `spirv/algebra`, translation in `backend/`, single instructions in
  `usse/`. SPIR-V stays the only intermediate form.
- What is known about the hardware comes from measurements on a console or from open sources, and is written down in `docs/`. Mark a guess as one.
- The compiler gives the same output for the same input, on the PC and on the Vita.
- Options and the C++ and C interfaces stay compatible. A new option needs a reason that the compiler cannot decide by itself.
- Remove what is no longer used, also debugging code. A comment says why, in simple English.

Before a commit:

1. All tests: `ctest --test-dir build -j 8`. A fixed bug or a new optimisation brings a shader that fails, or stays slow, without the change. No
   existing test is weakened to make it pass.
2. If instructions, registers or their order change: `hardware-tests` on a console.
3. If speed is the reason: compare the GPU time before and after with `hardware-tests/bench`, and look at other shaders that become slower.
4. Build the library for the Vita again (`vita/build.py`).
5. State in the commit message or the answer what was not tested.

One subject for each commit. Commit, push and tag only when the owner asks for it, and never rewrite what has been pushed.

## Rules for agents

- Never add `libshacccg.suprx`, other parts of Sony's SDK, or shaders and data of commercial games to a repository.
- Start programs on a console only if its owner agrees. A wrong program can hang the GPU.
- Test a shader on the PC first: exit code, messages, `--check`.
- After a change to the compiler run all tests (`ctest`), and rebuild the library for the Vita.
