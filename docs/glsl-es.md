# GLSL ES 1.00

The language of OpenGL ES 2.0 and WebGL 1. It needs an option; without it nothing changes.

    vita-shaderc --es100 --pair shader.frag shader.vert -o shader_v.gxp
    vita-shaderc --es100 --pair shader.vert shader.frag -o shader_f.gxp

In the library: `Options::es100` and `Options::es100_pair` (the source of the other stage).

glslang checks the shader with the rules of GLSL ES 1.00 and expands the macros. `spirv/es100` then writes it as
GLSL 450, and everything behind that is the same as for other shaders. Errors name the lines of the original source.

## Varyings

Both stages are translated on their own, but must agree on the places of the varyings. They are ordered by name. With
`--pair` the varyings of both shaders count, so one of them may declare more than the other. Without it there is a
warning, because the places only fit if both declare the same ones. There are 10 places; a matrix takes one for each column and
a list one for each element.

## What becomes of the interface

| GLSL ES 1.00 | GXP |
|---|---|
| attributes | attributes with the same names |
| uniforms | default uniform buffer, same names |
| `sampler2D`, `samplerCube` | texture units 0, 1, ... in the order of the source, then those in structures; `sceGxmProgramParameterGetResourceIndex` tells them |
| `gl_FragColor`, `gl_FragData[0]` | the colour |

A `float` or `vec2` in a list takes four words, as in `std140`; the GXP file describes such a list as `vec4`.

## Extensions

`GL_OES_standard_derivatives`, `GL_EXT_shader_texture_lod` and `GL_EXT_frag_depth`.

## Differences to OpenGL ES

- `gl_FragCoord.y` counts from the top of the picture (warning).
- Precision words have no effect, all calculations have 32 bits.
- Some names are keywords of GLSL 450, for example `sample` and `buffer`. They get `vsc_es_` in front, also in the GXP file (warning).
- The compiler does not change `gl_Position`. Its range of depth depends on the viewport that the program sets.

## Not supported (error)

- lists of samplers, external and shadow textures
- more than one colour (`GL_EXT_draw_buffers`), `gl_DepthRange`
- GLSL ES 3.00. Version 3.10 can work without the option, but is not tested.
