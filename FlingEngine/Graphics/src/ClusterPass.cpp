#include "ClusterPass.h"
#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "FrameSync.h"
#include "Lighting/DeferredLightSettings.h"
#include "Lighting/PointLight.hpp"
#include "Logger.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "Profiler.h"
#include "RenderSnapshot.h"

#include <cmath>
#include <cstddef>
#include <cstring>

namespace Fling
{
    namespace Cluster = Shaders::Lighting::cluster;

    namespace
    {
        /** The same numbers as in Lighting/Clusters.h */
        constexpr uint32 ClusterCount = 16 * 9 * 24;
        constexpr uint32 ClusterStride = 256;

        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        // The bytes of a PointLight are copied into the buffer of the shaders
        static_assert(sizeof(PointLight) == sizeof(Cluster::PointLight) &&
                      offsetof(PointLight, DiffuseColor) == offsetof(Cluster::PointLight, Color) &&
                      offsetof(PointLight, Pos) == offsetof(Cluster::PointLight, Pos) &&
                      offsetof(PointLight, Intensity) == offsetof(Cluster::PointLight, Intensity) &&
                      offsetof(PointLight, Range) == offsetof(Cluster::PointLight, Range));
    } // namespace

    ClusterPass::ClusterPass(const LogicalDevice* t_Dev,
                             const Swapchain* t_Swap,
                             const FirstPersonCamera* t_Cam,
                             const OffscreenSubpass* t_Offscreen,
                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Camera(t_Cam), m_Offscreen(t_Offscreen)
    {
        m_Clusters = std::make_unique<TypedBuffer<uint32>>(static_cast<size_t>(ClusterCount) * ClusterStride,
                                                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        const std::vector<VkDescriptorSet> Sets = AllocateSets(FrameSync::FramesInFlight);
        m_Slots.resize(Sets.size());
        for (size_t i = 0; i < Sets.size(); ++i)
        {
            PerSlot& Each = m_Slots[i];
            Each.Set = Sets[i];
            Each.View =
                std::make_unique<TypedBuffer<Cluster::ClusterView>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible);
            Each.View->MapMemory();
            Each.Lights = std::make_unique<TypedBuffer<Cluster::PointLight>>(
                DeferredLightSettings::MaxPointLights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HostVisible);
            Each.Lights->MapMemory();
            m_Program->Write(Each.Set,
                             Cluster::Bindings{.clusterView = *Each.View,
                                               .flingPointLights = *Each.Lights,
                                               .flingClusters = *m_Clusters});
        }
    }

    ClusterPass::~ClusterPass()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        m_RetiredPipelines.ReleaseAll([Dev](const VkPipeline t_Old) { vkDestroyPipeline(Dev, t_Old, nullptr); });
        vkDestroyPipeline(Dev, m_Pipeline, nullptr);
    }

    void ClusterPass::CreateGraphicsPipeline()
    {
        const bool bCpuDriver =
            m_Device->GetPhysicalDevice()->GetDeviceProps().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        const auto Constants = Cluster::Constants{.CPU_DRIVER = bCpuDriver}.Bits();
        const VkPipeline Fresh = m_Program->CreateComputePipeline(Constants);
        if (Fresh == VK_NULL_HANDLE)
        {
            F_LOG_FATAL("Cannot make the pipeline that sorts the lights");
        }
        if (m_Pipeline != VK_NULL_HANDLE)
        {
            m_RetiredPipelines.Add(m_Pipeline);
        }
        m_Pipeline = Fresh;
    }

    bool ClusterPass::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
    {
        if (m_Program->GetDesc().Name != t_Program.File.Desc.Name)
        {
            return false;
        }
        if (m_Program->Reload(t_Program, t_OutError))
        {
            CreateGraphicsPipeline();
        }
        return true;
    }

    void ClusterPass::Draw(CommandBuffer& t_CmdBuf,
                           const uint32 t_ActiveFrameInFlight,
                           const RenderSnapshot& t_Snapshot,
                           const float DeltaTime)
    {
        FLING_PROFILE_SCOPE("Lights.Record");
        m_RetiredPipelines.Release([this](const VkPipeline t_Old)
                                   { vkDestroyPipeline(m_Device->GetVkDevice(), t_Old, nullptr); });
        const PerSlot& Target = m_Slots[FrameSync::Slot()];

        // Point lights, with their world position already set by Graphics.PublishSnapshot.
        // Then the lights of the emissive meshes: when there are too many, a light that somebody placed stays
        m_LightCount = 0;
        for (const std::vector<PointLight>* Lights : {&t_Snapshot.PointLights, &m_Offscreen->GetEmissiveLights()})
        {
            for (const PointLight& Light : *Lights)
            {
                if (m_LightCount < DeferredLightSettings::MaxPointLights)
                {
                    std::memcpy(Target.Lights->Mapped() + m_LightCount++, &Light, sizeof(PointLight));
                }
            }
        }
        if (!m_Enabled)
        {
            return;
        }

        const glm::mat4 Projection = m_Camera->GetProjectionMatrix();
        Cluster::ClusterView View = {};
        View.view = m_Camera->GetViewMatrix();
        View.clusterParams = glm::vec4(
            NearDepth, FarDepth, 1.0f / std::abs(Projection[1][1]), std::abs(Projection[1][1] / Projection[0][0]));
        View.lightCount = m_LightCount;
        *Target.View->Mapped() = View;

        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        // The frame before can still read the lists
        vkCmdPipelineBarrier(Cmd,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             0,
                             nullptr);
        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Pipeline);
        m_Program->BindSet(Cmd, Target.Set);
        const uint32 Group = m_Program->GetDesc().GroupSize[0];
        vkCmdDispatch(Cmd, (ClusterCount + Group - 1) / Group, 1, 1);

        VkMemoryBarrier Barrier = {};
        Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        Barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        Barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(Cmd,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0,
                             1,
                             &Barrier,
                             0,
                             nullptr,
                             0,
                             nullptr);
    }
} // namespace Fling
