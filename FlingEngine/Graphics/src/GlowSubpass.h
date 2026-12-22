#pragma once

#include "Shaders/Glow/composite.h"
#include "Shaders/Glow/glow_down.h"
#include "Shaders/Glow/glow_up.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class FirstPersonCamera;
    class OffscreenSubpass;

    /**
     * The glow (bloom) around emissive surfaces: the light that a surface gives as SurfaceOutput.Emissive spreads over
     * the pixels around it. See Skills/shaders.md.
     *
     * Two compute shaders blur the emissive image of the G-buffer: down to ever smaller images, then up again, adding
     * them. That is recorded in a command buffer of its own, which runs after the G-buffer and before the frame. Then
     * one full screen triangle puts the result over the lit picture.
     *
     * A frame with no emissive surface, or with VulkanApp::SetGlowStrength(0), records nothing.
     */
    class GlowSubpass : public Subpass
    {
    public:
        /** @param t_Offscreen  Has the emissive image. It must be before this pass in the pipeline. */
        GlowSubpass(const LogicalDevice* t_Dev,
                    const Swapchain* t_Swap,
                    VkRenderPass t_GlobalRenderPass,
                    const FirstPersonCamera* t_Cam,
                    OffscreenSubpass* t_Offscreen,
                    std::shared_ptr<ShaderProgram> t_Program);
        ~GlowSubpass() override;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        const char* DebugName() const override { return "Glow"; }

        void CreateGraphicsPipeline() override;
        void CreateDescriptorSets() override;
        void OnSwapchainResized() override;

        void GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                       std::vector<VkSemaphore>& t_Deps,
                                       uint32 t_ActiveFrameIndex,
                                       uint32 t_CurrentFrameInFlight) override;

        void GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const override;
        bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError) override;

    private:
        /** One of the two compute shaders, with a descriptor set for each image that it writes */
        struct Step
        {
            std::shared_ptr<ShaderProgram> Program;
            VkPipeline Pipeline = VK_NULL_HANDLE;
            VkDescriptorPool Pool = VK_NULL_HANDLE;
            std::vector<VkDescriptorSet> Sets;
        };

        void MakeStep(Step& t_Step, const ProgramDesc& t_Desc) const;
        void CreateImages();
        void DestroyImages();
        void RecordBlur(CommandBuffer& t_CmdBuf) const;
        void Dispatch(VkCommandBuffer t_Cmd, const Step& t_Step, size_t t_Level) const;

        VkRenderPass m_GlobalRenderPass;
        const FirstPersonCamera* m_Camera;
        OffscreenSubpass* m_Offscreen;

        Step m_Down;
        Step m_Up;
        RetireList<VkPipeline> m_RetiredPipelines;
        /** False when the compute shaders did not load: there is then no glow */
        bool m_Supported = false;

        /** One image with a level for each size, from half of the picture down. Always in the layout GENERAL. */
        VkImage m_Image = VK_NULL_HANDLE;
        VkDeviceMemory m_Memory = VK_NULL_HANDLE;
        std::vector<VkImageView> m_Levels;
        std::vector<VkExtent2D> m_Sizes;
        VkSampler m_Sampler = VK_NULL_HANDLE;

        VkDescriptorSet m_Set = VK_NULL_HANDLE;

        VkCommandPool m_CommandPool = VK_NULL_HANDLE;
        /** One for each frame slot */
        std::vector<std::unique_ptr<CommandBuffer>> m_BlurCmdBufs;
        /** True when this frame recorded its blur */
        bool m_Recorded = false;
    };
} // namespace Fling
