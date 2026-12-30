#pragma once

#include "ShaderBindings.h"
#include "Shaders/Particles/particle.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class FirstPersonCamera;
    class OffscreenSubpass;
    class GeometrySubpass;
    struct TransparentDraw;

    /**
     * What is transparent: the meshes with a transparent surface and the particles, drawn over the lit picture from
     * far to near. They are tested against the depth of the opaque meshes and write none.
     */
    class ForwardPass : public Subpass
    {
    public:
        /** @param t_Program  Particles/particle */
        ForwardPass(const LogicalDevice* t_Dev,
                    const Swapchain* t_Swap,
                    const FirstPersonCamera* t_Cam,
                    const OffscreenSubpass* t_Offscreen,
                    GeometrySubpass* t_Lighting,
                    std::shared_ptr<ShaderProgram> t_Program);
        ~ForwardPass() override;

        RenderStage Stage() const override { return RenderStage::Scene; }
        const char* DebugName() const override { return "Transparent"; }

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateGraphicsPipeline() override;
        void CreateDescriptorSets() override;
        void OnSwapchainResized() override;
        bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError) override;

        /** True when a particle of this frame gives light by itself */
        bool HasGlow() const { return m_HasGlow; }

        /** Add the light of the particles to the emissive image, outside a render pass */
        void RecordGlow(VkCommandBuffer t_Cmd) const;

    private:
        /** What the CPU writes each frame: one for each frame slot */
        struct PerSlot
        {
            std::unique_ptr<TypedBuffer<Shaders::Particles::particle::Particle>> Particles;
            std::unique_ptr<TypedBuffer<Shaders::Particles::particle::View>> View;
            size_t Capacity = 0;
            VkDescriptorSet Set = VK_NULL_HANDLE;
        };

        void WriteSet(PerSlot& t_Slot) const;
        void DrawParticles(VkCommandBuffer t_Cmd,
                           const GraphicsPipeline& t_Pipeline,
                           uint32 t_First,
                           uint32 t_Count,
                           bool t_GlowOnly) const;

        const FirstPersonCamera* m_Camera;
        const OffscreenSubpass* m_Offscreen;
        GeometrySubpass* m_Lighting;

        std::vector<PerSlot> m_Slots;
        /** The particles into the emissive image */
        std::unique_ptr<GraphicsPipeline> m_GlowPipeline;
        uint32 m_Count = 0;
        bool m_HasGlow = false;
    };
} // namespace Fling
