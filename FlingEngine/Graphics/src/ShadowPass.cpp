#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "PhyscialDevice.h"
#include "ShadowMath.h"
#include "ShadowPass.h"

#include <algorithm>

namespace Fling
{
    ShadowPass::ShadowPass(const LogicalDevice* t_Device,
                           const uint32 t_CascadeSize,
                           const uint32 t_PointSize,
                           const uint32 t_PointCount)
        : m_Device(t_Device)
    {
        VkAttachmentDescription Depth = {};
        Depth.format = Format;
        Depth.samples = VK_SAMPLE_COUNT_1_BIT;
        Depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        Depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        Depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        Depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        Depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        Depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        const VkAttachmentReference Reference = {0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription Subpass = {};
        Subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        Subpass.pDepthStencilAttachment = &Reference;

        constexpr VkPipelineStageFlags DepthStages =
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        std::array<VkSubpassDependency, 2> Dependencies = {};
        // The lighting of the frame before read the map
        Dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        Dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        Dependencies[0].dstStageMask = DepthStages;
        Dependencies[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        Dependencies[1].srcSubpass = 0;
        Dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        Dependencies[1].srcStageMask = DepthStages;
        Dependencies[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        Dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        Dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        Info.attachmentCount = 1;
        Info.pAttachments = &Depth;
        Info.subpassCount = 1;
        Info.pSubpasses = &Subpass;
        Info.dependencyCount = static_cast<uint32>(Dependencies.size());
        Info.pDependencies = Dependencies.data();
        VK_CHECK_RESULT(vkCreateRenderPass(m_Device->GetVkDevice(), &Info, nullptr, &m_RenderPass));

        // The sampler compares, and filters the four answers where the format can
        const VkFormatProperties Props = m_Device->GetPhysicalDevice()->GetFormatProperties(Format);
        const VkFilter Filter = (Props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                                    ? VK_FILTER_LINEAR
                                    : VK_FILTER_NEAREST;
        VkSamplerCreateInfo Sampler = {};
        Sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Sampler.magFilter = Sampler.minFilter = Filter;
        // Outside the map: lit
        Sampler.addressModeU = Sampler.addressModeV = Sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        Sampler.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        Sampler.compareEnable = VK_TRUE;
        Sampler.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VK_CHECK_RESULT(vkCreateSampler(m_Device->GetVkDevice(), &Sampler, nullptr, &m_Sampler));

        Make(m_Cascades, t_CascadeSize, ShadowMath::CascadeCount);
        Make(m_Points, t_PointSize, std::max(t_PointCount, 1u) * 6);
    }

    ShadowPass::~ShadowPass()
    {
        Destroy(m_Cascades);
        Destroy(m_Points);
        vkDestroySampler(m_Device->GetVkDevice(), m_Sampler, nullptr);
        vkDestroyRenderPass(m_Device->GetVkDevice(), m_RenderPass, nullptr);
    }

    void ShadowPass::Make(Map& t_Map, const uint32 t_Size, const uint32 t_Layers) const
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        t_Map.Size = t_Size;
        GraphicsHelpers::CreateVkImage(Dev,
                                       t_Size,
                                       t_Size,
                                       1,
                                       1,
                                       t_Layers,
                                       Format,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       0,
                                       t_Map.Image,
                                       t_Map.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        VkImageViewCreateInfo View = {};
        View.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        View.image = t_Map.Image;
        View.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        View.format = Format;
        View.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, t_Layers};
        VK_CHECK_RESULT(vkCreateImageView(Dev, &View, nullptr, &t_Map.View));

        for (uint32 i = 0; i < t_Layers; ++i)
        {
            View.viewType = VK_IMAGE_VIEW_TYPE_2D;
            View.subresourceRange.baseArrayLayer = i;
            View.subresourceRange.layerCount = 1;
            VK_CHECK_RESULT(vkCreateImageView(Dev, &View, nullptr, &t_Map.Layers.emplace_back()));
            VkFramebufferCreateInfo Frame = {};
            Frame.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            Frame.renderPass = m_RenderPass;
            Frame.attachmentCount = 1;
            Frame.pAttachments = &t_Map.Layers.back();
            Frame.width = Frame.height = t_Size;
            Frame.layers = 1;
            VK_CHECK_RESULT(vkCreateFramebuffer(Dev, &Frame, nullptr, &t_Map.Frames.emplace_back()));
        }

        // A layer that no frame draws into is in the layout that the lighting expects all the same
        VkCommandBuffer Cmd = GraphicsHelpers::BeginSingleTimeCommands();
        GraphicsHelpers::SetImageLayout(Cmd,
                                        t_Map.Image,
                                        VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, t_Layers},
                                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        GraphicsHelpers::EndSingleTimeCommands(Cmd);
    }

    void ShadowPass::Destroy(Map& t_Map) const
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        for (const VkFramebuffer Frame : t_Map.Frames)
        {
            vkDestroyFramebuffer(Dev, Frame, nullptr);
        }
        for (const VkImageView Layer : t_Map.Layers)
        {
            vkDestroyImageView(Dev, Layer, nullptr);
        }
        vkDestroyImageView(Dev, t_Map.View, nullptr);
        vkDestroyImage(Dev, t_Map.Image, nullptr);
        vkFreeMemory(Dev, t_Map.Memory, nullptr);
    }

    void ShadowPass::Begin(const VkCommandBuffer t_Cmd, const uint32 t_View) const
    {
        const bool bCascade = t_View < ShadowMath::CascadeCount;
        const Map& Target = bCascade ? m_Cascades : m_Points;
        VkClearValue Clear = {};
        Clear.depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        Info.renderPass = m_RenderPass;
        Info.framebuffer = Target.Frames[bCascade ? t_View : t_View - ShadowMath::CascadeCount];
        Info.renderArea.extent = {Target.Size, Target.Size};
        Info.clearValueCount = 1;
        Info.pClearValues = &Clear;
        vkCmdBeginRenderPass(t_Cmd, &Info, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport Viewport =
            Initializers::Viewport(static_cast<float>(Target.Size), static_cast<float>(Target.Size), 0.0f, 1.0f);
        const VkRect2D Scissor = Initializers::Rect2D(Target.Size, Target.Size, 0, 0);
        vkCmdSetViewport(t_Cmd, 0, 1, &Viewport);
        vkCmdSetScissor(t_Cmd, 0, 1, &Scissor);
    }
} // namespace Fling
