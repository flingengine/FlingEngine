#include "CommandBuffer.h"
#include "FrameBuffer.h"
#include "GraphicsHelpers.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "RenderPipeline.h"
#include "SwapChain.h"

namespace Fling
{
    RenderPipeline::RenderPipeline(LogicalDevice* t_Dev,
                                   Swapchain* t_Swap,
                                   std::vector<std::unique_ptr<Subpass>>& t_Subpasses)
        : m_Subpasses(std::move(t_Subpasses)), m_Device(t_Dev), m_SwapChain(t_Swap)
    {
        assert(m_Device && m_SwapChain);

        // Create the graphics pipelines on each subpass now that we have render passes for them
        for (const std::unique_ptr<Subpass>& pass : m_Subpasses)
        {
            pass->CreateGraphicsPipeline();
        }
        F_LOG_TRACE("Render pipeline Graphics Pipelines created...");

        for (const std::unique_ptr<Subpass>& Pass : m_Subpasses)
        {
            Pass->CreateDescriptorSets();
        }

        F_LOG_TRACE("Render pipeline Creation done!");
    }

    RenderPipeline::~RenderPipeline()
    {
        // Cleanup subpasses
        m_Subpasses.clear();
    }

    void RenderPipeline::Draw(const RenderStage t_Stage,
                              CommandBuffer& t_CmdBuf,
                              uint32 t_ActiveFrameInFlight,
                              const RenderSnapshot& t_Snapshot,
                              float DeltaTime)
    {
        assert(!m_Subpasses.empty() && "Render pipeline should contain at least one sub-pass");

        for (size_t i = 0; i < m_Subpasses.size(); ++i)
        {
            if (m_Subpasses[i]->Stage() != t_Stage)
            {
                continue;
            }
            // Build the subpasses for the active frame in flight
            // The label groups this pass's commands in a capture
            const bool bLabel = m_Subpasses[i]->DrawsInFrameCommands();
            if (bLabel)
            {
                t_CmdBuf.BeginLabel(m_Subpasses[i]->DebugName());
            }
            m_Subpasses[i]->Draw(t_CmdBuf, t_ActiveFrameInFlight, t_Snapshot, DeltaTime);
            if (bLabel)
            {
                t_CmdBuf.EndLabel();
            }
        }
    }

    void RenderPipeline::GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                                   std::vector<VkSemaphore>& t_Deps,
                                                   uint32 t_ActiveFrameIndex,
                                                   uint32 t_CurrentFrameInFlight)
    {
        for (const auto& subpass : m_Subpasses)
        {
            subpass->GatherPresentDependencies(t_CmdBuffs, t_Deps, t_ActiveFrameIndex, t_CurrentFrameInFlight);
        }
    }

    void RenderPipeline::GatherPresentBuffers(std::vector<CommandBuffer*>& t_CmdBuffs, uint32 t_ActiveFrameIndex)
    {
        for (const auto& subpass : m_Subpasses)
        {
            subpass->GatherPresentBuffers(t_CmdBuffs, t_ActiveFrameIndex);
        }
    }

    void RenderPipeline::CleanUp()
    {
        for (const auto& Sub : m_Subpasses)
        {
            Sub->CleanUp();
        }
    }

    void RenderPipeline::OnSwapchainResized()
    {
        for (const auto& Sub : m_Subpasses)
        {
            Sub->OnSwapchainResized();
        }
    }
} // namespace Fling
