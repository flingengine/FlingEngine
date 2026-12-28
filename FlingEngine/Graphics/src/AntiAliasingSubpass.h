#pragma once

#include "Shaders/PostProcess/fxaa.h"
#include "Subpass.h"

namespace Fling
{
    /**
     * Anti-aliasing as a post-process (FXAA, Assets/Shaders/PostProcess/fxaa.frag). See Skills/shaders.md.
     *
     * The scene pipeline draws into a color image that this pass owns, in a render pass that is compatible with the
     * global one. Then this pass draws one full screen triangle into the swap chain image, in the global render pass.
     * The editor UI draws after it, so its text stays sharp.
     *
     * The image is made when the first frame needs it, so a run with anti-aliasing off has none. It has no history:
     * the pixels of a frame come from that frame only.
     *
     * VulkanApp owns it, not a RenderPipeline, because it sits between two render passes.
     */
    class AntiAliasingSubpass : public Subpass
    {
    public:
        AntiAliasingSubpass(const LogicalDevice* t_Dev,
                            const Swapchain* t_Swap,
                            VkRenderPass t_GlobalRenderPass,
                            std::shared_ptr<ShaderProgram> t_Program);
        ~AntiAliasingSubpass() override;

        /**
         * The framebuffer that the scene draws into: this pass's color image and t_DepthView.
         *
         * @param t_SceneRenderPass Compatible with the global render pass. It leaves the color image in
         *                          COLOR_ATTACHMENT_OPTIMAL.
         */
        VkFramebuffer GetSceneFrameBuffer(VkRenderPass t_SceneRenderPass, VkImageView t_DepthView);

        /** Record, between the two render passes, that the fragment shader reads what the scene wrote. */
        void MakeSceneReadable(CommandBuffer& t_CmdBuf) const;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        const char* DebugName() const override { return "AntiAliasing"; }

        void CreateGraphicsPipeline() override;

        /** The device must be idle. The next frame makes the image again, at the new size. */
        void OnSwapchainResized() override;

    private:
        void DestroyTarget();

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;

        VkImage m_Image = VK_NULL_HANDLE;
        VkDeviceMemory m_Memory = VK_NULL_HANDLE;
        VkImageView m_View = VK_NULL_HANDLE;
        VkFramebuffer m_FrameBuffer = VK_NULL_HANDLE;
        VkSampler m_Sampler = VK_NULL_HANDLE;
        VkDescriptorSet m_Set = VK_NULL_HANDLE;
    };
} // namespace Fling
