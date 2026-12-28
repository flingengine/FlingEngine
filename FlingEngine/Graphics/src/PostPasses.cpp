#include "CommandBuffer.h"
#include "FirstPersonCamera.h"
#include "GlowSubpass.h"
#include "OffscreenSubpass.h"
#include "PostPasses.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

namespace Fling
{
    namespace Tone = Shaders::Post::tonemap;
    namespace Edges = Shaders::Post::fxaa;

    namespace
    {
        /** A full screen triangle from Deferred/deferred.vert is wound the other way around */
        constexpr PipelineState FullScreen()
        {
            PipelineState State;
            State.Cull = VK_CULL_MODE_FRONT_BIT;
            State.DepthTest = false;
            State.DepthWrite = false;
            return State;
        }
    } // namespace

    TonemapPass::TonemapPass(const LogicalDevice* t_Dev,
                             const Swapchain* t_Swap,
                             const FirstPersonCamera* t_Cam,
                             const OffscreenSubpass* t_Offscreen,
                             const GlowSubpass* t_Glow,
                             std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Camera(t_Cam), m_Offscreen(t_Offscreen), m_Glow(t_Glow)
    {
    }

    void TonemapPass::CreateGraphicsPipeline()
    {
        SetPipeline(FullScreen(), m_Offscreen->GetTargets().GetDisplayPass());
    }

    void TonemapPass::CreateDescriptorSets()
    {
        if (m_Set == VK_NULL_HANDLE)
        {
            m_Set = AllocateSets(1)[0];
        }
        const SceneTargets& Targets = m_Offscreen->GetTargets();
        m_Program->Write(m_Set,
                         Tone::Bindings{.scene = SampledRef(Targets.GetSampler(), Targets.GetSceneView()),
                                        .glow = m_Glow->GetResult()});
    }

    void TonemapPass::OnSwapchainResized()
    {
        CreateDescriptorSets();
    }

    void TonemapPass::Draw(CommandBuffer& t_CmdBuf,
                           const uint32 t_ActiveFrameInFlight,
                           const RenderSnapshot& t_Snapshot,
                           const float DeltaTime)
    {
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        m_Offscreen->GetTargets().BeginDisplay(Cmd);
        m_GraphicsPipeline->Bind(Cmd);
        m_Program->BindSet(Cmd, m_Set);
        m_Program->Push(Cmd,
                        Tone::Settings{.exposure = m_Camera->GetExposure(),
                                       .gamma = m_Camera->GetGamma(),
                                       .glowScale = m_Glow->GetScale()});
        vkCmdDraw(Cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(Cmd);
    }

    FxaaPass::FxaaPass(const LogicalDevice* t_Dev,
                       const Swapchain* t_Swap,
                       const OffscreenSubpass* t_Offscreen,
                       std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)), m_Offscreen(t_Offscreen)
    {
    }

    void FxaaPass::CreateGraphicsPipeline()
    {
        SetPipeline(FullScreen(), VulkanApp::Get().GetState().m_RenderPass);
    }

    void FxaaPass::CreateDescriptorSets()
    {
        if (m_Set == VK_NULL_HANDLE)
        {
            m_Set = AllocateSets(1)[0];
        }
        const SceneTargets& Targets = m_Offscreen->GetTargets();
        m_Program->Write(m_Set, Edges::Bindings{.source = SampledRef(Targets.GetSampler(), Targets.GetDisplayView())});
    }

    void FxaaPass::OnSwapchainResized()
    {
        // The global render pass is new
        CreateGraphicsPipeline();
        CreateDescriptorSets();
    }

    void FxaaPass::Draw(CommandBuffer& t_CmdBuf,
                        const uint32 t_ActiveFrameInFlight,
                        const RenderSnapshot& t_Snapshot,
                        const float DeltaTime)
    {
        const VkCommandBuffer Cmd = t_CmdBuf.GetHandle();
        m_GraphicsPipeline->Bind(Cmd);
        m_Program->BindSet(Cmd, m_Set);
        m_Program->Push(Cmd, Edges::Settings{.enabled = VulkanApp::Get().GetRenderSettings().Fxaa ? 1u : 0u});
        vkCmdDraw(Cmd, 3, 1, 0, 0);
    }
} // namespace Fling
