#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"

namespace Fling
{
    class LogicalDevice;

    /**
     * The images between the G-buffer and the screen, and their render passes:
     *
     *  - scene: linear light in floats. The sky, the lighting and what is transparent draw into it, tested against
     *    the depth of the G-buffer, which they do not write.
     *  - emissive: the G-buffer image again, for the particles that glow.
     *  - display: the tone mapped picture, which FXAA reads.
     */
    class SceneTargets
    {
    public:
        static constexpr VkFormat SceneFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        static constexpr VkFormat DisplayFormat = VK_FORMAT_R8G8B8A8_UNORM;

        SceneTargets(const LogicalDevice* t_Device, VkFormat t_DepthFormat, VkFormat t_EmissiveFormat);
        ~SceneTargets();
        SceneTargets(const SceneTargets&) = delete;
        SceneTargets& operator=(const SceneTargets&) = delete;

        /** Make the images and frame buffers for the G-buffer of this size. The device must be idle. */
        void Resize(VkExtent2D t_Size, VkImageView t_Depth, VkImageView t_Emissive);

        VkRenderPass GetScenePass() const { return m_Scene.Pass; }
        VkRenderPass GetEmissivePass() const { return m_Emissive.Pass; }
        VkRenderPass GetDisplayPass() const { return m_Display.Pass; }

        void BeginScene(VkCommandBuffer t_Cmd) const { Begin(t_Cmd, m_Scene); }
        void BeginEmissive(VkCommandBuffer t_Cmd) const { Begin(t_Cmd, m_Emissive); }
        void BeginDisplay(VkCommandBuffer t_Cmd) const { Begin(t_Cmd, m_Display); }

        VkImageView GetSceneView() const { return m_SceneImage.View; }
        VkImageView GetDisplayView() const { return m_DisplayImage.View; }
        VkSampler GetSampler() const { return m_Sampler; }
        VkExtent2D GetSize() const { return m_Size; }

    private:
        struct Image
        {
            VkImage Handle = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            VkImageView View = VK_NULL_HANDLE;
        };

        struct Target
        {
            VkRenderPass Pass = VK_NULL_HANDLE;
            VkFramebuffer Frame = VK_NULL_HANDLE;
        };

        Image MakeImage(VkFormat t_Format) const;
        void DestroyImages();
        void Begin(VkCommandBuffer t_Cmd, const Target& t_Target) const;
        VkRenderPass MakePass(VkFormat t_Color, VkAttachmentLoadOp t_Load, VkImageLayout t_Before, bool t_Depth) const;

        const LogicalDevice* m_Device;
        VkFormat m_DepthFormat;
        VkExtent2D m_Size{0, 0};
        Image m_SceneImage;
        Image m_DisplayImage;
        Target m_Scene;
        Target m_Emissive;
        Target m_Display;
        VkSampler m_Sampler = VK_NULL_HANDLE;
    };
} // namespace Fling
