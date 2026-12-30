#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "FrameBuffer.h"
#include "FrameSync.h"
#include "GeometrySubpass.h"
#include "GraphicsHelpers.h"
#include "Lighting/DeferredLightSettings.h"
#include "Lighting/DirectionalLight.hpp"
#include "Lighting/PointLight.hpp"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <cstddef>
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

    GeometrySubpass::GeometrySubpass(const LogicalDevice* t_Dev,
                                     const Swapchain* t_Swap,
                                     VkRenderPass t_GlobalRenderPass,
                                     FirstPersonCamera* t_Cam,
                                     const OffscreenSubpass* t_Offscreen,
                                     std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_GlobalRenderPass(t_GlobalRenderPass),
          m_Camera(t_Cam),
          m_Offscreen(t_Offscreen),
          m_OffscreenFrameBuf(t_Offscreen->GetOffscreenFrameBuffer())
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE);

        // Set clear values
        m_ClearValues.resize(2);
        m_ClearValues[0].color = {0.0f, 0.0f, 0.0f, 0.2F};
        m_ClearValues[1].depthStencil = {1.0f, ~0U};

        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // One per frame slot, not per swap chain image: a new swap chain can have more images
        for (uint32 i = 0; i < FrameSync::FramesInFlight; ++i)
        {
            m_LightingUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::LightingData>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_LightingUboBuffers.back()->MapMemory();
            m_CameraUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::UBO>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_CameraUboBuffers.back()->MapMemory();
            m_ShadowUboBuffers.push_back(
                std::make_unique<TypedBuffer<Lit::ShadowData>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible));
            m_ShadowUboBuffers.back()->MapMemory();
        }
    }

    GeometrySubpass::~GeometrySubpass() = default;

    void GeometrySubpass::Draw(CommandBuffer& t_CmdBuf,
                               uint32 t_ActiveFrameInFlight,
                               const RenderSnapshot& t_Snapshot,
                               float DeltaTime)
    {
        UpdateLightingUBO(t_Snapshot, FrameSync::Slot());
        UpdateShadowUBO(FrameSync::Slot());

        Lit::UBO Camera;
        Camera.projection = m_Camera->GetProjectionMatrix();
        Camera.modelview = m_Camera->GetViewMatrix();
        Camera.camPos = glm::vec4(m_Camera->GetPosition(), 1.0f);
        Camera.gamma = m_Camera->GetGamma();
        Camera.exposure = m_Camera->GetExposure();
        *m_CameraUboBuffers[FrameSync::Slot()]->Mapped() = Camera;

        // Final composition as one full screen triangle, which the vertex shader makes from gl_VertexIndex
        m_Program->BindSet(t_CmdBuf.GetHandle(), m_DescriptorSets[FrameSync::Slot()]);
        m_GraphicsPipeline->Bind(t_CmdBuf.GetHandle());
        vkCmdDraw(t_CmdBuf.GetHandle(), 3, 1, 0, 0);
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
        const ShadowPass& Shadows = m_Offscreen->GetShadowPass();
        auto ShadowMap = [&](const VkImageView t_View)
        {
            return SampledRef(Shadows.GetSampler(), t_View, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        };
        for (size_t i = 0; i < m_DescriptorSets.size(); ++i)
        {
            m_Program->Write(m_DescriptorSets[i],
                             Lit::Bindings{.samplerposition = Attachment(0),
                                           .samplerNormal = Attachment(1),
                                           .samplerAlbedo = Attachment(2),
                                           .samplerMetalRoughness = Attachment(3),
                                           .samplerEmissive = Attachment(OffscreenSubpass::EmissiveAttachment),
                                           .lights = *m_LightingUboBuffers[i],
                                           .ubo = *m_CameraUboBuffers[i],
                                           .shadows = *m_ShadowUboBuffers[i],
                                           .samplerCascadeShadows = ShadowMap(Shadows.GetCascadeView()),
                                           .samplerPointShadows = ShadowMap(Shadows.GetPointView())});
        }
    }

    void GeometrySubpass::CreateGraphicsPipeline()
    {
        // deferred.frag's CPU_DRIVER: its llvmpipe workaround runs on a CPU driver only
        const bool bCpuDriver =
            VulkanApp::Get().GetPhysicalDevice()->GetDeviceProps().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        const auto Constants = Lit::Constants{.CPU_DRIVER = bCpuDriver}.Bits();

        // The full screen triangle is wound the other way around
        SetPipeline({.Cull = VK_CULL_MODE_FRONT_BIT}, m_GlobalRenderPass, {Constants.begin(), Constants.end()});
    }

    void GeometrySubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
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
