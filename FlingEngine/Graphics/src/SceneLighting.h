#pragma once

#include "Buffer.h"
#include "ShaderBindings.h"
#include "Shaders/Lighting/cluster.h"
#include "ShadowSetup.h"
#include "SphericalHarmonics.h"
#include "Subpass.h"

#include <map>
#include <memory>
#include <vector>

namespace Fling
{
    class Cubemap;
    class FirstPersonCamera;
    class OffscreenSubpass;

    /**
     * What lights a frame (Lighting/Scene.h): the lights, their clusters, the shadow maps and the light of the sky.
     * The pass fills the buffers, sorts the point lights into clusters with a compute shader, and gives each program
     * that lights surfaces the descriptors for it.
     */
    class SceneLighting : public Subpass
    {
    public:
        /**
         * @param t_Offscreen  Has the shadow maps and the lights of the emissive meshes. It must be before this pass
         * @param t_Sky        The skybox. Null: the light of the sky is RenderSettings::AmbientColor
         */
        SceneLighting(const LogicalDevice* t_Dev,
                      const Swapchain* t_Swap,
                      const FirstPersonCamera* t_Cam,
                      const OffscreenSubpass* t_Offscreen,
                      const Cubemap* t_Sky,
                      std::shared_ptr<ShaderProgram> t_Program);
        ~SceneLighting() override;

        RenderStage Stage() const override { return RenderStage::Prepare; }
        const char* DebugName() const override { return "Lights"; }

        void CreateGraphicsPipeline() override;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError) override;

        /** Write the bindings of the lights that t_Program has in set t_SetIndex, for one frame slot */
        void Write(const ShaderProgram& t_Program, VkDescriptorSet t_Set, uint32 t_SetIndex, size_t t_Slot) const;

        /**
         * The set t_SetIndex of t_Program for one frame slot, made the first time. For programs that have only
         * the lights in that set.
         */
        VkDescriptorSet SetFor(const std::shared_ptr<ShaderProgram>& t_Program, uint32 t_SetIndex, size_t t_Slot);

    private:
        /** What the CPU writes each frame: one for each frame slot */
        struct PerSlot
        {
            std::unique_ptr<TypedBuffer<Shaders::Lighting::cluster::SceneData>> Scene;
            std::unique_ptr<TypedBuffer<Shaders::Lighting::cluster::PointLight>> Lights;
        };

        /** The sets of one program, with their pool */
        struct ProgramSets
        {
            std::shared_ptr<ShaderProgram> Program;
            VkDescriptorPool Pool = VK_NULL_HANDLE;
            std::vector<VkDescriptorSet> Sets;
        };

        struct Image
        {
            VkImage Handle = VK_NULL_HANDLE;
            VkDeviceMemory Memory = VK_NULL_HANDLE;
            VkImageView View = VK_NULL_HANDLE;
        };

        /** Make the reflection map from the sky, and the table of the split sum (Ibl/) */
        void BuildSkyLight(const Cubemap* t_Sky);

        const FirstPersonCamera* m_Camera;
        const OffscreenSubpass* m_Offscreen;
        SphericalHarmonics m_Irradiance;

        std::vector<PerSlot> m_Slots;
        /** The light lists of the clusters. One buffer: the GPU frames run one after the other */
        std::unique_ptr<TypedBuffer<uint32>> m_Clusters;
        std::vector<VkDescriptorSet> m_ClusterSets;
        VkPipeline m_Pipeline = VK_NULL_HANDLE;
        RetireList<VkPipeline> m_RetiredPipelines;

        Image m_Reflection;
        Image m_BrdfTable;
        VkSampler m_Sampler = VK_NULL_HANDLE;

        std::map<std::pair<const ShaderProgram*, uint32>, ProgramSets> m_ProgramSets;
    };
} // namespace Fling
