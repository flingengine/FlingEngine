#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"
#include "GpuProfiler.h"

#include <memory>
#include <vector>

namespace Fling
{
	class LogicalDevice;
	class FrameBuffer;

	// #TODO Pipeline state class definition (just grab it from the official vulkan samples)
	// #TODO Resource binding state class definition

    /**
     * Encapsulates functionality of a Vulkan Command buffer
     */
    class CommandBuffer
    {
	public:
		enum class ResetMode
		{
			ResetPool,
			ResetIndividually,
			AlwaysAllocate,
		};

		enum class State
		{
			Invalid,
			Initial,
			Recording,
			Executable,
		};

		CommandBuffer(const LogicalDevice* t_Device, VkCommandPool t_CmdPool);
		~CommandBuffer();

		inline VkCommandBuffer GetHandle() const { return m_Handle; }
		inline const LogicalDevice* GetDevice() const { return m_Device; }
		inline const VkCommandPool& GetPoolHandle() const { return m_Pool; }

		/** Begin recording for this command buffer */
		void Begin(VkCommandBufferUsageFlagBits t_Usage = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);

		void BeginRenderPass(const FrameBuffer& t_frameBuf, const std::vector<VkClearValue>& t_ClearVales);

		/** Begin the frame buffer's load render pass: it keeps the contents the first pass drew */
		void BeginLoadRenderPass(const FrameBuffer& t_frameBuf);

		void NextSubpass();

		void BindPipeline(VkPipelineBindPoint t_BindPoint, VkPipeline t_Pipeline);

		void SetViewport(uint32 first_viewport, const std::vector<VkViewport>& viewports);

		void SetScissor(uint32 first_scissor, const std::vector<VkRect2D> &scissors);

		void EndRenderPass();

		/** Stop recording commands to the command buffer */
		void End();

		/**
		 * Open a named group of commands, shown by a graphics debugger (RenderDoc, Nsight).
		 * It is a GPU pass in a profile capture too (GpuProfiler). Close it with EndLabel.
		 */
		void BeginLabel(const char* t_Name);

		/** Close the group opened by the last BeginLabel. */
		void EndLabel();

		inline bool IsRecording() const { return m_State == State::Recording; }

#if WITH_PROFILER
		/** The timestamps of the labels. Null until a recording is timed. */
		GpuPassTimer* GetPassTimer() const { return m_PassTimer.get(); }
#endif

	private:
#if WITH_PROFILER
		std::unique_ptr<GpuPassTimer> m_PassTimer;
#endif

		const LogicalDevice* m_Device;

		const VkCommandPool m_Pool;

		VkCommandBuffer m_Handle = VK_NULL_HANDLE;

		// Keep track of the state of this command buffer
		State m_State = State::Initial;

    };
}   // namespace Fling