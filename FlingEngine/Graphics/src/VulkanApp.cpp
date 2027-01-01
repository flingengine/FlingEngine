#include "AntiAliasingSubpass.h"
#include "BuildConfig.h"
#include "ClusterPass.h"
#include "CommandBuffer.h"
#include "Components/CameraView.h"
#include "Cubemap.h"
#include "DebugLineSubpass.h"
#include "DepthBuffer.h"
#include "FirstPersonCamera.h"
#include "FlingConfig.h"
#include "FlingIntegers.h"
#include "FlingWindow.h"
#include "ForwardPass.h"
#include "FrameCapture.h"
#include "FrameSync.h"
#include "GeometrySubpass.h"
#include "GitVersion.h"
#include "GlowSubpass.h"
#include "GpuProfiler.h"
#include "GraphicsHelpers.h"
#include "ImGuiSubpass.h"
#include "Instance.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "Material.h"
#include "OffscreenSubpass.h"
#include "PhyscialDevice.h"
#include "Profiler.h"
#include "RenderPipeline.h"
#include "RenderSnapshot.h"
#include "ResourceManager.h"
#include "Screenshot.h"
#include "ShaderReloader.h"
#include "Shaders/imgui/ui.h"
#include "SkyboxSubpass.h"
#include "Strings/String.h"
#include "SwapChain.h"
#include "TonemapPass.h"
#include "Version.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"
#include "VulkanLoader.h"
#include "WithDebugDraw.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace
{
    /** Puts the camera back at the end of the scope, whatever moved it. */
    class CameraPlaceScope
    {
    public:
        explicit CameraPlaceScope(Fling::FirstPersonCamera& t_Camera)
            : m_Camera(t_Camera), m_Position(t_Camera.GetPosition()), m_Rotation(t_Camera.GetRotation())
        {
        }

        CameraPlaceScope(const CameraPlaceScope&) = delete;
        CameraPlaceScope& operator=(const CameraPlaceScope&) = delete;

        ~CameraPlaceScope()
        {
            m_Camera.SetPosition(m_Position);
            m_Camera.SetLookRotation(m_Rotation.x, m_Rotation.y);
        }

    private:
        Fling::FirstPersonCamera& m_Camera;
        const glm::vec3 m_Position;
        const glm::vec3 m_Rotation;
    };

    [[noreturn]] void StopForMissingVulkan(const Fling::StringView t_Detail)
    {
        const bool Untrusted = t_Detail.find("not signed") != Fling::StringView::npos ||
                               t_Detail.find("not trusted") != Fling::StringView::npos;
        const char* Message = Untrusted ? "Vulkan loader was found, but its signature is not trusted"
                                        : "Vulkan runtime not found: install a GPU driver with Vulkan support";
        if (const auto Console = Fling::Logger::GetCurrentConsole())
        {
            if (!t_Detail.empty())
            {
                Console->error("Vulkan loader: {}", t_Detail);
            }
            Console->error(Message);
            Console->flush();
        }
        if (const auto File = Fling::Logger::GetCurrentLogFile())
        {
            if (!t_Detail.empty())
            {
                File->error("Vulkan loader: {}", t_Detail);
            }
            File->error(Message);
        }
        throw std::runtime_error(Message);
    }

    VkExtent2D
    ChooseSwapExtent(Fling::FlingWindow* t_Window, Fling::PhysicalDevice* t_PhysicalDevice, VkSurfaceKHR t_Surface)
    {
        assert(t_Window);

        VkSurfaceCapabilitiesKHR t_Capabilies = {};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(t_PhysicalDevice->GetVkPhysicalDevice(), t_Surface, &t_Capabilies);

        if (t_Capabilies.currentExtent.width != std::numeric_limits<uint32>::max())
        {
            return t_Capabilies.currentExtent;
        }

        uint32 width = t_Window->GetFramebufferWidth();
        uint32 height = t_Window->GetFramebufferHeight();

        VkExtent2D actualExtent = {width, height};

        actualExtent.width = std::max(t_Capabilies.minImageExtent.width,
                                      std::min(t_Capabilies.maxImageExtent.width, actualExtent.width));
        actualExtent.height = std::max(t_Capabilies.minImageExtent.height,
                                       std::min(t_Capabilies.maxImageExtent.height, actualExtent.height));

        return actualExtent;
    }

    /** A render pass with one color and one depth attachment, both cleared. */
    VkRenderPass MakeRenderPass(const VkDevice t_Device,
                                const VkFormat t_ColorFormat,
                                const VkPipelineStageFlags t_WaitStages,
                                const VkImageLayout t_FinalColorLayout)
    {
        VkAttachmentDescription colorAttachment = {};
        colorAttachment.format = t_ColorFormat;
        colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAttachment.finalLayout = t_FinalColorLayout;

        VkAttachmentDescription depthAttachment = {};
        depthAttachment.format = Fling::DepthBuffer::GetDepthBufferFormat();
        depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkAttachmentReference colorAttachmentRef = {};
        colorAttachmentRef.attachment = 0;
        colorAttachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkAttachmentReference depthAttachmentRef = {};
        depthAttachmentRef.attachment = 1;
        depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass = {};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorAttachmentRef;
        subpass.pDepthStencilAttachment = &depthAttachmentRef;

        VkSubpassDependency dependency = {};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        // All frames share one depth buffer: the clear waits for the depth writes of the frame before
        const VkPipelineStageFlags DepthStages =
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dependency.srcStageMask = t_WaitStages | DepthStages;
        dependency.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependency.dstStageMask = t_WaitStages | DepthStages;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

        std::array<VkAttachmentDescription, 2> attachments = {colorAttachment, depthAttachment};
        VkRenderPassCreateInfo renderPassInfo = {};
        renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        renderPassInfo.attachmentCount = static_cast<uint32>(attachments.size());
        renderPassInfo.pAttachments = attachments.data();
        renderPassInfo.subpassCount = 1;
        renderPassInfo.pSubpasses = &subpass;
        renderPassInfo.dependencyCount = 1;
        renderPassInfo.pDependencies = &dependency;

        VkRenderPass RenderPass = VK_NULL_HANDLE;
        VK_CHECK_RESULT(vkCreateRenderPass(t_Device, &renderPassInfo, nullptr, &RenderPass));
        return RenderPass;
    }
} // namespace

namespace Fling
{
    VulkanApp& VulkanApp::Get()
    {
        static VulkanApp Instance;
        return Instance;
    }

    static_assert(FrameSync::FramesInFlight == VkConfig::MAX_FRAMES_IN_FLIGHT,
                  "FrameSync and the swap chain resources must agree on the frames in flight");

    VulkanApp::VulkanApp() : m_State(std::make_unique<State>())
    {
    }

    VulkanApp::~VulkanApp() = default;

    VulkanApp::State& VulkanApp::GetState()
    {
        return *m_State;
    }

    const VulkanApp::State& VulkanApp::GetState() const
    {
        return *m_State;
    }

    String VulkanApp::GetPhysicalDeviceName() const
    {
        if (m_PhysicalDevice == nullptr)
        {
            return {};
        }
        return m_PhysicalDevice->GetDeviceProps().deviceName;
    }

    void VulkanApp::Init(PipelineFlags t_Conf, Fling::EntityStorage& t_Reg, std::shared_ptr<Fling::IDebugUI> t_DebugUI)
    {
        // Open the loader before Prepare. Prepare calls glfwInit.
        String LoaderError;
        if (!VulkanLoader::LoadLoader(&LoaderError))
        {
            StopForMissingVulkan(LoaderError);
        }

        Prepare();

        // #TODO Build VMA allocator

#if WITH_SHADER_RELOAD
        if (m_ShaderReload)
        {
            m_State->m_Reloader = std::make_unique<ShaderReloader>(ShaderReloader::Compiler());
        }
#endif
        BuildRenderPipelines(t_Conf, t_Reg, t_DebugUI);
#if WITH_SHADER_RELOAD
        if (m_State->m_Reloader)
        {
            std::vector<const ProgramDesc*> Programs;
            for (const RenderPipeline* Pipeline : m_RenderPipelines)
            {
                for (const std::unique_ptr<Subpass>& Pass : Pipeline->GetSubpasses())
                {
                    Pass->GatherPrograms(Programs);
                }
            }
            if (m_AntiAliasingPass)
            {
                m_AntiAliasingPass->GatherPrograms(Programs);
            }
            for (const ProgramDesc* Each : Programs)
            {
                m_State->m_Reloader->WatchProgram(*Each);
            }
        }
#endif

        // Set the window icon for this application
        if (m_CurrentWindow)
        {
            String IconPath = FlingConfig::GetString("Game", "WindowIcon", "Icons/Fling_Logo.png");
            m_CurrentWindow->SetWindowIcon(AssetPath(IconPath));
        }

        F_LOG_TRACE("Vulkan App Init!");
    }

    void VulkanApp::Prepare()
    {
        // --resolution, else the config
        const uint32 Width = m_SurfaceDesc.Width > 0
                                 ? m_SurfaceDesc.Width
                                 : FlingConfig::GetInt("Engine", "WindowWidth", FLING_DEFAULT_WINDOW_WIDTH);
        const uint32 Height = m_SurfaceDesc.Height > 0
                                  ? m_SurfaceDesc.Height
                                  : FlingConfig::GetInt("Engine", "WindowHeight", FLING_DEFAULT_WINDOW_HEIGHT);
        const bool bOffscreen = m_SurfaceDesc.Offscreen;

        // Offscreen: no window, no glfwInit, and no window system extension
        if (!bOffscreen)
        {
            CreateGameWindow(Width, Height);
        }

        m_Instance = new Instance(/* t_WithSurface */ !bOffscreen);
        assert(m_Instance);

        if (!bOffscreen)
        {
            if (const char* Missing = VulkanLoader::MissingSurfaceCommand())
            {
                F_LOG_ERROR("The Vulkan driver has no {}: a window cannot be shown", Missing);
                F_LOG_FATAL("The Vulkan driver cannot show a window (no VK_KHR_surface). Try --offscreen");
            }
            m_CurrentWindow->CreateSurface(m_Instance->GetRawVkInstance(), &m_State->m_Surface);
        }

        m_PhysicalDevice = new PhysicalDevice(m_Instance->GetBestPhysicalDevice());
        assert(m_PhysicalDevice);
        F_LOG_TRACE("Render device: {} ({})", GetPhysicalDeviceName(), bOffscreen ? "offscreen" : "window");

        m_LogicalDevice = new LogicalDevice(m_Instance, m_PhysicalDevice, m_State->m_Surface);
        assert(m_LogicalDevice);
        GpuProfiler::Init(*m_LogicalDevice);
        if (!bOffscreen)
        {
            if (const char* Missing = VulkanLoader::MissingSwapchainCommand())
            {
                F_LOG_ERROR("The Vulkan driver has no {}: a window cannot be shown", Missing);
                F_LOG_FATAL("The Vulkan driver cannot show a window (no VK_KHR_swapchain). Try --offscreen");
            }
        }

        if (bOffscreen)
        {
            const VkExtent2D Extent = {std::max<uint32>(Width, 1), std::max<uint32>(Height, 1)};
            m_SwapChain = new Swapchain(Extent, m_LogicalDevice, m_PhysicalDevice, VkConfig::MAX_FRAMES_IN_FLIGHT);
        }
        else
        {
            m_SwapChain = new Swapchain(ChooseSwapExtent(m_CurrentWindow, m_PhysicalDevice, m_State->m_Surface),
                                        m_LogicalDevice,
                                        m_PhysicalDevice,
                                        m_State->m_Surface,
                                        m_VSync);
        }
        assert(m_SwapChain);
        // Holds nothing until the first Screenshot::Request: no thread and no buffer
        m_Capturer = std::make_unique<FrameCapturer>();

        GraphicsHelpers::CreateCommandPool(&m_State->m_CommandPool, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);

        CreateFrameSyncResources();

        // Create the camera
        float CamMoveSpeed = FlingConfig::GetFloat("Camera", "MoveSpeed", 10.0f);
        float CamRotSpeed = FlingConfig::GetFloat("Camera", "RotationSpeed", 40.0f);
        const float Aspect = m_CurrentWindow ? m_CurrentWindow->GetAspectRatio()
                                             : static_cast<float>(m_SwapChain->GetExtents().width) /
                                                   static_cast<float>(m_SwapChain->GetExtents().height);
        m_Camera = new FirstPersonCamera(Aspect, CamMoveSpeed, CamRotSpeed);

        BuildSwapChainResources();

        StartPresentThread();
    }

    void VulkanApp::StartPresentThread()
    {
        if (m_SwapChain->IsOffscreen())
        {
            return;
        }
        // [Graphics] PresentThread: on by default. Off, or without a second queue, the render thread presents
        const bool bWanted = FlingConfig::GetBool("Graphics", "PresentThread", true);
        if (!bWanted || !m_LogicalDevice->HasSeparatePresentQueue())
        {
            F_LOG_TRACE("Present thread: off ({}); the render thread presents the frame before the one it submits",
                        bWanted ? "the device has no second queue" : "[Graphics] PresentThread is false");
            return;
        }
        MakeAcquireSemaphores();
        auto Thread = std::make_unique<PresentThread>([this](const VkSemaphore t_Semaphore, uint32& t_OutIndex)
                                                      { return m_SwapChain->AcquireImage(t_Semaphore, t_OutIndex); },
                                                      &m_State->m_AcquireSemaphores);
        if (!Thread->IsRunning())
        {
            DestroyAcquireSemaphores();
            return;
        }
        m_State->m_PresentThread = std::move(Thread);
        F_LOG_TRACE("Present thread: on");
        // WaitForIdle needs the present queue free: let the presents that wait on the GPU return first
        m_LogicalDevice->SetBeforeIdle(
            [this]()
            {
                if (m_State->m_PresentThread)
                {
                    m_State->m_PresentThread->Drain();
                }
            });
        // The images of the first frames
        m_State->m_PresentThread->Prime(FrameSync::FramesInFlight);
    }

    void VulkanApp::MakeAcquireSemaphores()
    {
        DestroyAcquireSemaphores();
        m_State->m_AcquireSemaphores.resize(FrameSync::FramesInFlight + 2);
        for (VkSemaphore& Each : m_State->m_AcquireSemaphores)
        {
            Each = GraphicsHelpers::CreateSemaphore(m_LogicalDevice->GetVkDevice());
        }
    }

    void VulkanApp::DestroyAcquireSemaphores()
    {
        for (const VkSemaphore Each : m_State->m_AcquireSemaphores)
        {
            vkDestroySemaphore(m_LogicalDevice->GetVkDevice(), Each, nullptr);
        }
        m_State->m_AcquireSemaphores.clear();
    }

    void VulkanApp::BuildSwapChainResources()
    {
        // Default clear values
        m_State->m_SwapChainClearVals[0].color = {0.0f, 0.0f, 0.0f, 0.2F};
        m_State->m_SwapChainClearVals[1].depthStencil = {1.0f, ~0U};

        // The command buffers should certainly be empty whenever we are creating them here
        // This is a sanity check for when we are recreating the swap chain
        assert(m_DrawCmdBuffers.size() == 0);

        // One render-finished semaphore for each swap chain image. A present can still wait on
        // the semaphore of its image after the frame's fence signals, so a semaphore is only
        // safe to signal again when its image is acquired again. Only add semaphores here, never
        // destroy them: there is no safe point to destroy one that a present may still wait on.
        while (m_State->m_RenderFinishedSemaphores.size() < m_SwapChain->GetImageCount())
        {
            m_State->m_RenderFinishedSemaphores.push_back(
                GraphicsHelpers::CreateSemaphore(m_LogicalDevice->GetVkDevice()));
        }

        // Build command buffers (one for each swap chain image)
        for (size_t i = 0; i < m_SwapChain->GetImageViewCount(); ++i)
        {
            m_DrawCmdBuffers.emplace_back(new CommandBuffer(m_LogicalDevice, m_State->m_CommandPool));
        }

        // Build the depth stencil
        // The depth buffer can be not-null when we are recreating the swap chain
        if (m_DepthBuffer == nullptr)
        {
            m_DepthBuffer = new DepthBuffer(m_LogicalDevice, VK_SAMPLE_COUNT_1_BIT, m_SwapChain->GetExtents());
        }
        else
        {
            m_DepthBuffer->SetExtents(m_SwapChain->GetExtents());
        }
        assert(m_DepthBuffer);

        BuildGlobalRenderPass();

        BuildSwapChainFrameBuffer();
    }

    void VulkanApp::BuildGlobalRenderPass()
    {
        assert(m_SwapChain);
        // PRESENT_SRC for a window; offscreen, TRANSFER_SRC (a capture copies from it)
        const auto Make = [this](const VkImageLayout t_FinalColorLayout)
        {
            return MakeRenderPass(m_LogicalDevice->GetVkDevice(),
                                  m_SwapChain->GetImageFormat(),
                                  m_State->m_WaitStages,
                                  t_FinalColorLayout);
        };
        m_State->m_RenderPass = Make(m_SwapChain->GetFinalLayout());
        // The scene, when anti-aliasing reads it afterwards. Compatible with the global render pass
        m_State->m_SceneRenderPass = Make(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }

    void VulkanApp::BuildSwapChainFrameBuffer()
    {
        assert(m_DepthBuffer);

        const std::vector<VkImageView>& ImageViews = m_SwapChain->GetImageViews();

        // Create frame buffers for every swap chain image
        m_State->m_SwapChainFrameBuffers.resize(m_SwapChain->GetImageCount());
        for (uint32 i = 0; i < m_State->m_SwapChainFrameBuffers.size(); i++)
        {
            VkImageView attachments[2];

            VkFramebufferCreateInfo frameBufferCreateInfo = {};
            frameBufferCreateInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            frameBufferCreateInfo.pNext = nullptr;
            frameBufferCreateInfo.renderPass = m_State->m_RenderPass;
            frameBufferCreateInfo.attachmentCount = 2;
            frameBufferCreateInfo.pAttachments = attachments;
            frameBufferCreateInfo.width = m_SwapChain->GetExtents().width;
            frameBufferCreateInfo.height = m_SwapChain->GetExtents().height;
            frameBufferCreateInfo.layers = 1;

            attachments[0] = ImageViews[i];

            // Depth/Stencil attachment is the same for all frame buffers
            attachments[1] = m_DepthBuffer->GetVkImageView();
            VK_CHECK_RESULT(vkCreateFramebuffer(
                m_LogicalDevice->GetVkDevice(), &frameBufferCreateInfo, nullptr, &m_State->m_SwapChainFrameBuffers[i]));
        }
    }

    void VulkanApp::CreateFrameSyncResources()
    {
        assert(m_LogicalDevice);

        m_State->m_PresentCompleteSemaphores.resize(VkConfig::MAX_FRAMES_IN_FLIGHT);
        m_State->m_InFlightFences.resize(VkConfig::MAX_FRAMES_IN_FLIGHT);

        m_State->m_FrameChain = GraphicsHelpers::CreateSemaphore(m_LogicalDevice->GetVkDevice());

        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        for (int32 i = 0; i < VkConfig::MAX_FRAMES_IN_FLIGHT; i++)
        {
            m_State->m_PresentCompleteSemaphores[i] = GraphicsHelpers::CreateSemaphore(m_LogicalDevice->GetVkDevice());
            if (vkCreateFence(m_LogicalDevice->GetVkDevice(), &fenceInfo, nullptr, &m_State->m_InFlightFences[i]) !=
                VK_SUCCESS)
            {
                F_LOG_FATAL("Failed to create fence!");
            }
        }
    }

    void VulkanApp::CreateGameWindow(const uint32 t_width, const uint32 t_height)
    {
        WindowProps Props = {};

        // Ensure the window width is valid
        if (t_width > 0 && t_width < 5000 && t_height > 0 && t_height < 5000)
        {
            Props.m_Width = t_width;
            Props.m_Height = t_height;
        }
        else
        {
            F_LOG_ERROR("Window Width of {} or height of {} is invalid! Using default values", t_width, t_height);
            Props.m_Width = FLING_DEFAULT_WINDOW_WIDTH;
            Props.m_Height = FLING_DEFAULT_WINDOW_HEIGHT;
        }

        // Get the window title
        String Title = FlingConfig::GetString("Engine", "WindowTitle");

        if (FlingConfig::GetBool("Engine", "DisplayVersionInfoInTitle", true))
        {
            Title += " // Version: " + Version::EngineVersion.ToString();
        }

        if (FlingConfig::GetBool("Engine", "DisplayBuildInfoInTitle", true))
        {
            Title += " // Built from " + (String)(GIT_BRANCH) + " @ " + GIT_COMMIT_HASH;
        }

        Props.m_Title = Title;

        m_CurrentWindow = FlingWindow::Create(Props);
    }

    void VulkanApp::OnWindowResized(int Width, int Height)
    {
        bSwapchainOutOfDate = true;
    }

    void VulkanApp::SetFrustumCulling(const bool t_On)
    {
        if (m_MeshPass != nullptr)
        {
            m_MeshPass->SetFrustumCulling(t_On);
        }
    }

    void VulkanApp::SetOcclusionCulling(const bool t_On)
    {
        if (m_MeshPass != nullptr)
        {
            m_MeshPass->SetOcclusionCulling(t_On);
        }
    }

    void VulkanApp::SetGpuBlend(const bool t_On)
    {
        if (m_MeshPass != nullptr)
        {
            m_MeshPass->SetGpuBlend(t_On);
        }
    }

    void VulkanApp::SetShadows(const bool t_On)
    {
        if (m_MeshPass != nullptr)
        {
            m_MeshPass->SetShadows(t_On);
        }
    }

    void VulkanApp::SetLightCulling(const bool t_On)
    {
        if (m_ClusterPass != nullptr)
        {
            m_ClusterPass->SetEnabled(t_On);
        }
    }

    void VulkanApp::SetGpuCullStats(const bool t_On)
    {
        if (m_MeshPass != nullptr)
        {
            m_MeshPass->SetGpuCullStats(t_On);
        }
    }

    CullStats VulkanApp::GetCullStats() const
    {
        return m_MeshPass != nullptr ? m_MeshPass->GetCullStats() : CullStats{};
    }

    void VulkanApp::SetVSync(const bool t_VSync)
    {
        if (t_VSync == m_VSync)
        {
            return;
        }
        m_VSync = t_VSync;
        if (m_SwapChain)
        {
            m_SwapChain->SetVSync(t_VSync);
            bSwapchainOutOfDate = true;
        }
    }

    PresentMode VulkanApp::GetPresentMode() const
    {
        return m_SwapChain ? m_SwapChain->GetPresentMode() : PresentMode::Fifo;
    }

    uint32 VulkanApp::GetFrameWidth() const
    {
        return m_SwapChain ? m_SwapChain->GetExtents().width : 0;
    }

    uint32 VulkanApp::GetFrameHeight() const
    {
        return m_SwapChain ? m_SwapChain->GetExtents().height : 0;
    }

    void VulkanApp::FinishScreenshots()
    {
        if (m_Capturer)
        {
            // The last copies may still be on the GPU: wait for them, then the writer takes them
            if (m_Capturer->HasRecorded() && m_LogicalDevice != nullptr)
            {
                m_LogicalDevice->WaitForIdle();
                m_Capturer->TakeAllFrames();
            }
            m_Capturer->Flush();
        }
    }

    bool VulkanApp::RecreateSwapchain()
    {
        F_LOG_TRACE("Making the swap chain again");
        // Offscreen images keep their size (there is no window)
        if (m_CurrentWindow != nullptr && !m_CurrentWindow->WaitForNewWindowSize())
        {
            // The window was closed while minimized. ShouldTick sees the close next.
            return false;
        }
        // The frame that is held back belongs to the old swap chain: show it first
        PresentPendingFrame();
        m_LogicalDevice->WaitForIdle();

        CleanupSwapChainResources();

        m_SwapChain->Recreate(m_CurrentWindow != nullptr
                                  ? ChooseSwapExtent(m_CurrentWindow, m_PhysicalDevice, m_State->m_Surface)
                                  : m_SwapChain->GetExtents());

        BuildSwapChainResources();

        // The camera makes its projection again in its next update
        const VkExtent2D Extent = m_SwapChain->GetExtents();
        m_Camera->SetAspectRatio(static_cast<float>(Extent.width) / static_cast<float>(Extent.height));

        for (RenderPipeline* Pipeline : m_RenderPipelines)
        {
            Pipeline->OnSwapchainResized();
        }
        if (m_AntiAliasingPass)
        {
            m_AntiAliasingPass->OnSwapchainResized();
        }

        if (m_State->m_PresentThread)
        {
            // The images that were acquired belong to the old swap chain, and their semaphores may be signaled
            m_State->m_PresentThread->Reset();
            MakeAcquireSemaphores();
            m_State->m_PresentThread->Prime(FrameSync::FramesInFlight);
        }
        return true;
    }

    void VulkanApp::CleanupSwapChainResources()
    {
        // Global Render pass
        vkDestroyRenderPass(m_LogicalDevice->GetVkDevice(), m_State->m_RenderPass, nullptr);
        m_State->m_RenderPass = VK_NULL_HANDLE;
        vkDestroyRenderPass(m_LogicalDevice->GetVkDevice(), m_State->m_SceneRenderPass, nullptr);
        m_State->m_SceneRenderPass = VK_NULL_HANDLE;

        // Frame buffers
        for (size_t i = 0; i < m_State->m_SwapChainFrameBuffers.size(); i++)
        {
            vkDestroyFramebuffer(m_LogicalDevice->GetVkDevice(), m_State->m_SwapChainFrameBuffers[i], nullptr);
        }
        m_State->m_SwapChainFrameBuffers.clear();

        // Clean up command buffers and command pool -------------
        for (CommandBuffer* CmdBuf : m_DrawCmdBuffers)
        {
            delete CmdBuf;
        }
        m_DrawCmdBuffers.clear();

        m_SwapChain->Cleanup();
    }

    void VulkanApp::BuildRenderPipelines(PipelineFlags t_Conf,
                                         Fling::EntityStorage& t_Reg,
                                         std::shared_ptr<Fling::IDebugUI> t_DebugUI)
    {
        if (t_Conf & PipelineFlags::DEFERRED)
        {
            F_LOG_TRACE("Bulid DEFERRED render pipeline!");
            std::vector<std::unique_ptr<Subpass>> Subpasses = {};

            // Offscreen pipeline ------
            // These shaders have vertex input and fill in the buffers that the final pass uses
            Subpasses.emplace_back(std::make_unique<OffscreenSubpass>(
                m_LogicalDevice,
                m_SwapChain,
                m_Camera,
                ShaderProgram::Create(Shaders::Materials::Default::Desc(), m_LogicalDevice),
                m_State->Reloader()));

            // Create geometry pass ------
            // These shaders do not have any vertex input and do the final processing to the screen
            OffscreenSubpass* Offscreen = static_cast<OffscreenSubpass*>(Subpasses[0].get());
            assert(Offscreen);
            m_MeshPass = Offscreen;

            // Skybox pass ------
            // Draws before the geometry pass, which discards the pixels that have no geometry
            std::shared_ptr<Cubemap> Sky;
            if (t_Conf & PipelineFlags::CUBEMAP)
            {
                const String SkyboxPath = FlingConfig::GetString("Graphics", "Skybox", "Textures/Skybox/Garden");
                Sky = SkyboxPath.empty() ? nullptr : Cubemap::Create(AssetPath(SkyboxPath));
                if (Sky && !Sky->IsValid())
                {
                    Sky.reset();
                }
                if (Sky)
                {
                    F_LOG_TRACE("Add skybox {} to the DEFERRED render pipeline", SkyboxPath);
                    Subpasses.emplace_back(std::make_unique<SkyboxSubpass>(
                        m_LogicalDevice,
                        m_SwapChain,
                        Offscreen->GetTargets().GetScenePass(),
                        m_Camera,
                        Sky,
                        ShaderProgram::Create(Shaders::skybox::skybox::Desc(), m_LogicalDevice)));
                }
                else if (!SkyboxPath.empty())
                {
                    F_LOG_ERROR("Skybox {} did not load, so the DEFERRED render pipeline has no skybox", SkyboxPath);
                }
            }
            m_AmbientStrength = std::max(FlingConfig::GetFloat("Graphics", "AmbientStrength", m_AmbientStrength), 0.0f);
            // Before the lighting: the point lights of the frame, and which of them each part of the view can see
            auto Culling = std::make_unique<ClusterPass>(
                m_LogicalDevice,
                m_SwapChain,
                m_Camera,
                Offscreen,
                ShaderProgram::Create(Shaders::Lighting::cluster::Desc(), m_LogicalDevice));
            m_ClusterPass = Culling.get();
            Subpasses.emplace_back(std::move(Culling));

            auto Lit = std::make_unique<GeometrySubpass>(
                m_LogicalDevice,
                m_SwapChain,
                Offscreen->GetTargets().GetScenePass(),
                m_Camera,
                Offscreen,
                Sky.get(),
                m_ClusterPass,
                ShaderProgram::Create(Shaders::Deferred::deferred::Desc(), m_LogicalDevice));
            GeometrySubpass* Lighting = Lit.get();
            Subpasses.emplace_back(std::move(Lit));

            // Glass, smoke and particles, over the lit meshes
            auto Transparent = std::make_unique<ForwardPass>(
                m_LogicalDevice,
                m_SwapChain,
                m_Camera,
                Offscreen,
                Lighting,
                ShaderProgram::Create(Shaders::Particles::particle::Desc(), m_LogicalDevice));
            ForwardPass* Forward = Transparent.get();
            Subpasses.emplace_back(std::move(Transparent));

            // Glow pass ------
            // The blur of the light that surfaces give by themselves
            m_GlowStrength = std::max(FlingConfig::GetFloat("Graphics", "GlowStrength", m_GlowStrength), 0.0f);
            auto Bloom =
                std::make_unique<GlowSubpass>(m_LogicalDevice,
                                              m_SwapChain,
                                              Offscreen,
                                              Forward,
                                              ShaderProgram::Create(Shaders::Glow::glow_down::Desc(), m_LogicalDevice));
            GlowSubpass* Glow = Bloom.get();
            Subpasses.emplace_back(std::move(Bloom));

            // Makes the display color from the lit picture and the glow
            Subpasses.emplace_back(
                std::make_unique<TonemapPass>(m_LogicalDevice,
                                              m_SwapChain,
                                              m_Camera,
                                              Offscreen,
                                              Glow,
                                              ShaderProgram::Create(Shaders::Post::tonemap::Desc(), m_LogicalDevice)));

#if WITH_DEBUG_DRAW
            // Debug line pass ------
            // Draws over the lit frame, and tests against the depth of the offscreen pass
            if (t_Conf & PipelineFlags::DEBUG)
            {
                Subpasses.emplace_back(std::make_unique<DebugLineSubpass>(
                    m_LogicalDevice,
                    m_SwapChain,
                    m_State->m_RenderPass,
                    m_Camera,
                    Offscreen,
                    ShaderProgram::Create(Shaders::DebugDraw::debug_line::Desc(), m_LogicalDevice)));
            }
#endif

            m_RenderPipelines.emplace_back(new Fling::RenderPipeline(m_LogicalDevice, m_SwapChain, Subpasses));
            m_ScenePipeline = m_RenderPipelines.back();

            // Anti-aliasing ------
            // Between the scene and what draws over it (the editor UI)
            m_AntiAliasingPass = std::make_unique<AntiAliasingSubpass>(
                m_LogicalDevice,
                m_SwapChain,
                m_State->m_RenderPass,
                ShaderProgram::Create(Shaders::PostProcess::fxaa::Desc(), m_LogicalDevice));
            m_AntiAliasingPass->CreateGraphicsPipeline();
        }

        if (t_Conf & PipelineFlags::REFLECTIONS)
        {
            F_LOG_WARN("Bulid REFLECTIONS render pipeline! (NOT YET IMPL)");
        }

        if ((t_Conf & PipelineFlags::IMGUI) && m_CurrentWindow == nullptr)
        {
            // ImGui reads its input from the window
            F_LOG_WARN("IMGUI render pipeline needs a window: there is none offscreen, so it is left out");
        }
        else if (t_Conf & PipelineFlags::IMGUI)
        {
#if WITH_IMGUI
            F_LOG_TRACE("Bulid IMGUI render pipeline! ");
            std::vector<std::unique_ptr<Subpass>> Subpasses = {};
            Subpasses.emplace_back(
                std::make_unique<ImGuiSubpass>(m_LogicalDevice,
                                               m_SwapChain,
                                               t_Reg,
                                               m_CurrentWindow,
                                               m_State->m_RenderPass,
                                               t_DebugUI,
                                               ShaderProgram::Create(Shaders::imgui::ui::Desc(), m_LogicalDevice)));

            m_RenderPipelines.emplace_back(new Fling::RenderPipeline(m_LogicalDevice, m_SwapChain, Subpasses));
#else
            F_LOG_ERROR("IMGUI requested but failed because the CMake flag is not set!");
#endif
        }
    }

    void VulkanApp::ApplyShaderChanges()
    {
#if WITH_SHADER_RELOAD
        if (!m_State->m_Reloader)
        {
            return;
        }
        const ShaderReloader::Changes Changes = m_State->m_Reloader->Take();
        for (const String& File : Changes.Files)
        {
            const std::shared_ptr<Material> Changed =
                ResourceManager::Get().GetResourceOfType<Material>(AssetPath(File).GetId());
            if (Changed && Changed->Reload())
            {
                F_LOG_TRACE("Read {} again", File);
            }
        }
        for (const ShaderReloader::Result& Each : Changes.Programs)
        {
            String Error = Each.Error;
            for (const RenderPipeline* Pipeline : m_RenderPipelines)
            {
                for (const std::unique_ptr<Subpass>& Pass : Pipeline->GetSubpasses())
                {
                    if (Error.empty())
                    {
                        Pass->OnProgramCompiled(Each.Program, Error);
                    }
                }
            }
            if (m_AntiAliasingPass && Error.empty())
            {
                m_AntiAliasingPass->OnProgramCompiled(Each.Program, Error);
            }
            if (Error.empty())
            {
                F_LOG_TRACE("Compiled {} again", Each.Name);
            }
            else
            {
                F_LOG_ERROR("{} keeps its last version:\n{}", Each.Name, Error);
            }
        }
#endif
    }

    void VulkanApp::Update(float DeltaTime, const Fling::EntityStorage& t_Reg)
    {
        // The passes read only the snapshot that Graphics.PublishSnapshot wrote this frame
        static const RenderSnapshot s_EmptySnapshot{};
        const RenderSnapshot* SnapshotPtr = t_Reg.TryGetSingleton<RenderSnapshot>();
        const RenderSnapshot& Snapshot = SnapshotPtr ? *SnapshotPtr : s_EmptySnapshot;

        // Prepare the frame for submission by waiting for the swap chain
        if (m_CurrentWindow)
        {
            m_CurrentWindow->Update();
            m_Camera->SetViewportSize(static_cast<float>(m_CurrentWindow->GetFramebufferWidth()),
                                      static_cast<float>(m_CurrentWindow->GetFramebufferHeight()));
        }
        else
        {
            m_Camera->SetViewportSize(static_cast<float>(m_SwapChain->GetExtents().width),
                                      static_cast<float>(m_SwapChain->GetExtents().height));
        }
        m_Camera->Update(DeltaTime);
        // A game's view (CameraView, written by its frame system) turns the camera. The debug camera still moves it.
        const CameraView* View = t_Reg.TryGetSingleton<CameraView>();
        m_GameTurnsCamera = View != nullptr && View->Active;
        if (m_GameTurnsCamera)
        {
            m_Camera->SetLookRotation(View->Yaw, View->Pitch);
        }

        // The screenshots that the writer thread finished: their callbacks (one atomic load when none)
        m_Capturer->DeliverResults();

        // A screenshot can have its own view and no UI. That is for this frame only
        const ScreenshotOptions* const Shot = m_Capturer->BeginFrame();
        const bool bHideUi = Shot != nullptr && Shot->HideUi;
        const CameraPlaceScope KeepCamera(*m_Camera);
        if (Shot != nullptr && Shot->HasView)
        {
            m_Camera->SetPosition(Shot->ViewPosition);
            m_Camera->LookAt(Shot->ViewTarget);
        }

        // Offscreen there is no present engine: no semaphores between the acquire, the frame and the present
        const bool bPresentSync = !m_SwapChain->IsOffscreen();

        // What the presents on the present thread found out about the swap chain (a resize, a new surface size)
        if (m_State->m_PresentThread)
        {
            const VkResult Presented = m_State->m_PresentThread->TakeResult();
            if (Presented == VK_ERROR_OUT_OF_DATE_KHR || Presented == VK_SUBOPTIMAL_KHR)
            {
                bSwapchainOutOfDate = true;
            }
            else if (Presented != VK_SUCCESS)
            {
                F_LOG_FATAL("Failed to present swap chain image!");
            }
        }
        if (bSwapchainOutOfDate)
        {
            bSwapchainOutOfDate = false;
            RecreateSwapchain();
        }

        // The frame slot: the frame that used it last (FramesInFlight frames ago) must be done before this one
        // writes what that frame read. The frame before it may still be on the GPU: that is the overlap.
        const uint64 Frame = m_State->m_FrameNumber;
        CurrentFrameIndex = static_cast<size_t>(Frame % FrameSync::FramesInFlight);
        {
            // The CPU waits here for the GPU: a long wait means the frame is GPU bound
            FLING_PROFILE_SCOPE("Vk.WaitForGpu");
            vkWaitForFences(m_LogicalDevice->GetVkDevice(),
                            1,
                            &m_State->m_InFlightFences[CurrentFrameIndex],
                            VK_TRUE,
                            std::numeric_limits<uint64>::max());
        }
        FrameSync::Begin(Frame);
        ApplyShaderChanges();
        GpuProfiler::BeginFrame();

        // The writer thread takes the screenshot copies of the frames that are done
        m_Capturer->TakeDoneFrames();

        // Aquire the active image index. With the present thread the image was acquired ahead of the frame
        VkResult iResult = VK_SUCCESS;
        uint32 ImageIndex = 0;
        VkSemaphore AcquireSemaphore = m_State->m_PresentCompleteSemaphores[CurrentFrameIndex];
        {
            FLING_PROFILE_SCOPE("Vk.Acquire");
            if (m_State->m_PresentThread)
            {
                const PresentThread::Acquired Image = m_State->m_PresentThread->TakeAcquired();
                iResult = Image.Result;
                ImageIndex = Image.Index;
                AcquireSemaphore = Image.Semaphore;
            }
            else
            {
                iResult = m_SwapChain->AquireNextImage(AcquireSemaphore);
                ImageIndex = m_SwapChain->GetActiveImageIndex();
            }
        }

        if (iResult == VK_ERROR_OUT_OF_DATE_KHR)
        {
            F_LOG_WARN("Swap chain out of date! ");
            bSwapchainOutOfDate = false;
            if (!RecreateSwapchain() && m_State->m_PresentThread)
            {
                // The swap chain stays (the window is closing): the next frame still needs an image
                m_State->m_PresentThread->Prime(1);
            }
            return;
        }

        vkResetFences(m_LogicalDevice->GetVkDevice(), 1, &m_State->m_InFlightFences[CurrentFrameIndex]);
        ++m_State->m_FrameNumber;

        if (iResult != VK_SUCCESS && iResult != VK_SUBOPTIMAL_KHR)
        {
            F_LOG_ERROR("Acquire result {}", static_cast<int>(iResult));
            F_LOG_FATAL("Failed to acquire swap chain image!");
        }

        // Fill this with the render pipelines
        std::vector<VkSemaphore> SemaphoresToWaitOn = {};
        std::vector<CommandBuffer*> DependentCmdBufs = {};

        // Vector of command buffers to be sent out with the final swap chain presentation
        // the swap chain draw buffer is always first
        std::vector<CommandBuffer*> FinalSubmissionBufs = {};
        FinalSubmissionBufs.emplace_back(m_DrawCmdBuffers[ImageIndex]);

        // vkResetCommandPool(m_LogicalDevice->GetVkDevice(), m_State->m_CommandPool, 0);

        {
            // Get the current drawing command buffer associated with the current swap chain image
            CommandBuffer* CmdBuf = m_DrawCmdBuffers[ImageIndex];
            VkFramebuffer FrameBuf = m_State->m_SwapChainFrameBuffers[ImageIndex];
            assert(CmdBuf && FrameBuf != VK_NULL_HANDLE);

            CmdBuf->Begin();

            // Start a render pass using the global render pass settings
            VkRenderPassBeginInfo renderPassBeginInfo = Initializers::RenderPassBeginInfo();
            renderPassBeginInfo.renderPass = m_State->m_RenderPass;
            renderPassBeginInfo.framebuffer = FrameBuf;

            renderPassBeginInfo.renderArea.offset = {0, 0};
            renderPassBeginInfo.renderArea.extent = m_SwapChain->GetExtents();

            renderPassBeginInfo.clearValueCount = m_State->m_SwapChainClearVals.size();
            renderPassBeginInfo.pClearValues = m_State->m_SwapChainClearVals.data();

            // With anti-aliasing the scene draws into the image of that pass, which then draws it into the swap
            // chain image. Without it, everything draws into the swap chain image in the one global render pass
            const VkFramebuffer SmoothedFrameBuf =
                m_AntiAliasingPass ? m_AntiAliasingPass->PrepareFrame(
                                         m_AntiAliasing, m_State->m_SceneRenderPass, m_DepthBuffer->GetVkImageView())
                                   : VK_NULL_HANDLE;
            VkRenderPassBeginInfo ScenePassBeginInfo = renderPassBeginInfo;
            if (SmoothedFrameBuf != VK_NULL_HANDLE)
            {
                ScenePassBeginInfo.renderPass = m_State->m_SceneRenderPass;
                ScenePassBeginInfo.framebuffer = SmoothedFrameBuf;
            }

            // The passes before the picture of the swap chain: the G-buffer and shadow maps, then the lit picture in
            // linear light, then what reads it
            FLING_PROFILE_SCOPE("Vk.RecordPipelines");
            auto DrawStage = [&](const RenderStage t_Stage)
            {
                for (RenderPipeline* Pipeline : m_RenderPipelines)
                {
                    Pipeline->Draw(t_Stage, *CmdBuf, ImageIndex, Snapshot, DeltaTime);
                }
            };
            DrawStage(RenderStage::Prepare);
            if (m_MeshPass != nullptr)
            {
                m_MeshPass->GetTargets().BeginScene(CmdBuf->GetHandle());
                DrawStage(RenderStage::Scene);
                vkCmdEndRenderPass(CmdBuf->GetHandle());
                DrawStage(RenderStage::Post);
            }

            vkCmdBeginRenderPass(CmdBuf->GetHandle(), &ScenePassBeginInfo, VK_SUBPASS_CONTENTS_INLINE);

            VkExtent2D swapExtents = m_SwapChain->GetExtents();

            VkViewport viewport = Initializers::Viewport(
                static_cast<float>(swapExtents.width), static_cast<float>(swapExtents.height), 0.0f, 1.0f);

            VkRect2D scissor =
                Initializers::Rect2D(swapExtents.width, swapExtents.height, /** offsetX */ 0, /** offsetY */ 0);

            CmdBuf->SetViewport(0, {viewport});
            CmdBuf->SetScissor(0, {scissor});

            for (RenderPipeline* Pipeline : m_RenderPipelines)
            {
                if (bHideUi && Pipeline != m_ScenePipeline)
                {
                    continue;
                }
                Pipeline->Draw(RenderStage::Screen, *CmdBuf, ImageIndex, Snapshot, DeltaTime);
                if (SmoothedFrameBuf != VK_NULL_HANDLE && Pipeline == m_ScenePipeline)
                {
                    m_AntiAliasingPass->Resolve(*CmdBuf, renderPassBeginInfo);
                }
            }
            FLING_PROFILE_COUNTER("Render.MeshesDrawn", GetCullStats().Drawn);
            FLING_PROFILE_COUNTER("Render.MeshesOutsideView", GetCullStats().Culled);
            FLING_PROFILE_COUNTER("Render.MeshesOccluded", GetCullStats().Occluded);
            FLING_PROFILE_COUNTER("Render.PlacedLights", Snapshot.PointLights.size());
            FLING_PROFILE_COUNTER("Render.EmissiveLights",
                                  m_MeshPass != nullptr ? m_MeshPass->GetEmissiveLights().size() : 0);

            CmdBuf->EndRenderPass();

            // A screenshot waits: the GPU copies this frame out in the same command buffer
            // (nothing is recorded when none waits)
            m_Capturer->RecordCopy(CmdBuf->GetHandle(), *m_SwapChain, ImageIndex);

            // End command buffer recording
            CmdBuf->End();
        }

        // Gather deps for the current frame only
        for (RenderPipeline* Pipeline : m_RenderPipelines)
        {
            // Gather the dependencies
            Pipeline->GatherPresentDependencies(DependentCmdBufs, SemaphoresToWaitOn, ImageIndex, CurrentFrameIndex);
            Pipeline->GatherPresentBuffers(FinalSubmissionBufs, ImageIndex);
        }

        for (const std::vector<CommandBuffer*>* const Submitted : {&DependentCmdBufs, &FinalSubmissionBufs})
        {
            for (CommandBuffer* const Buf : *Submitted)
            {
                GpuProfiler::OnSubmit(*Buf);
            }
        }

        // Wait for the color attachment to be done
        VkPipelineStageFlags waitStages[] = {m_State->m_WaitStages};

        // What the first submission of the frame waits for: the swap chain image, and the frame before this one
        // (it shares the G-buffer images, the depth and the occlusion buffers with this one)
        std::vector<VkSemaphore> FirstWaits;
        std::vector<VkPipelineStageFlags> FirstWaitStages;
        if (bPresentSync)
        {
            FirstWaits.push_back(AcquireSemaphore);
            FirstWaitStages.push_back(m_State->m_WaitStages);
        }
        if (m_State->m_FrameChainSignaled)
        {
            FirstWaits.push_back(m_State->m_FrameChain);
            FirstWaitStages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
            m_State->m_FrameChainSignaled = false;
        }

        std::vector<VkPipelineStageFlags> FinalWaitStages;

        // Submit any PIPELINE command buffers for work
        VkSubmitInfo FinalScreenSubmitInfo = {};
        FinalScreenSubmitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        FinalScreenSubmitInfo.pWaitDstStageMask = waitStages;

        // If There are dependent semaphores, then wait for them
        // otherwise wait for the present
        if (!SemaphoresToWaitOn.empty() && !DependentCmdBufs.empty())
        {
            // Submit sub pass command buffers with their waits
            VkSubmitInfo OffscreenSubmission = {};
            OffscreenSubmission.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            // Wait on Present complete, and on the frame before
            OffscreenSubmission.pWaitDstStageMask = FirstWaitStages.data();
            OffscreenSubmission.pWaitSemaphores = FirstWaits.data();
            OffscreenSubmission.waitSemaphoreCount = static_cast<uint32>(FirstWaits.size());

            // Signal that the dependent semaphores are done when this is complete
            OffscreenSubmission.pSignalSemaphores = SemaphoresToWaitOn.data();
            OffscreenSubmission.signalSemaphoreCount = (uint32)SemaphoresToWaitOn.size();

            // Mark the draw command buffer at this frame for submission
            std::vector<VkCommandBuffer> submitCommandBuffers = {};

            for (CommandBuffer* Buf : DependentCmdBufs)
            {
                submitCommandBuffers.emplace_back(Buf->GetHandle());
            }

            OffscreenSubmission.pCommandBuffers = submitCommandBuffers.data();
            OffscreenSubmission.commandBufferCount = (uint32)submitCommandBuffers.size();
            // Signal off screen semaphore when this is completed
            {
                FLING_PROFILE_SCOPE("Vk.SubmitOffscreen");
                VK_CHECK_RESULT(
                    vkQueueSubmit(m_LogicalDevice->GetGraphicsQueue(), 1, &OffscreenSubmission, VK_NULL_HANDLE));
            }

            // Wait for dependent semaphores. The pass samples the G-buffer in its fragment shaders, and its depth
            // tests start before the color output: the wait covers every stage
            FinalWaitStages.assign(SemaphoresToWaitOn.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
            FinalScreenSubmitInfo.pWaitDstStageMask = FinalWaitStages.data();
            FinalScreenSubmitInfo.waitSemaphoreCount = (uint32)SemaphoresToWaitOn.size();
            FinalScreenSubmitInfo.pWaitSemaphores = SemaphoresToWaitOn.data();
        }
        else
        {
            // Track any semaphores that we may need to wait on for the render pipeline
            FinalScreenSubmitInfo.pWaitDstStageMask = FirstWaitStages.data();
            FinalScreenSubmitInfo.waitSemaphoreCount = static_cast<uint32>(FirstWaits.size());
            FinalScreenSubmitInfo.pWaitSemaphores = FirstWaits.data();
        }

        // Collect any addition command buffers that we want to submit, but are not dependent on offscreen
        std::vector<VkCommandBuffer> submitCommandBuffers = {};
        for (CommandBuffer* buf : FinalSubmissionBufs)
        {
            submitCommandBuffers.emplace_back(buf->GetHandle());
        }

        FinalScreenSubmitInfo.pCommandBuffers = submitCommandBuffers.data();
        FinalScreenSubmitInfo.commandBufferCount = (uint32)submitCommandBuffers.size();

        // Actually present the swap chain queue. This is always going to be the signal for the final semaphore.
        // The next frame waits for the other one.
        VkSemaphore FinalSignals[2] = {VK_NULL_HANDLE, m_State->m_FrameChain};
        uint32 FinalSignalCount = 1;
        if (bPresentSync)
        {
            FinalSignals[0] = m_State->m_RenderFinishedSemaphores[ImageIndex];
            FinalSignalCount = 2;
        }
        else
        {
            FinalSignals[0] = m_State->m_FrameChain;
        }
        FinalScreenSubmitInfo.signalSemaphoreCount = FinalSignalCount;
        FinalScreenSubmitInfo.pSignalSemaphores = FinalSignals;
        m_State->m_FrameChainSignaled = true;

        {
            FLING_PROFILE_SCOPE("Vk.Submit");
            VK_CHECK_RESULT(vkQueueSubmit(m_LogicalDevice->GetGraphicsQueue(),
                                          1,
                                          &FinalScreenSubmitInfo,
                                          m_State->m_InFlightFences[CurrentFrameIndex]));
        }

        // The frame is on its way. The next Update waits for its fence (the frame slot) before it reuses what it read.
        // Present: on the present thread when there is one, so that a driver that blocks the call until the GPU has
        // finished the frame does not make this thread wait
        if (m_State->m_PresentThread && bPresentSync)
        {
            const VkSemaphore Finished = m_State->m_RenderFinishedSemaphores[ImageIndex];
            FLING_PROFILE_SCOPE("Vk.QueuePresent");
            m_State->m_PresentThread->SubmitPresent(
                [this, Finished, ImageIndex]()
                { return m_SwapChain->QueuePresent(m_LogicalDevice->GetPresentQueue(), Finished, ImageIndex); });
        }
        else
        {
            // No present thread. The present call can wait for the GPU (on the NVIDIA Wayland driver it does until the
            // frame is done), so it is made after the next frame is submitted, not right after this one: the GPU then
            // has that frame queued while the call waits. This frame is held until then
            // (PresentPendingFrame also runs when the frame limiter sleeps, so a capped run shows it at once).
            PresentPendingFrame();
            m_State->m_HeldFrame.Valid = true;
            m_State->m_HeldFrame.Finished =
                bPresentSync ? m_State->m_RenderFinishedSemaphores[ImageIndex] : VK_NULL_HANDLE;
            m_State->m_HeldFrame.ImageIndex = ImageIndex;
        }
    }

    void VulkanApp::PresentPendingFrame()
    {
        VulkanApp::State::HeldFrame Held = m_State->m_HeldFrame;
        if (!Held.Valid)
        {
            return;
        }
        m_State->m_HeldFrame.Valid = false;

        FLING_PROFILE_SCOPE("Vk.QueuePresent");
        const VkResult Result =
            m_SwapChain->QueuePresent(m_LogicalDevice->GetPresentQueue(), Held.Finished, Held.ImageIndex);
        // Check if the swap chain is out of date and needs to be rebuilt
        if (Result == VK_ERROR_OUT_OF_DATE_KHR || Result == VK_SUBOPTIMAL_KHR)
        {
            bSwapchainOutOfDate = true;
        }
        else if (Result != VK_SUCCESS)
        {
            F_LOG_FATAL("Failed to present swap chain image!");
        }
    }

    void VulkanApp::WaitForGpuIdle()
    {
        PresentPendingFrame();
        if (m_LogicalDevice != nullptr)
        {
            m_LogicalDevice->WaitForIdle();
            GpuProfiler::ReadFinished(/* t_All */ true);
        }
    }

    void VulkanApp::ShutdownRenderer()
    {
        // The last frames still run, and the present thread uses the swap chain
        PresentPendingFrame();
        if (m_LogicalDevice != nullptr)
        {
            m_LogicalDevice->WaitForIdle();
            m_LogicalDevice->SetBeforeIdle(nullptr);
        }
        m_State->m_PresentThread.reset();
#if WITH_SHADER_RELOAD
        m_State->m_Reloader.reset();
#endif
        DestroyAcquireSemaphores();

        // Wait for the device to be ready before shutting down
        m_LogicalDevice->WaitForIdle();
        if (m_Capturer)
        {
            m_Capturer->TakeAllFrames();
        }

        // Cleanup render pipelines (created in BuildRenderPipelines) -----------------
        m_MeshPass = nullptr;
        m_ScenePipeline = nullptr;
        m_AntiAliasingPass.reset();
        for (RenderPipeline* pipeline : m_RenderPipelines)
        {
            if (pipeline)
            {
                pipeline->CleanUp();
            }

            delete pipeline;
            pipeline = nullptr;
        }
        m_RenderPipelines.clear();

        for (size_t i = 0; i < m_State->m_SwapChainFrameBuffers.size(); i++)
        {
            vkDestroyFramebuffer(m_LogicalDevice->GetVkDevice(), m_State->m_SwapChainFrameBuffers[i], nullptr);
        }

        vkDestroyRenderPass(m_LogicalDevice->GetVkDevice(), m_State->m_RenderPass, nullptr);
        vkDestroyRenderPass(m_LogicalDevice->GetVkDevice(), m_State->m_SceneRenderPass, nullptr);

        // Camera cleanup ------------
        delete m_Camera;
        m_Camera = nullptr;

        // Screenshots: the writes that are queued finish, and the staging buffers go before the device
        if (m_Capturer)
        {
            m_Capturer->Release();
            m_Capturer.reset();
        }

        // Destroy swap chain (created in Prepare) -----------
        delete m_SwapChain;
        m_SwapChain = nullptr;

        delete m_DepthBuffer;
        m_DepthBuffer = nullptr;

        // #TODO Cleanup VMA allocator -------------

        // Clean up Frame sync resources (created in CreateFrameSyncResources and BuildSwapChainResources) ---
        for (VkSemaphore Semaphore : m_State->m_RenderFinishedSemaphores)
        {
            vkDestroySemaphore(m_LogicalDevice->GetVkDevice(), Semaphore, nullptr);
        }
        m_State->m_RenderFinishedSemaphores.clear();

        vkDestroySemaphore(m_LogicalDevice->GetVkDevice(), m_State->m_FrameChain, nullptr);
        m_State->m_FrameChain = VK_NULL_HANDLE;
        for (size_t i = 0; i < VkConfig::MAX_FRAMES_IN_FLIGHT; i++)
        {
            vkDestroySemaphore(m_LogicalDevice->GetVkDevice(), m_State->m_PresentCompleteSemaphores[i], nullptr);
            vkDestroyFence(m_LogicalDevice->GetVkDevice(), m_State->m_InFlightFences[i], nullptr);
        }

        // Clean up command buffers and command pool -------------
        for (CommandBuffer* CmdBuf : m_DrawCmdBuffers)
        {
            delete CmdBuf;
            CmdBuf = nullptr;
        }
        m_DrawCmdBuffers.clear();

        vkDestroyCommandPool(m_LogicalDevice->GetVkDevice(), m_State->m_CommandPool, nullptr);

        GpuProfiler::Shutdown();

        // Clean up devices and surface (created in Prepare) --------------
        delete m_LogicalDevice;
        m_LogicalDevice = nullptr;

        // Offscreen there is no surface
        if (m_State->m_Surface != VK_NULL_HANDLE)
        {
            vkDestroySurfaceKHR(m_Instance->GetRawVkInstance(), m_State->m_Surface, nullptr);
            m_State->m_Surface = VK_NULL_HANDLE;
        }

        delete m_PhysicalDevice;
        m_PhysicalDevice = nullptr;

        delete m_Instance;
        m_Instance = nullptr;

        // Cleanup Window --------
        delete m_CurrentWindow;
        m_CurrentWindow = nullptr;

        // vkDestroyInstance already ran in the Instance destructor.
        VulkanLoader::UnloadLoader();

        F_LOG_TRACE("Vulkan App Shutdown!");
    }
} // namespace Fling