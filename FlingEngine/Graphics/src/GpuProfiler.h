#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    class CommandBuffer;
    class LogicalDevice;

#if WITH_PROFILER

    /**
     * GPU time of the named passes (CommandBuffer::BeginLabel), while a profile capture records.
     *
     * Each command buffer has its own timestamp queries, because a recording can be used for many
     * frames. The results are read after the fence wait that starts a frame, so nothing waits
     * for the GPU. A command buffer that is not recorded again each frame must be recorded again when
     * IsOn changes.
     *
     * Render thread only, except OnMemoryAllocated.
     */
    class GpuProfiler
    {
    public:
        /** Add the instance extensions that AddDeviceExtensions needs, if the driver has them. */
        static void AddInstanceExtensions(std::vector<const char*>& t_Extensions);

        /** Add the extension that reads the GPU clock (VK_EXT_calibrated_timestamps), if the driver has it. */
        static void AddDeviceExtensions(VkPhysicalDevice t_Device, std::vector<const char*>& t_Extensions);

        /** After the device is made. */
        static void Init(const LogicalDevice& t_Device);
        static void Shutdown();

        /** After FrameSync::Begin: read the passes of the frames that are done, and find out if this frame is timed. */
        static void BeginFrame();

        /** The commands recorded in this frame write timestamps. It changes only in BeginFrame. */
        static bool IsOn();

        /** t_Buffer is submitted with the frame that is recorded now. */
        static void OnSubmit(CommandBuffer& t_Buffer);

        /** Read the passes of the frames that are done (FrameSync::IsDone), or all: the device is idle. */
        static void ReadFinished(bool t_All = false);

        /** One vkAllocateMemory. Any thread. The captures have the totals of the run as counters. */
        static void OnMemoryAllocated(VkDeviceSize t_Bytes);
    };

    /** The timestamp queries of one command buffer. */
    class GpuPassTimer
    {
    public:
        GpuPassTimer() = default;
        ~GpuPassTimer();

        GpuPassTimer(const GpuPassTimer&) = delete;
        GpuPassTimer& operator=(const GpuPassTimer&) = delete;

        /** The recording starts. Outside a render pass. */
        void OnBegin(VkCommandBuffer t_Commands);
        void BeginPass(VkCommandBuffer t_Commands, StringView t_Name);
        void EndPass(VkCommandBuffer t_Commands);

    private:
        friend class GpuProfiler;

        static constexpr uint32 MaxPasses = 32;
        static constexpr uint32 NotTimed = 0xFFFFFFFFu;

        struct Pass
        {
            uint32 Name = 0;
            uint32 Depth = 0;
        };

        void Read();

        /** Pass i has the queries 2i (start) and 2i + 1 (end). */
        VkQueryPool m_Pool = VK_NULL_HANDLE;
        std::vector<Pass> m_Passes;
        std::vector<uint32> m_Open;
        /** The passes in the order they ended. */
        std::vector<uint32> m_Ended;
        /** The last submission: the renderer's frame, the profiler's frame, and the CPU time. */
        uint64 m_Frame = 0;
        uint64 m_ProfileFrame = 0;
        int64 m_SubmitNs = 0;
        bool m_Waiting = false;
    };

#else

    // Compiled out: the calls stay, and do nothing
    class GpuProfiler
    {
    public:
        static void AddInstanceExtensions(std::vector<const char*>&) {}
        static void AddDeviceExtensions(VkPhysicalDevice, std::vector<const char*>&) {}
        static void Init(const LogicalDevice&) {}
        static void Shutdown() {}
        static void BeginFrame() {}
        static constexpr bool IsOn() { return false; }
        static void OnSubmit(CommandBuffer&) {}
        static void ReadFinished(bool = false) {}
        static void OnMemoryAllocated(VkDeviceSize) {}
    };

#endif
} // namespace Fling
