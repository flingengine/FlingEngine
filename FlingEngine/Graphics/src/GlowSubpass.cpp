#include "CommandBuffer.h"
#include "ForwardPass.h"
#include "FrameBuffer.h"
#include "GlowSubpass.h"
#include "GraphicsHelpers.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "OffscreenSubpass.h"
#include "Profiler.h"
#include "SwapChain.h"
#include "VulkanApp.h"

#include <algorithm>

namespace Fling
{
    namespace Down = Shaders::Glow::glow_down;
    namespace Up = Shaders::Glow::glow_up;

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
                             const OffscreenSubpass* t_Offscreen,
                             const ForwardPass* t_Forward,
                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Offscreen(t_Offscreen), m_Forward(t_Forward)
    {
        assert(m_Offscreen && m_Forward);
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

        // The tone map pass binds it also in a frame with no glow
        VkCommandBuffer Cmd = GraphicsHelpers::BeginSingleTimeCommands();
        GraphicsHelpers::SetImageLayout(Cmd,
                                        m_Image,
                                        VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_IMAGE_LAYOUT_GENERAL,
                                        {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32>(m_Levels.size()), 0, 1},
                                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        GraphicsHelpers::EndSingleTimeCommands(Cmd);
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
        // At the start, or after a resize with the device idle
        DestroyImages();
        CreateImages();
        if (!m_Supported)
        {
            return;
        }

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
    }

    void GlowSubpass::CreateGraphicsPipeline()
    {
    }

    void GlowSubpass::OnSwapchainResized()
    {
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
        // The tone map pass reads the result
        WaitForWrites(Cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        t_CmdBuf.EndLabel();
    }

    void GlowSubpass::Draw(CommandBuffer& t_CmdBuf,
                           const uint32 t_ActiveFrameInFlight,
                           const RenderSnapshot& t_Snapshot,
                           const float DeltaTime)
    {
        m_RetiredPipelines.Release([this](const VkPipeline t_Pipeline)
                                   { vkDestroyPipeline(m_Device->GetVkDevice(), t_Pipeline, nullptr); });

        const float Strength = VulkanApp::Get().GetGlowStrength();
        m_Scale = 0.0f;
        const bool bParticles = m_Forward->HasGlow();
        if (!m_Supported || Strength <= 0.0f || !(m_Offscreen->HasEmissive() || bParticles))
        {
            return;
        }
        FLING_PROFILE_SCOPE("Glow.Record");
        if (bParticles)
        {
            m_Forward->RecordGlow(t_CmdBuf.GetHandle());
        }
        RecordBlur(t_CmdBuf);
        m_Scale = Strength / static_cast<float>(m_Levels.size());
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
