#pragma once

#include "CoreAPI.h"
#include "FlingTypes.h"
#include "Profiling/NetProfile.h"
#include "Strings/String.h"

#include <map>
#include <span>
#include <vector>

/**
 * Reads and compares profile captures, for tools (FlingProf, a GUI) and tests. Not for game code.
 * It is not built when the profiler is compiled out (WITH_PROFILER is 0).
 */
#if WITH_PROFILER

namespace Fling
{
    /** One .flingprof file in memory. Times are in nanoseconds from the start of the capture. */
    struct ProfileCapture
    {
        static constexpr StringView Extension = ".flingprof";
        static constexpr uint32 NoParent = 0xFFFFFFFFu;

        struct Scope
        {
            int64 StartNs = 0;
            int64 DurationNs = 0;
            /** The time not spent in child scopes. */
            int64 SelfNs = 0;
            /** The frame or tick, for the scopes that have one. A GPU pass has its frame. Otherwise 0. */
            uint64 Number = 0;
            /** With the child scopes, then without them. */
            uint64 AllocatedBytes = 0;
            uint64 SelfAllocatedBytes = 0;
            uint32 Allocations = 0;
            uint32 SelfAllocations = 0;
            uint32 Frees = 0;
            /** An index into Names. */
            uint32 Name = 0;
            /** The scope around this one: an index into Scopes of the same thread, or NoParent. */
            uint32 Parent = NoParent;
            uint32 Depth = 0;

            int64 EndNs() const { return StartNs + DurationNs; }
        };

        struct Sample
        {
            int64 TimeNs = 0;
            double Value = 0.0;
            uint32 Name = 0;
        };

        struct ThreadData
        {
            String Name;
            /** By start time, a parent before its children. */
            std::vector<Scope> Scopes;
            uint64 Allocations = 0;
            uint64 Frees = 0;
            uint64 AllocatedBytes = 0;
            /** Events that were lost because the buffer of the thread was full. */
            uint64 Dropped = 0;
        };

        std::map<String, String> Metadata;
        std::vector<String> Names;
        std::vector<ThreadData> Threads;
        /** The GPU passes, as one more thread. */
        ThreadData Gpu;
        /** The samples of every counter, by time. */
        std::vector<Sample> Samples;
        /** The network events, by time. HasNetwork: the capture recorded them, also when there were none. */
        std::vector<ProfileNetEvent> Network;
        bool HasNetwork = false;
        /** What must run in which order in a scope: the name of the scope, then the names. */
        std::map<String, std::vector<String>> Orders;
        int64 DurationNs = 0;
        /** Names that were not recorded: there were too many. */
        uint64 RefusedNames = 0;
        /** The version of the file format. */
        uint32 Version = 0;
        /** Parts of the file that this build does not know, because a newer one made it. The rest is here. */
        uint64 UnknownBlocks = 0;
        /** False when the run ended before the capture did (a crash). What was recorded is here. */
        bool Complete = false;

        const String& NameOf(const Scope& t_Scope) const { return Names[t_Scope.Name]; }

        uint64 DroppedEvents() const;

        /** The scopes with this name, of every thread, by start time. Empty when there are none. */
        std::vector<const Scope*> Find(StringView t_Name) const;

        /**
         * Read a file.
         *
         * @return False for a file that is not a capture, has a version that this build does not read, or is damaged
         */
        static CORE_API bool Load(StringView t_Path, ProfileCapture& t_Out, String& t_OutError);

        /** As Load, from the bytes of a file. */
        static CORE_API bool Parse(StringView t_Bytes, ProfileCapture& t_Out, String& t_OutError);
    };

    /** The numbers of a set of times, in milliseconds. */
    struct ProfileTimes
    {
        uint64 Count = 0;
        double AverageMs = 0.0;
        double P50Ms = 0.0;
        double P95Ms = 0.0;
        double P99Ms = 0.0;
        double MaxMs = 0.0;

        static CORE_API ProfileTimes Of(std::vector<int64> t_DurationsNs);
    };

    /** What all calls of one scope add up to. */
    struct ProfileScopeStats
    {
        String Name;
        uint64 Calls = 0;
        /** The calls that ran inside a tick. */
        uint64 CallsInTicks = 0;
        int64 TotalNs = 0;
        int64 SelfNs = 0;
        int64 MaxNs = 0;
        uint64 SelfAllocations = 0;
        uint64 SelfAllocatedBytes = 0;
        /** The names of the threads it ran on. */
        std::vector<String> Threads;
    };

    /** Every scope of the CPU threads, or of the GPU, with the largest self time first. */
    CORE_API std::vector<ProfileScopeStats> ProfileScopeTable(const ProfileCapture& t_Capture, bool t_Gpu = false);

    /** For each frame that has GPU passes: the time from the start of its first pass to the end of its last. */
    CORE_API std::map<uint64, int64> ProfileGpuFrames(const ProfileCapture& t_Capture);

    /** What the connections of a capture did. Bytes count the IP and UDP headers too, as 28 for each datagram. */
    struct ProfileNetStats
    {
        static constexpr uint32 UdpHeaderBytes = 28;

        struct Traffic
        {
            uint64 Packets = 0;
            uint64 Bytes = 0;
        };

        struct Stream
        {
            String Name;
            uint64 SentBits = 0;
            uint64 ReceivedBits = 0;
            /** Of SentBits: sent before, because nobody knew that it had arrived. */
            uint64 ResentBits = 0;
            /** Of SentBits: in packets that were lost. */
            uint64 LostBits = 0;
            /** The packets that it wrote in. */
            uint64 Packets = 0;
            /** The CPU time of its Write and its Read, over all connections. 0 in the numbers of one connection. */
            int64 WriteNs = 0;
            int64 ReadNs = 0;
        };

        struct Link
        {
            uint32 Id = 0;
            bool IsIncoming = false;
            /** Its first event, and the time from there to its last one: what its rates are divided by. At least 1 s.
             */
            int64 StartNs = 0;
            double Seconds = 0.0;
            /** Why it ended. Empty: it was there at the end of the capture. */
            String EndedFor;
            /** When it ended: the packets that had no ack yet. They are not in Lost. */
            uint64 Unanswered = 0;
            double AverageJitterMs = 0.0;
            Traffic Sent;
            Traffic Received;
            uint64 Delivered = 0;
            uint64 Lost = 0;
            ProfileTimes RoundTrip;
            /** The average and the smallest send budget, in bytes per second. 0: not recorded. */
            double AverageBudget = 0.0;
            uint32 LowestBudget = 0;

            double LossPercent() const;
        };

        /**
         * The CPU time in the scopes of the network code, whose names start with "Net": of one thread, or of all that
         * have one name, as the net threads of several clients.
         */
        struct ThreadCpu
        {
            String Name;
            uint32 Count = 0;
            int64 BusyNs = 0;
            /** Of BusyNs: in the streams, which write and read the data ("Net.Write", "Net.Read"). */
            int64 StreamNs = 0;
            /** Of BusyNs: in the calls of the OS ("Net.Socket"). */
            int64 SocketNs = 0;
        };

        /** One of Parts equal parts of the time. */
        struct Part
        {
            uint64 SentBytes = 0;
            uint64 ReceivedBytes = 0;
            uint64 Lost = 0;
            ProfileTimes RoundTrip;
        };
        static constexpr uint32 Parts = 20;

        /** The time that the numbers are about: the capture, or the life of the one connection. */
        int64 StartNs = 0;
        double Seconds = 0.0;
        Traffic Sent;
        Traffic Received;
        /**
         * The most bytes in one second that ran from a full tenth of a second. In a shorter time: the average, because
         * there is no full second.
         */
        uint64 PeakSentPerSecond = 0;
        uint64 PeakReceivedPerSecond = 0;
        /** The bytes of Sent that are not the data of a stream: IP and UDP, and then those of Fling. */
        uint64 UdpHeaders = 0;
        uint64 FlingHeaders = 0;
        uint64 Delivered = 0;
        uint64 Lost = 0;
        /** By the type of the packet, and by the reason. */
        std::map<String, Traffic> SentByType;
        std::map<String, Traffic> ReceivedByType;
        std::map<String, Traffic> Refused;
        /** The largest one first. */
        std::vector<Stream> Streams;
        std::vector<Link> Links;
        std::vector<ThreadCpu> Threads;
        std::vector<Part> Timeline;
        ProfileTimes RoundTrip;
        /** From the first stream that wrote into a packet until it left. */
        ProfileTimes WaitToSend;
        /** From the arrival of a packet until the game read it: most of it is the wait for the next sim frame. */
        ProfileTimes WaitToRead;

        double LossPercent() const;
    };

    /**
     * Everything is 0 for a capture with no network events. t_Link: only this connection, with no CPU times, because
     * one call works for several connections. 0: all.
     */
    CORE_API ProfileNetStats ProfileNetwork(const ProfileCapture& t_Capture, uint32 t_Link = 0);

    /** ProfileNetwork as JSON text. SummarizeCapture has it too, in "network". */
    CORE_API String SummarizeNetwork(const ProfileCapture& t_Capture, uint32 t_Link = 0);

    /** One datagram that left or arrived, and what became of it. */
    struct ProfileNetPacket
    {
        struct Part
        {
            String Stream;
            uint64 Bits = 0;
            /** Of Bits: sent before. Only for a packet that left. */
            uint64 ResentBits = 0;
        };

        enum class Fate : uint8
        {
            /** The capture does not say. A heartbeat and a packet of the handshake never have more. */
            Unknown,
            /** An ack came. */
            Delivered,
            Lost,
            /** The game read it. */
            Read,
            /** It arrived, and was not used. */
            Refused,
        };

        int64 TimeNs = 0;
        /** The time from TimeNs to its fate. */
        int64 FateNs = 0;
        /**
         * Sent: the number of a packet with data, 0 for others. Received: the sequence, which counts heartbeats too. So
         * the two ends have different numbers for one packet.
         */
        uint64 Number = 0;
        /** With 28 for the IP and UDP headers. */
        uint64 Bytes = 0;
        uint32 Link = 0;
        bool IsSent = false;
        Fate Result = Fate::Unknown;
        String Type;
        /** Why it was refused. */
        String Reason;
        std::vector<Part> Parts;
    };

    /** The packets that left or arrived from t_FromNs to t_ToNs, by time. t_Link: as for ProfileNetwork. */
    CORE_API std::vector<ProfileNetPacket>
    ProfileNetPackets(const ProfileCapture& t_Capture, uint32 t_Link, int64 t_FromNs, int64 t_ToNs);

    /** ProfileNetPackets as JSON text: an array. */
    CORE_API String NetPacketsToJson(const std::vector<ProfileNetPacket>& t_Packets);

    CORE_API StringView ToString(ProfileNetPacket::Fate t_Fate);

    /** The summary of a capture, as JSON text. Skills/profiling.md describes the fields. */
    CORE_API String SummarizeCapture(const ProfileCapture& t_Capture);

    /** How the order that ran compares with ProfileCapture::Orders. */
    struct ProfileOrderCheck
    {
        /** The scopes (ticks, frames) that were checked. 0: there was nothing to check. */
        uint64 Checked = 0;
        uint64 ErrorCount = 0;
        /** The first errors, as sentences. */
        std::vector<String> Errors;
        /** What is not wrong but good to know: something declared that never ran. */
        std::vector<String> Notes;

        bool Ok() const { return Checked > 0 && ErrorCount == 0; }
    };

    CORE_API ProfileOrderCheck CheckProfileOrder(const ProfileCapture& t_Capture);

    enum class ProfileChange : uint8
    {
        /** No change that is larger than the noise between runs of one build. */
        None,
        Slower,
        Faster,
        /** The numbers differ, but there are fewer than MinDiffRuns runs of a side, so it may be noise. */
        Unknown,
    };

    /** One number of two builds, A and B, each the average of its runs. */
    struct ProfileDiffRow
    {
        String Metric;
        /** "ms", "allocs", "KB/s" or "%". */
        StringView Unit = "ms";
        double A = 0.0;
        double B = 0.0;
        ProfileChange Change = ProfileChange::None;
    };

    /** The runs of each side that a diff needs to tell a change from noise. */
    inline constexpr size_t MinDiffRuns = 3;

    /**
     * Compare several captures of build A with several of build B: frame, tick and GPU times, and
     * the self time and the allocations of each scope in one tick or frame. A row is a change
     * only if Welch's t-test says so (99.9%) and it is large enough to matter: at least 5% of the
     * number and 1% of the frame or tick (half an allocation).
     */
    CORE_API std::vector<ProfileDiffRow> DiffProfiles(std::span<const ProfileCapture> t_A,
                                                      std::span<const ProfileCapture> t_B);

    /** The capture as Chrome trace JSON, which https://ui.perfetto.dev opens. */
    CORE_API String ExportPerfetto(const ProfileCapture& t_Capture);
} // namespace Fling

#endif // WITH_PROFILER
