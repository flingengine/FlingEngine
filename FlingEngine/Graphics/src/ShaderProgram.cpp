#include "FlingPaths.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "ShaderProgram.h"

#include <algorithm>
#include <cassert>
#include <map>

namespace Fling
{
    namespace
    {
        VkDescriptorType TypeOf(const BindingKind t_Kind)
        {
            switch (t_Kind)
            {
            case BindingKind::UniformBuffer:
                return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            case BindingKind::StorageBuffer:
                return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            case BindingKind::SampledImage:
                return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            default:
                return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            }
        }

        VkShaderStageFlagBits StageOf(const ShaderStage t_Stage)
        {
            return t_Stage == ShaderStage::Vertex     ? VK_SHADER_STAGE_VERTEX_BIT
                   : t_Stage == ShaderStage::Fragment ? VK_SHADER_STAGE_FRAGMENT_BIT
                                                      : VK_SHADER_STAGE_COMPUTE_BIT;
        }

        VkShaderStageFlags StagesOf(const uint32 t_Stages)
        {
            VkShaderStageFlags Out = 0;
            for (const ShaderStage Stage : {ShaderStage::Vertex, ShaderStage::Fragment, ShaderStage::Compute})
            {
                Out |= (t_Stages & StageBit(Stage)) != 0 ? static_cast<VkShaderStageFlags>(StageOf(Stage)) : 0u;
            }
            return Out;
        }
    } // namespace

    void DescriptorWriter::Flush(const VkDevice t_Device, const VkDescriptorSet t_Set) const
    {
        std::vector<VkWriteDescriptorSet> Writes;
        for (const Item& Each : m_Items)
        {
            VkWriteDescriptorSet Write = {};
            Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            Write.dstSet = t_Set;
            Write.dstBinding = Each.Binding;
            Write.descriptorCount = 1;
            Write.descriptorType = Each.Type;
            Write.pImageInfo = &Each.Image;
            Write.pBufferInfo = &Each.Buffer;
            Writes.push_back(Write);
        }
        vkUpdateDescriptorSets(t_Device, static_cast<uint32>(Writes.size()), Writes.data(), 0, nullptr);
    }

    bool ShaderProgram::LoadFiles(const StringView t_ShaderDir,
                                  const StringView t_Name,
                                  const ProgramDesc* t_Expected,
                                  ProgramFile& t_OutFile,
                                  StageCodes& t_OutCodes,
                                  String& t_OutError)
    {
        const String Folder = String(t_ShaderDir) + "/";
        const String Path = Folder + ProgramFile::FileOf(t_Name);
        String Text;
        if (!ReadTextFile(Path, Text, t_OutError))
        {
            return false;
        }
        if (!ProgramFile::FromText(Text, t_OutFile, t_OutError))
        {
            t_OutError = Path + ": " + t_OutError;
            return false;
        }
        if (t_Expected != nullptr && t_OutFile.Desc.InterfaceHash() != t_Expected->InterfaceHash())
        {
            t_OutError = Path + " has another interface than this program was built with: the compiled shaders are "
                                "from another build. Build the shaders again, or replace the Shaders folder";
            return false;
        }
        t_OutCodes.assign(t_OutFile.Desc.Stages.size(), {});
        for (size_t i = 0; i < t_OutCodes.size(); ++i)
        {
            const String CodePath = Folder + t_OutFile.Desc.Stages[i].File;
            if (!ReadShaderCode(CodePath, t_OutCodes[i], t_OutError))
            {
                return false;
            }
            if (ShaderCodeHash(t_OutCodes[i]) != t_OutFile.CodeHashes[i])
            {
                t_OutError = CodePath + " does not match " + Path +
                             ": the files are from two builds. Build the shaders again, or replace the Shaders folder";
                return false;
            }
        }
        return true;
    }

    std::shared_ptr<ShaderProgram> ShaderProgram::Create(const ProgramDesc& t_Desc, const LogicalDevice* t_Device)
    {
        ProgramFile File;
        StageCodes Codes;
        String Error;
        std::shared_ptr<ShaderProgram> Out;
        if (LoadFiles(FlingPaths::CompiledShaderDir(), t_Desc.Name, &t_Desc, File, Codes, Error))
        {
            Out = Create(t_Desc, Codes, t_Device, Error);
        }
        if (!Out)
        {
            F_LOG_ERROR("Cannot load the shader program {}: {}", t_Desc.Name, Error);
        }
        return Out;
    }

    std::shared_ptr<ShaderProgram> ShaderProgram::Create(const ProgramDesc& t_Desc,
                                                         const StageCodes& t_Codes,
                                                         const LogicalDevice* t_Device,
                                                         String& t_OutError)
    {
        assert(t_Device);
        std::shared_ptr<ShaderProgram> Out(new ShaderProgram(t_Desc, t_Device->GetVkDevice()));
        if (!Out->CreateModules(t_Codes, Out->m_Modules, t_OutError) || !Out->CreateLayouts(t_OutError))
        {
            return nullptr;
        }
        return Out;
    }

    ShaderProgram::ShaderProgram(const ProgramDesc& t_Desc, const VkDevice t_Device)
        : m_Desc(t_Desc), m_Device(t_Device)
    {
    }

    ShaderProgram::~ShaderProgram()
    {
        DestroyModules();
        vkDestroyPipelineLayout(m_Device, m_PipelineLayout, nullptr);
        for (const VkDescriptorSetLayout Layout : m_SetLayouts)
        {
            vkDestroyDescriptorSetLayout(m_Device, Layout, nullptr);
        }
    }

    void ShaderProgram::DestroyModules()
    {
        for (const VkShaderModule Module : m_Modules)
        {
            vkDestroyShaderModule(m_Device, Module, nullptr);
        }
        m_Modules.clear();
    }

    bool ShaderProgram::CreateModules(const StageCodes& t_Codes,
                                      std::vector<VkShaderModule>& t_Out,
                                      String& t_OutError) const
    {
        if (t_Codes.size() != m_Desc.Stages.size())
        {
            t_OutError = "it has " + std::to_string(t_Codes.size()) + " compiled stages and needs " +
                         std::to_string(m_Desc.Stages.size());
            return false;
        }
        for (size_t i = 0; i < t_Codes.size(); ++i)
        {
            VkShaderModuleCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            Info.codeSize = t_Codes[i].size() * sizeof(uint32);
            Info.pCode = t_Codes[i].data();
            VkShaderModule Module = VK_NULL_HANDLE;
            if (vkCreateShaderModule(m_Device, &Info, nullptr, &Module) != VK_SUCCESS)
            {
                t_OutError = "the driver refused " + m_Desc.Stages[i].File;
                return false;
            }
            t_Out.push_back(Module);
        }
        return true;
    }

    bool ShaderProgram::CreateLayouts(String& t_OutError)
    {
        for (uint32 Set = 0; Set < m_Desc.SetCount(); ++Set)
        {
            std::vector<VkDescriptorSetLayoutBinding> Bindings;
            for (const ShaderBinding& Each : m_Desc.BindingsOf(Set))
            {
                VkDescriptorSetLayoutBinding Binding = {};
                Binding.binding = Each.Binding;
                Binding.descriptorType = TypeOf(Each.Kind);
                Binding.descriptorCount = Each.Count;
                Binding.stageFlags = StagesOf(Each.Stages);
                Bindings.push_back(Binding);
            }
            VkDescriptorSetLayoutCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            Info.bindingCount = static_cast<uint32>(Bindings.size());
            Info.pBindings = Bindings.data();
            VkDescriptorSetLayout Layout = VK_NULL_HANDLE;
            if (vkCreateDescriptorSetLayout(m_Device, &Info, nullptr, &Layout) != VK_SUCCESS)
            {
                t_OutError = "cannot make the layout of descriptor set " + std::to_string(Set);
                return false;
            }
            m_SetLayouts.push_back(Layout);
        }

        const VkPushConstantRange Push = {StagesOf(m_Desc.Push.Stages), 0, m_Desc.Push.Size};
        VkPipelineLayoutCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        Info.setLayoutCount = static_cast<uint32>(m_SetLayouts.size());
        Info.pSetLayouts = m_SetLayouts.data();
        Info.pushConstantRangeCount = Push.size != 0 ? 1 : 0;
        Info.pPushConstantRanges = &Push;
        if (vkCreatePipelineLayout(m_Device, &Info, nullptr, &m_PipelineLayout) != VK_SUCCESS)
        {
            t_OutError = "cannot make the pipeline layout";
            return false;
        }
        return true;
    }

    bool ShaderProgram::ReplaceCode(const StageCodes& t_Codes, String& t_OutError)
    {
        std::vector<VkShaderModule> Modules;
        const bool bMade = CreateModules(t_Codes, Modules, t_OutError);
        if (bMade)
        {
            std::swap(Modules, m_Modules);
        }
        for (const VkShaderModule Module : Modules)
        {
            vkDestroyShaderModule(m_Device, Module, nullptr);
        }
        return bMade;
    }

    bool ShaderProgram::Reload(const CompiledProgram& t_Program, String& t_OutError)
    {
        if (t_Program.File.Desc.InterfaceHash() != m_Desc.InterfaceHash())
        {
            t_OutError = "its bindings, structs, inputs or constants have changed, and the C++ code was built for the "
                         "old ones. Build the project and start again to see the change";
            return false;
        }
        return ReplaceCode(t_Program.Codes, t_OutError);
    }

    ShaderProgram::Stages::Stages(const ShaderProgram& t_Program, const std::span<const uint32> t_Constants)
    {
        const ProgramDesc& Desc = t_Program.m_Desc;
        assert(t_Constants.empty() || t_Constants.size() == Desc.Constants.size());
        for (size_t i = 0; i < t_Constants.size(); ++i)
        {
            m_Entries.push_back({Desc.Constants[i].Id, static_cast<uint32>(i * sizeof(uint32)), sizeof(uint32)});
        }
        m_Constants.mapEntryCount = static_cast<uint32>(m_Entries.size());
        m_Constants.pMapEntries = m_Entries.data();
        m_Constants.dataSize = t_Constants.size_bytes();
        m_Constants.pData = t_Constants.data();
        for (size_t i = 0; i < Desc.Stages.size(); ++i)
        {
            VkPipelineShaderStageCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            Info.stage = StageOf(Desc.Stages[i].Stage);
            Info.module = t_Program.m_Modules[i];
            Info.pName = "main";
            // An id that a stage does not have is ignored
            Info.pSpecializationInfo = m_Entries.empty() ? nullptr : &m_Constants;
            m_Infos.push_back(Info);
        }
    }

    VkPipeline ShaderProgram::CreateComputePipeline(const std::span<const uint32> t_Constants) const
    {
        assert(m_Desc.IsCompute());
        const Stages Stage(*this, t_Constants);
        VkComputePipelineCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        Info.layout = m_PipelineLayout;
        Info.stage = Stage.Infos()[0];
        VkPipeline Pipeline = VK_NULL_HANDLE;
        if (vkCreateComputePipelines(m_Device, VK_NULL_HANDLE, 1, &Info, nullptr, &Pipeline) != VK_SUCCESS)
        {
            F_LOG_ERROR("Cannot make the compute pipeline of {}", m_Desc.Name);
            return VK_NULL_HANDLE;
        }
        return Pipeline;
    }

    std::vector<VkDescriptorPoolSize> ShaderProgram::PoolSizes(const uint32 t_SetCount, const uint32 t_Set) const
    {
        std::map<VkDescriptorType, uint32> Counts;
        for (const ShaderBinding& Each : m_Desc.BindingsOf(t_Set))
        {
            Counts[TypeOf(Each.Kind)] += Each.Count * t_SetCount;
        }
        std::vector<VkDescriptorPoolSize> Out;
        for (const auto& [Type, Count] : Counts)
        {
            Out.push_back({Type, Count});
        }
        return Out;
    }

    VkDescriptorPool ShaderProgram::CreatePool(const uint32 t_SetCount,
                                               const uint32 t_Set,
                                               const VkDescriptorPoolCreateFlags t_Flags) const
    {
        const std::vector<VkDescriptorPoolSize> Sizes = PoolSizes(t_SetCount, t_Set);
        VkDescriptorPoolCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        Info.flags = t_Flags;
        Info.maxSets = t_SetCount;
        Info.poolSizeCount = static_cast<uint32>(Sizes.size());
        Info.pPoolSizes = Sizes.data();
        VkDescriptorPool Pool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(m_Device, &Info, nullptr, &Pool) != VK_SUCCESS)
        {
            F_LOG_ERROR("Cannot make a descriptor pool for {} sets of {}", t_SetCount, m_Desc.Name);
            F_LOG_FATAL("Failed to create a descriptor pool");
        }
        return Pool;
    }

    VkDescriptorSet ShaderProgram::AllocateSet(const VkDescriptorPool t_Pool, const uint32 t_Set) const
    {
        VkDescriptorSetAllocateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        Info.descriptorPool = t_Pool;
        Info.descriptorSetCount = 1;
        Info.pSetLayouts = &m_SetLayouts[t_Set];
        VkDescriptorSet Set = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets(m_Device, &Info, &Set) != VK_SUCCESS)
        {
            F_LOG_ERROR("Cannot allocate a descriptor set of {}: the pool is full", m_Desc.Name);
            return VK_NULL_HANDLE;
        }
        return Set;
    }

    void
    ShaderProgram::BindSet(const VkCommandBuffer t_Cmd, const VkDescriptorSet t_DescriptorSet, const uint32 t_Set) const
    {
        vkCmdBindDescriptorSets(t_Cmd, GetBindPoint(), m_PipelineLayout, t_Set, 1, &t_DescriptorSet, 0, nullptr);
    }

    void ShaderProgram::PushBytes(const VkCommandBuffer t_Cmd, const void* t_Data, const size_t t_Size) const
    {
        assert(t_Size == m_Desc.Push.Size && "not the push constant struct of this program");
        vkCmdPushConstants(
            t_Cmd, m_PipelineLayout, StagesOf(m_Desc.Push.Stages), 0, static_cast<uint32>(t_Size), t_Data);
    }
} // namespace Fling
