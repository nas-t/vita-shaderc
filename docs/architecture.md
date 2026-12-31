# Architecture

| Folder | Task |
|---|---|
| `spirv/` | front end (glslang), required and optional SPIRV-Tools passes, parser, analysis, use of values |
| `backend/` | direct translation of every SPIR-V instruction into USSE instructions, control flow, phis |
| `usse/` | instructions, registers, allocator, scheduler, encoder |
| `gxm/` | shader interface, uniforms, metadata |
| `gxp/` | file format |

There is no intermediate representation of our own. `backend/value_mapping` is a table from
(SPIR-V id, component) to a place: a register, a constant, a uniform, or another value with a sign.

## Steps

1. **Front end.** glslang produces SPIR-V 1.0 for Vulkan 1.0. `spirv-val` checks it before and after the passes.
   Inlining and SSA construction are required, the other passes are optional (`--no-opt`).
2. **Analysis.** Interfaces, uniform layout, unsupported operations, dominators, loops, and blocks that not
   all four pixels of a quad run (`divergent_blocks`).
   `spirv/algebra` rewrites the arithmetic of the SPIR-V code itself: normalize, length and distance become steps that
   others can share, the same calculation is done once, factors that are the same for all pixels are multiplied
   first, sums are ordered so that products join them, and common factors are taken out (a * x + b * x * y becomes
   x * (a + b * y)). (x - a) * b becomes x * b - a * b if a and b are the same for all pixels, and dot products that differ
   only in signs, also those in `reflect` and `refract`, are calculated once. Powers with small whole exponents become products.
   Sines and cosines of a block that do not need each other are calculated in one vector (`join_waves`), and the least and
   the largest of four or more numbers two pairs at a time (`join_extremes`). `smoothstep` with limits that are the same for
   all pixels takes its scale and offset from the secondary program, and several of them share one vector. A colour of that
   kind that several numbers multiply is taken out of their sum (`color_out`). Where different ways through the program add
   something to several sums and only the total of these counts, they add it to one sum (`accumulate`).
3. **Use of values.** For every component: needed or not, first and last position. Work that only depends on
   uniforms moves to the secondary program, which runs once for each draw call.
4. **Translation.** Blocks are visited in order. Registers are taken when a value appears and given back
   behind its last use (linear scan on SSA ids). Phis become moves at the end of the preceding blocks. Most of these
   moves are not needed, because the phi, its operands and the results that go on to it get the same register where
   none of them is needed while another one lives there (`may_share`, `into_phi`).
   Words that lie next to each other in a buffer are read together, up to 16 at a time (`find_neighbours`). Two
   uniforms that do not lie side by side are joined to a pair by the secondary program (`uniform_pair`). Filters, which
   only multiply texels by small numbers and add them, calculate with 16 bits (`backend/half_values.cpp`).
   Arithmetic that is marked as `mediump` in a fragment shader also takes 16 bits, four lanes in one instruction
   (`backend/relaxed_values.cpp`). `--no-mediump` calculates it with 32 bits.
   `relax_filters` in `spirv/algebra` marks sums of texels with constant factors up to 1, and choices between such sums, in the
   same way. `--no-half` leaves that out.
   A choice between uniforms by such a number is one instruction, and what follows it is calculated for both values in
   the secondary program (`choice` and `test` in `spirv/algebra.cpp`). A colour that is the same everywhere is packed there.
   In a shader that discards pixels, `order_discards` calculates first what decides about that, so that the rest,
   above all textures, can move behind the `kill`.
5. **Simplification** (`usse/peephole`). Copies and instructions without a use go. Then everything that decides about a
   branch is marked to run for helper pixels as well.
   A texture whose colour only goes to the output writes it there itself, as 16-bit numbers. If the colour is a sum
   of texels with factors up to 1, texels and sums have 16 bits, too: no error grows then, each step adds at most
   1/4096 of the largest texel. `--no-half` leaves both out.
   Then `usse/widen` joins neighbouring arithmetic to instructions with three or four lanes, whose results stay in the
   internal registers. A straight piece only changes if it becomes shorter; `--no-wide` leaves the step out.
   These steps may calculate -(b - a) for a - b, 0 * x + c for a constant c and exp2(x + n) for 2^n * exp2(x). The sign
   of a zero, infinite numbers and the last bit can differ from the order in the source.
   `usse/through_internal` hands values between 32-bit and 16-bit arithmetic over in internal registers, which both kinds
   read and write, so that no conversion is needed. A number that went through 16 bits before keeps 32 bits then.
   `usse/transforms` shortens chains of dot products: a point (x, y, z, 1) takes its 1 from the instruction, the words of
   the next point are calculated in the internal register itself, the same point is loaded once, and a result that is an
   output and an operand lies in the output only.
   In the same file, `join_alpha` lets the last step of a colour write a constant alpha of 0 or 1 as well, and `join_copies`
   makes one instruction of two copies, or of two equal operations, whose results are the two registers of a pair.
   `square_inside` reads both factors of a squared length from the internal register, so that a second operation fits
   into the instruction.
   `half_dots` lets a dot product load 16-bit numbers directly. `widen` may also take two instructions with two lanes each
   in place of two loads and one instruction.
   Several versions of a program are translated to the end and the shortest one is taken, without counting `nop` and Wait,
   which take no time. In a program with branches the longest way counts most (`usse::expense`). The versions are: with and without `widen`, which
   also runs a second time and rates each step by the length behind the scheduler, with the textures early
   (`early_textures`) or late (`late_textures`), and with or without `output_steps`. The best ones go through the search
   for a better order. One version puts two numbers that later form a vector into a pair of registers from the start
   (`find_partners`). This takes most of the time of the compiler.
   `join_tests` calculates max(x, 0) and its test in one instruction.
   `usse::output_steps` lets the last step write the colour with 16 bits itself, `usse::discard_early` moves work that only
   the colour needs behind the `kill`. `usse::split_end` writes the colour at the end of each way through the program, so that
   `output_steps` can work there, too. `usse::share_places` gives the temporaries new places, so that fewer are used.
6. **Scheduling.** Every straight piece is ordered by the longest chain; texture reads go early and their
   users late. Then waits are inserted, and marks that keep a thread running while an internal register is in use.
   `usse/dual` puts two operations into one instruction where the units and operands allow it. For the shortest version
   `usse/ordering` then tries up to 200 orders of every straight piece, with a new choice of internal registers, and
   counts what they cost.
7. **Encoder** and **GXP writer.**

What pays depends on the shader. So `compiler.cpp` translates the program several times (three levels of algebra, each with
and without joining the steps of colour and alpha, pairs of `max`, `min` or `clamp` with constants in one vector or not, calculating constant components at once, and 16-bit arithmetic for
`mediump`) and takes the cheapest result: the one with the fewest instructions, where a texel with 32-bit numbers
counts as three more. Versions that would come out the
same are left out.

If registers run out, `translate` repeats the work with fewer uniforms in registers, then without moving
work to the secondary program, and at last without early textures.

## Fragment programs

- Textures whose coordinates are unchanged inputs are read by the iterators before the program starts. An iterator with
  an input for the program takes one of them as well, also with coordinates from another input (`place_inputs`). That
  made small programs up to 25 % faster and left long ones as they were. It can change the order of the registers, so
  it is only used where the program does not become longer; with `--quick` always.
- `discard` and `gl_FragDepth` need two phases: the first ends with `kill` or `depthf`, the second writes the
  colour. p1 says if the pixel stays.
- In blocks that not all pixels of a quad run, `texture()` cannot find its level: the hardware would wait for
  the other pixels forever. Level 0 is used there, and derivatives are 0. Both give a warning.

## Tests

The software model in `tests/support/usse_vm.cpp` was corrected with measurements on a console.
Places that rest on such a measurement carry the comment "measured".
