#pragma once

#include "FrameSync.h"
#include "Shaders/PostProcess/fxaa.h"
#include "Subpass.h"

namespace Fling
{
    /**
     * Anti-aliasing as a post-process (FXAA, Assets/Shaders/PostProcess/fxaa.frag). See Skills/shaders.md.
     *
     * In each frame: PrepareFrame gives the framebuffer that the scene draws into, a color image that this pass owns.
     * After the scene, Resolve draws that image into the swap chain image with one full screen triangle. What draws
     * after Resolve, the editor UI, stays sharp.
     *
     * The image exists only while anti-aliasing is on. There is no history: the pixels of a frame come from that
     * frame only.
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
         * Call once in each frame, before the scene is recorded. It makes the color image when anti-aliasing is
         * turned on, and frees it when the frames that used it are done after it is turned off.
         *
         * @param t_Enabled         Whether this frame has anti-aliasing
         * @param t_SceneRenderPass Compatible with the global render pass. It leaves the color image in
         *                          COLOR_ATTACHMENT_OPTIMAL.
         * @param t_DepthView       The depth attachment of the scene
         * @return The framebuffer for the scene, or VK_NULL_HANDLE when t_Enabled is false: the scene then draws
         *         into the swap chain image, and Resolve must not be called.
         */
        VkFramebuffer PrepareFrame(bool t_Enabled, VkRenderPass t_SceneRenderPass, VkImageView t_DepthView);

        /**
         * End the render pass of the scene, begin t_ScreenPass, and draw the smoothed scene into it. t_ScreenPass
         * stays open, for what draws over the scene.
         */
        void Resolve(CommandBuffer& t_CmdBuf, const VkRenderPassBeginInfo& t_ScreenPass);

        /** The full screen triangle only, which Resolve records */
        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        const char* DebugName() const override { return "AntiAliasing"; }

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

        void CreateTarget(VkRenderPass t_SceneRenderPass, VkImageView t_DepthView);
        void Destroy(const Target& t_Target) const;
        /** Destroy the current target and the retired ones. The device must be idle. */
        void DestroyAll();
        void MakeSceneReadable(VkCommandBuffer t_Cmd) const;
        void DrawTriangle(VkCommandBuffer t_Cmd) const;

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;

        Target m_Target;
        RetireList<Target> m_Retired;
        VkSampler m_Sampler = VK_NULL_HANDLE;
    };
} // namespace Fling
