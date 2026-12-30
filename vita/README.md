# The compiler on the PS Vita

`build.py` builds the compiler as a static library for the console, `build-vita/libvita_shaderc.a`. `vsc_vita.h` is its interface:
one C function that takes GLSL 450 and returns a GXP program.

It works like `vita-shaderc --quick`: one translation with a short search instead of the many versions that the PC compares. The
programs are byte for byte the same as on the PC with `--quick`. For 951 shaders of a game they have about 2 % more instructions than
with the full search.

Measured with 80 of these shaders at 444 MHz:

| | |
|---|---|
| Time for a shader | 0.2 s in the middle, at most 1.1 s |
| First shader | 2.3 s, because glslang reads its built-in functions once |
| Heap | up to 31 MB while it works, 14 MB stay in use |
| Stack | 65 KB |
| Size of an `eboot.bin` | 3 MB more |

`build.py --test` also builds a test program that translates the shaders in `ux0:data/vsc/jobs.bin`: for each its flags, its length
with the zero at the end (32 bits each) and its source. `hardware-tests/run.py` starts it if it takes the place of the `eboot.bin` of the
test app.
