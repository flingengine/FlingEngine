#include "FrameUploader.h"
#include "GraphicsHelpers.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "OcclusionCuller.h"
#include "OcclusionTest.h"
#include "PhyscialDevice.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace Fling
{
    namespace Cull = Shaders::Occlusion::cull;
    namespace Hiz = Shaders::Occlusion::hiz_downsample;

    static_assert(sizeof(OcclusionSlot) == sizeof(Cull::Slot) &&
                  offsetof(OcclusionSlot, BoundsMin) == offsetof(Cull::Slot, BoundsMin) &&
                  offsetof(OcclusionSlot, BoundsMax) == offsetof(Cull::Slot, BoundsMax) &&
                  offsetof(OcclusionSlot, Info) == offsetof(Cull::Slot, Info) &&
                  offsetof(OcclusionSlot, FromPos) == offsetof(Cull::Slot, FromPos) &&
                  offsetof(OcclusionSlot, FromRot) == offsetof(Cull::Slot, FromRot) &&
                  offsetof(OcclusionSlot, FromScale) == offsetof(Cull::Slot, FromScale) &&
                  offsetof(OcclusionSlot, ToPos) == offsetof(Cull::Slot, ToPos) &&
                  offsetof(OcclusionSlot, ToRot) == offsetof(Cull::Slot, ToRot) &&
                  offsetof(OcclusionSlot, ToScale) == offsetof(Cull::Slot, ToScale));
    // The render pass reads the commands that the shader writes
    static_assert(sizeof(Cull::DrawCmd) == sizeof(VkDrawIndexedIndirectCommand) &&
                  offsetof(Cull::DrawCmd, indexCount) == offsetof(VkDrawIndexedIndirectCommand, indexCount) &&
                  offsetof(Cull::DrawCmd, instanceCount) == offsetof(VkDrawIndexedIndirectCommand, instanceCount) &&
                  offsetof(Cull::DrawCmd, firstIndex) == offsetof(VkDrawIndexedIndirectCommand, firstIndex) &&
                  offsetof(Cull::DrawCmd, vertexOffset) == offsetof(VkDrawIndexedIndirectCommand, vertexOffset) &&
                  offsetof(Cull::DrawCmd, firstInstance) == offsetof(VkDrawIndexedIndirectCommand, firstInstance));
    static_assert(sizeof(Cull::Params::Planes) / sizeof(glm::vec4) == Frustum::Count);

    namespace
    {
        constexpr VkFormat PyramidFormat = VK_FORMAT_R32_SFLOAT;
        constexpr uint32 MaxLevels = 16;
        constexpr VkMemoryPropertyFlags HostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        /** The buffers that the CPU fills each frame are in GPU memory: the frame's upload copies into them */
        constexpr VkMemoryPropertyFlags DeviceLocal = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        /** The work groups that cover t_Count items */
        uint32 GroupCount(const uint32 t_Count, const uint32 t_GroupSize)
        {
            return (t_Count + t_GroupSize - 1) / t_GroupSize;
        }

        void ComputeBarrier(VkCommandBuffer t_Cmd,
                            const VkPipelineStageFlags t_SrcStage,
                            const VkAccessFlags t_SrcAccess,
                            const VkPipelineStageFlags t_DstStage,
                            const VkAccessFlags t_DstAccess)
        {
            VkMemoryBarrier Barrier = {};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            Barrier.srcAccessMask = t_SrcAccess;
            Barrier.dstAccessMask = t_DstAccess;
            vkCmdPipelineBarrier(t_Cmd, t_SrcStage, t_DstStage, 0, 1, &Barrier, 0, nullptr, 0, nullptr);
        }
    } // namespace

    OcclusionCuller::OcclusionCuller(const LogicalDevice* t_Device, FrameUploader* t_Uploader)
        : m_Device(t_Device), m_Uploader(t_Uploader)
    {
        assert(m_Device);
        m_Cull = ShaderProgram::Create(Cull::Desc(), m_Device);
        m_Downsample = ShaderProgram::Create(Hiz::Desc(), m_Device);
        if (m_Cull && m_Downsample)
        {
            m_CullPipeline = m_Cull->CreateComputePipeline();
            m_DownsamplePipeline = m_Downsample->CreateComputePipeline();
        }
        if (m_CullPipeline == VK_NULL_HANDLE || m_DownsamplePipeline == VK_NULL_HANDLE)
        {
            F_LOG_WARN("Occlusion culling is off: its compute shaders did not load");
            return;
        }
        const VkDevice Dev = m_Device->GetVkDevice();

        VkSamplerCreateInfo SamplerInfo = {};
        SamplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        SamplerInfo.magFilter = VK_FILTER_NEAREST;
        SamplerInfo.minFilter = VK_FILTER_NEAREST;
        SamplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        SamplerInfo.addressModeU = SamplerInfo.addressModeV = SamplerInfo.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        SamplerInfo.maxLod = static_cast<float>(MaxLevels);
        VK_CHECK_RESULT(vkCreateSampler(Dev, &SamplerInfo, nullptr, &m_Sampler));

        m_CullPool = m_Cull->CreatePool(1);
        m_CullSet = m_Cull->AllocateSet(m_CullPool);
        // One set for each level of the pyramid
        m_DownsamplePool = m_Downsample->CreatePool(MaxLevels);

        m_Params = new TypedBuffer<Cull::Params>(
            1, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, DeviceLocal);
        m_Stats = new TypedBuffer<Cull::Stats>(1,
                                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                               DeviceLocal);
        for (TypedBuffer<Cull::Stats>*& Each : m_Readback)
        {
            Each = new TypedBuffer<Cull::Stats>(1, VK_BUFFER_USAGE_TRANSFER_DST_BIT, HostVisible);
            Each->MapMemory();
            *Each->Mapped() = {};
        }

        m_Supported = true;
    }

    OcclusionCuller::~OcclusionCuller()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        DestroyPyramid();
        m_Retired.ReleaseAll([](Buffer* t_Buffer) { delete t_Buffer; });
        m_RetiredPipelines.ReleaseAll([Dev](const VkPipeline t_Pipeline)
                                      { vkDestroyPipeline(Dev, t_Pipeline, nullptr); });
        for (Buffer* Each : m_Readback)
        {
            delete Each;
        }
        delete m_Params;
        delete m_Slots;
        delete m_Draw2;
        delete m_Visible;
        delete m_Stats;
        // Vulkan ignores a null handle
        vkDestroySampler(Dev, m_Sampler, nullptr);
        vkDestroyDescriptorPool(Dev, m_CullPool, nullptr);
        vkDestroyDescriptorPool(Dev, m_DownsamplePool, nullptr);
        vkDestroyPipeline(Dev, m_CullPipeline, nullptr);
        vkDestroyPipeline(Dev, m_DownsamplePipeline, nullptr);
    }

    void OcclusionCuller::DestroyPyramid()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        if (!m_DownsampleSets.empty())
        {
            VK_CHECK_RESULT(vkResetDescriptorPool(Dev, m_DownsamplePool, 0));
            m_DownsampleSets.clear();
        }
        for (VkImageView View : m_LevelViews)
        {
            vkDestroyImageView(Dev, View, nullptr);
        }
        m_LevelViews.clear();
        if (m_PyramidAllLevels != VK_NULL_HANDLE)
        {
            vkDestroyImageView(Dev, m_PyramidAllLevels, nullptr);
            m_PyramidAllLevels = VK_NULL_HANDLE;
        }
        if (m_PyramidImage != VK_NULL_HANDLE)
        {
            vkDestroyImage(Dev, m_PyramidImage, nullptr);
            m_PyramidImage = VK_NULL_HANDLE;
        }
        if (m_PyramidMemory != VK_NULL_HANDLE)
        {
            vkFreeMemory(Dev, m_PyramidMemory, nullptr);
            m_PyramidMemory = VK_NULL_HANDLE;
        }
    }

    void OcclusionCuller::SetDepth(const VkImageView t_DepthView,
                                   const uint32 t_Width,
                                   const uint32 t_Height,
                                   const VkFormat t_DepthFormat)
    {
        if (!m_Supported)
        {
            return;
        }
        const PhysicalDevice* Phys = m_Device->GetPhysicalDevice();
        const bool bSampleDepth =
            (Phys->GetFormatProperties(t_DepthFormat).optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
        const bool bStorage =
            (Phys->GetFormatProperties(PyramidFormat).optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        const uint32 Levels = DepthPyramid::LevelsFor(t_Width, t_Height);
        if (!bSampleDepth || !bStorage || Levels > MaxLevels)
        {
            F_LOG_WARN("Occlusion culling is off: the device cannot sample the depth format or store the pyramid");
            m_Supported = false;
            return;
        }

        const VkDevice Dev = m_Device->GetVkDevice();
        DestroyPyramid();
        m_Width = t_Width;
        m_Height = t_Height;
        m_DepthView = t_DepthView;

        GraphicsHelpers::CreateVkImage(Dev,
                                       t_Width,
                                       t_Height,
                                       Levels,
                                       1,
                                       1,
                                       PyramidFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       0,
                                       m_PyramidImage,
                                       m_PyramidMemory,
                                       VK_SAMPLE_COUNT_1_BIT);

        auto MakeView = [&](const uint32 t_Base, const uint32 t_Count)
        {
            VkImageViewCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            Info.image = m_PyramidImage;
            Info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            Info.format = PyramidFormat;
            Info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, t_Base, t_Count, 0, 1};
            VkImageView View = VK_NULL_HANDLE;
            VK_CHECK_RESULT(vkCreateImageView(Dev, &Info, nullptr, &View));
            return View;
        };
        m_PyramidAllLevels = MakeView(0, Levels);
        for (uint32 L = 0; L < Levels; ++L)
        {
            m_LevelViews.push_back(MakeView(L, 1));
        }

        // One set per level: the source (the depth, then the level above) and the level it writes
        for (uint32 L = 0; L < Levels; ++L)
        {
            m_DownsampleSets.push_back(m_Downsample->AllocateSet(m_DownsamplePool));
            m_Downsample->Write(
                m_DownsampleSets[L],
                Hiz::Bindings{
                    .uSrc = L == 0 ? SampledRef(m_Sampler, m_DepthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
                                   : SampledRef(m_Sampler, m_LevelViews[L - 1], VK_IMAGE_LAYOUT_GENERAL),
                    .uDst = StorageImageRef(m_LevelViews[L])});
        }

        WriteCullDescriptors();
    }

    bool OcclusionCuller::EnsureCapacity(const size_t t_Slots, DrawBuffer* t_Draw1)
    {
        if (!m_Supported)
        {
            return false;
        }
        if (m_Slots != nullptr && m_Capacity >= t_Slots && m_Draw1 == t_Draw1)
        {
            return false;
        }

        if (m_Capacity < t_Slots || m_Slots == nullptr)
        {
            const size_t Capacity = std::max<size_t>(t_Slots, 64);
            const bool bReplace = m_Slots != nullptr;
            if (bReplace)
            {
                // The sets of the frames in flight point at the old buffers: let those frames finish first
                m_Device->WaitForIdle();
            }
            for (Buffer* Old : std::initializer_list<Buffer*>{m_Slots, m_Draw2, m_Visible})
            {
                if (Old != nullptr)
                {
                    m_Retired.Add(Old);
                }
            }
            m_Slots = new TypedBuffer<Cull::Slot>(
                Capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, DeviceLocal);
            m_Draw2 = new DrawBuffer(Capacity,
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     DeviceLocal);
            m_Uploader->Fill(*m_Draw2, 0, m_Draw2->GetSize(), 0);
            // Nothing was visible yet, so the first frame draws everything in the second pass
            m_Visible = new TypedBuffer<uint32>(
                Capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, DeviceLocal);
            m_Uploader->Fill(*m_Visible, 0, m_Visible->GetSize(), 0);
            m_Capacity = Capacity;
        }
        if (m_Draw1 != t_Draw1 && m_Draw1 != nullptr)
        {
            m_Device->WaitForIdle();
        }
        m_Draw1 = t_Draw1;
        WriteCullDescriptors();
        return true;
    }

    void OcclusionCuller::ReleaseRetired()
    {
        m_Retired.Release([](Buffer* t_Buffer) { delete t_Buffer; });
        m_RetiredPipelines.Release([this](const VkPipeline t_Pipeline)
                                   { vkDestroyPipeline(m_Device->GetVkDevice(), t_Pipeline, nullptr); });
    }

    std::vector<const ProgramDesc*> OcclusionCuller::Programs() const
    {
        return m_Cull && m_Downsample ? std::vector{&m_Cull->GetDesc(), &m_Downsample->GetDesc()}
                                      : std::vector<const ProgramDesc*>();
    }

    bool OcclusionCuller::Reload(const CompiledProgram& t_Program, String& t_OutError)
    {
        for (const auto& [Program, Pipeline] :
             {std::pair(m_Cull.get(), &m_CullPipeline), std::pair(m_Downsample.get(), &m_DownsamplePipeline)})
        {
            if (Program == nullptr || Program->GetDesc().Name != t_Program.File.Desc.Name)
            {
                continue;
            }
            if (Program->Reload(t_Program, t_OutError))
            {
                const VkPipeline Fresh = Program->CreateComputePipeline();
                if (Fresh == VK_NULL_HANDLE)
                {
                    t_OutError = "the driver refused the pipeline";
                    return true;
                }
                m_RetiredPipelines.Add(*Pipeline);
                *Pipeline = Fresh;
            }
            return true;
        }
        return false;
    }

    void OcclusionCuller::WriteCullDescriptors() const
    {
        if (m_Slots == nullptr || m_Draw1 == nullptr || m_Worlds == nullptr || m_PyramidAllLevels == VK_NULL_HANDLE)
        {
            return;
        }
        m_Cull->Write(m_CullSet,
                      Cull::Bindings{.u = *m_Params,
                                     .Slots = *m_Slots,
                                     .Draw1 = *m_Draw1,
                                     .Draw2 = *m_Draw2,
                                     .Visible = *m_Visible,
                                     .stats = *m_Stats,
                                     .uPyramid = {m_Sampler, m_PyramidAllLevels, VK_IMAGE_LAYOUT_GENERAL},
                                     .Worlds = *m_Worlds});
    }

    OcclusionSlot* OcclusionCuller::StageSlots(const size_t t_Count)
    {
        assert(m_Slots != nullptr && t_Count <= m_Capacity);
        return static_cast<OcclusionSlot*>(m_Uploader->Stage(*m_Slots, 0, sizeof(OcclusionSlot) * t_Count));
    }

    void OcclusionCuller::QueueStatsReadback()
    {
        if (!m_Supported)
        {
            return;
        }
        if (!m_StatsReady)
        {
            // Device memory starts with whatever was there
            m_Uploader->Fill(*m_Stats, 0, m_Stats->GetSize(), 0);
            m_StatsReady = true;
        }
        m_Uploader->Copy(*m_Stats, *m_Readback[FrameSync::Slot()], m_Stats->GetSize());
    }

    uint32 OcclusionCuller::ReadOccludedCount() const
    {
        return m_Readback[FrameSync::Slot()]->Mapped()->occluded;
    }

    uint32 OcclusionCuller::ReadFrustumCulledCount() const
    {
        return m_Readback[FrameSync::Slot()]->Mapped()->frustumCulled;
    }

    void OcclusionCuller::SetWorlds(WorldBuffer* t_Worlds)
    {
        if (m_Worlds != t_Worlds)
        {
            m_Worlds = t_Worlds;
            WriteCullDescriptors();
        }
    }

    void OcclusionCuller::WriteParams(const glm::mat4& t_ViewProjection,
                                      const Frustum& t_View,
                                      const uint32 t_SlotCount,
                                      const float t_BlendFactor)
    {
        m_SlotCount = t_SlotCount;
        Cull::Params Params;
        Params.ViewProjection = t_ViewProjection;
        Params.Counts = glm::uvec4(t_SlotCount, 0u, 0u, 0u);
        Params.Blend = glm::vec4(t_BlendFactor, 0.0f, 0.0f, 0.0f);
        for (uint32 i = 0; i < Frustum::Count; ++i)
        {
            Params.Planes[i] = t_View.Planes[i];
        }
        std::memcpy(m_Uploader->Stage(*m_Params, 0, sizeof(Params)), &Params, sizeof(Params));
    }

    void OcclusionCuller::Dispatch(VkCommandBuffer t_Cmd, const uint32 t_Phase) const
    {
        vkCmdBindPipeline(t_Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_CullPipeline);
        m_Cull->BindSet(t_Cmd, m_CullSet);
        m_Cull->Push(t_Cmd, Cull::Phase{t_Phase});
        // The recording holds the group count, so it covers the capacity. The shader stops at the slot count.
        vkCmdDispatch(t_Cmd, GroupCount(static_cast<uint32>(m_Capacity), m_Cull->GetDesc().GroupSize[0]), 1, 1);
    }

    void OcclusionCuller::RecordFirstPhase(VkCommandBuffer t_Cmd) const
    {
        // The pyramid is made again each frame, so its old contents do not matter. Phase 0 does not
        // read it, but the descriptor set that it binds holds it, so it must be in its layout by then.
        VkImageMemoryBarrier ToGeneral = {};
        ToGeneral.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ToGeneral.srcAccessMask = 0;
        ToGeneral.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        ToGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ToGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ToGeneral.srcQueueFamilyIndex = ToGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToGeneral.image = m_PyramidImage;
        ToGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32>(m_LevelViews.size()), 0, 1};
        vkCmdPipelineBarrier(t_Cmd,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &ToGeneral);

        // The count of hidden meshes starts at 0 for this frame
        vkCmdFillBuffer(t_Cmd, m_Stats->GetVkBuffer(), 0, VK_WHOLE_SIZE, 0);
        ComputeBarrier(t_Cmd,
                       VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

        Dispatch(t_Cmd, 0);

        // The first render pass reads the commands, and its vertex shader reads the world matrices that
        // this phase made. Phase 1 reads the visible flags that this phase read, and the matrices.
        ComputeBarrier(t_Cmd,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }

    void OcclusionCuller::RecordSecondPhase(VkCommandBuffer t_Cmd) const
    {
        vkCmdBindPipeline(t_Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_DownsamplePipeline);
        uint32 SrcW = m_Width;
        uint32 SrcH = m_Height;
        for (uint32 L = 0; L < m_LevelViews.size(); ++L)
        {
            const uint32 DstW = L == 0 ? m_Width : DepthPyramid::NextSize(SrcW);
            const uint32 DstH = L == 0 ? m_Height : DepthPyramid::NextSize(SrcH);
            m_Downsample->BindSet(t_Cmd, m_DownsampleSets[L]);
            m_Downsample->Push(t_Cmd,
                               Hiz::Params{.SrcSize = glm::ivec2(SrcW, SrcH),
                                           .DstSize = glm::ivec2(DstW, DstH),
                                           .Copy = L == 0 ? 1 : 0});
            const uint32* Group = m_Downsample->GetDesc().GroupSize;
            vkCmdDispatch(t_Cmd, GroupCount(DstW, Group[0]), GroupCount(DstH, Group[1]), 1);
            ComputeBarrier(t_Cmd,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_SHADER_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_SHADER_READ_BIT);
            SrcW = DstW;
            SrcH = DstH;
        }

        Dispatch(t_Cmd, 1);

        // The second render pass reads the commands, and the CPU reads the count next frame
        ComputeBarrier(t_Cmd,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT);
    }
} // namespace Fling
