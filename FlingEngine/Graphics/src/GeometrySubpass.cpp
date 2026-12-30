#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "FlingConfig.h"
#include "FrameBuffer.h"
#include "FrameSync.h"
#include "GeometrySubpass.h"
#include "GraphicsHelpers.h"
#include "Lighting/DeferredLightSettings.h"
#include "Lighting/DirectionalLight.hpp"
#include "Lighting/PointLight.hpp"
#include "Logger.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>

namespace Fling
{
    namespace Lit = Shaders::Deferred::deferred;

    // The light components are public and have no Vulkan or shader types, so they are written by hand. Their bytes are
    // copied into the uniform buffer: these checks fail when deferred.frag changes and they do not
    static_assert(sizeof(DirectionalLight) == sizeof(Lit::DirLight) &&
                  offsetof(DirectionalLight, DiffuseColor) == offsetof(Lit::DirLight, DiffuseColor) &&
                  offsetof(DirectionalLight, Direction) == offsetof(Lit::DirLight, Direction) &&
                  offsetof(DirectionalLight, Intensity) == offsetof(Lit::DirLight, Intensity));
    static_assert(sizeof(PointLight) == sizeof(Lit::PointLight) &&
                  offsetof(PointLight, DiffuseColor) == offsetof(Lit::PointLight, Color) &&
                  offsetof(PointLight, Pos) == offsetof(Lit::PointLight, Pos) &&
                  offsetof(PointLight, Intensity) == offsetof(Lit::PointLight, Intensity) &&
                  offsetof(PointLight, Range) == offsetof(Lit::PointLight, Range));
    static_assert(sizeof(Lit::LightingData::DirLights) / sizeof(Lit::DirLight) ==
                      DeferredLightSettings::MaxDirectionalLights &&
                  sizeof(Lit::LightingData::PointLights) / sizeof(Lit::PointLight) ==
                      DeferredLightSettings::MaxPointLights);
    static_assert(sizeof(Lit::LightingData) < VULKAN_MAX_UBO_SIZE, "UBO size must be within the Vulkan Spec!");
    static_assert(std::size(decltype(Lit::ShadowData::cascadeViewProjection){}) == ShadowMath::CascadeCount &&
                  std::size(decltype(Lit::ShadowData::pointViewProjection){}) == ShadowSetup::MaxPointShadows * 6 &&
                  ShadowSetup::MaxPointShadows == 4);

    namespace
    {
        /** Three numbers with spaces between them, each 0 or more. False leaves t_Out as it was */
        bool ReadColor(const StringView t_Text, glm::vec3& t_Out)
        {
            // strtof needs a text that ends with a zero
            const String Text(t_Text);
            const char* At = Text.c_str();
            glm::vec3 Color{0.0f};
            for (int i = 0; i < 3; ++i)
            {
                char* End = nullptr;
                Color[i] = std::strtof(At, &End);
                if (End == At || !(Color[i] >= 0.0f) || !std::isfinite(Color[i]))
                {
                    return false;
                }
                At = End;
            }
            t_Out = Color;
            return true;
        }
    } // namespace

    GeometrySubpass::GeometrySubpass(const LogicalDevice* t_Dev,
                                     const Swapchain* t_Swap,
                                     VkRenderPass t_ScenePass,
                                     FirstPersonCamera* t_Cam,
                                     const OffscreenSubpass* t_Offscreen,
                                     const Cubemap* t_Sky,
                                     std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_ScenePass(t_ScenePass),
          m_Camera(t_Cam),
          m_Offscreen(t_Offscreen),
          m_OffscreenFrameBuf(t_Offscreen->GetOffscreenFrameBuffer())
    {
        assert(m_ScenePass != VK_NULL_HANDLE);

        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // One per frame slot, not per swap chain image: a new swap chain can have more images
        for (uint32 i = 0; i < FrameSync::FramesInFlight; ++i)
        {
            m_LightingUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::LightingData>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_LightingUboBuffers.back()->MapMemory();
            m_CameraUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::FlingCamera>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_CameraUboBuffers.back()->MapMemory();
            m_ShadowUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::ShadowData>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_ShadowUboBuffers.back()->MapMemory();
            m_SkyUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::FlingSky>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_SkyUboBuffers.back()->MapMemory();
        }

        glm::vec3 Color(0.15f, 0.17f, 0.2f);
        const String Configured = FlingConfig::GetString("Graphics", "AmbientColor", "");
        if (!Configured.empty() && !ReadColor(Configured, Color))
        {
            F_LOG_ERROR("[Graphics] AmbientColor must be three numbers, 0 or more: {}", Configured);
        }
        m_SkyLight = std::make_unique<SkyLight>(m_Device, t_Sky, Color);
    }

    GeometrySubpass::~GeometrySubpass()
    {
        for (const auto& [Key, Each] : m_LightSets)
        {
            vkDestroyDescriptorPool(m_Device->GetVkDevice(), Each.Pool, nullptr);
        }
    }

    void GeometrySubpass::Draw(CommandBuffer& t_CmdBuf,
                               uint32 t_ActiveFrameInFlight,
                               const RenderSnapshot& t_Snapshot,
                               float DeltaTime)
    {
        UpdateLightingUBO(t_Snapshot, FrameSync::Slot());
        UpdateShadowUBO(FrameSync::Slot());

        Lit::FlingSky Sky = {};
        for (uint32 i = 0; i < 9; ++i)
        {
            Sky.irradiance[i] = glm::vec4(m_SkyLight->GetIrradiance().Coefficients[i], 0.0f);
        }
        Sky.ambient = glm::vec4(VulkanApp::Get().GetAmbientStrength(), SkyLight::ReflectionMips - 1, 0.0f, 0.0f);
        *m_SkyUboBuffers[FrameSync::Slot()]->Mapped() = Sky;

        Lit::FlingCamera Camera;
        Camera.projection = m_Camera->GetProjectionMatrix();
        Camera.modelview = m_Camera->GetViewMatrix();
        Camera.camPos = glm::vec4(m_Camera->GetPosition(), 1.0f);
        *m_CameraUboBuffers[FrameSync::Slot()]->Mapped() = Camera;

        // Final composition as one full screen triangle, which the vertex shader makes from gl_VertexIndex
        m_Program->BindSet(t_CmdBuf.GetHandle(), m_DescriptorSets[FrameSync::Slot()]);
        m_GraphicsPipeline->Bind(t_CmdBuf.GetHandle());
        vkCmdDraw(t_CmdBuf.GetHandle(), 3, 1, 0, 0);
    }

    void GeometrySubpass::WriteLights(const ShaderProgram& t_Program,
                                      const VkDescriptorSet t_Set,
                                      const uint32 t_SetIndex,
                                      const size_t t_Slot) const
    {
        const ShadowPass& Shadows = m_Offscreen->GetShadowPass();
        auto ShadowMap = [&](const VkImageView t_View)
        {
            return SampledRef(Shadows.GetSampler(), t_View, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        };
        DescriptorWriter Writer;
        for (const ShaderBinding& Each : t_Program.GetDesc().BindingsOf(t_SetIndex))
        {
            if (Each.Name == "flingLights")
            {
                Writer.Add(Each.Binding, UniformRef<Lit::LightingData>(*m_LightingUboBuffers[t_Slot]));
            }
            else if (Each.Name == "flingCamera")
            {
                Writer.Add(Each.Binding, UniformRef<Lit::FlingCamera>(*m_CameraUboBuffers[t_Slot]));
            }
            else if (Each.Name == "flingShadows")
            {
                Writer.Add(Each.Binding, UniformRef<Lit::ShadowData>(*m_ShadowUboBuffers[t_Slot]));
            }
            else if (Each.Name == "flingSky")
            {
                Writer.Add(Each.Binding, UniformRef<Lit::FlingSky>(*m_SkyUboBuffers[t_Slot]));
            }
            else if (Each.Name == "flingReflectionMap")
            {
                Writer.Add(Each.Binding, SampledRef(m_SkyLight->GetSampler(), m_SkyLight->GetReflectionView()));
            }
            else if (Each.Name == "flingBrdfTable")
            {
                Writer.Add(Each.Binding, SampledRef(m_SkyLight->GetSampler(), m_SkyLight->GetBrdfTableView()));
            }
            else if (Each.Name == "flingCascadeMap")
            {
                Writer.Add(Each.Binding, ShadowMap(Shadows.GetCascadeView()));
            }
            else if (Each.Name == "flingPointMap")
            {
                Writer.Add(Each.Binding, ShadowMap(Shadows.GetPointView()));
            }
        }
        Writer.Flush(m_Device->GetVkDevice(), t_Set);
    }

    VkDescriptorSet GeometrySubpass::LightSetFor(const std::shared_ptr<ShaderProgram>& t_Program, const size_t t_Slot)
    {
        LightSets& Out = m_LightSets[t_Program.get()];
        if (!Out.Program)
        {
            Out.Program = t_Program;
            Out.Pool = t_Program->CreatePool(FrameSync::FramesInFlight, 2);
            for (uint32 i = 0; i < FrameSync::FramesInFlight; ++i)
            {
                Out.Sets.push_back(t_Program->AllocateSet(Out.Pool, 2));
                WriteLights(*t_Program, Out.Sets.back(), 2, i);
            }
        }
        return Out.Sets[t_Slot];
    }

    void GeometrySubpass::CreateDescriptorSets()
    {
        assert(m_OffscreenFrameBuf);
        if (m_DescriptorSets.empty())
        {
            m_DescriptorSets = AllocateSets(FrameSync::FramesInFlight);
        }

        // The G-buffer images that the offscreen pass wrote
        auto Attachment = [&](const uint32 t_Index)
        {
            return SampledRef(m_OffscreenFrameBuf->GetSamplerHandle(),
                              m_OffscreenFrameBuf->GetAttachmentAtIndex(t_Index)->GetViewHandle());
        };
        for (size_t i = 0; i < m_DescriptorSets.size(); ++i)
        {
            const VkDescriptorSet Set = m_DescriptorSets[i];
            m_Program->WriteOne(Set, Lit::Ids::samplerposition, Attachment(0));
            m_Program->WriteOne(Set, Lit::Ids::samplerNormal, Attachment(1));
            m_Program->WriteOne(Set, Lit::Ids::samplerAlbedo, Attachment(2));
            m_Program->WriteOne(Set, Lit::Ids::samplerMetalRoughness, Attachment(3));
            m_Program->WriteOne(Set, Lit::Ids::samplerEmissive, Attachment(OffscreenSubpass::EmissiveAttachment));
            WriteLights(*m_Program, Set, 0, i);
        }
        // After a resize the shadow maps are new. The device is idle then
        for (const auto& [Key, Each] : m_LightSets)
        {
            for (size_t i = 0; i < Each.Sets.size(); ++i)
            {
                WriteLights(*Each.Program, Each.Sets[i], 2, i);
            }
        }
    }

    void GeometrySubpass::CreateGraphicsPipeline()
    {
        // deferred.frag's CPU_DRIVER: its llvmpipe workaround runs on a CPU driver only
        const bool bCpuDriver =
            VulkanApp::Get().GetPhysicalDevice()->GetDeviceProps().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        const auto Constants = Lit::Constants{.CPU_DRIVER = bCpuDriver}.Bits();

        // The full screen triangle is wound the other way around
        // The depth of the lit picture's render pass is read only
        SetPipeline({.Cull = VK_CULL_MODE_FRONT_BIT, .DepthTest = false, .DepthWrite = false},
                    m_ScenePass,
                    {Constants.begin(), Constants.end()});
    }

    void GeometrySubpass::OnSwapchainResized()
    {
        CreateGraphicsPipeline();
        CreateDescriptorSets();
    }

    void GeometrySubpass::UpdateShadowUBO(const uint32 t_ActiveFrame)
    {
        const ShadowSetup& Shadows = m_Offscreen->GetShadows();
        Lit::ShadowData Data = {};
        Data.sun = glm::ivec4(Shadows.Sun, 0, 0, 0);
        for (uint32 i = 0; i < ShadowMath::CascadeCount; ++i)
        {
            Data.cascadeSplits[i] = Shadows.Splits[i];
            Data.cascadeTexel[i] = Shadows.TexelSizes[i];
            Data.cascadeViewProjection[i] = Shadows.Views[i];
        }
        // The lights of the snapshot are first in LightingData, so their indices are the same there
        Data.pointLights = glm::ivec4(-1);
        for (uint32 k = 0; k < Shadows.PointLights.size(); ++k)
        {
            Data.pointLights[k] = static_cast<int32>(Shadows.PointLights[k]);
        }
        for (uint32 i = 0; i < Shadows.PointLights.size() * 6; ++i)
        {
            Data.pointViewProjection[i] = Shadows.Views[ShadowMath::CascadeCount + i];
        }
        *m_ShadowUboBuffers[t_ActiveFrame]->Mapped() = Data;
    }

    void GeometrySubpass::UpdateLightingUBO(const RenderSnapshot& t_Snapshot, uint32 t_ActiveFrame)
    {
        uint32 CurLightCount = 0;
        // Directional Lights ----------------
        for (const DirectionalLight& Light : t_Snapshot.DirectionalLights)
        {
            if (CurLightCount < DeferredLightSettings::MaxDirectionalLights)
            {
                std::memcpy((m_LightingUBO.DirLights + (CurLightCount++)), &Light, sizeof(DirectionalLight));
            }
        }

        m_LightingUBO.DirLightCount = CurLightCount;

        CurLightCount = 0;

        // Point lights, with their world position already set by Graphics.PublishSnapshot
        // Then the lights of the emissive meshes: when there are too many, a light that somebody placed stays
        for (const std::vector<PointLight>* Lights : {&t_Snapshot.PointLights, &m_Offscreen->GetEmissiveLights()})
        {
            for (const PointLight& Light : *Lights)
            {
                if (CurLightCount < DeferredLightSettings::MaxPointLights)
                {
                    std::memcpy((m_LightingUBO.PointLights + (CurLightCount++)), &Light, sizeof(PointLight));
                }
            }
        }

        // Memcpy to the buffer
        m_LightingUBO.PointLightCount = CurLightCount;

        *m_LightingUboBuffers[t_ActiveFrame]->Mapped() = m_LightingUBO;
    }
} // namespace Fling
