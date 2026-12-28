#pragma once

#include "FlingVulkan.h"
#include "FrameSync.h"
#include "ShaderBindings.h"
#include "ShaderInterface.h"

#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    class LogicalDevice;

    /**
     * The Vulkan objects of one shader program (a vertex and a fragment shader, or a compute shader): its modules, its
     * descriptor set layouts, its pipeline layout and its push constant range. All of them come from a ProgramDesc.
     *
     * For an engine pass, the ProgramDesc and the types to fill are in a generated header (Skills/shaders.md):
     *
     *     namespace Lit = Shaders::Deferred::deferred;
     *     m_Program = ShaderProgram::Create(Lit::Desc(), m_Device);
     *     m_Program->Write(Set, Lit::Bindings{.samplerposition = ..., ...});
     *
     * For a material, the ProgramDesc is made while the game runs. This class cannot tell the difference: it keeps a
     * copy of the ProgramDesc. Main (render) thread only.
     */
    class ShaderProgram
    {
    public:
        /** The compiled code of each stage, in the order of ProgramDesc::Stages */
        using StageCodes = std::vector<std::vector<uint32>>;

        /**
         * Load a program from the compiled shader folder, and check that the files there are the ones this build made:
         * the .program file must have the interface of t_Desc, and the .spv files its hashes.
         *
         * @return Null, with an error in the log that names the file, when a file is missing, old or changed
         */
        static std::shared_ptr<ShaderProgram> Create(const ProgramDesc& t_Desc, const LogicalDevice* t_Device);

        /** The same from code in memory. @return Null, with the reason in t_OutError, when Vulkan refuses it */
        static std::shared_ptr<ShaderProgram>
        Create(const ProgramDesc& t_Desc, const StageCodes& t_Codes, const LogicalDevice* t_Device, String& t_OutError);

        /**
         * Read the files of a program and check them, with no device: what the first Create does before it makes
         * anything. A null t_Expected accepts any interface (a surface, whose interface no header states).
         *
         * @return False, with the reason (which names the file) in t_OutError
         */
        static bool LoadFiles(StringView t_ShaderDir,
                              StringView t_Name,
                              const ProgramDesc* t_Expected,
                              ProgramFile& t_OutFile,
                              StageCodes& t_OutCodes,
                              String& t_OutError);

        ~ShaderProgram();
        ShaderProgram(const ShaderProgram&) = delete;
        ShaderProgram& operator=(const ShaderProgram&) = delete;

        const ProgramDesc& GetDesc() const { return m_Desc; }
        VkDescriptorSetLayout GetSetLayout(const uint32 t_Set = 0) const { return m_SetLayouts[t_Set]; }
        VkPipelineLayout GetPipelineLayout() const { return m_PipelineLayout; }
        VkPipelineBindPoint GetBindPoint() const
        {
            return m_Desc.IsCompute() ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
        }

        /** The stages of a pipeline. t_Constants must live as long as the result. */
        class Stages
        {
        public:
            Stages(const ShaderProgram& t_Program, std::span<const uint32> t_Constants);
            Stages(const Stages&) = delete;
            Stages& operator=(const Stages&) = delete;

            std::span<const VkPipelineShaderStageCreateInfo> Infos() const { return m_Infos; }

        private:
            std::vector<VkSpecializationMapEntry> m_Entries;
            VkSpecializationInfo m_Constants = {};
            std::vector<VkPipelineShaderStageCreateInfo> m_Infos;
        };

        /**
         * Make the pipeline of a compute program. The caller destroys it.
         *
         * @param t_Constants  A value for each of ProgramDesc::Constants (Constants::Bits), or empty for the defaults
         * @return VK_NULL_HANDLE when Vulkan refuses it
         */
        VkPipeline CreateComputePipeline(std::span<const uint32> t_Constants = {}) const;

        /** The descriptors that t_SetCount sets need, for a descriptor pool */
        std::vector<VkDescriptorPoolSize> PoolSizes(uint32 t_SetCount, uint32 t_Set = 0) const;

        /** Make a pool for exactly t_SetCount sets. The caller destroys it. */
        VkDescriptorPool CreatePool(uint32 t_SetCount, uint32 t_Set = 0, VkDescriptorPoolCreateFlags t_Flags = 0) const;

        /** @return VK_NULL_HANDLE when the pool is full */
        VkDescriptorSet AllocateSet(VkDescriptorPool t_Pool, uint32 t_Set = 0) const;

        /** Write every binding of a set. t_Bindings is the Bindings struct of the program's generated header. */
        template <typename Bindings>
        void Write(const VkDescriptorSet t_Set, const Bindings& t_Bindings) const
        {
            DescriptorWriter Writer;
            t_Bindings.WriteTo(Writer);
            Writer.Flush(m_Device, t_Set);
        }

        /** Write one binding of a set, named by Ids in the generated header */
        template <typename Ref>
        void
        WriteOne(const VkDescriptorSet t_Set, const BindingId<Ref> t_Id, const std::type_identity_t<Ref>& t_Ref) const
        {
            DescriptorWriter Writer;
            Writer.Add(t_Id.Binding, t_Ref);
            Writer.Flush(m_Device, t_Set);
        }

        /** Bind a descriptor set for the draws or dispatches that follow */
        void BindSet(VkCommandBuffer t_Cmd, VkDescriptorSet t_DescriptorSet, uint32 t_Set = 0) const;

        /** Set the push constants. T is the push constant struct of the generated header. */
        template <typename T>
        void Push(const VkCommandBuffer t_Cmd, const T& t_Data) const
        {
            PushBytes(t_Cmd, &t_Data, sizeof(T));
        }

        /**
         * Use new code with the same interface. Pipelines that exist keep the old code: make them again. The old
         * modules go at once, because Vulkan needs them only while a pipeline is made.
         *
         * @return False, with the reason in t_OutError, when Vulkan refuses the code. The old code stays.
         */
        bool ReplaceCode(const StageCodes& t_Codes, String& t_OutError);

        /**
         * ReplaceCode for a program that a running build compiled again. It refuses a program with another interface:
         * the C++ code was built for the old one.
         */
        bool Reload(const CompiledProgram& t_Program, String& t_OutError);

    private:
        ShaderProgram(const ProgramDesc& t_Desc, VkDevice t_Device);

        bool CreateModules(const StageCodes& t_Codes, std::vector<VkShaderModule>& t_Out, String& t_OutError) const;
        bool CreateLayouts(String& t_OutError);
        void DestroyModules();
        void PushBytes(VkCommandBuffer t_Cmd, const void* t_Data, size_t t_Size) const;

        ProgramDesc m_Desc;
        VkDevice m_Device;
        std::vector<VkShaderModule> m_Modules;
        std::vector<VkDescriptorSetLayout> m_SetLayouts;
        VkPipelineLayout m_PipelineLayout = VK_NULL_HANDLE;
    };
} // namespace Fling
