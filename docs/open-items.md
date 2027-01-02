# Open items

State: 2027-01-02. Remove an item when it is done; the reasons are then in the commit.

## Faults and risks

- **GPU hangs.** A texture with automatic level behind a branch, in a program that also discards pixels or writes the depth, can stop the
  GPU. The cause is not known, the compiler only warns. Finding it means provoking hangs on a console: only with the owner's consent.

## Still to be tested

- `centroid` inputs and `gl_PointCoord` in one iterator with another input. The compiler keeps them apart.
- Vertex and fragment programs of different compilers in one pair.
- Visual Studio, and GLSL ES 3.10 without `--es100`.

## Missing functions

Each of these is an error with a message today.

- Reading the colour already in the picture (blending in the shader). Two shaders of OpenRCT2 need it.
- More than one colour output.
- Arrays of samplers.
- Shadow samplers, 3D textures, texture arrays, `textureOffset`; `textureGrad` and `textureGather` with cubes.
- Integer inputs of fragment shaders, `gl_CullDistance`, `frexp`, `modf`.
- GLSL ES 3.00.

## Interface

- `--version` and the same in the library, so that caches and the packages of vitaGL2 can name the compiler.
- Types and names next to the GXP. `tools/vglpack.py` of vitaGL2 reads them from the SPIR-V until then, and refuses `push_constant`
  blocks.
- `vsc_compile` in `vita/` only takes GLSL 450. GLSL ES 1.00 needs the C++ interface.

## Speed

- Precision words have no effect with `--es100`, everything is calculated with 32 bits. `mediump` could be used as in GLSL 450.
- `join_tests` could join `max` of two lanes with the test of one of them: `vec2 x = max(a.xy, 0.0); if (x.x > 0.0) ...`. It saves one
  instruction at most. The hardware writes both results (see Test in [the instructions](usse-instructions.md)). Not built: about 2000
  shaders had no such place. It needs the words of source and result in the same order, no signs, 0 for both words of the second operand,
  and `effects` has to report both words of the first operand as read.
- Shaders that are still slower than with Sony's compiler: Sobel outlines, a shadow with four samples, FXAA, soft particles and two bloom
  shaders, 2 to 10 % (see [performance](performance.md)). The causes are not known yet.
- Time to compile on the PC: up to 5.6 s for a large shader.
- On the console: 0.2 s in the middle, 1.1 s at most, about 2 s more for the first shader, up to 31 MB of heap. The programs have about 2 %
  more instructions than those of the PC.
