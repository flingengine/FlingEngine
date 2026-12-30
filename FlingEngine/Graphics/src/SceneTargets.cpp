#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "SceneTargets.h"

#include <array>

namespace Fling
{
    SceneTargets::SceneTargets(const LogicalDevice* t_Device, const VkFormat t_DepthFormat)
        : m_Device(t_Device), m_DepthFormat(t_DepthFormat)
    {
        MakePass();

        VkSamplerCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Info.magFilter = Info.minFilter = VK_FILTER_LINEAR;
        Info.addressModeU = Info.addressModeV = Info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK_CHECK_RESULT(vkCreateSampler(m_Device->GetVkDevice(), &Info, nullptr, &m_Sampler));
    }

    SceneTargets::~SceneTargets()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        DestroyImages();
        vkDestroyRenderPass(Dev, m_Pass, nullptr);
        vkDestroySampler(Dev, m_Sampler, nullptr);
    }

    void SceneTargets::MakePass()
    {
        std::array<VkAttachmentDescription, 2> Attachments = {};
        Attachments[0].format = SceneFormat;
        Attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
        Attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        Attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        Attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        Attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        Attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        Attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        // The depth of the G-buffer: read, and left as it was
        Attachments[1] = Attachments[0];
        Attachments[1].format = m_DepthFormat;
        Attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        Attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        Attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

        const VkAttachmentReference Color = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference Depth = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        VkSubpassDescription Subpass = {};
        Subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        Subpass.colorAttachmentCount = 1;
        Subpass.pColorAttachments = &Color;
        Subpass.pDepthStencilAttachment = &Depth;

        std::array<VkSubpassDependency, 2> Dependencies = {};
        Dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        Dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        Dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        Dependencies[0].dstStageMask = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
        Dependencies[0].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        Dependencies[1].srcSubpass = 0;
        Dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        Dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        Dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        Dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        Dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        VkRenderPassCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        Info.attachmentCount = static_cast<uint32>(Attachments.size());
        Info.pAttachments = Attachments.data();
        Info.subpassCount = 1;
        Info.pSubpasses = &Subpass;
        Info.dependencyCount = static_cast<uint32>(Dependencies.size());
        Info.pDependencies = Dependencies.data();
        VK_CHECK_RESULT(vkCreateRenderPass(m_Device->GetVkDevice(), &Info, nullptr, &m_Pass));
    }

    void SceneTargets::DestroyImages()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        vkDestroyFramebuffer(Dev, m_Frame, nullptr);
        m_Frame = VK_NULL_HANDLE;
        vkDestroyImageView(Dev, m_SceneImage.View, nullptr);
        vkDestroyImage(Dev, m_SceneImage.Handle, nullptr);
        vkFreeMemory(Dev, m_SceneImage.Memory, nullptr);
        m_SceneImage = {};
    }

    void SceneTargets::Resize(const VkExtent2D t_Size, const VkImageView t_Depth)
    {
        DestroyImages();
        m_Size = t_Size;

        const VkDevice Dev = m_Device->GetVkDevice();
        GraphicsHelpers::CreateVkImage(Dev,
                                       m_Size.width,
                                       m_Size.height,
                                       SceneFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       m_SceneImage.Handle,
                                       m_SceneImage.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        VkImageViewCreateInfo View = {};
        View.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        View.image = m_SceneImage.Handle;
        View.viewType = VK_IMAGE_VIEW_TYPE_2D;
        View.format = SceneFormat;
        View.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK_RESULT(vkCreateImageView(Dev, &View, nullptr, &m_SceneImage.View));

        const std::array<VkImageView, 2> Views = {m_SceneImage.View, t_Depth};
        VkFramebufferCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        Info.renderPass = m_Pass;
        Info.attachmentCount = static_cast<uint32>(Views.size());
        Info.pAttachments = Views.data();
        Info.width = m_Size.width;
        Info.height = m_Size.height;
        Info.layers = 1;
        VK_CHECK_RESULT(vkCreateFramebuffer(Dev, &Info, nullptr, &m_Frame));
    }

    void SceneTargets::BeginScene(const VkCommandBuffer t_Cmd) const
    {
        std::array<VkClearValue, 2> Clears = {};
        Clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderPassBeginInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        Info.renderPass = m_Pass;
        Info.framebuffer = m_Frame;
        Info.renderArea.extent = m_Size;
        Info.clearValueCount = static_cast<uint32>(Clears.size());
        Info.pClearValues = Clears.data();
        vkCmdBeginRenderPass(t_Cmd, &Info, VK_SUBPASS_CONTENTS_INLINE);

        const VkViewport Viewport =
            Initializers::Viewport(static_cast<float>(m_Size.width), static_cast<float>(m_Size.height), 0.0f, 1.0f);
        const VkRect2D Scissor = Initializers::Rect2D(m_Size.width, m_Size.height, 0, 0);
        vkCmdSetViewport(t_Cmd, 0, 1, &Viewport);
        vkCmdSetScissor(t_Cmd, 0, 1, &Scissor);
    }
} // namespace Fling
