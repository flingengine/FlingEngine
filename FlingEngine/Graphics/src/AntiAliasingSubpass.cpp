#include "AntiAliasingSubpass.h"
#include "CommandBuffer.h"
#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <array>

namespace Fling
{
    namespace Fxaa = Shaders::PostProcess::fxaa;

    AntiAliasingSubpass::AntiAliasingSubpass(const LogicalDevice* t_Dev,
                                             const Swapchain* t_Swap,
                                             const VkRenderPass t_GlobalRenderPass,
                                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_GlobalRenderPass(t_GlobalRenderPass)
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE);

        VkSamplerCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Info.magFilter = Info.minFilter = VK_FILTER_LINEAR;
        Info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        Info.addressModeU = Info.addressModeV = Info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK_CHECK_RESULT(vkCreateSampler(m_Device->GetVkDevice(), &Info, nullptr, &m_Sampler));
    }

    AntiAliasingSubpass::~AntiAliasingSubpass()
    {
        // The device is idle
        DestroyTarget();
        vkDestroySampler(m_Device->GetVkDevice(), m_Sampler, nullptr);
    }

    VkFramebuffer AntiAliasingSubpass::GetSceneFrameBuffer(const VkRenderPass t_SceneRenderPass,
                                                           const VkImageView t_DepthView)
    {
        if (m_FrameBuffer != VK_NULL_HANDLE)
        {
            return m_FrameBuffer;
        }
        const VkDevice Dev = m_Device->GetVkDevice();
        const VkExtent2D Extent = m_SwapChain->GetExtents();
        const VkFormat Format = m_SwapChain->GetImageFormat();

        GraphicsHelpers::CreateVkImage(Dev,
                                       Extent.width,
                                       Extent.height,
                                       Format,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       m_Image,
                                       m_Memory);

        VkImageViewCreateInfo ViewInfo = {};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = m_Image;
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = Format;
        ViewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK_RESULT(vkCreateImageView(Dev, &ViewInfo, nullptr, &m_View));

        const std::array<VkImageView, 2> Attachments = {m_View, t_DepthView};
        VkFramebufferCreateInfo FrameBufferInfo = {};
        FrameBufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        FrameBufferInfo.renderPass = t_SceneRenderPass;
        FrameBufferInfo.attachmentCount = static_cast<uint32>(Attachments.size());
        FrameBufferInfo.pAttachments = Attachments.data();
        FrameBufferInfo.width = Extent.width;
        FrameBufferInfo.height = Extent.height;
        FrameBufferInfo.layers = 1;
        VK_CHECK_RESULT(vkCreateFramebuffer(Dev, &FrameBufferInfo, nullptr, &m_FrameBuffer));

        // No frame uses the set here: it is new, or the device was idle when the last image went
        if (m_Set == VK_NULL_HANDLE)
        {
            m_Set = AllocateSets(1)[0];
        }
        m_Program->Write(m_Set, Fxaa::Bindings{.sceneColor = SampledRef(m_Sampler, m_View)});
        return m_FrameBuffer;
    }

    void AntiAliasingSubpass::MakeSceneReadable(CommandBuffer& t_CmdBuf) const
    {
        VkImageMemoryBarrier ToRead = {};
        ToRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ToRead.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        ToRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ToRead.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ToRead.srcQueueFamilyIndex = ToRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToRead.image = m_Image;
        ToRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(t_CmdBuf.GetHandle(),
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &ToRead);
    }

    void AntiAliasingSubpass::Draw(CommandBuffer& t_CmdBuf,
                                   const uint32 t_ActiveFrameInFlight,
                                   const RenderSnapshot& t_Snapshot,
                                   const float DeltaTime)
    {
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        m_Program->BindSet(Cmd, m_Set);
        m_GraphicsPipeline->Bind(Cmd);
        vkCmdDraw(Cmd, 3, 1, 0, 0);
    }

    void AntiAliasingSubpass::CreateGraphicsPipeline()
    {
        SetPipeline({.Cull = VK_CULL_MODE_NONE, .DepthTest = false, .DepthWrite = false}, m_GlobalRenderPass);
    }

    void AntiAliasingSubpass::OnSwapchainResized()
    {
        DestroyTarget();
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();
    }

    void AntiAliasingSubpass::DestroyTarget()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        // Vulkan ignores a null handle
        vkDestroyFramebuffer(Dev, m_FrameBuffer, nullptr);
        vkDestroyImageView(Dev, m_View, nullptr);
        vkDestroyImage(Dev, m_Image, nullptr);
        vkFreeMemory(Dev, m_Memory, nullptr);
        m_FrameBuffer = VK_NULL_HANDLE;
        m_View = VK_NULL_HANDLE;
        m_Image = VK_NULL_HANDLE;
        m_Memory = VK_NULL_HANDLE;
    }
} // namespace Fling
