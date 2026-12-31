#pragma once

#include "Shaders/skybox/skybox.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class Cubemap;
    class FirstPersonCamera;
    class LogicalDevice;
    class Swapchain;

    /**
     * Draws a cube map behind the scene. It draws one full screen triangle with no depth test
     * in the global render pass, before the deferred composite. The composite discards pixels
     * that have no geometry, so the sky shows through there.
     *
     * @see GeometrySubpass
     */
    class SkyboxSubpass : public Subpass
    {
    public:
        SkyboxSubpass(const LogicalDevice* t_Dev,
                      const Swapchain* t_Swap,
                      VkRenderPass t_ScenePass,
                      FirstPersonCamera* t_Cam,
                      std::shared_ptr<Cubemap> t_Cubemap,
                      std::shared_ptr<ShaderProgram> t_Program);

        virtual ~SkyboxSubpass();

        RenderStage Stage() const override { return RenderStage::Scene; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateDescriptorSets() override;

        const char* DebugName() const override { return "Sky"; }

        void CreateGraphicsPipeline() override;

        void OnSwapchainResized() override;

    private:
        VkRenderPass m_ScenePass = VK_NULL_HANDLE;

        const FirstPersonCamera* m_Camera = nullptr;

        std::shared_ptr<Cubemap> m_Cubemap;

        /** One UBO for each frame slot */
        std::vector<std::unique_ptr<TypedBuffer<Shaders::skybox::skybox::UBO>>> m_UboBuffers;

        std::vector<VkDescriptorSet> m_DescriptorSets;
    };
} // namespace Fling
