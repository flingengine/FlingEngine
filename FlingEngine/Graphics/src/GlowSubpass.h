#pragma once

#include "ShaderBindings.h"
#include "Shaders/Glow/glow_down.h"
#include "Shaders/Glow/glow_up.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class ForwardPass;
    class OffscreenSubpass;

    /**
     * The glow (bloom) around emissive surfaces and particles: the light that they give by themselves spreads over
     * the pixels around them. See Skills/shaders.md.
     *
     * Two compute shaders blur the emissive image of the G-buffer: down to ever smaller images, then up again, adding
     * them. The tone map pass (TonemapPass) adds the result to the lit picture, in linear light.
     *
     * A frame with nothing emissive, or with VulkanApp::SetGlowStrength(0), records nothing.
     */
    class GlowSubpass : public Subpass
    {
    public:
        /**
         * @param t_Offscreen  Has the emissive image. It must be before this pass in the pipeline.
         * @param t_Forward    Adds the light of the particles to the emissive image. It must be before this pass too
         * @param t_Program    The compute program that makes the smaller images
         */
        GlowSubpass(const LogicalDevice* t_Dev,
                    const Swapchain* t_Swap,
                    const OffscreenSubpass* t_Offscreen,
                    const ForwardPass* t_Forward,
                    std::shared_ptr<ShaderProgram> t_Program);
        ~GlowSubpass() override;

        /** The blurred light. In the layout GENERAL */
        SampledRef GetResult() const { return SampledRef(m_Sampler, m_Levels[0], VK_IMAGE_LAYOUT_GENERAL); }

        /** What the result is multiplied by in this frame: 0 when there is no glow */
        float GetScale() const { return m_Scale; }

        RenderStage Stage() const override { return RenderStage::Post; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        const char* DebugName() const override { return "Glow"; }

        void CreateGraphicsPipeline() override;
        void CreateDescriptorSets() override;
        void OnSwapchainResized() override;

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

        const OffscreenSubpass* m_Offscreen;
        const ForwardPass* m_Forward;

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

        /** @see GetScale */
        float m_Scale = 0.0f;
    };
} // namespace Fling
