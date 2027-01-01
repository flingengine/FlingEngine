#pragma once

#include "Profiler.h"
#include "Profiling/NetProfile.h"

#include <span>

/**
 * The profiler's inside, for engine modules only. Game code uses Profiler.h.
 *
 * There is nothing here when WITH_PROFILER is 0, except FLING_PROFILE_SCOPE_ID, so guard the
 * other calls with #if WITH_PROFILER.
 */
#if WITH_PROFILER

namespace Fling::ProfilerBackend
{
    /** The most names of scopes and counters in one run. A name past it is not recorded, and is counted. */
    inline constexpr uint32 MaxNames = 16384;

    /** RegisterName when there are too many names. A scope with it records nothing. */
    inline constexpr uint32 InvalidName = 0xFFFFFFFFu;

    /** The scope of one main loop iteration, and of one tick. Their numbers are the frame and the tick. */
    inline constexpr StringView FrameScope = "Frame";
    inline constexpr StringView TickScope = "Tick";

    /** The id of a name that is not a literal in the code, for example of an ECS system. The name is copied. */
    CORE_API uint32 RegisterName(StringView t_Name);

    /** True while a capture records. One relaxed load. */
    inline bool IsCapturing()
    {
        return ::Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed) > 1;
    }

    CORE_API void RecordCounter(uint32 t_NameId, double t_Value);

    /** True while a capture records that also wants the network. One relaxed load. */
    inline bool IsRecordingNetwork()
    {
        return (::Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed) & 2) != 0;
    }

    /** Does nothing when IsRecordingNetwork is false. A TimeNs of 0 is now. */
    CORE_API void RecordNetwork(ProfileNetEvent t_Event);

    /** The number of the Frame scope that runs now. The main loop sets it, and the renderer gives it to its GPU passes.
     */
    CORE_API void SetCurrentFrame(uint64 t_Frame);
    CORE_API uint64 CurrentFrame();

    /**
     * One GPU pass, on the time line of PlatformTime::SteadyNanoseconds. t_Frame is the number of its Frame scope.
     * Record a pass after the passes inside it, as a scope is recorded when it ends.
     */
    CORE_API void RecordGpuScope(uint32 t_NameId, int64 t_StartNs, int64 t_DurationNs, uint32 t_Depth, uint64 t_Frame);

    /** A fact about the run that every capture stores: the GPU, the level, the seed. The same key replaces it. */
    CORE_API void SetMetadata(StringView t_Key, StringView t_Value);

    /**
     * What must run in which order inside a scope: each t_Names runs at most once in one t_Parent, in
     * this order. The captures store it, and `FlingProf check-order` checks it. The same parent replaces it.
     */
    CORE_API void DeclareOrder(StringView t_Parent, std::span<const StringView> t_Names);

    /**
     * Wait until the file of the last capture is written (StopCapture first).
     *
     * @return False if the file could not be written. t_OutError says why
     */
    CORE_API bool WaitForCapture(String& t_OutError);

    /**
     * Wait until the writer has taken every event that was recorded before this call. For a program that runs faster
     * than real time, such as a test: it can fill the buffer of a thread before the writer wakes, and then events are
     * lost. Returns at once when no capture records.
     */
    CORE_API void FlushCapture();

    /** --profile: totals for each scope in memory, with no file. Independent of captures. */
    CORE_API void SetTotalsEnabled(bool t_On);
    CORE_API void ResetTotals();

    /**
     * A table of the totals, slowest first: calls, total, average and max in milliseconds, and
     * each total as a share of t_WallSeconds when that is above 0. Times add up across threads.
     */
    CORE_API String TotalsReport(double t_WallSeconds);

    /** Thread: this thread has its engine name now. */
    CORE_API void NameThisThread(StringView t_Name);

    CORE_API void CountAllocation(size_t t_Bytes);
    CORE_API void CountFree();

    /** The memory hook (Core/hooks/ProfilerMemoryHook.cpp) calls these. Off, they cost one relaxed load. */
    inline void OnAllocate(const size_t t_Bytes)
    {
        if (IsCapturing()) [[unlikely]]
        {
            CountAllocation(t_Bytes);
        }
    }

    inline void OnFree()
    {
        if (IsCapturing()) [[unlikely]]
        {
            CountFree();
        }
    }
} // namespace Fling::ProfilerBackend

/** Time the rest of the block with an id from RegisterName. t_Number is a frame or tick number, or 0. */
#define FLING_PROFILE_SCOPE_ID(Id, Number)                                                                             \
    const ::Fling::Detail::ProfileScope FLING_PROFILE_CONCAT(FlingProfileScope, __LINE__)                              \
    {                                                                                                                  \
        Id, Number                                                                                                     \
    }

#else

#define FLING_PROFILE_SCOPE_ID(Id, Number) ((void)0)

#endif
