#pragma once

#include "Shaders/Post/tonemap.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class FirstPersonCamera;
    class GlowSubpass;
    class OffscreenSubpass;

    /** Makes the display color from the lit picture: adds the glow, exposes, tone maps and encodes with the gamma */
    class TonemapPass : public Subpass
    {
    public:
        TonemapPass(const LogicalDevice* t_Dev,
                    const Swapchain* t_Swap,
                    const FirstPersonCamera* t_Cam,
                    const OffscreenSubpass* t_Offscreen,
                    const GlowSubpass* t_Glow,
                    std::shared_ptr<ShaderProgram> t_Program);

        const char* DebugName() const override { return "Tonemap"; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateGraphicsPipeline() override;
        void CreateDescriptorSets() override;
        void OnSwapchainResized() override;

    private:
        const FirstPersonCamera* m_Camera;
        const OffscreenSubpass* m_Offscreen;
        const GlowSubpass* m_Glow;
        VkDescriptorSet m_Set = VK_NULL_HANDLE;
    };
} // namespace Fling
