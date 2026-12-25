#include "CommandBuffer.h"
#include "FrameBuffer.h"
#include "GraphicsHelpers.h"
#include "Logger.h"
#include "LogicalDevice.h"

namespace Fling
{
	CommandBuffer::CommandBuffer(const LogicalDevice* t_Device, VkCommandPool t_CmdPool)
		: m_Device(t_Device)
		, m_Pool(t_CmdPool)
	{
		assert(m_Device);
		VkCommandBufferAllocateInfo allocate_info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };

		allocate_info.commandPool = m_Pool;
		allocate_info.commandBufferCount = 1;
		allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;

		VkResult result = vkAllocateCommandBuffers(m_Device->GetVkDevice(), &allocate_info, &m_Handle);

		if (result != VK_SUCCESS)
		{
			F_LOG_ERROR("Failed to create command buffers");
		}
	}

	CommandBuffer::~CommandBuffer()
	{
		assert(m_Device);

		if (m_Handle != VK_NULL_HANDLE)
		{
			vkFreeCommandBuffers(m_Device->GetVkDevice(), m_Pool, 1, &m_Handle);
		}
	}
	
	void CommandBuffer::Begin(VkCommandBufferUsageFlagBits t_Usage)
	{
		assert(!IsRecording());
		m_State = State::Recording;

		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		//beginInfo.flags = t_Usage;
		beginInfo.pInheritanceInfo = nullptr;

		VK_CHECK_RESULT(vkBeginCommandBuffer(GetHandle(), &beginInfo));
#if WITH_PROFILER
		if (GpuProfiler::IsOn() && !m_PassTimer)
		{
			m_PassTimer = std::make_unique<GpuPassTimer>();
		}
		if (m_PassTimer)
		{
			m_PassTimer->OnBegin(GetHandle());
		}
#endif
	}

	void CommandBuffer::BeginRenderPass(const FrameBuffer& t_frameBuf, const std::vector<VkClearValue>& t_ClearVales)
	{
		VkRenderPassBeginInfo begin_info{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		// Frame buf info
		begin_info.renderPass = t_frameBuf.GetRenderPassHandle();
		begin_info.framebuffer = t_frameBuf.GetHandle();

		// Render area
		begin_info.renderArea.offset = { 0, 0 };
		begin_info.renderArea.extent.width = t_frameBuf.GetWidth();
		begin_info.renderArea.extent.height = t_frameBuf.GetHeight();

		// Clear vals
		begin_info.clearValueCount = to_u32(t_ClearVales.size());
		begin_info.pClearValues = t_ClearVales.data();

		vkCmdBeginRenderPass(GetHandle(), &begin_info, VK_SUBPASS_CONTENTS_INLINE);
	}

	void CommandBuffer::BeginLoadRenderPass(const FrameBuffer& t_frameBuf)
	{
		VkRenderPassBeginInfo begin_info{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		begin_info.renderPass = t_frameBuf.GetLoadRenderPassHandle();
		begin_info.framebuffer = t_frameBuf.GetHandle();
		begin_info.renderArea.offset = { 0, 0 };
		begin_info.renderArea.extent.width = t_frameBuf.GetWidth();
		begin_info.renderArea.extent.height = t_frameBuf.GetHeight();
		// Nothing is cleared, so there are no clear values
		vkCmdBeginRenderPass(GetHandle(), &begin_info, VK_SUBPASS_CONTENTS_INLINE);
	}

	void CommandBuffer::BeginLabel(const char* t_Name)
	{
#if WITH_PROFILER
		if (m_PassTimer)
		{
			m_PassTimer->BeginPass(GetHandle(), t_Name);
		}
#endif
		if (vkCmdBeginDebugUtilsLabelEXT == nullptr)
		{
			return;
		}
		VkDebugUtilsLabelEXT Label = {};
		Label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
		Label.pLabelName = t_Name;
		vkCmdBeginDebugUtilsLabelEXT(GetHandle(), &Label);
	}

	void CommandBuffer::EndLabel()
	{
#if WITH_PROFILER
		if (m_PassTimer)
		{
			m_PassTimer->EndPass(GetHandle());
		}
#endif
		if (vkCmdEndDebugUtilsLabelEXT != nullptr)
		{
			vkCmdEndDebugUtilsLabelEXT(GetHandle());
		}
	}

	void CommandBuffer::NextSubpass()
	{
		// track pipeline state ?

		vkCmdNextSubpass(GetHandle(), VK_SUBPASS_CONTENTS_INLINE);
	}

	void CommandBuffer::BindPipeline(VkPipelineBindPoint t_BindPoint, VkPipeline t_Pipeline)
	{
		vkCmdBindPipeline(GetHandle(), t_BindPoint, t_Pipeline);
	}

	void CommandBuffer::SetViewport(uint32 first_viewport, const std::vector<VkViewport>& viewports)
	{
		vkCmdSetViewport(GetHandle(), first_viewport, to_u32(viewports.size()), viewports.data());
	}

	void CommandBuffer::SetScissor(uint32 first_scissor, const std::vector<VkRect2D>& scissors)
	{
		vkCmdSetScissor(GetHandle(), first_scissor, to_u32(scissors.size()), scissors.data());
	}

	void CommandBuffer::EndRenderPass()
	{
		vkCmdEndRenderPass(GetHandle());
	}

	void CommandBuffer::End()
	{
		assert(IsRecording() && "Command buffer is not recording, please call begin before end");

		vkEndCommandBuffer(GetHandle());

		m_State = State::Executable;
	}
}