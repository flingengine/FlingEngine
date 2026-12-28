#include "CommandBuffer.h"
#include "FrameBuffer.h"
#include "FrameSync.h"
#include "GeometrySubpass.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "SceneLighting.h"

namespace Fling
{
    namespace Lit = Shaders::Deferred::deferred;

    GeometrySubpass::GeometrySubpass(const LogicalDevice* t_Dev,
                                     const Swapchain* t_Swap,
                                     const OffscreenSubpass* t_Offscreen,
                                     const SceneLighting* t_Lighting,
                                     std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Offscreen(t_Offscreen), m_Lighting(t_Lighting)
    {
    }

    GeometrySubpass::~GeometrySubpass() = default;

    void GeometrySubpass::Draw(CommandBuffer& t_CmdBuf,
                               uint32 t_ActiveFrameInFlight,
                               const RenderSnapshot& t_Snapshot,
                               float DeltaTime)
    {
        // One full screen triangle, which the vertex shader makes from gl_VertexIndex
        m_Program->BindSet(t_CmdBuf.GetHandle(), m_DescriptorSets[FrameSync::Slot()]);
        m_GraphicsPipeline->Bind(t_CmdBuf.GetHandle());
        vkCmdDraw(t_CmdBuf.GetHandle(), 3, 1, 0, 0);
    }

    void GeometrySubpass::CreateDescriptorSets()
    {
        if (m_DescriptorSets.empty())
        {
            m_DescriptorSets = AllocateSets(FrameSync::FramesInFlight);
        }

        // The G-buffer images that the offscreen pass wrote
        FrameBuffer* GBuffer = m_Offscreen->GetOffscreenFrameBuffer();
        auto Attachment = [&](const uint32 t_Index)
        {
            return SampledRef(GBuffer->GetSamplerHandle(), GBuffer->GetAttachmentAtIndex(t_Index)->GetViewHandle());
        };
        for (size_t i = 0; i < m_DescriptorSets.size(); ++i)
        {
            const VkDescriptorSet Set = m_DescriptorSets[i];
            m_Program->WriteOne(Set, Lit::Ids::samplerposition, Attachment(0));
            m_Program->WriteOne(Set, Lit::Ids::samplerNormal, Attachment(1));
            m_Program->WriteOne(Set, Lit::Ids::samplerAlbedo, Attachment(2));
            m_Program->WriteOne(Set, Lit::Ids::samplerMetalRoughness, Attachment(3));
            m_Program->WriteOne(Set, Lit::Ids::samplerEmissive, Attachment(OffscreenSubpass::EmissiveAttachment));
            m_Lighting->Write(*m_Program, Set, 0, i);
        }
    }

    void GeometrySubpass::CreateGraphicsPipeline()
    {
        // deferred.frag's CPU_DRIVER: its llvmpipe workaround runs on a CPU driver only
        const bool bCpuDriver =
            m_Device->GetPhysicalDevice()->GetDeviceProps().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        const auto Constants = Lit::Constants{.CPU_DRIVER = bCpuDriver}.Bits();

        // The full screen triangle is wound the other way around
        SetPipeline({.Cull = VK_CULL_MODE_FRONT_BIT, .DepthTest = false, .DepthWrite = false},
                    m_Offscreen->GetTargets().GetScenePass(),
                    {Constants.begin(), Constants.end()});
    }

    void GeometrySubpass::OnSwapchainResized()
    {
        CreateDescriptorSets();
    }
} // namespace Fling
