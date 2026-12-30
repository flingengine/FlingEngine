#pragma once

#include "Shaders/Deferred/deferred.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class FrameBuffer;
    class OffscreenSubpass;
    class Swapchain;
    class FirstPersonCamera;

    /**
     * The geometry subpass is in charge of sending the geometry portion of
     *			the Deferred pipeline to the GPU. This includes frame buffer attachments for
     *			albedo, normals, and depth as well some actual mesh data via a Uniform buffer
     *			Uses the Deferred shaders
     */
    class GeometrySubpass : public Subpass
    {
    public:
        GeometrySubpass(const LogicalDevice* t_Dev,
                        const Swapchain* t_Swap,
                        VkRenderPass t_ScenePass,
                        FirstPersonCamera* t_Cam,
                        const OffscreenSubpass* t_Offscreen,
                        std::shared_ptr<ShaderProgram> t_Program);

        virtual ~GeometrySubpass();

        RenderStage Stage() const override { return RenderStage::Scene; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateDescriptorSets() override;

        const char* DebugName() const override { return "Lighting"; }

        void CreateGraphicsPipeline() override;

        virtual void OnSwapchainResized() override final;

    private:
        void UpdateShadowUBO(uint32 t_ActiveFrame);

        void UpdateLightingUBO(const RenderSnapshot& t_Snapshot, uint32 t_ActiveFrame);

        VkRenderPass m_ScenePass = VK_NULL_HANDLE;

        const FirstPersonCamera* m_Camera;

        /** Has the lights of the emissive meshes. It draws before this pass. */
        const OffscreenSubpass* m_Offscreen = nullptr;

        /** The offscreen frame buffer that has the G Buffer attachments */
        FrameBuffer* m_OffscreenFrameBuf = nullptr;

        // Descriptor sets and Uniform buffers -- one per swap image
        std::vector<VkDescriptorSet> m_DescriptorSets;
        std::vector<std::unique_ptr<TypedBuffer<Shaders::Deferred::deferred::LightingData>>> m_LightingUboBuffers;
        std::vector<std::unique_ptr<TypedBuffer<Shaders::Deferred::deferred::UBO>>> m_CameraUboBuffers;
        std::vector<std::unique_ptr<TypedBuffer<Shaders::Deferred::deferred::ShadowData>>> m_ShadowUboBuffers;

        Shaders::Deferred::deferred::LightingData m_LightingUBO;
    };
} // namespace Fling
