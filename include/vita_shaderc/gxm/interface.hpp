// Attributes, varyings and built-in variables.
#pragma once

#include "vita_shaderc/spirv/module.hpp"

namespace vsc::gxm {

using spirv::Id;

struct Input {
    enum Kind : uint8_t { Location, VertexIndex, InstanceIndex, FragCoord, FrontFacing, PointCoord } kind = Location;
    int location = 0, components = 4; // up to the last one that is declared
    bool centroid = false, integer = false, is_signed = false;
    std::string name;
    Id variable[4] = {0, 0, 0, 0};    // per component, and the word in it
    int word[4] = {0, 0, 0, 0};
};

struct Output {
    enum Kind : uint8_t { Position, Location, PointSize, Clip, Color, Depth } kind = Location;
    int location = 0, components = 4;
    std::string name;
    Id variable[4] = {0, 0, 0, 0};
    int word[4] = {0, 0, 0, 0};
};

struct Interface {
    std::vector<Input> inputs;
    std::vector<Output> outputs;
};

constexpr int max_varyings = 10, max_attributes = 16;

Interface map_interface(const spirv::Module&);

} // namespace vsc::gxm
