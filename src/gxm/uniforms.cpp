#include "vita_shaderc/gxm/uniforms.hpp"

#include <algorithm>
#include <functional>

namespace vsc::gxm {

const Buffer* Uniforms::buffer(Id v) const {
    for (const Buffer& b : buffers) if (b.variable == v) return &b;
    return nullptr;
}
const Texture* Uniforms::texture(Id v) const {
    for (const Texture& t : textures) if (t.variable == v) return &t;
    return nullptr;
}

// The frontend puts uniforms outside of blocks into this one. A block of the
// shader may have the same name, but not this binding.
bool is_plain_uniforms(const spirv::Module& m, Id variable) {
    return m.name(m.pointee(variable)) == "defaultUniforms" && m.decoration(variable, spv::DecorationBinding, default_buffer) == default_buffer;
}

Uniforms map_uniforms(const spirv::Module& m) {
    using spirv::Type;
    Uniforms u;
    for (const spirv::Instruction& v : m.variables) {
        const auto storage = spv::StorageClass(v.ops.at(0));
        const Id type = m.pointee(v.id);
        const int set = m.decoration(v.id, spv::DecorationDescriptorSet, 0), binding = m.decoration(v.id, spv::DecorationBinding, 0);
        const std::string what = "'" + (m.name(v.id)[0] == '%' ? m.name(type) : m.name(v.id)) + "'";
        if (storage == spv::StorageClassUniformConstant) {
            const Type& t = m.type(type);
            if (t.kind == Type::Sampler) continue; // GXM keeps filters in the texture
            if (t.kind != Type::SampledImage && t.kind != Type::Image) throw Error("not supported: " + what + " is an array of textures");
            if (set) throw Error("texture " + what + ": only descriptor set 0 is possible");
            if (binding >= max_textures) throw Error("texture " + what + ": binding " + std::to_string(binding) + " is too high, there are 16 texture units");
            for (const Texture& o : u.textures) if (o.unit == binding) throw Error("the textures '" + o.name + "' and " + what + " have the same binding " + std::to_string(binding));
            const Type& image = t.kind == Type::Image ? t : m.type(t.element);
            u.textures.push_back({v.id, binding, image.dimension == int(spv::DimCube), m.name(v.id)});
            continue;
        }
        if (storage != spv::StorageClassUniform && storage != spv::StorageClassPushConstant) continue;
        if (m.has(type, spv::DecorationBufferBlock)) throw Error("not supported: " + what + " is a storage buffer");
        const Type& t = m.type(type);
        if (t.kind != Type::Struct) throw Error("not supported: " + what + " is an array of uniform blocks");
        const bool main = storage == spv::StorageClassPushConstant || is_plain_uniforms(m, v.id);
        Buffer b;
        b.variable = v.id;
        b.number = main ? default_buffer : binding;
        b.name = m.name(type);
        if (!main && set) throw Error("uniform block " + what + ": only descriptor set 0 is possible");
        if (!main && binding >= max_buffers) throw Error("uniform block " + what + ": binding " + std::to_string(binding) + " is too high, there are 14 uniform buffers");
        for (const Buffer& o : u.buffers)
            if (o.number == b.number) throw Error(main ? "push constants and plain uniforms cannot be used together" : "two uniform blocks have the binding " + std::to_string(binding));

        int end = 0; // in bytes
        std::function<void(Id, const std::string&, int, int, bool)> add = [&](Id id, const std::string& name, int offset, int matrix_stride, bool row_major) {
            const Type& e = m.type(id);
            auto leaf = [&](Id scalar, int components, int elements, int stride) {
                Uniform x;
                const Type& s = m.type(scalar);
                x.type = s.kind == Type::Int ? (s.is_signed ? Scalar::Int : Scalar::Uint) : Scalar::Float;
                x.name = name;
                x.word = offset / 4;
                x.buffer = b.number;
                // GXM derives the distance of the elements from their size: four
                // words for three and four components, else no gaps.
                const int natural = components == 3 ? 16 : 4 * components;
                x.components = elements > 1 && stride != natural ? 4 : components;
                x.elements = elements;
                if (elements > 1 && stride != natural && stride != 16) {
                    for (int k = 0; k < elements; ++k) {
                        Uniform y = x;
                        y.name = name + "[" + std::to_string(k) + "]";
                        y.word = (offset + k * stride) / 4;
                        y.components = components;
                        y.elements = 1;
                        u.members.push_back(y);
                    }
                } else u.members.push_back(x);
                end = std::max(end, offset + (elements - 1) * stride + 4 * components);
            };
            if (e.kind == Type::Struct) {
                for (size_t k = 0; k < e.members.size(); ++k) {
                    const auto n = m.member_names.find({id, uint32_t(k)});
                    const std::string part = n == m.member_names.end() ? "member" + std::to_string(k) : n->second;
                    if (part.rfind("/*", 0) == 0) continue; // glslang took a sampler out of the structure and left this
                    add(e.members[k], name.empty() ? part : name + "." + part, offset + m.member_decoration(id, uint32_t(k), spv::DecorationOffset, 0),
                        m.member_decoration(id, uint32_t(k), spv::DecorationMatrixStride, 0), m.member_decoration(id, uint32_t(k), spv::DecorationRowMajor, 0) != 0);
                }
            } else if (e.kind == Type::Matrix) {
                const int rows = m.type(e.element).count;
                leaf(m.type(e.element).element, row_major ? e.count : rows, row_major ? rows : e.count, matrix_stride);
            } else if (e.kind == Type::Array) {
                const int stride = m.decoration(id, spv::DecorationArrayStride, 0);
                const Type& x = m.type(e.element);
                if (!e.count) throw Error("not supported: '" + name + "' is an array without a size");
                if (x.kind == Type::Matrix && matrix_stride * (row_major ? m.type(x.element).count : x.count) == stride)
                    leaf(m.type(x.element).element, row_major ? x.count : m.type(x.element).count, e.count * (row_major ? m.type(x.element).count : x.count), matrix_stride);
                else if (x.kind == Type::Vector) leaf(x.element, x.count, e.count, stride);
                else if (x.kind == Type::Int || x.kind == Type::Float) leaf(e.element, 1, e.count, stride);
                else for (int k = 0; k < e.count; ++k) add(e.element, name + "[" + std::to_string(k) + "]", offset + k * stride, matrix_stride, row_major);
            } else if (e.kind == Type::Vector) leaf(e.element, e.count, 1, 0);
            else leaf(id, 1, 1, 0);
        };
        add(type, "", 0, 0, false);
        b.words = (end + 3) / 4;
        u.buffers.push_back(b);
    }
    return u;
}

} // namespace vsc::gxm
