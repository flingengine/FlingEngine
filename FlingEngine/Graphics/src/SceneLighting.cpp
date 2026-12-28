#include "CommandBuffer.h"
#include "Cubemap.h"
#include "FirstPersonCamera.h"
#include "FrameSync.h"
#include "GraphicsHelpers.h"
#include "Lighting/DeferredLightSettings.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "Profiler.h"
#include "SceneLighting.h"
#include "Shaders/Ibl/brdf.h"
#include "Shaders/Ibl/prefilter.h"
#include "SwapChain.h"
#include "VulkanApp.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Fling
{
    namespace Cluster = Shaders::Lighting::cluster;
    namespace Prefilter = Shaders::Ibl::prefilter;
    namespace Table = Shaders::Ibl::brdf;

    namespace
    {
        /** The same numbers as in Lighting/Clusters.h */
        constexpr uint32 ClusterCount = 16 * 9 * 24;
        constexpr uint32 ClusterStride = 256;
        /** The depths of the first and the last slice */
        constexpr float ClusterNear = 0.5f;
        constexpr float ClusterFar = 200.0f;

        constexpr VkFormat SkyFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        constexpr uint32 ReflectionSize = 128;
        constexpr uint32 ReflectionMips = 6;
        constexpr uint32 TableSize = 256;

        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        /** Everything before is done, and visible, before what comes after */
        void WaitForAll(const VkCommandBuffer t_Cmd)
        {
            VkMemoryBarrier Barrier = {};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            Barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            Barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(t_Cmd,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0,
                                 1,
                                 &Barrier,
                                 0,
                                 nullptr,
                                 0,
                                 nullptr);
        }

        VkImageView MakeView(const VkDevice t_Device,
                             const VkImage t_Image,
                             const VkImageViewType t_Type,
                             const uint32 t_Mip,
                             const uint32 t_Mips,
                             const uint32 t_Layers)
        {
            VkImageViewCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            Info.image = t_Image;
            Info.viewType = t_Type;
            Info.format = SkyFormat;
            Info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, t_Mip, t_Mips, 0, t_Layers};
            VkImageView View = VK_NULL_HANDLE;
            VK_CHECK_RESULT(vkCreateImageView(t_Device, &Info, nullptr, &View));
            return View;
        }
    } // namespace

    SceneLighting::SceneLighting(const LogicalDevice* t_Dev,
                                 const Swapchain* t_Swap,
                                 const FirstPersonCamera* t_Cam,
                                 const OffscreenSubpass* t_Offscreen,
                                 const Cubemap* t_Sky,
                                 std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Camera(t_Cam), m_Offscreen(t_Offscreen)
    {
        m_Clusters = std::make_unique<TypedBuffer<uint32>>(static_cast<size_t>(ClusterCount) * ClusterStride,
                                                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        m_Slots.resize(FrameSync::FramesInFlight);
        for (PerSlot& Each : m_Slots)
        {
            Each.Scene =
                std::make_unique<TypedBuffer<Cluster::SceneData>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible);
            Each.Scene->MapMemory();
            Each.Lights = std::make_unique<TypedBuffer<Cluster::PointLight>>(
                DeferredLightSettings::MaxPointLights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HostVisible);
            Each.Lights->MapMemory();
        }
        m_ClusterSets = AllocateSets(static_cast<uint32>(m_Slots.size()));
        for (size_t i = 0; i < m_Slots.size(); ++i)
        {
            m_Program->Write(m_ClusterSets[i],
                             Cluster::Bindings{.flingScene = *m_Slots[i].Scene,
                                               .flingPointLights = *m_Slots[i].Lights,
                                               .flingClusters = *m_Clusters});
        }
        BuildSkyLight(t_Sky);
    }

    SceneLighting::~SceneLighting()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        for (const auto& [Key, Each] : m_ProgramSets)
        {
            vkDestroyDescriptorPool(Dev, Each.Pool, nullptr);
        }
        m_RetiredPipelines.ReleaseAll([Dev](const VkPipeline t_Old) { vkDestroyPipeline(Dev, t_Old, nullptr); });
        vkDestroyPipeline(Dev, m_Pipeline, nullptr);
        vkDestroySampler(Dev, m_Sampler, nullptr);
        for (const Image* Each : {&m_Reflection, &m_BrdfTable})
        {
            vkDestroyImageView(Dev, Each->View, nullptr);
            vkDestroyImage(Dev, Each->Handle, nullptr);
            vkFreeMemory(Dev, Each->Memory, nullptr);
        }
    }

    void SceneLighting::CreateGraphicsPipeline()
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

    bool SceneLighting::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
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

    void SceneLighting::BuildSkyLight(const Cubemap* t_Sky)
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        const RenderSettings& Settings = VulkanApp::Get().GetRenderSettings();
        m_Irradiance = t_Sky ? t_Sky->GetIrradiance() : SphericalHarmonics::FromColor(Settings.AmbientColor);

        VkSamplerCreateInfo Sampler = {};
        Sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Sampler.magFilter = Sampler.minFilter = VK_FILTER_LINEAR;
        Sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        Sampler.addressModeU = Sampler.addressModeV = Sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        Sampler.maxLod = static_cast<float>(ReflectionMips);
        VK_CHECK_RESULT(vkCreateSampler(Dev, &Sampler, nullptr, &m_Sampler));

        constexpr VkImageUsageFlags Usage =
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        GraphicsHelpers::CreateVkImage(Dev,
                                       ReflectionSize,
                                       ReflectionSize,
                                       ReflectionMips,
                                       1,
                                       6,
                                       SkyFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       Usage,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
                                       m_Reflection.Handle,
                                       m_Reflection.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        m_Reflection.View =
            MakeView(Dev, m_Reflection.Handle, VK_IMAGE_VIEW_TYPE_CUBE, 0, ReflectionMips, /* t_Layers */ 6);
        GraphicsHelpers::CreateVkImage(Dev,
                                       TableSize,
                                       TableSize,
                                       1,
                                       1,
                                       1,
                                       SkyFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       Usage,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       0,
                                       m_BrdfTable.Handle,
                                       m_BrdfTable.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        m_BrdfTable.View = MakeView(Dev, m_BrdfTable.Handle, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 1);

        std::shared_ptr<ShaderProgram> Blur = ShaderProgram::Create(Prefilter::Desc(), m_Device);
        std::shared_ptr<ShaderProgram> Sum = ShaderProgram::Create(Table::Desc(), m_Device);
        if (!Blur || !Sum)
        {
            F_LOG_FATAL("A shader of the sky light did not load: see the error above");
        }
        const VkPipeline BlurPipeline = Blur->CreateComputePipeline();
        const VkPipeline SumPipeline = Sum->CreateComputePipeline();
        const VkDescriptorPool BlurPool = Blur->CreatePool(ReflectionMips);
        const VkDescriptorPool SumPool = Sum->CreatePool(1);
        std::vector<VkImageView> MipViews;

        const VkImageSubresourceRange All = {VK_IMAGE_ASPECT_COLOR_BIT, 0, ReflectionMips, 0, 6};
        const VkImageSubresourceRange One = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkCommandBuffer Cmd = GraphicsHelpers::BeginSingleTimeCommands();
        for (const auto& [Handle, Range] : {std::pair{m_Reflection.Handle, All}, std::pair{m_BrdfTable.Handle, One}})
        {
            GraphicsHelpers::SetImageLayout(Cmd,
                                            Handle,
                                            VK_IMAGE_LAYOUT_UNDEFINED,
                                            VK_IMAGE_LAYOUT_GENERAL,
                                            Range,
                                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }

        WaitForAll(Cmd);

        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SumPipeline);
        const VkDescriptorSet SumSet = Sum->AllocateSet(SumPool);
        Sum->Write(SumSet, Table::Bindings{.target = StorageImageRef(m_BrdfTable.View)});
        Sum->BindSet(Cmd, SumSet);
        vkCmdDispatch(Cmd, TableSize / 8, TableSize / 8, 1);

        if (t_Sky)
        {
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, BlurPipeline);
            for (uint32 Mip = 0; Mip < ReflectionMips; ++Mip)
            {
                MipViews.push_back(MakeView(Dev, m_Reflection.Handle, VK_IMAGE_VIEW_TYPE_2D_ARRAY, Mip, 1, 6));
                const VkDescriptorSet Set = Blur->AllocateSet(BlurPool);
                Blur->Write(Set,
                            Prefilter::Bindings{.sky = SampledRef(*t_Sky->GetDescriptorInfo()),
                                                .target = StorageImageRef(MipViews.back())});
                Blur->BindSet(Cmd, Set);
                Blur->Push(
                    Cmd,
                    Prefilter::Settings{.roughness = static_cast<float>(Mip) / static_cast<float>(ReflectionMips - 1)});
                const uint32 Groups = (std::max(ReflectionSize >> Mip, 1u) + 7) / 8;
                vkCmdDispatch(Cmd, Groups, Groups, 6);
            }
        }
        else
        {
            const glm::vec3& Color = Settings.AmbientColor;
            const VkClearColorValue Clear = {{Color.r, Color.g, Color.b, 1.0f}};
            vkCmdClearColorImage(Cmd, m_Reflection.Handle, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &All);
        }

        WaitForAll(Cmd);
        for (const auto& [Handle, Range] : {std::pair{m_Reflection.Handle, All}, std::pair{m_BrdfTable.Handle, One}})
        {
            GraphicsHelpers::SetImageLayout(Cmd,
                                            Handle,
                                            VK_IMAGE_LAYOUT_GENERAL,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                            Range,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }
        GraphicsHelpers::EndSingleTimeCommands(Cmd);

        for (const VkImageView View : MipViews)
        {
            vkDestroyImageView(Dev, View, nullptr);
        }
        vkDestroyDescriptorPool(Dev, BlurPool, nullptr);
        vkDestroyDescriptorPool(Dev, SumPool, nullptr);
        vkDestroyPipeline(Dev, BlurPipeline, nullptr);
        vkDestroyPipeline(Dev, SumPipeline, nullptr);
    }

    void SceneLighting::Draw(CommandBuffer& t_CmdBuf,
                             const uint32 t_ActiveFrameInFlight,
                             const RenderSnapshot& t_Snapshot,
                             const float DeltaTime)
    {
        FLING_PROFILE_SCOPE("Lights.Record");
        m_RetiredPipelines.Release([this](const VkPipeline t_Old)
                                   { vkDestroyPipeline(m_Device->GetVkDevice(), t_Old, nullptr); });
        const PerSlot& Target = m_Slots[FrameSync::Slot()];
        const RenderSettings& Settings = VulkanApp::Get().GetRenderSettings();
        const ShadowSetup& Shadows = m_Offscreen->GetShadows();

        // Field by field: the light components have other layouts than the shader's structs
        Cluster::PointLight* Lights = Target.Lights->Mapped();
        uint32 Count = 0;
        auto AddLight = [&](const PointLight& t_Light, const int32 t_Layer)
        {
            if (Count < DeferredLightSettings::MaxPointLights)
            {
                Cluster::PointLight Out;
                Out.Color = t_Light.DiffuseColor;
                Out.Pos = t_Light.Pos;
                Out.Intensity = t_Light.Intensity;
                Out.Range = t_Light.Range;
                Out.ShadowLayer = t_Layer;
                Lights[Count++] = Out;
            }
        };
        for (size_t i = 0; i < t_Snapshot.PointLights.size(); ++i)
        {
            int32 Layer = -1;
            for (size_t k = 0; k < Shadows.PointLights.size(); ++k)
            {
                Layer = Shadows.PointLights[k] == i ? static_cast<int32>(k * 6) : Layer;
            }
            AddLight(t_Snapshot.PointLights[i], Layer);
        }
        // Then the lights of the emissive meshes: when there are too many, a light that somebody placed stays
        for (const PointLight& Light : m_Offscreen->GetEmissiveLights())
        {
            AddLight(Light, -1);
        }

        Cluster::SceneData Data;
        Data.view = m_Camera->GetViewMatrix();
        Data.camPos = glm::vec4(m_Camera->GetPosition(), 1.0f);
        const glm::mat4 Projection = m_Camera->GetProjectionMatrix();
        const float TanHalfFovY = 1.0f / std::abs(Projection[1][1]);
        const float Aspect = std::abs(Projection[1][1] / Projection[0][0]);
        Data.clusterParams = glm::vec4(ClusterNear, ClusterFar, TanHalfFovY, Aspect);
        const VkExtent2D Size = m_SwapChain->GetExtents();
        Data.screen = glm::vec4(Size.width, Size.height, 0.0f, 0.0f);
        const uint32 DirCount = static_cast<uint32>(
            std::min<size_t>(t_Snapshot.DirectionalLights.size(), DeferredLightSettings::MaxDirectionalLights));
        for (uint32 i = 0; i < DirCount; ++i)
        {
            const DirectionalLight& Light = t_Snapshot.DirectionalLights[i];
            Data.dirLights[i].DiffuseColor = Light.DiffuseColor;
            Data.dirLights[i].Direction = Light.Direction;
            Data.dirLights[i].Intensity = Light.Intensity;
        }
        // With few lights the clusters cost more than they save, but one path is simpler to trust
        Data.counts = glm::uvec4(DirCount, Count, Settings.LightCulling ? 1u : 0u, 0u);
        Data.sun = glm::ivec4(Shadows.Sun, Shadows.Sun >= 0 ? ShadowMath::CascadeCount : 0, 0, 0);
        Data.ambient = glm::vec4(Settings.AmbientStrength, ReflectionMips - 1, 0.0f, 0.0f);
        for (uint32 i = 0; i < ShadowMath::CascadeCount; ++i)
        {
            Data.cascadeSplits[i] = Shadows.Splits[i];
            Data.cascadeTexel[i] = Shadows.TexelSizes[i];
            Data.cascadeViewProjection[i] = Shadows.Views[i];
        }
        for (uint32 i = 0; i < Shadows.PointLights.size() * 6; ++i)
        {
            Data.pointViewProjection[i] = Shadows.Views[ShadowMath::CascadeCount + i];
        }
        for (uint32 i = 0; i < 9; ++i)
        {
            Data.irradiance[i] = glm::vec4(m_Irradiance.Coefficients[i], 0.0f);
        }
        *Target.Scene->Mapped() = Data;

        if (!Settings.LightCulling)
        {
            return;
        }
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Pipeline);
        m_Program->BindSet(Cmd, m_ClusterSets[FrameSync::Slot()]);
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

    void SceneLighting::Write(const ShaderProgram& t_Program,
                              const VkDescriptorSet t_Set,
                              const uint32 t_SetIndex,
                              const size_t t_Slot) const
    {
        const ShadowPass& Maps = m_Offscreen->GetShadowPass();
        DescriptorWriter Writer;
        for (const ShaderBinding& Each : t_Program.GetDesc().BindingsOf(t_SetIndex))
        {
            const uint32 At = Each.Binding;
            if (Each.Name == "flingScene")
            {
                Writer.Add(At, UniformRef<Cluster::SceneData>(*m_Slots[t_Slot].Scene));
            }
            else if (Each.Name == "flingPointLights")
            {
                Writer.Add(At, StorageRef<Cluster::PointLight>(*m_Slots[t_Slot].Lights));
            }
            else if (Each.Name == "flingClusters")
            {
                Writer.Add(At, StorageRef<uint32>(*m_Clusters));
            }
            else if (Each.Name == "flingCascadeMap")
            {
                Writer.Add(At,
                           SampledRef(Maps.GetSampler(),
                                      Maps.GetCascadeView(),
                                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL));
            }
            else if (Each.Name == "flingPointMap")
            {
                Writer.Add(At,
                           SampledRef(Maps.GetSampler(),
                                      Maps.GetPointView(),
                                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL));
            }
            else if (Each.Name == "flingReflectionMap")
            {
                Writer.Add(At, SampledRef(m_Sampler, m_Reflection.View));
            }
            else if (Each.Name == "flingBrdfTable")
            {
                Writer.Add(At, SampledRef(m_Sampler, m_BrdfTable.View));
            }
        }
        Writer.Flush(m_Device->GetVkDevice(), t_Set);
    }

    VkDescriptorSet
    SceneLighting::SetFor(const std::shared_ptr<ShaderProgram>& t_Program, const uint32 t_SetIndex, const size_t t_Slot)
    {
        ProgramSets& Out = m_ProgramSets[{t_Program.get(), t_SetIndex}];
        if (!Out.Program)
        {
            Out.Program = t_Program;
            const uint32 Slots = static_cast<uint32>(m_Slots.size());
            Out.Pool = t_Program->CreatePool(Slots, t_SetIndex);
            for (uint32 i = 0; i < Slots; ++i)
            {
                Out.Sets.push_back(t_Program->AllocateSet(Out.Pool, t_SetIndex));
                Write(*t_Program, Out.Sets.back(), t_SetIndex, i);
            }
        }
        return Out.Sets[t_Slot];
    }
} // namespace Fling
