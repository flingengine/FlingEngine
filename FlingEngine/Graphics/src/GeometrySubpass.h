#pragma once

#include "Shaders/Deferred/deferred.h"
#include "Subpass.h"

#include <map>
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
     * Lights the G-buffer with one full screen triangle (the Deferred shaders), then draws the meshes with a
     * transparent surface over it, from far to near. It owns the buffers of the lights, which both read
     * (Lighting/Scene.h).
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
        /** The sets with the lights for one transparent surface: its program's set 2, one for each frame slot */
        struct LightSets
        {
            std::shared_ptr<ShaderProgram> Program;
            VkDescriptorPool Pool = VK_NULL_HANDLE;
            std::vector<VkDescriptorSet> Sets;
        };

        /** Write the bindings of the lights that t_Program has in set t_SetIndex, for one frame slot */
        void WriteLights(const ShaderProgram& t_Program, VkDescriptorSet t_Set, uint32 t_SetIndex, size_t t_Slot) const;

        /** The set 2 of a transparent surface for this frame slot, made the first time */
        VkDescriptorSet LightSetFor(const std::shared_ptr<ShaderProgram>& t_Program, size_t t_Slot);

        void DrawTransparents(VkCommandBuffer t_Cmd);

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
        std::vector<std::unique_ptr<TypedBuffer<Shaders::Deferred::deferred::FlingCamera>>> m_CameraUboBuffers;
        std::vector<std::unique_ptr<TypedBuffer<Shaders::Deferred::deferred::ShadowData>>> m_ShadowUboBuffers;

        Shaders::Deferred::deferred::LightingData m_LightingUBO;

        /** By program. A reloaded surface has a new program, and gets new sets */
        std::map<const ShaderProgram*, LightSets> m_LightSets;
    };
} // namespace Fling
