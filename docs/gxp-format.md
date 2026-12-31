# GXP format

Little endian, version 1.5. Offsets count from the field that holds them. Names as in
`include/vita_shaderc/gxp/header.hpp`.

| Offset | Field |
|---|---|
| 0x00 | magic "GXP\0" |
| 0x04 | version |
| 0x08 | size |
| 0x14 | flags, see below |
| 0x18 | uniform buffers: 0x10000000 default buffer in registers, 0x20000000 default buffer in memory, bit 2b+1 buffer b |
| 0x1c | textures, 4 bits for each unit: 1 read by an iterator, 2 read by the program (two words) |
| 0x24, 0x28 | parameters: count, offset |
| 0x2c | varyings |
| 0x30, 0x32, 0x34 | number of primary attributes, secondary attributes, temporaries (16 bits each) |
| 0x3a | phases (16 bits) |
| 0x3c, 0x40 | primary program: count, offset |
| 0x44, 0x48, 0x4c | secondary program: count, offset, end |
| 0x5c | words of container 19 |
| 0x64 | words of the default uniform buffer. GXM reserves this much, so all uniforms in the table must fit, also those in memory or without a use |
| 0x70, 0x74 | literals: count, offset |
| 0x78, 0x7c | uniform buffers in memory: count, offset |
| 0x80, 0x84 | sampler words: count, offset |
| 0x90, 0x94 | containers: count, offset |
| 0x98 | texture query formats |

## Flags

0x1 fragment program, 0x2 instances take different ways, 0x8 discards, 0x10 writes depth, 0x20 reads
`gl_PointCoord`, 0x800 iterators read textures, 0x1000 iterators read inputs, 0x20000 vertex index,
0x40000 instance index. 0x180000 is set in all fragment programs, 0x190000 in all vertex programs.

## Tables

- **Parameter** (16 bytes): offset of the name; category | type << 4 | components << 8 | container << 12;
  semantic; semantic index; elements; resource index.
- **Literal** (8 bytes): word in container 19, value.
- **Container** (8 bytes): number, 0, first secondary attribute, words. 14 is the default uniform buffer,
  19 holds addresses, literals and sampler data.
- **Uniform buffer** (8 bytes): number, word in container 19 with the address, base offset.
- **Sampler** (4 bytes): unit * 4 + word, word in container 19.
- **Iterator** (16 bytes, fragment programs): attribute, texture unit, size, format. Bits 12 to 15 of the attribute word are
  the input for the program, bits 0 to 3 the input with the coordinates of a texture, 15 means none. Both may differ. The
  words of the input come first in the registers, then those of the texture.

Programs with more than one phase store the index of the last phase behind the secondary program.

## Test data

Cube textures: the sides follow each other with room for the full chain of smaller pictures, also if the texture
has only one level (measured with 8 x 8 texels).
