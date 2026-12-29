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
        DestroyAll();
        vkDestroySampler(m_Device->GetVkDevice(), m_Sampler, nullptr);
    }

    VkFramebuffer AntiAliasingSubpass::PrepareFrame(const AntiAliasingMethod t_Method,
                                                    const VkRenderPass t_SceneRenderPass,
                                                    const VkImageView t_DepthView)
    {
        m_Retired.Release([this](const Target& t_Target) { Destroy(t_Target); });
        m_Method = t_Method;
        const bool bEnabled = t_Method != AntiAliasingMethod::Off;
        const bool bHasTarget = m_Target.FrameBuffer != VK_NULL_HANDLE;
        if (bEnabled && !bHasTarget)
        {
            CreateTarget(t_SceneRenderPass, t_DepthView);
        }
        else if (!bEnabled && bHasTarget)
        {
            // A frame on the GPU may still read it, so it is not destroyed yet
            m_Retired.Add(m_Target);
            m_Target = {};
        }
        return m_Target.FrameBuffer;
    }

    void AntiAliasingSubpass::CreateTarget(const VkRenderPass t_SceneRenderPass, const VkImageView t_DepthView)
    {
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
                                       m_Target.Image,
                                       m_Target.Memory);

        VkImageViewCreateInfo ViewInfo = {};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = m_Target.Image;
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = Format;
        ViewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK_RESULT(vkCreateImageView(Dev, &ViewInfo, nullptr, &m_Target.View));

        const std::array<VkImageView, 2> Attachments = {m_Target.View, t_DepthView};
        VkFramebufferCreateInfo FrameBufferInfo = {};
        FrameBufferInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        FrameBufferInfo.renderPass = t_SceneRenderPass;
        FrameBufferInfo.attachmentCount = static_cast<uint32>(Attachments.size());
        FrameBufferInfo.pAttachments = Attachments.data();
        FrameBufferInfo.width = Extent.width;
        FrameBufferInfo.height = Extent.height;
        FrameBufferInfo.layers = 1;
        VK_CHECK_RESULT(vkCreateFramebuffer(Dev, &FrameBufferInfo, nullptr, &m_Target.FrameBuffer));

        m_Target.Pool = m_Program->CreatePool(1);
        m_Target.Set = m_Program->AllocateSet(m_Target.Pool);
        m_Program->Write(m_Target.Set, Fxaa::Bindings{.sceneColor = SampledRef(m_Sampler, m_Target.View)});
    }

    void AntiAliasingSubpass::Resolve(CommandBuffer& t_CmdBuf, const VkRenderPassBeginInfo& t_ScreenPass)
    {
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        t_CmdBuf.EndRenderPass();
        t_CmdBuf.BeginLabel(DebugName());
        MakeSceneReadable(Cmd);
        vkCmdBeginRenderPass(Cmd, &t_ScreenPass, VK_SUBPASS_CONTENTS_INLINE);
        DrawTriangle(Cmd);
        t_CmdBuf.EndLabel();
    }

    void AntiAliasingSubpass::MakeSceneReadable(const VkCommandBuffer t_Cmd) const
    {
        VkImageMemoryBarrier ToRead = {};
        ToRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ToRead.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        ToRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ToRead.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ToRead.srcQueueFamilyIndex = ToRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToRead.image = m_Target.Image;
        ToRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(t_Cmd,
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
        DrawTriangle(t_CmdBuf.GetHandle());
    }

    void AntiAliasingSubpass::DrawTriangle(const VkCommandBuffer t_Cmd) const
    {
        m_Program->BindSet(t_Cmd, m_Target.Set);
        m_GraphicsPipeline->Bind(t_Cmd);
        m_Program->Push(t_Cmd, Fxaa::Settings{.fast = m_Method == AntiAliasingMethod::FxaaFast ? 1 : 0});
        vkCmdDraw(t_Cmd, 3, 1, 0, 0);
    }

    void AntiAliasingSubpass::CreateGraphicsPipeline()
    {
        SetPipeline({.Cull = VK_CULL_MODE_NONE, .DepthTest = false, .DepthWrite = false}, m_GlobalRenderPass);
    }

    void AntiAliasingSubpass::OnSwapchainResized()
    {
        DestroyAll();
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();
    }

    void AntiAliasingSubpass::DestroyAll()
    {
        Destroy(m_Target);
        m_Target = {};
        m_Retired.ReleaseAll([this](const Target& t_Target) { Destroy(t_Target); });
    }

    void AntiAliasingSubpass::Destroy(const Target& t_Target) const
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        // Vulkan ignores a null handle. The set goes with its pool
        vkDestroyDescriptorPool(Dev, t_Target.Pool, nullptr);
        vkDestroyFramebuffer(Dev, t_Target.FrameBuffer, nullptr);
        vkDestroyImageView(Dev, t_Target.View, nullptr);
        vkDestroyImage(Dev, t_Target.Image, nullptr);
        vkFreeMemory(Dev, t_Target.Memory, nullptr);
    }
} // namespace Fling
