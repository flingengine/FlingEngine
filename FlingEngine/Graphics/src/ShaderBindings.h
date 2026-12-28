#pragma once

#include "Buffer.h"
#include "FlingIntegers.h"
#include "FlingVulkan.h"

#include <span>
#include <vector>

namespace Fling
{
    /**
     * What a generated Bindings struct holds (Shaders/<program>.h). None of these types has a default constructor,
     * so a Bindings with a field that is not set does not compile.
     */

    /** A buffer that holds Ts: a block of a shader, or an array of its elements */
    template <typename T>
    class TypedBuffer final : public Buffer
    {
    public:
        /** Make a buffer of t_Count Ts. t_Data, if not null, is that many Ts. */
        TypedBuffer(const size_t t_Count,
                    const VkBufferUsageFlags t_Usage,
                    const VkMemoryPropertyFlags t_Properties,
                    const T* t_Data = nullptr)
            : Buffer(sizeof(T) * t_Count, t_Usage, t_Properties, t_Data)
        {
        }

        /** The mapped memory. Only after MapMemory. */
        T* Mapped() const { return static_cast<T*>(m_MappedMem); }
    };

    /** A texture with its sampler, and the layout that it has when the shader reads it */
    struct SampledRef
    {
        SampledRef(const VkSampler t_Sampler,
                   const VkImageView t_View,
                   const VkImageLayout t_Layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            : Info{t_Sampler, t_View, t_Layout}
        {
        }

        explicit SampledRef(const VkDescriptorImageInfo& t_Info) : Info(t_Info) {}

        VkDescriptorImageInfo Info;
    };

    /** An image that a shader reads and writes with no sampler */
    struct StorageImageRef
    {
        explicit StorageImageRef(const VkImageView t_View, const VkImageLayout t_Layout = VK_IMAGE_LAYOUT_GENERAL)
            : Info{VK_NULL_HANDLE, t_View, t_Layout}
        {
        }

        VkDescriptorImageInfo Info;
    };

    /** One T that a shader reads */
    template <typename T>
    struct UniformRef
    {
        UniformRef(const TypedBuffer<T>& t_Buffer) : Info{t_Buffer.GetVkBuffer(), 0, sizeof(T)} {}

        VkDescriptorBufferInfo Info;
    };

    /** Any number of Ts that a shader reads or writes: the whole buffer */
    template <typename T>
    struct StorageRef
    {
        StorageRef(const TypedBuffer<T>& t_Buffer) : Info{t_Buffer.GetVkBuffer(), 0, VK_WHOLE_SIZE} {}

        VkDescriptorBufferInfo Info;
    };

    /** The number of a binding, and the type that it takes */
    template <typename Ref>
    struct BindingId
    {
        uint32 Binding;
    };

    /** Collects the writes to one descriptor set and does them together */
    class DescriptorWriter
    {
    public:
        void Add(const uint32 t_Binding, const SampledRef& t_Ref)
        {
            m_Items.push_back({t_Binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, t_Ref.Info, {}});
        }

        void Add(const uint32 t_Binding, const StorageImageRef& t_Ref)
        {
            m_Items.push_back({t_Binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, t_Ref.Info, {}});
        }

        template <typename T>
        void Add(const uint32 t_Binding, const UniformRef<T>& t_Ref)
        {
            AddUniform(t_Binding, t_Ref.Info);
        }

        template <typename T>
        void Add(const uint32 t_Binding, const StorageRef<T>& t_Ref)
        {
            m_Items.push_back({t_Binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, {}, t_Ref.Info});
        }

        /** A uniform buffer whose struct is known only at run time (the parameters of a material) */
        void AddUniform(const uint32 t_Binding, const VkDescriptorBufferInfo& t_Info)
        {
            m_Items.push_back({t_Binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, {}, t_Info});
        }

        /** Write everything that was added into t_Set. No frame in flight may use the set. */
        void Flush(VkDevice t_Device, VkDescriptorSet t_Set) const;

    private:
        struct Item
        {
            uint32 Binding;
            VkDescriptorType Type;
            VkDescriptorImageInfo Image;
            VkDescriptorBufferInfo Buffer;
        };

        std::vector<Item> m_Items;
    };
} // namespace Fling
