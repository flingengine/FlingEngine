#pragma once

#include "Buffer.h"
#include "File.h"
#include "FlingTypes.h"
#include "FlingVulkan.h"
#include "Logger.h"
#include "Texture.h"

#include <memory>
#include <vector>

#define VK_CHECK_RESULT(f)                                                                                             \
    {                                                                                                                  \
        VkResult res = (f);                                                                                            \
        if (res != VK_SUCCESS)                                                                                         \
        {                                                                                                              \
            F_LOG_ERROR("VkResult is {} in {} at line {}", static_cast<int>(res), __FILE__, __LINE__);                 \
            assert(res == VK_SUCCESS);                                                                                 \
        }                                                                                                              \
    }

namespace Fling
{
    namespace GraphicsHelpers
    {
        /**
         * Find a suitable memory type for use on the current device
         *
         * @param t_Filter   Type of memory types that are suitable for this application
         * @param t_Props    Memory properties
         *
         * @return The
         */
        uint32 FindMemoryType(VkPhysicalDevice t_PhysicalDevice, uint32 t_Filter, VkMemoryPropertyFlags t_Props);

        void CreateBuffer(VkDevice t_Device,
                          VkPhysicalDevice t_PhysicalDevice,
                          VkDeviceSize t_Size,
                          VkBufferUsageFlags t_Usage,
                          VkMemoryPropertyFlags t_Properties,
                          VkBuffer& t_Buffer,
                          VkDeviceMemory& t_BuffMemory);

        VkCommandBuffer BeginSingleTimeCommands();

        void EndSingleTimeCommands(VkCommandBuffer t_CommandBuffer);

        void CreateVkImage(VkDevice t_Dev,
                           uint32 t_Width,
                           uint32 t_Height,
                           VkFormat t_Format,
                           VkImageTiling t_Tiling,
                           VkImageUsageFlags t_Useage,
                           VkMemoryPropertyFlags t_Props,
                           VkImage& t_Image,
                           VkDeviceMemory& t_Memory,
                           VkSampleCountFlagBits t_NumSamples = VK_SAMPLE_COUNT_1_BIT);

        VkSemaphore CreateSemaphore(VkDevice t_Dev);

        void CreateVkImage(VkDevice t_Dev,
                           uint32 t_Width,
                           uint32 t_Height,
                           uint32 t_MipLevels,
                           uint32 t_Depth,
                           uint32 t_ArrayLayers,
                           VkFormat t_Format,
                           VkImageTiling t_Tiling,
                           VkImageUsageFlags t_Useage,
                           VkMemoryPropertyFlags t_Props,
                           VkImageCreateFlags t_flags,
                           VkImage& t_Image,
                           VkDeviceMemory& t_Memory,
                           VkSampleCountFlagBits t_NumSamples = VK_SAMPLE_COUNT_1_BIT);

        void CreateVkSampler(VkFilter t_magFilter,
                             VkFilter t_minFilter,
                             VkSamplerMipmapMode t_mipmapMode,
                             VkSamplerAddressMode t_addressModeU,
                             VkSamplerAddressMode t_addressModeV,
                             VkSamplerAddressMode t_addressModeM,
                             VkBorderColor t_borderColor,
                             VkSampler& t_sampler);

        void SetImageLayout(VkCommandBuffer t_cmdbuffer,
                            VkImage t_image,
                            VkImageAspectFlags t_aspectMask,
                            VkImageLayout t_oldImageLayout,
                            VkImageLayout t_newImageLayout,
                            VkPipelineStageFlags t_srcStageMask,
                            VkPipelineStageFlags t_dstStageMask);

        void SetImageLayout(VkCommandBuffer t_cmdbuffer,
                            VkImage t_image,
                            VkImageLayout t_oldImageLayout,
                            VkImageLayout t_newImageLayout,
                            VkImageSubresourceRange t_subresourceRange,
                            VkPipelineStageFlags t_srcStageMask,
                            VkPipelineStageFlags t_dstStageMask);

        void CreateCommandPool(VkCommandPool* t_commandPool, VkCommandPoolCreateFlags t_flags);

        void CreateCommandBuffers(VkCommandBuffer* t_commandBuffer,
                                  uint32 t_commandBufferCount,
                                  VkCommandPool& t_commandPool);

        /**
         * Create a an image view for Vulkan with the given format
         */
        VkImageView
        CreateVkImageView(VkImage t_Image, VkFormat t_Format, VkImageAspectFlags t_AspectFalgs, uint32 t_MipLevels = 1);

        VkFormat FindSupportedFormat(const std::vector<VkFormat>& t_Candidates,
                                     VkImageTiling t_Tiling,
                                     VkFormatFeatureFlags t_Features);

        void TransitionImageLayout(VkImage t_Image,
                                   VkFormat t_Format,
                                   VkImageLayout t_oldLayout,
                                   VkImageLayout t_NewLayout,
                                   uint32 t_MipLevels = 1);

        /**
         * Returns true if the given format has a stencil component
         */
        bool HasStencilComponent(VkFormat t_format);

    } // namespace GraphicsHelpers

    // Some helpers for Vulkan initialization
    // Grabbed these from https://github.com/SaschaWillems/Vulkan/tree/master/examples/dynamicuniformbuffer
    namespace Initializers
    {
        VkMappedMemoryRange MappedMemoryRange();

        VkMemoryAllocateInfo MemoryAllocateInfo();

        inline VkRenderPassBeginInfo RenderPassBeginInfo()
        {
            VkRenderPassBeginInfo renderPassBeginInfo{};
            renderPassBeginInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            return renderPassBeginInfo;
        }

        VkSamplerCreateInfo SamplerCreateInfo();

        VkImageViewCreateInfo ImageViewCreateInfo();

        VkViewport Viewport(float t_width, float t_height, float t_minDepth, float t_maxDepth);

        VkRect2D Rect2D(int32 width, int32 height, int32 offsetX, int32 offsetY);
    } // namespace Initializers

} // namespace Fling
