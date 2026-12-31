#pragma once

#include "FlingVulkan.h"
#include "GraphicsPipeline.h"
#include "RenderSnapshot.h"

#include <memory>
#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;
    class FrameBuffer;
    class Swapchain;

    /** Where in the frame a pass records its commands */
    enum class RenderStage : uint8
    {
        /** Outside a render pass, before the lit picture: the G-buffer, shadow maps and compute work */
        Prepare,
        /** In the render pass of the lit picture, in linear light (SceneTargets) */
        Scene,
        /** Outside a render pass, after the lit picture: what reads it, up to the display color */
        Post,
        /** In the render pass of the swap chain image */
        Screen,
    };

    /**
     * A subpass represents one part of a RenderPipeline. Each subpass should
     *			can add attachments to the frame buffer, build it's own command buffers,
     *			and create its own descriptors. When overriding this class, add any additional
     *			uniform buffers or bindings you may need into the child class.
     *
     * @see GeometrySubpass for an example
     */
    class Subpass
    {
    public:
        Subpass(const Subpass&) = delete;
        Subpass& operator=(const Subpass&) = delete;

        /**
         * @param t_Program  What this pass draws with. Null (its files did not load) ends the program: a pass
         *                   that the picture needs cannot be left out.
         */
        Subpass(const LogicalDevice* t_Dev, const Swapchain* t_Swap, std::shared_ptr<ShaderProgram> t_Program);

        virtual ~Subpass();

        /** Add any attachments to a frame buffer that this subpass may need */
        virtual void PrepareAttachments() {}

        /** Make the pipeline with SetPipeline, and any other object that lives as long as the pass */
        virtual void CreateGraphicsPipeline() = 0;

        virtual RenderStage Stage() const { return RenderStage::Screen; }

        /** The name a graphics debugger shows for this pass's commands. */
        virtual const char* DebugName() const { return "Subpass"; }

        /**
         * False for a pass that puts nothing in the command buffer Draw gets, because it has its own.
         * Its label is then in that one.
         */
        virtual bool DrawsInFrameCommands() const { return true; }

        /**
         * Record this pass for one frame. A pass reads only the snapshot, never the
         * world, so the world can change while the frame is drawn.
         *
         * The GPU may still draw the frame before this one (Docs/frame-pipelining.md): do not write memory that
         * a recorded frame reads. Send per frame data through a FrameUploader, or keep a copy for each
         * FrameSync::Slot(), and free what a frame used with a RetireList.
         */
        virtual void Draw(CommandBuffer& t_CmdBuf,
                          uint32 t_ActiveFrameInFlight,
                          const RenderSnapshot& t_Snapshot,
                          float DeltaTime) = 0;

        /** Free the resources this pass made. Called after the device is idle. */
        virtual void CleanUp() {}

        /**
         * Make and write any descriptor sets that this pass needs. Called again after a resize.
         *			Assumes that the frame buffer has been prepared with it's attachments already.
         */
        virtual void CreateDescriptorSets() {}

        /**
         * If a subpass has a command buffer that the final swap chain presentation is dependent on,
         *			then add it this vector. The Deferred offscreen GBuffer is an example of this
         */
        virtual void GatherPresentDependencies(std::vector<CommandBuffer*>& t_CmdBuffs,
                                               std::vector<VkSemaphore>& t_Deps,
                                               uint32 t_ActiveFrameIndex,
                                               uint32 t_CurrentFrameInFlight)
        {
        }

        /**
         * If a subpass has an additional command buffer to add to the final swap chain draw submission
         *			but it is not dependent on it, then add it here. ImGUI is an example of this
         */
        virtual void GatherPresentBuffers(std::vector<CommandBuffer*>& t_CmdBuffs, uint32 t_ActiveFrameIndex) {}

        /** Function that is called when the swap chain is resized. Put any logic that may depend on Swapchain extents
         */
        virtual void OnSwapchainResized() {}

        /** Add the engine programs of this pass, so that their sources are watched (development builds) */
        virtual void GatherPrograms(std::vector<const ProgramDesc*>& t_Out) const;

        /**
         * A program was compiled again because its source changed (development builds). Called between two frames.
         *
         * @return True if this pass uses it. t_OutError then says why the last version stays, or is empty.
         */
        virtual bool OnProgramCompiled(const CompiledProgram& t_Program, String& t_OutError);

        inline const std::vector<VkClearValue>& GetClearValues() const { return m_ClearValues; }

    protected:
        /**
         * Make m_GraphicsPipeline for t_RenderPass, or build it again when it exists (the render pass is new).
         *
         * @param t_Constants  The specialization constants (Constants::Bits), or empty for the defaults
         */
        void SetPipeline(const PipelineState& t_State, VkRenderPass t_RenderPass, std::vector<uint32> t_Constants = {});

        /** Allocate t_Count sets of m_Program, from a pool that this pass owns. Once for each pass. */
        std::vector<VkDescriptorSet> AllocateSets(uint32 t_Count);

        const LogicalDevice* m_Device;
        const Swapchain* m_SwapChain;

        std::shared_ptr<ShaderProgram> m_Program;

        /** The clear values that will be used when building the command buffer to run this subpass */
        std::vector<VkClearValue> m_ClearValues = std::vector<VkClearValue>(2);

        std::unique_ptr<GraphicsPipeline> m_GraphicsPipeline;

    private:
        /** @see AllocateSets */
        VkDescriptorPool m_SetPool = VK_NULL_HANDLE;
    };
} // namespace Fling