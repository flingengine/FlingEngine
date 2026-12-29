#pragma once

#include "FrameSync.h"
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
     * The image is made when the first frame needs it, and freed when anti-aliasing is turned off. It has no history:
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

        /**
         * For a frame without anti-aliasing: retire the color image, its framebuffer and its descriptor set. They are
         * freed by a later call, when the frames that used them are done. Call it for each such frame.
         */
        void ReleaseTarget();

        void CreateGraphicsPipeline() override;

        /** The device must be idle. The next frame makes the image again, at the new size. */
        void OnSwapchainResized() override;

    private:
        /** What one size of the color image needs */
        struct Target
        {
            VkImage Image = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            VkImageView View = VK_NULL_HANDLE;
            VkFramebuffer FrameBuffer = VK_NULL_HANDLE;
            /** A pool for each target: a set that a frame in flight uses must not be written again */
            VkDescriptorPool Pool = VK_NULL_HANDLE;
            VkDescriptorSet Set = VK_NULL_HANDLE;
        };

        void Destroy(const Target& t_Target) const;
        void FreeRetired();

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;

        Target m_Target;
        RetireList<Target> m_Retired;
        VkSampler m_Sampler = VK_NULL_HANDLE;
    };
} // namespace Fling
