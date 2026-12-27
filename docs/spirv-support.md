# Supported SPIR-V

**Types:** bool, 32-bit int, uint and float, vectors, matrices, arrays with a size, structures, 2D and cube
samplers.

**Operations:** arithmetic on float, signed and unsigned numbers; bit operations, bit fields, shifts;
all comparisons; conversions; vector and matrix operations; `Select`, `Phi`; loads and stores through access
chains with constant and variable indices; `Dot`, `OuterProduct`, `Transpose`; derivatives; `Kill`.

**Textures:** implicit level, bias, explicit level, projection, `textureGrad` and `textureGather` (2D).

**Control flow:** branches, `switch`, loops, functions (inlined).

**GLSL.std.450:** all functions for these types except the ones listed below.

**Built-ins:** `gl_Position`, `gl_PointSize`, `gl_ClipDistance`, `gl_VertexIndex`, `gl_InstanceIndex`,
`gl_FragCoord`, `gl_FrontFacing`, `gl_PointCoord`, `gl_FragDepth`.

## Not supported (error)

- `textureOffset`, `textureGatherOffset`, `textureGrad` and `textureGather` with cubes, texture arrays, 3D, shadow, integer and multisampled textures
- arrays of samplers or uniform blocks, storage buffers and images, uniform blocks above 64 KiB
- integer inputs of fragment shaders, `gl_CullDistance`
- variable indices into arrays with more than 256 elements outside of uniform buffers
- `frexp`, `modf`, `packDouble2x32`, `interpolateAt...`

## Different meaning (warning)

- `texture()` in a block that not all pixels of a quad run, or in a loop of a program with such blocks, reads level 0.
- Derivatives in such a block are 0.
- `textureGather` needs a texture with a linear filter. With a point filter the hardware reads only one texel. It
  always reads level 0.

## Accuracy

Colours leave the program as 16-bit floats. `exp`, `log`, reciprocals and square roots have the accuracy of the
hardware. Integer division is exact.
