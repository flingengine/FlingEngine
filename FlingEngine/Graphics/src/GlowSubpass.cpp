#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "FrameBuffer.h"
#include "FrameSync.h"
#include "GlowSubpass.h"
#include "GraphicsHelpers.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "Profiler.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <algorithm>

namespace Fling
{
    namespace Down = Shaders::Glow::glow_down;
    namespace Up = Shaders::Glow::glow_up;
    namespace Composite = Shaders::Glow::composite;

    namespace
    {
        /** Every Vulkan device can sample it with a linear filter and store to it */
        constexpr VkFormat GlowFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        constexpr uint32 MaxLevels = 8;
        /** The smallest level has at least this many pixels on its short side, or it moves in visible steps */
        constexpr uint32 SmallestSide = 8;

        /** Wait for the writes of the compute shader before t_DstStage reads them */
        void WaitForWrites(const VkCommandBuffer t_Cmd, const VkPipelineStageFlags t_DstStage)
        {
            VkMemoryBarrier Barrier = {};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            Barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            Barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(
                t_Cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, t_DstStage, 0, 1, &Barrier, 0, nullptr, 0, nullptr);
        }
    } // namespace

    GlowSubpass::GlowSubpass(const LogicalDevice* t_Dev,
                             const Swapchain* t_Swap,
                             const VkRenderPass t_GlobalRenderPass,
                             const FirstPersonCamera* t_Cam,
                             OffscreenSubpass* t_Offscreen,
                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_GlobalRenderPass(t_GlobalRenderPass),
          m_Camera(t_Cam),
          m_Offscreen(t_Offscreen)
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE && m_Camera && m_Offscreen);
        MakeStep(m_Down, Down::Desc());
        MakeStep(m_Up, Up::Desc());
        m_Supported = m_Down.Pipeline != VK_NULL_HANDLE && m_Up.Pipeline != VK_NULL_HANDLE;
        if (!m_Supported)
        {
            F_LOG_ERROR("There is no glow: its compute shaders did not load");
        }

        VkSamplerCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Info.magFilter = Info.minFilter = VK_FILTER_LINEAR;
        Info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        Info.addressModeU = Info.addressModeV = Info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK_CHECK_RESULT(vkCreateSampler(m_Device->GetVkDevice(), &Info, nullptr, &m_Sampler));

        GraphicsHelpers::CreateCommandPool(&m_CommandPool, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
        for (uint32 i = 0; i < FrameSync::FramesInFlight; ++i)
        {
            m_BlurCmdBufs.push_back(std::make_unique<CommandBuffer>(m_Device, m_CommandPool));
        }
    }

    GlowSubpass::~GlowSubpass()
    {
        // The device is idle. Vulkan ignores a null handle
        const VkDevice Dev = m_Device->GetVkDevice();
        DestroyImages();
        m_RetiredPipelines.ReleaseAll([Dev](const VkPipeline t_Pipeline)
                                      { vkDestroyPipeline(Dev, t_Pipeline, nullptr); });
        for (const Step* Each : {&m_Down, &m_Up})
        {
            vkDestroyPipeline(Dev, Each->Pipeline, nullptr);
            vkDestroyDescriptorPool(Dev, Each->Pool, nullptr);
        }
        vkDestroySampler(Dev, m_Sampler, nullptr);
        m_BlurCmdBufs.clear();
        vkDestroyCommandPool(Dev, m_CommandPool, nullptr);
    }

    void GlowSubpass::MakeStep(Step& t_Step, const ProgramDesc& t_Desc) const
    {
        t_Step.Program = ShaderProgram::Create(t_Desc, m_Device);
        if (t_Step.Program)
        {
            t_Step.Pipeline = t_Step.Program->CreateComputePipeline();
            t_Step.Pool = t_Step.Program->CreatePool(MaxLevels);
        }
    }

    void GlowSubpass::CreateImages()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        const VkExtent2D Full = m_SwapChain->GetExtents();
        VkExtent2D Size = {std::max(Full.width / 2, 1u), std::max(Full.height / 2, 1u)};
        do
        {
            m_Sizes.push_back(Size);
            Size = {std::max(Size.width / 2, 1u), std::max(Size.height / 2, 1u)};
        } while (m_Sizes.size() < MaxLevels && std::min(Size.width, Size.height) >= SmallestSide);

        GraphicsHelpers::CreateVkImage(Dev,
                                       m_Sizes[0].width,
                                       m_Sizes[0].height,
                                       static_cast<uint32>(m_Sizes.size()),
                                       1,
                                       1,
                                       GlowFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       0,
                                       m_Image,
                                       m_Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        for (uint32 i = 0; i < m_Sizes.size(); ++i)
        {
            VkImageViewCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            Info.image = m_Image;
            Info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            Info.format = GlowFormat;
            Info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1};
            VK_CHECK_RESULT(vkCreateImageView(Dev, &Info, nullptr, &m_Levels.emplace_back()));
        }
    }

    void GlowSubpass::DestroyImages()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        for (Step* Each : {&m_Down, &m_Up})
        {
            if (!Each->Sets.empty())
            {
                VK_CHECK_RESULT(vkResetDescriptorPool(Dev, Each->Pool, 0));
                Each->Sets.clear();
            }
        }
        for (const VkImageView View : m_Levels)
        {
            vkDestroyImageView(Dev, View, nullptr);
        }
        m_Levels.clear();
        m_Sizes.clear();
        vkDestroyImage(Dev, m_Image, nullptr);
        vkFreeMemory(Dev, m_Memory, nullptr);
        m_Image = VK_NULL_HANDLE;
        m_Memory = VK_NULL_HANDLE;
    }

    void GlowSubpass::CreateDescriptorSets()
    {
        if (!m_Supported)
        {
            return;
        }
        // At the start, or after a resize with the device idle
        DestroyImages();
        CreateImages();

        auto Level = [this](const size_t t_Level)
        {
            return SampledRef(m_Sampler, m_Levels[t_Level], VK_IMAGE_LAYOUT_GENERAL);
        };
        const SampledRef Emissive(m_Sampler,
                                  m_Offscreen->GetOffscreenFrameBuffer()
                                      ->GetAttachmentAtIndex(OffscreenSubpass::EmissiveAttachment)
                                      ->GetViewHandle());
        for (size_t i = 0; i < m_Levels.size(); ++i)
        {
            m_Down.Sets.push_back(m_Down.Program->AllocateSet(m_Down.Pool));
            m_Down.Program->Write(
                m_Down.Sets[i],
                Down::Bindings{.source = i == 0 ? Emissive : Level(i - 1), .target = StorageImageRef(m_Levels[i])});
        }
        for (size_t i = 0; i + 1 < m_Levels.size(); ++i)
        {
            m_Up.Sets.push_back(m_Up.Program->AllocateSet(m_Up.Pool));
            m_Up.Program->Write(m_Up.Sets[i],
                                Up::Bindings{.source = Level(i + 1), .target = StorageImageRef(m_Levels[i])});
        }

        if (m_Set == VK_NULL_HANDLE)
        {
            m_Set = AllocateSets(1)[0];
        }
        m_Program->Write(m_Set, Composite::Bindings{.glow = Level(0)});
    }

    void GlowSubpass::CreateGraphicsPipeline()
    {
        SetPipeline(
            {.Cull = VK_CULL_MODE_NONE, .DepthTest = false, .DepthWrite = false, .Blend = PipelineState::ScreenBlend()},
            m_GlobalRenderPass);
    }

    void GlowSubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();
        CreateDescriptorSets();
    }

    void GlowSubpass::Dispatch(const VkCommandBuffer t_Cmd, const Step& t_Step, const size_t t_Level) const
    {
        t_Step.Program->BindSet(t_Cmd, t_Step.Sets[t_Level]);
        const uint32* Group = t_Step.Program->GetDesc().GroupSize;
        vkCmdDispatch(t_Cmd,
                      (m_Sizes[t_Level].width + Group[0] - 1) / Group[0],
                      (m_Sizes[t_Level].height + Group[1] - 1) / Group[1],
                      1);
    }

    void GlowSubpass::RecordBlur(CommandBuffer& t_CmdBuf) const
    {
        t_CmdBuf.Begin();
        t_CmdBuf.BeginLabel("Glow.Blur");
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();

        // Every level is written before it is read, so the picture of the last frame can go
        VkImageMemoryBarrier ToGeneral = {};
        ToGeneral.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ToGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        ToGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ToGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ToGeneral.srcQueueFamilyIndex = ToGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToGeneral.image = m_Image;
        ToGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32>(m_Levels.size()), 0, 1};
        vkCmdPipelineBarrier(Cmd,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &ToGeneral);

        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Down.Pipeline);
        for (size_t i = 0; i < m_Down.Sets.size(); ++i)
        {
            Dispatch(Cmd, m_Down, i);
            WaitForWrites(Cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_Up.Pipeline);
        for (size_t i = m_Up.Sets.size(); i-- > 0;)
        {
            Dispatch(Cmd, m_Up, i);
            WaitForWrites(Cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        // The full screen triangle is in the next submission of the queue
        WaitForWrites(Cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        t_CmdBuf.EndLabel();
        t_CmdBuf.End();
    }

    void GlowSubpass::Draw(CommandBuffer& t_CmdBuf,
                           const uint32 t_ActiveFrameInFlight,
                           const RenderSnapshot& t_Snapshot,
                           const float DeltaTime)
    {
        m_RetiredPipelines.Release([this](const VkPipeline t_Pipeline)
                                   { vkDestroyPipeline(m_Device->GetVkDevice(), t_Pipeline, nullptr); });

        const float Strength = VulkanApp::Get().GetGlowStrength();
        m_Recorded = m_Supported && Strength > 0.0f && m_Offscreen->HasEmissive();
        if (!m_Recorded)
        {
            return;
        }
        FLING_PROFILE_SCOPE("Glow.Record");
        RecordBlur(*m_BlurCmdBufs[FrameSync::Slot()]);

        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        m_Program->BindSet(Cmd, m_Set);
        m_Program->Push(
            Cmd,
            Composite::Settings{.scale = Strength * m_Camera->GetExposure() / static_cast<float>(m_Levels.size()),
                                .gamma = m_Camera->GetGamma()});
        m_GraphicsPipeline->Bind(Cmd);
        vkCmdDraw(Cmd, 3, 1, 0, 0);
    }

    void GlowSubpass::GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                                std::vector<VkSemaphore>& t_Deps,
                                                const uint32 t_ActiveFrameIndex,
                                                const uint32 t_CurrentFrameInFlight)
    {
        // After the G-buffer: OffscreenSubpass is before this pass. The frame waits for its semaphore.
        if (m_Recorded)
        {
            t_CmdBuffs.push_back(m_BlurCmdBufs[FrameSync::Slot()].get());
        }
    }

    void GlowSubpass::GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const
    {
        Subpass::GatherPrograms(t_Out);
        for (const Step* Each : {&m_Down, &m_Up})
        {
            if (Each->Program)
            {
                t_Out.push_back(&Each->Program->GetDesc());
            }
        }
    }

    bool GlowSubpass::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
    {
        for (Step* Each : {&m_Down, &m_Up})
        {
            if (!Each->Program || Each->Program->GetDesc().Name != t_Program.File.Desc.Name)
            {
                continue;
            }
            if (Each->Program->Reload(t_Program, t_OutError))
            {
                const VkPipeline Fresh = Each->Program->CreateComputePipeline();
                if (Fresh == VK_NULL_HANDLE)
                {
                    t_OutError = "the driver refused the pipeline";
                    return true;
                }
                m_RetiredPipelines.Add(Each->Pipeline);
                Each->Pipeline = Fresh;
            }
            return true;
        }
        return Subpass::OnProgramCompiled(t_Program, t_OutError);
    }
} // namespace Fling
