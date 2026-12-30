#include "CommandBuffer.h"
#include "Cubemap.h"
#include "FirstPersonCamera.h"
#include "FrameSync.h"
#include "LogicalDevice.h"
#include "SkyboxSubpass.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

namespace Fling
{
    namespace Sky = Shaders::skybox::skybox;

    SkyboxSubpass::SkyboxSubpass(const LogicalDevice* t_Dev,
                                 const Swapchain* t_Swap,
                                 VkRenderPass t_GlobalRenderPass,
                                 FirstPersonCamera* t_Cam,
                                 std::shared_ptr<Cubemap> t_Cubemap,
                                 std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_GlobalRenderPass(t_GlobalRenderPass),
          m_Camera(t_Cam),
          m_Cubemap(std::move(t_Cubemap))
    {
        assert(m_GlobalRenderPass != VK_NULL_HANDLE && m_Camera && m_Cubemap && m_Cubemap->IsValid());

        // One per frame slot, not per swap chain image: a new swap chain can have more images
        m_UboBuffers.resize(FrameSync::FramesInFlight);
        for (auto& Buf : m_UboBuffers)
        {
            Buf = std::make_unique<TypedBuffer<Sky::UBO>>(1,
                                                          VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            Buf->MapMemory();
        }
    }

    SkyboxSubpass::~SkyboxSubpass() = default;

    void SkyboxSubpass::Draw(CommandBuffer& t_CmdBuf,
                             uint32 t_ActiveFrameInFlight,
                             const RenderSnapshot& t_Snapshot,
                             float DeltaTime)
    {
        // Invert the projection Y to match the Vulkan clip space, like the other passes
        glm::mat4 Projection = m_Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;

        // Only the camera rotation moves the sky
        const glm::mat4 ViewRotation = glm::mat4(glm::mat3(m_Camera->GetViewMatrix()));

        // The inverse of projection * view, with the camera translation removed
        m_UboBuffers[FrameSync::Slot()]->Mapped()->invViewProjection = glm::inverse(Projection * ViewRotation);

        m_Program->BindSet(t_CmdBuf.GetHandle(), m_DescriptorSets[FrameSync::Slot()]);
        m_GraphicsPipeline->Bind(t_CmdBuf.GetHandle());

        // One full screen triangle. The vertex shader makes the positions from gl_VertexIndex.
        vkCmdDraw(t_CmdBuf.GetHandle(), 3, 1, 0, 0);
    }

    void SkyboxSubpass::CreateDescriptorSets()
    {
        if (m_DescriptorSets.empty())
        {
            m_DescriptorSets = AllocateSets(FrameSync::FramesInFlight);
        }
        for (size_t i = 0; i < m_DescriptorSets.size(); ++i)
        {
            m_Program->Write(
                m_DescriptorSets[i],
                Sky::Bindings{.ubo = *m_UboBuffers[i], .samplerCubeMap = SampledRef(*m_Cubemap->GetDescriptorInfo())});
        }
    }

    void SkyboxSubpass::CreateGraphicsPipeline()
    {
        // The full screen triangle covers every pixel, so cull nothing and ignore depth
        SetPipeline({.Cull = VK_CULL_MODE_NONE, .DepthTest = false, .DepthWrite = false}, m_GlobalRenderPass);
    }

    void SkyboxSubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        CreateGraphicsPipeline();
        CreateDescriptorSets();
    }
} // namespace Fling
