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
3. **Use of values.** For every component: needed or not, first and last position. Work that only depends on
   uniforms moves to the secondary program, which runs once for each draw call.
4. **Translation.** Blocks are visited in order. Registers are taken when a value appears and given back
   behind its last use (linear scan on SSA ids). Phis become moves at the end of the preceding blocks.
5. **Simplification** (`usse/peephole`). Copies and instructions without a use go. Then everything that decides about a
   branch is marked to run for helper pixels as well.
   A texture whose colour only goes to the output writes it there itself, as 16-bit numbers. If the colour is a sum
   of texels with factors up to 1, texels and sums have 16 bits, too: no error grows then, each step adds at most
   1/4096 of the largest texel. `--no-half` leaves both out.
   Then `usse/widen` joins neighbouring arithmetic to instructions with three or four lanes, whose results stay in the
   internal registers. A straight piece only changes if it becomes shorter; `--no-wide` leaves the step out.
   These steps may calculate -(b - a) for a - b, 0 * x + c for a constant c and exp2(x + n) for 2^n * exp2(x). The sign
   of a zero, infinite numbers and the last bit can differ from the order in the source.
6. **Scheduling.** Every straight piece is ordered by the longest chain; texture reads go early and their
   users late. Then waits are inserted, and marks that keep a thread running while an internal register is in use.
7. **Encoder** and **GXP writer.**

If registers run out, `translate` repeats the work with fewer uniforms in registers, then without moving
work to the secondary program, and at last without early textures.

## Fragment programs

- Textures whose coordinates are unchanged inputs are read by the iterators before the program starts.
- `discard` and `gl_FragDepth` need two phases: the first ends with `kill` or `depthf`, the second writes the
  colour. p1 says if the pixel stays.
- In blocks that not all pixels of a quad run, `texture()` cannot find its level: the hardware would wait for
  the other pixels forever. Level 0 is used there, and derivatives are 0. Both give a warning.

## Tests

The software model in `tests/support/usse_vm.cpp` was corrected with measurements on a console.
Places that rest on such a measurement carry the comment "measured".
