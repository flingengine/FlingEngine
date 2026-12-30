#pragma once

#include "WithDebugDraw.h"

#if WITH_DEBUG_DRAW

#include "FrameSync.h"
#include "Shaders/DebugDraw/debug_line.h"
#include "Subpass.h"

#include <array>
#include <memory>

namespace Fling
{
    class CommandBuffer;
    class FirstPersonCamera;
    class LogicalDevice;
    class OffscreenSubpass;
    class Swapchain;

    /**
     * Draws the debug lines of the snapshot (DebugDraw.h) over the lit frame, in the global
     * render pass. It reads the depth of the G-buffer, so that the part of a line behind a mesh is
     * faint. With no lines it records nothing.
     */
    class DebugLineSubpass : public Subpass
    {
    public:
        /** @param t_Offscreen  Has the depth. It must be before this pass in the pipeline. */
        DebugLineSubpass(const LogicalDevice* t_Dev,
                         const Swapchain* t_Swap,
                         VkRenderPass t_GlobalRenderPass,
                         const FirstPersonCamera* t_Cam,
                         const OffscreenSubpass* t_Offscreen,
                         std::shared_ptr<ShaderProgram> t_Program);

        ~DebugLineSubpass() override;

        void Draw(CommandBuffer& t_CmdBuf,
                  uint32 t_ActiveFrameInFlight,
                  const RenderSnapshot& t_Snapshot,
                  float DeltaTime) override;

        void CreateDescriptorSets() override;

        const char* DebugName() const override { return "Debug lines"; }

        void CreateGraphicsPipeline() override;

        void OnSwapchainResized() override;

    private:
        /** What one frame slot (FrameSync::Slot) writes. The GPU is done with it when the slot comes around again. */
        struct SlotResources
        {
            std::unique_ptr<TypedBuffer<Shaders::DebugDraw::debug_line::ViewUBO>> View;
            std::unique_ptr<TypedBuffer<Shaders::DebugDraw::debug_line::DebugLine>> Lines;
            /** The number of lines that Lines holds */
            size_t Capacity = 0;
            VkDescriptorSet Set = VK_NULL_HANDLE;
        };

        /** Make the line buffer of a slot hold t_Count lines. The slot's set must be written after a change. */
        void MakeLineBuffer(SlotResources& t_Slot, size_t t_Count) const;

        void WriteDescriptorSet(const SlotResources& t_Slot) const;

        VkRenderPass m_GlobalRenderPass = VK_NULL_HANDLE;

        const FirstPersonCamera* m_Camera = nullptr;

        const OffscreenSubpass* m_Offscreen = nullptr;

        std::array<SlotResources, FrameSync::FramesInFlight> m_Slots;
    };
} // namespace Fling

#endif // WITH_DEBUG_DRAW
