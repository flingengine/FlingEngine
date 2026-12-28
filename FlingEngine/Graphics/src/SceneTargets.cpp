#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "SceneTargets.h"

#include <array>

namespace Fling
{
    SceneTargets::SceneTargets(const LogicalDevice* t_Device,
                               const VkFormat t_DepthFormat,
                               const VkFormat t_EmissiveFormat)
        : m_Device(t_Device), m_DepthFormat(t_DepthFormat)
    {
        m_Scene.Pass = MakePass(SceneFormat, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_UNDEFINED, true);
        m_Emissive.Pass =
            MakePass(t_EmissiveFormat, VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
        m_Display.Pass = MakePass(DisplayFormat, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, false);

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
        for (const Target* Each : {&m_Scene, &m_Emissive, &m_Display})
        {
            vkDestroyRenderPass(Dev, Each->Pass, nullptr);
        }
        vkDestroySampler(Dev, m_Sampler, nullptr);
    }

    VkRenderPass SceneTargets::MakePass(const VkFormat t_Color,
                                        const VkAttachmentLoadOp t_Load,
                                        const VkImageLayout t_Before,
                                        const bool t_Depth) const
    {
        std::array<VkAttachmentDescription, 2> Attachments = {};
        Attachments[0].format = t_Color;
        Attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
        Attachments[0].loadOp = t_Load;
        Attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        Attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        Attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        Attachments[0].initialLayout = t_Before;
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
        Subpass.pDepthStencilAttachment = t_Depth ? &Depth : nullptr;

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
        Info.attachmentCount = t_Depth ? 2 : 1;
        Info.pAttachments = Attachments.data();
        Info.subpassCount = 1;
        Info.pSubpasses = &Subpass;
        Info.dependencyCount = static_cast<uint32>(Dependencies.size());
        Info.pDependencies = Dependencies.data();
        VkRenderPass Out = VK_NULL_HANDLE;
        VK_CHECK_RESULT(vkCreateRenderPass(m_Device->GetVkDevice(), &Info, nullptr, &Out));
        return Out;
    }

    SceneTargets::Image SceneTargets::MakeImage(const VkFormat t_Format) const
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        Image Out;
        GraphicsHelpers::CreateVkImage(Dev,
                                       m_Size.width,
                                       m_Size.height,
                                       t_Format,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       Out.Handle,
                                       Out.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        VkImageViewCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        Info.image = Out.Handle;
        Info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        Info.format = t_Format;
        Info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK_RESULT(vkCreateImageView(Dev, &Info, nullptr, &Out.View));
        return Out;
    }

    void SceneTargets::DestroyImages()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        for (Target* Each : {&m_Scene, &m_Emissive, &m_Display})
        {
            vkDestroyFramebuffer(Dev, Each->Frame, nullptr);
            Each->Frame = VK_NULL_HANDLE;
        }
        for (Image* Each : {&m_SceneImage, &m_DisplayImage})
        {
            vkDestroyImageView(Dev, Each->View, nullptr);
            vkDestroyImage(Dev, Each->Handle, nullptr);
            vkFreeMemory(Dev, Each->Memory, nullptr);
            *Each = {};
        }
    }

    void SceneTargets::Resize(const VkExtent2D t_Size, const VkImageView t_Depth, const VkImageView t_Emissive)
    {
        DestroyImages();
        m_Size = t_Size;
        m_SceneImage = MakeImage(SceneFormat);
        m_DisplayImage = MakeImage(DisplayFormat);

        auto MakeFrame = [this](Target& t_Target, const VkImageView t_Color, const VkImageView t_With)
        {
            const std::array<VkImageView, 2> Views = {t_Color, t_With};
            VkFramebufferCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            Info.renderPass = t_Target.Pass;
            Info.attachmentCount = t_With != VK_NULL_HANDLE ? 2 : 1;
            Info.pAttachments = Views.data();
            Info.width = m_Size.width;
            Info.height = m_Size.height;
            Info.layers = 1;
            VK_CHECK_RESULT(vkCreateFramebuffer(m_Device->GetVkDevice(), &Info, nullptr, &t_Target.Frame));
        };
        MakeFrame(m_Scene, m_SceneImage.View, t_Depth);
        MakeFrame(m_Emissive, t_Emissive, t_Depth);
        MakeFrame(m_Display, m_DisplayImage.View, VK_NULL_HANDLE);
    }

    void SceneTargets::Begin(const VkCommandBuffer t_Cmd, const Target& t_Target) const
    {
        std::array<VkClearValue, 2> Clears = {};
        Clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderPassBeginInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        Info.renderPass = t_Target.Pass;
        Info.framebuffer = t_Target.Frame;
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
