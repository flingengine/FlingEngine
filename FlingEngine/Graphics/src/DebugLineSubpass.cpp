#include "Buffer.h"
#include "CommandBuffer.h"
#include "DebugDraw.h"
#include "DebugLineSubpass.h"
#include "FirstPersonCamera.h"
#include "FrameBuffer.h"
#include "GraphicsHelpers.h"
#include "GraphicsPipeline.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "Profiler.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <cstring>

namespace Fling
{
    namespace
    {
        constexpr VkMemoryPropertyFlags MappedMemory =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        constexpr size_t FirstCapacity = 1024;

        /** debug_line.vert makes a quad of each line */
        constexpr uint32 VerticesPerLine = 6;
    } // namespace

    DebugLineSubpass::DebugLineSubpass(const LogicalDevice* t_Dev,
                                       const Swapchain* t_Swap,
                                       VkRenderPass t_GlobalRenderPass,
                                       const FirstPersonCamera* t_Cam,
                                       FrameBuffer* t_OffscreenDep,
                                       std::shared_ptr<Fling::Shader> t_Vert,
                                       std::shared_ptr<Fling::Shader> t_Frag)
        : Subpass(t_Dev, t_Swap, t_Vert, t_Frag),
          m_GlobalRenderPass(t_GlobalRenderPass),
          m_Camera(t_Cam),
          m_OffscreenFrameBuf(t_OffscreenDep)
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE && m_Camera && m_OffscreenFrameBuf);

        for (SlotResources& Slot : m_Slots)
        {
            Slot.Ubo = std::make_unique<Buffer>(sizeof(ViewUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, MappedMemory);
            Slot.Ubo->MapMemory(sizeof(ViewUbo));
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
        EnsureCapacity(Slot, Lines.size());
        memcpy(Slot.Lines->m_MappedMem, Lines.data(), Lines.size() * sizeof(DebugLine));

        // Invert the projection Y to match the Vulkan clip space, like the other passes
        glm::mat4 Projection = m_Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;
        const VkExtent2D Extents = m_SwapChain->GetExtents();

        ViewUbo Ubo;
        Ubo.ViewProjection = Projection * m_Camera->GetViewMatrix();
        Ubo.Viewport = glm::vec2(static_cast<float>(Extents.width), static_cast<float>(Extents.height));
        // depth = (P[2][2] * z + P[3][2]) / -z, solved for the distance -z
        Ubo.DepthToDistance = glm::vec2(Projection[2][2], Projection[3][2]);
        memcpy(Slot.Ubo->m_MappedMem, &Ubo, sizeof(Ubo));

        vkCmdBindDescriptorSets(t_CmdBuf.GetHandle(),
                                VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_GraphicsPipeline->GetPipelineLayout(),
                                0,
                                1,
                                &Slot.Set,
                                0,
                                nullptr);
        vkCmdBindPipeline(t_CmdBuf.GetHandle(), VK_PIPELINE_BIND_POINT_GRAPHICS, m_GraphicsPipeline->GetPipeline());
        vkCmdDraw(t_CmdBuf.GetHandle(), static_cast<uint32>(Lines.size()) * VerticesPerLine, 1, 0, 0);
    }

    void DebugLineSubpass::EnsureCapacity(SlotResources& t_Slot, const size_t t_Count)
    {
        if (t_Slot.Capacity >= t_Count)
        {
            return;
        }
        size_t Capacity = Math::Max(t_Slot.Capacity, FirstCapacity);
        while (Capacity < t_Count)
        {
            Capacity *= 2;
        }
        // The last frame of this slot is done, so its buffer can go and its set can change now
        const VkDeviceSize Size = Capacity * sizeof(DebugLine);
        t_Slot.Lines = std::make_unique<Buffer>(Size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MappedMemory);
        t_Slot.Lines->MapMemory(Size);
        t_Slot.Capacity = Capacity;
        WriteDescriptorSet(t_Slot);
    }

    void DebugLineSubpass::CreateDescriptorSets(VkDescriptorPool t_Pool)
    {
        for (SlotResources& Slot : m_Slots)
        {
            const VkDescriptorSetLayout Layout = m_GraphicsPipeline->GetDescriptorSetLayout();
            VkDescriptorSetAllocateInfo AllocInfo = {};
            AllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            AllocInfo.descriptorPool = t_Pool;
            AllocInfo.descriptorSetCount = 1;
            AllocInfo.pSetLayouts = &Layout;
            VK_CHECK_RESULT(vkAllocateDescriptorSets(m_Device->GetVkDevice(), &AllocInfo, &Slot.Set));
        }
        // EnsureCapacity writes a set when its slot first has lines
    }

    void DebugLineSubpass::WriteDescriptorSet(const SlotResources& t_Slot)
    {
        const VkDescriptorBufferInfo LinesInfo = {t_Slot.Lines->GetVkBuffer(), 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet LinesWrite = {};
        LinesWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        LinesWrite.dstSet = t_Slot.Set;
        LinesWrite.dstBinding = 0;
        LinesWrite.descriptorCount = 1;
        LinesWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        LinesWrite.pBufferInfo = &LinesInfo;

        // The G-buffer passes leave the depth in this layout
        VkDescriptorImageInfo DepthInfo = Initializers::DescriptorImageInfo(
            m_OffscreenFrameBuf->GetSamplerHandle(),
            m_OffscreenFrameBuf->GetAttachmentAtIndex(OffscreenSubpass::DepthAttachment)->GetViewHandle(),
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

        const std::array<VkWriteDescriptorSet, 3> Writes = {
            LinesWrite,
            Initializers::WriteDescriptorSetUniform(t_Slot.Ubo.get(), t_Slot.Set, 1),
            Initializers::WriteDescriptorSet(t_Slot.Set, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, &DepthInfo),
        };
        vkUpdateDescriptorSets(m_Device->GetVkDevice(), static_cast<uint32>(Writes.size()), Writes.data(), 0, nullptr);
    }

    void DebugLineSubpass::CreateGraphicsPipeline()
    {
        // The vertex shader makes the quads, which face either way
        m_GraphicsPipeline->m_HasVertexInput = false;
        m_GraphicsPipeline->m_RasterizationState = Initializers::PipelineRasterizationStateCreateInfo(
            VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE);

        // The fragment shader tests the depth: this render pass does not have the scene's
        m_GraphicsPipeline->m_DepthStencilState.depthTestEnable = VK_FALSE;
        m_GraphicsPipeline->m_DepthStencilState.depthWriteEnable = VK_FALSE;

        VkPipelineColorBlendAttachmentState& Blend = m_GraphicsPipeline->m_ColorBlendAttachmentStates[0];
        Blend.blendEnable = VK_TRUE;
        Blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        Blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        Blend.colorBlendOp = VK_BLEND_OP_ADD;
        // The alpha of the frame stays as it is
        Blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        Blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        Blend.alphaBlendOp = VK_BLEND_OP_ADD;

        m_GraphicsPipeline->CreateGraphicsPipeline(m_GlobalRenderPass, nullptr);
    }

    void DebugLineSubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();

        // The depth image is new. The device is idle
        for (const SlotResources& Slot : m_Slots)
        {
            if (Slot.Lines)
            {
                WriteDescriptorSet(Slot);
            }
        }
    }
} // namespace Fling
