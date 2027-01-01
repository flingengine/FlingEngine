#pragma once

#include "CoreAPI.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <atomic>

/**
 * The profiler, for engine and game code. Three things to know:
 *
 *     FLING_PROFILE_SCOPE("Ai.PickTarget");              // times the rest of the block
 *     FLING_PROFILE_COUNTER("Ai.Agents", Agents.size()); // one sample of a number
 *     Fling::Profiler::StartCapture();                   // or --profile-capture, or F9
 *
 * All of it works on any thread, in fixed rate systems too, and needs no #if: when the
 * profiler is compiled out (WITH_PROFILER is 0, as in shipping builds) the macros are
 * nothing and the functions do nothing. How to read a capture: Skills/profiling.md.
 */

namespace Fling
{
#if WITH_PROFILER

    /** Captures of a running game. Every function is safe on any thread. */
    class CORE_API Profiler
    {
    public:
        /**
         * Start to record to the file t_Path (.flingprof), which FlingProf reads. A relative path is in
         * the project folder. Empty: a new file in Saved/Profiles.
         *
         * @return The full path of the capture. Empty if one is already recording, or if the
         *         file cannot be written (the log says which)
         */
        static String StartCapture(StringView t_Path = {});

        /** Stop recording. The file is finished in the background, and the log says when. */
        static void StopCapture();

        static bool IsCapturing();

        /**
         * Captures that start from now on also record the network: each packet, what each stream wrote, acks, losses
         * and round trips. `FlingProf net` shows it. Off by default: with many players it is many events. --profile-net
         */
        static void SetRecordNetwork(bool t_On);
    };

    namespace Detail
    {
        /** What the scopes do now: 0 is nothing. Bit 0: totals (--profile). Bit 1: the capture also records the
         * network. The other bits: the number of the capture.
         */
        extern CORE_API std::atomic<uint32> g_ProfilerMode;

        /** One FLING_PROFILE_SCOPE or FLING_PROFILE_COUNTER in the code. */
        struct ProfileSite
        {
            StringView Name;
            /** The id of the name. 0 until the first call that records. */
            std::atomic<uint32> Id{0};
        };

        /** The timer behind FLING_PROFILE_SCOPE. Off, it costs one relaxed atomic load. */
        class ProfileScope
        {
        public:
            explicit ProfileScope(ProfileSite& t_Site) : m_Mode(g_ProfilerMode.load(std::memory_order_relaxed))
            {
                if (m_Mode != 0) [[unlikely]]
                {
                    Begin(SiteId(t_Site), 0);
                }
            }

            /** t_Id is from ProfilerBackend::RegisterName. t_Number is a frame or tick number, or 0. */
            explicit ProfileScope(const uint32 t_Id, const uint64 t_Number = 0)
                : m_Mode(g_ProfilerMode.load(std::memory_order_relaxed))
            {
                if (m_Mode != 0) [[unlikely]]
                {
                    Begin(t_Id, t_Number);
                }
            }

            ~ProfileScope()
            {
                if (m_Mode != 0) [[unlikely]]
                {
                    End();
                }
            }

            ProfileScope(const ProfileScope&) = delete;
            ProfileScope& operator=(const ProfileScope&) = delete;

        private:
            static CORE_API uint32 SiteId(ProfileSite& t_Site);
            CORE_API void Begin(uint32 t_Id, uint64 t_Number);
            CORE_API void End();

            // Only m_Mode is set when the profiler is off
            uint32 m_Mode;
            uint32 m_Id;
            uint64 m_Number;
            int64 m_StartNs;
            uint64 m_Allocations;
            uint64 m_Frees;
            uint64 m_AllocatedBytes;
        };

        CORE_API void RecordCounter(ProfileSite& t_Site, double t_Value);
    } // namespace Detail

#else

    // Compiled out: the calls stay valid and do nothing
    class Profiler
    {
    public:
        static String StartCapture(StringView = {}) { return {}; }
        static void StopCapture() {}
        static constexpr bool IsCapturing() { return false; }
        static void SetRecordNetwork(bool) {}
    };

#endif
} // namespace Fling

#if WITH_PROFILER

#define FLING_PROFILE_CONCAT_INNER(A, B) A##B
#define FLING_PROFILE_CONCAT(A, B) FLING_PROFILE_CONCAT_INNER(A, B)

/** Time the rest of the enclosing block. Name is a string literal. Scopes with one name add up. */
#define FLING_PROFILE_SCOPE(Name)                                                                                      \
    static constinit ::Fling::Detail::ProfileSite FLING_PROFILE_CONCAT(FlingProfileSite, __LINE__){"" Name};           \
    const ::Fling::Detail::ProfileScope FLING_PROFILE_CONCAT(FlingProfileScope, __LINE__)                              \
    {                                                                                                                  \
        FLING_PROFILE_CONCAT(FlingProfileSite, __LINE__)                                                               \
    }

/**
 * Record one sample of a number (an entity count, a queue length). Name is a string literal.
 * Value is evaluated only while a capture records.
 */
#define FLING_PROFILE_COUNTER(Name, Value)                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        if (::Fling::Detail::g_ProfilerMode.load(std::memory_order_relaxed) > 1) [[unlikely]]                          \
        {                                                                                                              \
            static constinit ::Fling::Detail::ProfileSite FlingProfileSite{"" Name};                                   \
            ::Fling::Detail::RecordCounter(FlingProfileSite, static_cast<double>(Value));                              \
        }                                                                                                              \
    } while (false)

#else

#define FLING_PROFILE_SCOPE(Name) ((void)0)
#define FLING_PROFILE_COUNTER(Name, Value) ((void)sizeof(Value))

#endif
