#pragma once

#include "FlingMath.h"
#include "FrameSync.h"
#include "Subpass.h"

#include <array>
#include <cstddef>
#include <memory>

namespace Fling
{
    class Buffer;
    class CommandBuffer;
    class FirstPersonCamera;
    class FrameBuffer;
    class LogicalDevice;
    class Swapchain;

    /**
     * Draws the debug lines of the snapshot (DebugDraw.h) over the lit frame, in the global
     * render pass. It reads the depth of the G-buffer, so that the part of a line behind a mesh is
     * faint. With no lines it records nothing.
     */
    class DebugLineSubpass : public Subpass
    {
    public:
        DebugLineSubpass(const LogicalDevice* t_Dev,
                         const Swapchain* t_Swap,
                         VkRenderPass t_GlobalRenderPass,
                         const FirstPersonCamera* t_Cam,
                         FrameBuffer* t_OffscreenDep,
                         std::shared_ptr<Fling::Shader> t_Vert,
                         std::shared_ptr<Fling::Shader> t_Frag);

        virtual ~DebugLineSubpass();

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateDescriptorSets(VkDescriptorPool t_Pool) override;

        const char* DebugName() const override { return "Debug lines"; }

        void CreateGraphicsPipeline() override;

        void OnSwapchainResized() override;

    private:
        /** The std140 layout of the UBO at binding 1 of debug_line.vert and debug_line.frag */
        struct ViewUbo
        {
            glm::mat4 ViewProjection;
            /** In pixels */
            glm::vec2 Viewport;
            /** The distance in front of the camera is y / (depth + x) */
            glm::vec2 DepthToDistance;
        };
        static_assert(offsetof(ViewUbo, Viewport) == 64 && offsetof(ViewUbo, DepthToDistance) == 72 &&
                      sizeof(ViewUbo) == 80);

        /** What one frame slot (FrameSync::Slot) writes. The GPU is done with it when the slot comes around again. */
        struct SlotResources
        {
            std::unique_ptr<Buffer> Ubo;
            std::unique_ptr<Buffer> Lines;
            /** The number of lines that Lines holds */
            size_t Capacity = 0;
            VkDescriptorSet Set = VK_NULL_HANDLE;
        };

        /** Make the line buffer of a slot hold t_Count lines, and point the slot's set at it */
        void EnsureCapacity(SlotResources& t_Slot, size_t t_Count);

        void WriteDescriptorSet(const SlotResources& t_Slot);

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;

        const FirstPersonCamera* m_Camera = nullptr;

        /** The frame buffer that has the G-buffer depth */
        FrameBuffer* m_OffscreenFrameBuf = nullptr;

        std::array<SlotResources, FrameSync::FramesInFlight> m_Slots;
    };
} // namespace Fling
