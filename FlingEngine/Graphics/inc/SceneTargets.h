#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"

namespace Fling
{
    class LogicalDevice;

    /**
     * The image between the G-buffer and the screen: the lit picture, in linear light, in floats. The sky and the
     * lighting draw into it, TonemapPass reads it. Its render pass can test against the depth of the G-buffer, which it
     * does not write.
     */
    class SceneTargets
    {
    public:
        static constexpr VkFormat SceneFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

        SceneTargets(const LogicalDevice* t_Device, VkFormat t_DepthFormat);
        ~SceneTargets();
        SceneTargets(const SceneTargets&) = delete;
        SceneTargets& operator=(const SceneTargets&) = delete;

        /** Make the image and frame buffer for the G-buffer of this size. The device must be idle. */
        void Resize(VkExtent2D t_Size, VkImageView t_Depth);

        VkRenderPass GetScenePass() const { return m_Pass; }

        /** Start the render pass of the lit picture, with the viewport and scissor of the whole image */
        void BeginScene(VkCommandBuffer t_Cmd) const;

        VkImageView GetSceneView() const { return m_SceneImage.View; }
        VkSampler GetSampler() const { return m_Sampler; }
        VkExtent2D GetSize() const { return m_Size; }

    private:
        struct Image
        {
            VkImage Handle = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            VkImageView View = VK_NULL_HANDLE;
        };

        void DestroyImages();
        void MakePass();

        const LogicalDevice* m_Device;
        VkFormat m_DepthFormat;
        VkExtent2D m_Size{0, 0};
        Image m_SceneImage;
        VkRenderPass m_Pass = VK_NULL_HANDLE;
        VkFramebuffer m_Frame = VK_NULL_HANDLE;
        VkSampler m_Sampler = VK_NULL_HANDLE;
    };
} // namespace Fling
