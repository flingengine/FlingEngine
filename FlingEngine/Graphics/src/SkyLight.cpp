#include "Cubemap.h"
#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "ShaderProgram.h"
#include "Shaders/Ibl/brdf.h"
#include "Shaders/Ibl/prefilter.h"
#include "SkyLight.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace Fling
{
    namespace Prefilter = Shaders::Ibl::prefilter;
    namespace Table = Shaders::Ibl::brdf;

    namespace
    {
        constexpr VkFormat SkyFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        constexpr uint32 ReflectionSize = 128;
        constexpr uint32 ReflectionMips = SkyLight::ReflectionMips;
        constexpr uint32 TableSize = 256;

        /** Everything before is done, and visible, before what comes after */
        void WaitForAll(const VkCommandBuffer t_Cmd)
        {
            VkMemoryBarrier Barrier = {};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            Barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            Barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(t_Cmd,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 0,
                                 1,
                                 &Barrier,
                                 0,
                                 nullptr,
                                 0,
                                 nullptr);
        }

        VkImageView MakeView(const VkDevice t_Device,
                             const VkImage t_Image,
                             const VkImageViewType t_Type,
                             const uint32 t_Mip,
                             const uint32 t_Mips,
                             const uint32 t_Layers)
        {
            VkImageViewCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            Info.image = t_Image;
            Info.viewType = t_Type;
            Info.format = SkyFormat;
            Info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, t_Mip, t_Mips, 0, t_Layers};
            VkImageView View = VK_NULL_HANDLE;
            VK_CHECK_RESULT(vkCreateImageView(t_Device, &Info, nullptr, &View));
            return View;
        }
    } // namespace

    SkyLight::SkyLight(const LogicalDevice* t_Device, const Cubemap* t_Sky, const glm::vec3& t_Color)
        : m_Device(t_Device), m_Irradiance(t_Sky ? t_Sky->GetIrradiance() : SphericalHarmonics::FromColor(t_Color))
    {
        const VkDevice Dev = m_Device->GetVkDevice();

        VkSamplerCreateInfo Sampler = {};
        Sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        Sampler.magFilter = Sampler.minFilter = VK_FILTER_LINEAR;
        Sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        Sampler.addressModeU = Sampler.addressModeV = Sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        Sampler.maxLod = static_cast<float>(ReflectionMips);
        VK_CHECK_RESULT(vkCreateSampler(Dev, &Sampler, nullptr, &m_Sampler));

        constexpr VkImageUsageFlags Usage =
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        GraphicsHelpers::CreateVkImage(Dev,
                                       ReflectionSize,
                                       ReflectionSize,
                                       ReflectionMips,
                                       1,
                                       6,
                                       SkyFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       Usage,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
                                       m_Reflection.Handle,
                                       m_Reflection.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        m_Reflection.View =
            MakeView(Dev, m_Reflection.Handle, VK_IMAGE_VIEW_TYPE_CUBE, 0, ReflectionMips, /* t_Layers */ 6);
        GraphicsHelpers::CreateVkImage(Dev,
                                       TableSize,
                                       TableSize,
                                       1,
                                       1,
                                       1,
                                       SkyFormat,
                                       VK_IMAGE_TILING_OPTIMAL,
                                       Usage,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                       0,
                                       m_BrdfTable.Handle,
                                       m_BrdfTable.Memory,
                                       VK_SAMPLE_COUNT_1_BIT);
        m_BrdfTable.View = MakeView(Dev, m_BrdfTable.Handle, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 1);

        std::shared_ptr<ShaderProgram> Blur = ShaderProgram::Create(Prefilter::Desc(), m_Device);
        std::shared_ptr<ShaderProgram> Sum = ShaderProgram::Create(Table::Desc(), m_Device);
        if (!Blur || !Sum)
        {
            F_LOG_FATAL("A shader of the sky light did not load: see the error above");
        }
        const VkPipeline BlurPipeline = Blur->CreateComputePipeline();
        const VkPipeline SumPipeline = Sum->CreateComputePipeline();
        const VkDescriptorPool BlurPool = Blur->CreatePool(ReflectionMips);
        const VkDescriptorPool SumPool = Sum->CreatePool(1);
        std::vector<VkImageView> MipViews;

        const VkImageSubresourceRange All = {VK_IMAGE_ASPECT_COLOR_BIT, 0, ReflectionMips, 0, 6};
        const VkImageSubresourceRange One = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkCommandBuffer Cmd = GraphicsHelpers::BeginSingleTimeCommands();
        for (const auto& [Handle, Range] : {std::pair{m_Reflection.Handle, All}, std::pair{m_BrdfTable.Handle, One}})
        {
            GraphicsHelpers::SetImageLayout(Cmd,
                                            Handle,
                                            VK_IMAGE_LAYOUT_UNDEFINED,
                                            VK_IMAGE_LAYOUT_GENERAL,
                                            Range,
                                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }

        WaitForAll(Cmd);

        vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SumPipeline);
        const VkDescriptorSet SumSet = Sum->AllocateSet(SumPool);
        Sum->Write(SumSet, Table::Bindings{.target = StorageImageRef(m_BrdfTable.View)});
        Sum->BindSet(Cmd, SumSet);
        vkCmdDispatch(Cmd, TableSize / 8, TableSize / 8, 1);

        if (t_Sky)
        {
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, BlurPipeline);
            for (uint32 Mip = 0; Mip < ReflectionMips; ++Mip)
            {
                MipViews.push_back(MakeView(Dev, m_Reflection.Handle, VK_IMAGE_VIEW_TYPE_2D_ARRAY, Mip, 1, 6));
                const VkDescriptorSet Set = Blur->AllocateSet(BlurPool);
                Blur->Write(Set,
                            Prefilter::Bindings{.sky = SampledRef(*t_Sky->GetDescriptorInfo()),
                                                .target = StorageImageRef(MipViews.back())});
                Blur->BindSet(Cmd, Set);
                Blur->Push(
                    Cmd,
                    Prefilter::Settings{.roughness = static_cast<float>(Mip) / static_cast<float>(ReflectionMips - 1)});
                const uint32 Groups = (std::max(ReflectionSize >> Mip, 1u) + 7) / 8;
                vkCmdDispatch(Cmd, Groups, Groups, 6);
            }
        }
        else
        {
            const VkClearColorValue Clear = {{t_Color.r, t_Color.g, t_Color.b, 1.0f}};
            vkCmdClearColorImage(Cmd, m_Reflection.Handle, VK_IMAGE_LAYOUT_GENERAL, &Clear, 1, &All);
        }

        WaitForAll(Cmd);
        for (const auto& [Handle, Range] : {std::pair{m_Reflection.Handle, All}, std::pair{m_BrdfTable.Handle, One}})
        {
            GraphicsHelpers::SetImageLayout(Cmd,
                                            Handle,
                                            VK_IMAGE_LAYOUT_GENERAL,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                            Range,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }
        GraphicsHelpers::EndSingleTimeCommands(Cmd);

        for (const VkImageView View : MipViews)
        {
            vkDestroyImageView(Dev, View, nullptr);
        }
        vkDestroyDescriptorPool(Dev, BlurPool, nullptr);
        vkDestroyDescriptorPool(Dev, SumPool, nullptr);
        vkDestroyPipeline(Dev, BlurPipeline, nullptr);
        vkDestroyPipeline(Dev, SumPipeline, nullptr);
    }

    SkyLight::~SkyLight()
    {
        const VkDevice Dev = m_Device->GetVkDevice();
        vkDestroySampler(Dev, m_Sampler, nullptr);
        for (const Image* Each : {&m_Reflection, &m_BrdfTable})
        {
            vkDestroyImageView(Dev, Each->View, nullptr);
            vkDestroyImage(Dev, Each->Handle, nullptr);
            vkFreeMemory(Dev, Each->Memory, nullptr);
        }
    }
} // namespace Fling
