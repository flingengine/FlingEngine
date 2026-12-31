#pragma once

#include "Shaders/Deferred/deferred.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class OffscreenSubpass;
    class SceneLighting;
    class Swapchain;

    /**
     * Lights the G-buffer: one full screen triangle in the render pass of the lit picture, over the sky. The result is
     * linear light (SceneTargets).
     */
    class GeometrySubpass : public Subpass
    {
    public:
        GeometrySubpass(const LogicalDevice* t_Dev,
                        const Swapchain* t_Swap,
                        const OffscreenSubpass* t_Offscreen,
                        const SceneLighting* t_Lighting,
                        std::shared_ptr<ShaderProgram> t_Program);

        ~GeometrySubpass() override;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        RenderStage Stage() const override { return RenderStage::Scene; }

        void CreateDescriptorSets() override;

        const char* DebugName() const override { return "Lighting"; }

        void CreateGraphicsPipeline() override;

        void OnSwapchainResized() override;

    private:
        /** Has the G-buffer. It draws before this pass */
        const OffscreenSubpass* m_Offscreen;

        const SceneLighting* m_Lighting;

        /** One for each frame slot */
        std::vector<VkDescriptorSet> m_DescriptorSets;
    };
} // namespace Fling
