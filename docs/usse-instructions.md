# USSE instructions

What the encoder (`src/usse/encoder.cpp`) relies on. "Measured" means: tested on a console with our own programs.

## Registers

`r` temporaries, `pa` primary attributes (inputs, later free), `sa` secondary attributes (uniforms, constants,
sampler data), `o` vertex outputs, `i0`-`i2` internal registers with 128 bits, `p0`-`p3` predicates.
All others have 32 bits. Most float instructions work on pairs that start at an even register.

## Instructions

| Opcode | Meaning |
|---|---|
| Mad, Mul, Add, Frc, Min, Max, Dsx, Dsy | one or two lanes; `Frc` is a - floor(b) |
| Cmov | (a test 0) ? b : c |
| Rcp, Rsq, Log, Exp | one lane |
| And, Or, Xor, Shl, Shr, Asr | one register, 16-bit immediate |
| Imad, Imad16 | integer multiply and add |
| Pack, Unpack, PackHalf | conversions between float and parts of a word |
| Dot, LoadInternal | four lanes with an internal register |
| Dual | two operations in one instruction |
| Sample, Fetch, Wait | texture, uniform memory, waiting for both |
| Test, TestBits, TestLess, TestFace | set a predicate |
| Branch, Kill, Depth, Phase..., Emit | control |

## Measured facts

- **Cmov:** `< 0` is a comparison, so -0 is not negative (the sign test of Test looks at the sign bit), and NaN is neither
  `< 0` nor `<= 0`. `a < b ? x : y` is calculated as `b - a <= 0 ? y : x`, which treats both zeros alike. If one of them is
  NaN, the result is x.
  With 16-bit numbers (4 in the field at bit 40) it chooses four of them, and each lane tests its own.
- **Dot:** the number of the lanes of the internal operand can be 15 with four lanes: x, y, z and the number 1. An internal
  result goes to the lanes of the mask, the others stay.
  Only a dot product can give the distance to a clip plane: bit 54 is set, bits 34 to 36 name the plane, and the result
  also goes to the output register of `gl_ClipDistance`. If a program writes that register in another way, the hardware
  clips with the distances of an earlier program. So every other value becomes x / 4 + x / 4 + x / 2.
- **Internal registers** hold 32 bits in each lane, also for instructions with 16-bit numbers. They write and read them
  without a conversion.
- **Test:** two tests, on zero and on the sign. Bit 39 set: both must pass. Clear: one is enough. `<= 0` and `>= 0`
  need it clear, all others set. The value that is tested can be a - b, but also the larger one of a and b (10 in the
  field at bit 14), and bit 20 writes it to a register, too: to the word of the pair that the first operand has there.
  The operation runs for every lane of the pair and all results are written: two with 32 bits, four with 16 bits. The
  tested lane only decides about the predicate. A dot product goes to all of them. Measured with maximum, sum and dot
  product to temporary registers, not with an internal register. The compiler treats the other word as lost.
- **Frc** applies the signs to each operand on its own: with a = -1.5 and b = 1.5 the result is -2.5. So it is the fraction
  only if both operands are the same, with their signs.
- **Immediate numbers in the short Mad** are not converted to a float. With 32 bits the product with 5 or 63 is 0, also if the
  other factor is 2^127. With 16 bits x takes the number as the bits of a half (5 is 5 * 2^-24), the other lanes read 0.
  The encoder refuses them in all such instructions.
- **Imad:** one step multiplies with 16 bits of the second factor. A full product takes two steps, the first
  one into an internal register.
- **Pack:** only the selected halves of the destination change. The others keep their old value. From a float to an integer
  it rounds, it does not cut off: `int(x)` needs floor(|x|) first.
  `pck.f32.f32` also writes a pair of any other register, with any words of two pairs. It keeps all bits, so it copies
  whole numbers, too.
- **Unpack** of 16-bit floats writes two words at once, and three or four to an internal register.
  One word in an odd register takes the choice of the second lane (bits 16 and 17), not that of the first (bits 0 and 1).
- **Fetch** reads up to 16 words at once.
- **Wait** can carry the mark against a change of the thread (bit 43). It needs no `nop` behind it.
- **Rcp, Rsq, Log, Exp** read any word of an internal register, bits 35 and 36 say which.
- **Mad, second form** (four words of any register in the middle): the sign of the product stands at the middle operand
  (bit 38), that of the sum in bit 36. Bit 11 is no sign, although it looks like one.
- **Dual:** two operations with three or four lanes, or one with lanes and one with a number. Together they have one
  operand and one result anywhere, all others are internal registers. Each needs a unit of its own: only one of mad, dp,
  mul and add with lanes; only one mov; only one of rcp, rsq, log and exp. Two that need the same one hang nothing, but the
  result is wrong. With four lanes a dp, mul, add or mad also needs the unit for single numbers. An operation with one
  operand must not stand in front of a mad, only behind it. An internal result gets all lanes, also those that nobody wants. There is no mark against a change of the thread.
- **Kill, Depth:** the register with the constant 0xe000 must have an even number. The depth operand of `depthf`
  counts single registers.
- **Iterators:** an input with two or more words starts at an even register. If the layout asks for an odd one,
  the hardware overwrites the word in front of it.
- **Texture results:** bits 46 and 47 of a texture instruction choose the format: 3 = four 32-bit, 2 = four 16-bit numbers
  in two registers.
- **Four lanes:** only an internal register takes more than two 32-bit results. In the usual form of Mad the third and
  fourth word of an operand read as 0 unless it is an internal register; the same holds for the second operand of
  Mul, Add, Frc, Min and Max, but not for their first. The other form of Mad takes four words of any register in the
  middle operand, the two others must be internal.
  With 16-bit numbers a pair of registers holds all four, so Mad, Mul and Add take and write any register.
- **Numbers as lanes:** the first operand of Mul, Add, Frc, Min and Max can take 0, 1, 2 or 0.5 in place of each word
  (4 to 7 in its field).
  The second operand of all but Mad has only x, y, z and the number 1 (15 in its field).
- **Time:** nearly every instruction takes one step, also with four lanes, and also Rcp, Rsq, Log and Exp. Operands of
  all kinds of registers are equally fast. Only secondary attributes together with other registers, or two different ones
  in an instruction with two operands, can take 0.1 to 0.25 steps more; it depends on the numbers of the registers.
  `nop` and Wait take no measurable time: a program with 32 of them in place of 32 Mul was as fast as one without
  both. So only the other instructions count for the length of a program. A texel with 32-bit numbers costs more than
  one with 16-bit numbers: nine for each pixel took 48 ms and 37 ms in the same program. The number of temporaries
  (9 to 32 in the header) and the order of the texture reads made no difference.
- **Quads:** an implicit texture read in a branch that not all four pixels take hangs the GPU.
- **Helper pixels** outside of the triangle skip instructions with `skipinv`, but always run branches. So everything
  that decides about a branch must run without `skipinv`. Otherwise they use a condition that an earlier program left
  behind, and may never leave a loop.
- **Phase:** the first of two phases needs bit 45 if its pixels take different ways. Without it the GPU hangs now
  and then.
- **Branches, discard and a dependent texture:** a program of two phases that reads a texture with automatic level
  behind a branch stopped the GPU on a full screen, sometimes even if all pixels took the same way. The same happened
  with a program of Sony's compiler, only when the pixels took different ways. The reason is unknown. Without
  branches the same shader runs, therefore short ones become instructions under a condition. For longer ones the
  compiler prints a warning. Small pictures do not show the fault.
- **Dependent texture in front of a discard:** one program that read such a texture with 32-bit numbers into four
  temporaries in the first of its two phases stopped the GPU. Others with 16-bit texels and at most two temporaries
  run, as those of Sony's compiler do. The reason is not proven; the compiler moves the texture behind the discard
  where the condition does not need it.
- **Conditions:** `mad` in its short form and two instructions in one word have two bits: 1 = p0, 2 = not p0, 3 = each lane has
  its own predicate. There is no way to name p1. The other vector instructions (`mul`, `add`, `frc`, `min`, `max`, `dp`, `mad` with
  four lanes) count 4 = not p0 and 7 = each lane its own, all the rest 5 = not p0.
- **Each lane its own predicate:** x is written if p0 is set, y if p1, z if p2, w if p3. The short `mad` with 16 bits has one bit in its
  mask for each register, and one predicate, too: p0 for the first register, p2 for the second. A copy of two registers with 7 follows
  p0 alone. The compiler does not use this.
- **Program flag 0x2** marks programs whose instances take different ways. An implicit texture read in a loop of a
  program with this flag hangs the GPU, too.

## Gather and gradients

Field names and bit positions were compared with the tables of the emulator Vita3K (GPL-2.0; only facts were used, no
code): all instructions of the test shaders match its patterns. Measured on the console:

- Bits 40 and 41 of a texture instruction: 3 = gradients. The third source then holds four words: x and y of the
  first gradient, x and y of the second one.
- Bits 37 and 38: 1 = gather. With 32-bit results it writes 16 registers, the texels (0, 0), (1, 0), (0, 1), (1, 1) one
  behind the other, each with all components. Vita3K assumes the order of GLSL here: (0, 1), (1, 1), (1, 0), (0, 0).
- Gather with a point filter writes only the nearest texel, the other 12 registers keep their old values.
- A program that reads a texture unit without a texture stops the GPU.
