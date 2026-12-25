#include "Logger.h"
#include "LogicalDevice.h"
#include "Subpass.h"
#include "SwapChain.h"

namespace Fling
{
    Subpass::Subpass(const LogicalDevice* t_Dev, const Swapchain* t_Swap, std::shared_ptr<ShaderProgram> t_Program)
        : m_Device(t_Dev), m_SwapChain(t_Swap), m_Program(std::move(t_Program))
    {
        assert(m_Device);
        if (!m_Program)
        {
            // ShaderProgram::Create logged which file is missing or old
            F_LOG_FATAL("A render pass has no shader program: see the error above");
        }

        // Default clear values
        m_ClearValues[0].color = {0.0f, 0.0f, 0.0f, 1.0f};
        m_ClearValues[1].depthStencil = {1.0f, ~0U};
    }

    Subpass::~Subpass()
    {
        // The sets go with their pool
        vkDestroyDescriptorPool(m_Device->GetVkDevice(), m_SetPool, nullptr);
    }

    void
    Subpass::SetPipeline(const PipelineState& t_State, const VkRenderPass t_RenderPass, std::vector<uint32> t_Constants)
    {
        if (!m_GraphicsPipeline)
        {
            m_GraphicsPipeline =
                std::make_unique<GraphicsPipeline>(m_Program, t_State, m_Device->GetVkDevice(), std::move(t_Constants));
        }
        String Error;
        if (!m_GraphicsPipeline->Build(t_RenderPass, Error))
        {
            F_LOG_ERROR("Failed to create the graphics pipeline of the {} pass. {}", DebugName(), Error);
            F_LOG_FATAL("Failed to create a graphics pipeline");
        }
    }

    void Subpass::GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const
    {
        t_Out.push_back(&m_Program->GetDesc());
    }

    bool Subpass::OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError)
    {
        if (m_Program->GetDesc().Name != t_Program.File.Desc.Name)
        {
            return false;
        }
        if (m_Program->Reload(t_Program, t_OutError) && m_GraphicsPipeline)
        {
            m_GraphicsPipeline->Rebuild(t_OutError);
        }
        return true;
    }

    std::vector<VkDescriptorSet> Subpass::AllocateSets(const uint32 t_Count)
    {
        assert(m_SetPool == VK_NULL_HANDLE);
        m_SetPool = m_Program->CreatePool(t_Count);
        std::vector<VkDescriptorSet> Sets(t_Count);
        for (VkDescriptorSet& Set : Sets)
        {
            Set = m_Program->AllocateSet(m_SetPool);
        }
        return Sets;
    }
} // namespace Fling
