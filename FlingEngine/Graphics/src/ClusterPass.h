#pragma once

#include "Buffer.h"
#include "ShaderBindings.h"
#include "Shaders/Lighting/cluster.h"
#include "Subpass.h"

#include <memory>
#include <vector>

namespace Fling
{
    class FirstPersonCamera;
    class OffscreenSubpass;

    /**
     * The point lights of a frame, and which of them can reach each cluster of the view (Lighting/Clusters.h). A
     * compute shader makes the lists, and the lighting reads only the list of its cluster. The picture is the same as
     * with every light for every pixel.
     */
    class ClusterPass : public Subpass
    {
    public:
        /** The depths of the first and the last slice */
        static constexpr float NearDepth = 0.5f;
        static constexpr float FarDepth = 200.0f;

        /** @param t_Offscreen  Has the lights of the emissive meshes. It must be before this pass */
        ClusterPass(const LogicalDevice* t_Dev,
                    const Swapchain* t_Swap,
                    const FirstPersonCamera* t_Cam,
                    const OffscreenSubpass* t_Offscreen,
                    std::shared_ptr<ShaderProgram> t_Program);
        ~ClusterPass() override;

        RenderStage Stage() const override { return RenderStage::Prepare; }
        const char* DebugName() const override { return "Light culling"; }

        void CreateGraphicsPipeline() override;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError) override;

        /** RunSettings::LightCulling, from the next frame on */
        void SetEnabled(const bool t_On) { m_Enabled = t_On; }
        bool IsEnabled() const { return m_Enabled; }

        /** The point lights of this frame. Made in Draw */
        uint32 GetLightCount() const { return m_LightCount; }

        const TypedBuffer<Shaders::Lighting::cluster::PointLight>& GetLights(const size_t t_Slot) const
        {
            return *m_Slots[t_Slot].Lights;
        }
        const TypedBuffer<uint32>& GetClusters() const { return *m_Clusters; }

    private:
        /** What the CPU writes each frame: one for each frame slot */
        struct PerSlot
        {
            std::unique_ptr<TypedBuffer<Shaders::Lighting::cluster::ClusterView>> View;
            std::unique_ptr<TypedBuffer<Shaders::Lighting::cluster::PointLight>> Lights;
            VkDescriptorSet Set = VK_NULL_HANDLE;
        };

        const FirstPersonCamera* m_Camera;
        const OffscreenSubpass* m_Offscreen;

        std::vector<PerSlot> m_Slots;
        /** The light lists. One buffer: each frame waits for the reads of the one before */
        std::unique_ptr<TypedBuffer<uint32>> m_Clusters;
        VkPipeline m_Pipeline = VK_NULL_HANDLE;
        RetireList<VkPipeline> m_RetiredPipelines;
        uint32 m_LightCount = 0;
        bool m_Enabled = true;
    };
} // namespace Fling
