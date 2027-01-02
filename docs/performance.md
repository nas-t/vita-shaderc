# Performance

GPU time of programs from vita-shaderc and from Sony's compiler (`libshacccg`), measured on a PlayStation Vita on 2027-01-02 with
commit `744725d`.

| Group | Shaders | GPU time, Sony = 100 % | Faster / same / slower |
|---|---:|---:|---:|
| 3D and effects, pixel | 33 | 93 % | 21 / 6 / 6 |
| 2D of OpenRCT2, pixel | 8 | 90 % | 6 / 2 / 0 |
| Small tests, pixel | 6 | 88 % | 5 / 1 / 0 |
| Vertex | 12 | 94 % | 7 / 5 / 0 |

The averages are geometric means. "Same" means within 1 %.

## How it was measured

- Both compilers got the same shader, as GLSL and as Cg. Sony's ran with its highest optimization level (3) and fast math, ours with its defaults.
- Where games usually write `half`, a second Cg version does so. The faster of Sony's two programs counts, column "Build". Against the
  version with 32 bits alone our pixel shaders look better: 91 % instead of 93 % for the first group.
- Our GLSL has no `mediump`. The compiler itself calculates with 16 bits where it expects no visible difference.
- Pixel shaders fill 960 x 544 pixels, 2 to 8 layers with blending. Vertex shaders run for 65532 vertices of triangles without an area.
  The GPU ran at 111 MHz, the default. The times contain the fixed cost of drawing.
- Each time is the median of three runs with the shaders in another order, and each run is the median of ten scenes. The runs agree within
  0.5 % for nearly all. One of the three runs of FXAA took only half the time for a reason that is not known; the median leaves it out.
- The app compares the pictures of both compilers. Ours and those of Sony's 32-bit programs agree except for rounding (2 of 255 at most) and, in two
  shaders, up to 141 of 522240 pixels, where a coordinate falls on the edge between two texels of the noise texture.

## What it does not show

- Shaders with * were written for this comparison. All others were also used to tune the compiler, so they may flatter it. The eight new
  pixel shaders need 92 % of Sony's time.
- No vertex program got below 35.6 ns. Where both are near that, something else than the shader is the limit.
- The noise texture is small and has no smaller levels. In a game, textures, blending and geometry take a part of the time that no compiler changes.
- One more shader (SSAO) was left out: Sony's program did not pass the safety check that runs before anything is sent to the console.
- Sony's compiler reads Cg and supports more, see [open items](open-items.md).

## 3D and effects, pixel

| Shader | Sony, ns | Build | vita-shaderc, ns | Difference | Instructions, Sony / ours |
|---|---:|---|---:|---:|---:|
| Ray-marched fog | 92.33 | float | 60.25 | −35 % | 146 / 99 |
| Hologram \* | 42.23 | float | 30.26 | −28 % | 69 / 48 |
| Hair (Kajiya-Kay) | 40.11 | float | 32.34 | −19 % | 64 / 51 |
| Skin with scattering | 32.47 | half | 26.62 | −18 % | 53 / 43 |
| Toon shading | 27.72 | half | 22.84 | −18 % | 44 / 36 |
| Heat haze \* | 28.05 | float | 24.30 | −13 % | 45 / 39 |
| Oren-Nayar \* | 20.82 | float | 18.25 | −12 % | 34 / 30 |
| Triplanar mapping | 26.36 | half | 23.13 | −12 % | 40 / 39 |
| Glass with refraction | 27.82 | float | 24.94 | −10 % | 45 / 40 |
| Clouds, four octaves \* | 22.99 | float | 20.66 | −10 % | 34 / 29 |
| PBR, normal map | 57.73 | half | 53.32 | −8 % | 92 / 86 |
| Water | 39.76 | half | 36.88 | −7 % | 66 / 59 |
| Anisotropic metal \* | 36.61 | half | 34.12 | −7 % | 59 / 54 |
| Lightmap and fog | 15.11 | float | 14.10 | −7 % | 24 / 22 |
| Normal map and shadow | 44.91 | half | 42.02 | −6 % | 72 / 66 |
| Four point lights | 74.18 | half | 70.00 | −6 % | 118 / 112 |
| Phong, two lights | 42.51 | float | 40.30 | −5 % | 121 / 114 |
| Hemisphere and rim light \* | 24.90 | half | 23.83 | −4 % | 40 / 38 |
| Colour grading | 17.41 | float | 16.85 | −3 % | 28 / 28 |
| Radial blur | 17.67 | float | 17.35 | −2 % | 25 / 25 |
| Spot light with cookie | 28.03 | half | 27.65 | −1 % | 49 / 48 |
| Blinn-Phong | 21.63 | float | 21.50 | −1 % | 34 / 34 |
| Parallax mapping | 38.06 | half | 37.92 | ±0 % | 62 / 63 |
| Deferred light | 19.62 | float | 19.62 | ±0 % | 32 / 32 |
| Depth of field | 29.52 | float | 29.51 | ±0 % | 42 / 41 |
| Fixed function, two textures | 11.40 | float | 11.43 | ±0 % | 21 / 21 |
| Terrain, four layers | 36.93 | half | 37.06 | ±0 % | 62 / 56 |
| Bloom and tone mapping | 29.36 | half | 30.09 | +2 % | 47 / 46 |
| Soft particles | 10.19 | half | 10.59 | +4 % | 19 / 20 |
| Bloom filter \* | 17.36 | half | 18.10 | +4 % | 27 / 28 |
| FXAA | 37.73 | half | 39.45 | +5 % | 61 / 61 |
| Shadow, four samples \* | 24.70 | float | 26.70 | +8 % | 40 / 45 |
| Sobel outlines | 30.71 | half | 33.85 | +10 % | 53 / 50 |

## 2D of OpenRCT2, pixel

| Shader | Sony, ns | Build | vita-shaderc, ns | Difference | Instructions, Sony / ours |
|---|---:|---|---:|---:|---:|
| Palette remap | 27.75 | float | 18.58 | −33 % | 45 / 30 |
| Sprite | 4.31 | float | 3.89 | −10 % | 7 / 6 |
| Smooth enlarging | 9.06 | float | 8.21 | −9 % | 14 / 13 |
| Hatching | 6.79 | float | 6.23 | −8 % | 14 / 12 |
| Palette to screen | 5.36 | float | 5.06 | −6 % | 8 / 7 |
| Weather | 8.08 | float | 7.66 | −5 % | 15 / 14 |
| Sprite with mask | 5.36 | float | 5.36 | ±0 % | 8 / 7 |
| Copy | 1.77 | float | 1.77 | ±0 % | 1 / 1 |

## Small tests, pixel

| Shader | Sony, ns | Build | vita-shaderc, ns | Difference | Instructions, Sony / ours |
|---|---:|---|---:|---:|---:|
| Waves | 34.80 | float | 24.48 | −30 % | 59 / 38 |
| One light | 15.52 | float | 12.14 | −22 % | 26 / 19 |
| Branch | 9.80 | float | 9.03 | −8 % | 19 / 18 |
| Loop | 26.17 | float | 24.54 | −6 % | 23 / 22 |
| Arithmetic | 23.83 | float | 23.24 | −2 % | 40 / 39 |
| Blur | 20.23 | float | 20.03 | −1 % | 34 / 28 |

## Vertex

| Shader | Sony, ns | Build | vita-shaderc, ns | Difference | Instructions, Sony / ours |
|---|---:|---|---:|---:|---:|
| Gerstner waves \* | 48.97 | float | 35.61 | −27 % | 80 / 53 |
| World, normal and tangent | 42.53 | float | 36.98 | −13 % | 52 / 47 |
| Grass in the wind | 40.14 | float | 35.66 | −11 % | 63 / 49 |
| Four point lights \* | 38.33 | float | 35.80 | −7 % | 61 / 50 |
| Fixed function, two lights | 71.51 | float | 68.23 | −5 % | 158 / 162 |
| Billboard particles | 37.44 | float | 35.76 | −5 % | 60 / 42 |
| Skinning, four bones | 59.66 | float | 58.72 | −2 % | 66 / 69 |
| Morph targets | 36.88 | float | 36.74 | ±0 % | 59 / 57 |
| Full screen | 36.00 | float | 35.96 | ±0 % | 5 / 5 |
| Shadow coordinates and fog \* | 35.87 | float | 35.89 | ±0 % | 31 / 26 |
| 2D quad | 35.91 | float | 35.94 | ±0 % | 13 / 10 |
| Environment mapping | 35.89 | float | 35.96 | ±0 % | 41 / 36 |

Times are for one pixel or one vertex. `hardware-tests/bench/bench.py` measures other programs in the same way.
