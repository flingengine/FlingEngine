#pragma once

#include "Ecs/EntityStorage.h"
#include "FrameSync.h"
#include "Subpass.h"

#include <array>
#include <memory>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class Swapchain;
    class IDebugUI;
    class FlingWindow;

    class ImGuiSubpass : public Subpass
    {
    public:
        ImGuiSubpass(const LogicalDevice* t_Dev,
                     const Swapchain* t_Swap,
                     Fling::EntityStorage& t_reg,
                     FlingWindow* t_Window,
                     VkRenderPass t_GlobalRenderPass,
                     std::shared_ptr<Fling::IDebugUI> t_DebugUI,
                     std::shared_ptr<ShaderProgram> t_Program);

        virtual ~ImGuiSubpass();

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateDescriptorSets() override;

        const char* DebugName() const override { return "UI"; }

        void CreateGraphicsPipeline() override;

        void CleanUp() override;

        void OnSwapchainResized() override;

    private:
        /** The world storage that the editor UI reads and changes. The render passes never see it. */
        Fling::EntityStorage* m_EditorStorage = nullptr;

        void PrepImGuiStyleSettings();

        /** Upload the font atlas of ImGui to an image */
        void CreateFontImage();

        void PrepareResources();

        void BuildCommandBuffer(VkCommandBuffer t_commandBuffer);

        void UpdateUniforms();

        /** The geometry of the UI: one pair of buffers for each frame slot, because the CPU writes the pair of the
         * frame it records */
        std::array<std::unique_ptr<class Buffer>, FrameSync::FramesInFlight> m_vertexBuffer;
        std::array<std::unique_ptr<class Buffer>, FrameSync::FramesInFlight> m_indexBuffer;

        VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;

        FlingWindow* m_Window = nullptr;

        VkDeviceMemory m_fontMemory = VK_NULL_HANDLE;
        VkImage m_fontImage = VK_NULL_HANDLE;
        VkImageView m_fontImageView = VK_NULL_HANDLE;
        VkSampler m_sampler = VK_NULL_HANDLE;

        /** Instance of the editor that we will get what commands to build from */
        std::shared_ptr<Fling::IDebugUI> m_DebugUI;

        std::array<int32, FrameSync::FramesInFlight> m_vertexCount{};
        std::array<int32, FrameSync::FramesInFlight> m_indexCount{};

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;
    };
} // namespace Fling
