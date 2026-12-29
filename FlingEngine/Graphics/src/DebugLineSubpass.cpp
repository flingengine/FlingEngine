#include "CommandBuffer.h"
#include "DebugLineSubpass.h"
#if WITH_DEBUG_DRAW

#include "FirstPersonCamera.h"
#include "FrameBuffer.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "Profiler.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

namespace Fling
{
    namespace Program = Shaders::DebugDraw::debug_line;

    namespace
    {
        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        constexpr size_t FirstCapacity = 1024;

        /** debug_line.vert makes a quad of each line */
        constexpr uint32 VerticesPerLine = 6;
    } // namespace

    DebugLineSubpass::DebugLineSubpass(const LogicalDevice* t_Dev,
                                       const Swapchain* t_Swap,
                                       VkRenderPass t_GlobalRenderPass,
                                       const FirstPersonCamera* t_Cam,
                                       const OffscreenSubpass* t_Offscreen,
                                       std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_GlobalRenderPass(t_GlobalRenderPass),
          m_Camera(t_Cam),
          m_Offscreen(t_Offscreen)
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE && m_Camera && m_Offscreen);

        for (SlotResources& Slot : m_Slots)
        {
            Slot.View =
                std::make_unique<TypedBuffer<Program::ViewUBO>>(1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HostVisible);
            Slot.View->MapMemory();
            MakeLineBuffer(Slot, FirstCapacity);
        }
    }

    DebugLineSubpass::~DebugLineSubpass() = default;

    void DebugLineSubpass::Draw(CommandBuffer& t_CmdBuf,
                                uint32 t_ActiveFrameInFlight,
                                const RenderSnapshot& t_Snapshot,
                                float DeltaTime)
    {
        const std::vector<DebugLine>& Lines = t_Snapshot.DebugLines;
        FLING_PROFILE_COUNTER("Render.DebugLines", Lines.size());
        if (Lines.empty())
        {
            return;
        }
        FLING_PROFILE_SCOPE("DebugLines.Draw");

        SlotResources& Slot = m_Slots[FrameSync::Slot()];
        if (Slot.Capacity < Lines.size())
        {
            // The last frame of this slot is done, so its buffer can go and its set can change now
            MakeLineBuffer(Slot, Lines.size());
            WriteDescriptorSet(Slot);
        }
        Program::DebugLine* Out = Slot.Lines->Mapped();
        for (const DebugLine& Each : Lines)
        {
            Out->from = Each.From;
            Out->width = Each.Width;
            Out->to = Each.To;
            Out->hiddenOpacity = Each.HiddenOpacity;
            Out->color = Each.Color;
            ++Out;
        }

        // Invert the projection Y to match the Vulkan clip space, like the other passes
        glm::mat4 Projection = m_Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;
        const VkExtent2D Extents = m_SwapChain->GetExtents();

        Program::ViewUBO& View = *Slot.View->Mapped();
        View.viewProjection = Projection * m_Camera->GetViewMatrix();
        View.viewport = glm::vec2(static_cast<float>(Extents.width), static_cast<float>(Extents.height));
        // depth = (P[2][2] * z + P[3][2]) / -z, solved for the distance -z
        View.depthToDistance = glm::vec2(Projection[2][2], Projection[3][2]);

        m_Program->BindSet(t_CmdBuf.GetHandle(), Slot.Set);
        m_GraphicsPipeline->Bind(t_CmdBuf.GetHandle());
        vkCmdDraw(t_CmdBuf.GetHandle(), static_cast<uint32>(Lines.size()) * VerticesPerLine, 1, 0, 0);
    }

    void DebugLineSubpass::MakeLineBuffer(SlotResources& t_Slot, const size_t t_Count) const
    {
        size_t Capacity = Math::Max(t_Slot.Capacity, FirstCapacity);
        while (Capacity < t_Count)
        {
            Capacity *= 2;
        }
        t_Slot.Lines = std::make_unique<TypedBuffer<Program::DebugLine>>(
            Capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HostVisible);
        t_Slot.Lines->MapMemory();
        t_Slot.Capacity = Capacity;
    }

    void DebugLineSubpass::CreateDescriptorSets()
    {
        if (m_Slots[0].Set == VK_NULL_HANDLE)
        {
            const std::vector<VkDescriptorSet> Sets = AllocateSets(static_cast<uint32>(m_Slots.size()));
            for (size_t i = 0; i < m_Slots.size(); ++i)
            {
                m_Slots[i].Set = Sets[i];
            }
        }
        for (const SlotResources& Slot : m_Slots)
        {
            WriteDescriptorSet(Slot);
        }
    }

    void DebugLineSubpass::WriteDescriptorSet(const SlotResources& t_Slot) const
    {
        FrameBuffer* Offscreen = m_Offscreen->GetOffscreenFrameBuffer();
        // The G-buffer passes leave the depth in this layout
        const SampledRef Depth(Offscreen->GetSamplerHandle(),
                               Offscreen->GetAttachmentAtIndex(OffscreenSubpass::DepthAttachment)->GetViewHandle(),
                               VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
        m_Program->Write(t_Slot.Set,
                         Program::Bindings{.Lines = *t_Slot.Lines, .view = *t_Slot.View, .samplerDepth = Depth});
    }

    void DebugLineSubpass::CreateGraphicsPipeline()
    {
        // The alpha of the frame stays as it is
        VkPipelineColorBlendAttachmentState Blend = PipelineState::AlphaBlend();
        Blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        Blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;

        // The quads face either way, and the fragment shader tests the depth: this render pass does not have the
        // scene's
        SetPipeline({.Cull = VK_CULL_MODE_NONE, .DepthTest = false, .DepthWrite = false, .Blend = Blend},
                    m_GlobalRenderPass);
    }

    void DebugLineSubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();
        // The depth image is new
        CreateDescriptorSets();
    }
} // namespace Fling

#endif // WITH_DEBUG_DRAW
