// Places and values in the header of a GXP file (version 1.5). Offsets in the
// file count from the field that holds them.
#pragma once

#include <cstddef>
#include <cstdint>

namespace vsc::gxp {

constexpr uint32_t magic = 0x00505847, version = 0x03000501;

enum Field : size_t {
    Magic = 0x00, Version = 0x04, Size = 0x08, Flags = 0x14, BufferFlags = 0x18, TextureFlags = 0x1c,
    ParameterCount = 0x24, Parameters = 0x28, Varyings = 0x2c,
    PrimaryAttributes = 0x30, SecondaryAttributes = 0x32, Temporaries = 0x34, Phases = 0x3a,
    PrimaryCount = 0x3c, PrimaryCode = 0x40, SecondaryCount = 0x44, SecondaryCode = 0x48, SecondaryEnd = 0x4c,
    DataWords = 0x5c, DefaultWords = 0x64, LiteralBuffer = 0x68, CompilerVersion = 0x6c,
    LiteralCount = 0x70, Literals = 0x74, BufferCount = 0x78, Buffers = 0x7c, SamplerCount = 0x80, Samplers = 0x84,
    Unused8c = 0x8c, ContainerCount = 0x90, Containers = 0x94, TextureQuery = 0x98, HeaderSize = 0x9c
};

enum ProgramFlag : uint32_t {
    Fragment = 0x1, Branches = 0x2, Discards = 0x8, WritesDepth = 0x10, UsesPointCoord = 0x20,
    ReadsTextures = 0x800, ReadsInputs = 0x1000, UsesVertexIndex = 0x20000, UsesInstanceIndex = 0x40000,
    AlwaysVertex = 0x190000, AlwaysFragment = 0x180000
};

enum Category : uint32_t { Attribute = 0, UniformValue = 1, SamplerValue = 2, UniformBuffer = 4 };
enum ValueType : uint32_t { F32 = 0, F16 = 1, U32 = 3, S32 = 4, Aggregate = 9 };

constexpr size_t parameter_size = 16;
constexpr uint32_t data_container = 19;

} // namespace vsc::gxp
