#include "MathUtils.h"
#include "Profiling/ProfileCapture.h"
#include "Profiling/ProfilerBackend.h"
#include "Strings/String.h"
#include "Strings/StringUtils.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <span>
#include <vector>

using namespace Fling;

namespace
{
    /** The exit codes, for scripts. */
    enum Result : int
    {
        Success = 0,
        /** check-order found an error. */
        Failed = 1,
        /** The arguments or a file are not usable, or there was nothing to check. */
        CannotRun = 2,
    };

    constexpr const char* Usage =
        "FlingProf reads profile captures (Skills/profiling.md).\n"
        "\n"
        "  FlingProf summary <capture> [--json]      The numbers of a run. --json: for scripts and agents\n"
        "  FlingProf frame <capture> <N>             Every scope of frame N, on each thread and the GPU\n"
        "  FlingProf scope <capture> <name>          One scope over time\n"
        "  FlingProf net <capture> [--json]          Bandwidth, latency and CPU time of the network, for a capture\n"
        "                                            that was recorded with --profile-net\n"
        "      [--connection <N>]                    Only this connection. 0: all of them\n"
        "      [--packets [--from <ms>] [--to <ms>]] Each packet of that time, and what became of it\n"
        "  FlingProf diff <a>... --vs <b>... [--all] Compare two builds. Give 3 or more runs of each, so that\n"
        "                                            noise is not reported. --all: the rows with no change too\n"
        "  FlingProf check-order <capture>           Did the systems run in the declared order? 0: yes, 1: no\n"
        "  FlingProf export <capture> <out.json>     A trace for https://ui.perfetto.dev\n";

    double Ms(const int64 t_Ns)
    {
        return static_cast<double>(t_Ns) * 1e-6;
    }

    bool Load(const StringView t_Path, ProfileCapture& t_Out)
    {
        String Error;
        if (!ProfileCapture::Load(t_Path, t_Out, Error))
        {
            std::fprintf(stderr, "%s\n", Error.c_str());
            return false;
        }
        if (!t_Out.Complete)
        {
            std::fprintf(stderr, "%s: the run ended before the capture did\n", String(t_Path).c_str());
        }
        if (t_Out.UnknownBlocks > 0)
        {
            std::fprintf(stderr,
                         "%s: a newer build made it, with data that this FlingProf does not know\n",
                         String(t_Path).c_str());
        }
        if (const uint64 Dropped = t_Out.DroppedEvents(); Dropped > 0)
        {
            std::fprintf(stderr,
                         "%s: %llu events were lost (a buffer was full)\n",
                         String(t_Path).c_str(),
                         static_cast<unsigned long long>(Dropped));
        }
        return true;
    }

    void PrintTimes(const StringView t_What, const ProfileTimes& t_Times)
    {
        if (t_Times.Count > 0)
        {
            std::printf("%-12s %8llu  avg %9.4f  p50 %9.4f  p95 %9.4f  p99 %9.4f  max %9.4f ms\n",
                        String(t_What).c_str(),
                        static_cast<unsigned long long>(t_Times.Count),
                        t_Times.AverageMs,
                        t_Times.P50Ms,
                        t_Times.P95Ms,
                        t_Times.P99Ms,
                        t_Times.MaxMs);
        }
    }

    ProfileTimes TimesOf(const std::vector<const ProfileCapture::Scope*>& t_Scopes)
    {
        std::vector<int64> Durations;
        for (const ProfileCapture::Scope* Each : t_Scopes)
        {
            Durations.push_back(Each->DurationNs);
        }
        return ProfileTimes::Of(std::move(Durations));
    }

    void PrintTable(const std::vector<ProfileScopeStats>& t_Table, const StringView t_Title)
    {
        if (t_Table.empty())
        {
            return;
        }
        std::printf("\n%-40s %9s %10s %10s %9s %9s %9s\n",
                    String(t_Title).c_str(),
                    "calls",
                    "self ms",
                    "total ms",
                    "avg",
                    "max",
                    "allocs");
        for (size_t i = 0; i < std::min<size_t>(t_Table.size(), 40); ++i)
        {
            const ProfileScopeStats& Each = t_Table[i];
            std::printf("%-40s %9llu %10.3f %10.3f %9.4f %9.4f %9llu\n",
                        Each.Name.c_str(),
                        static_cast<unsigned long long>(Each.Calls),
                        Ms(Each.SelfNs),
                        Ms(Each.TotalNs),
                        Ms(Each.TotalNs) / static_cast<double>(Each.Calls),
                        Ms(Each.MaxNs),
                        static_cast<unsigned long long>(Each.SelfAllocations));
        }
    }

    int Summary(const ProfileCapture& t_Capture, const bool t_Json)
    {
        if (t_Json)
        {
            std::printf("%s", SummarizeCapture(t_Capture).c_str());
            return Success;
        }
        for (const auto& [Key, Value] : t_Capture.Metadata)
        {
            std::printf("%-18s %s\n", Key.c_str(), Value.c_str());
        }
        std::printf("\n");
        PrintTimes("frames", TimesOf(t_Capture.Find(ProfilerBackend::FrameScope)));
        PrintTimes("ticks", TimesOf(t_Capture.Find(ProfilerBackend::TickScope)));
        std::vector<int64> GpuFrames;
        for (const auto& [Frame, DurationNs] : ProfileGpuFrames(t_Capture))
        {
            GpuFrames.push_back(DurationNs);
        }
        PrintTimes("gpu frames", ProfileTimes::Of(std::move(GpuFrames)));
        PrintTable(ProfileScopeTable(t_Capture), "scope");
        PrintTable(ProfileScopeTable(t_Capture, true), "gpu pass");

        std::printf("\n%-40s %9s %9s %9s %12s\n", "thread", "scopes", "allocs", "frees", "bytes");
        for (const ProfileCapture::ThreadData& Each : t_Capture.Threads)
        {
            std::printf("%-40s %9zu %9llu %9llu %12llu\n",
                        Each.Name.c_str(),
                        Each.Scopes.size(),
                        static_cast<unsigned long long>(Each.Allocations),
                        static_cast<unsigned long long>(Each.Frees),
                        static_cast<unsigned long long>(Each.AllocatedBytes));
        }
        if (t_Capture.HasNetwork)
        {
            std::printf("\nThe capture has the network too: FlingProf net\n");
        }

        std::map<StringView, double> LastValues;
        for (const ProfileCapture::Sample& Each : t_Capture.Samples)
        {
            LastValues[t_Capture.Names[Each.Name]] = Each.Value;
        }
        if (!LastValues.empty())
        {
            std::printf("\n%-40s %12s\n", "counter", "last");
        }
        for (const auto& [Name, Value] : LastValues)
        {
            std::printf("%-40s %12.6g\n", String(Name).c_str(), Value);
        }
        return Success;
    }

    void PrintScope(const ProfileCapture& t_Capture, const ProfileCapture::Scope& t_Scope, const int64 t_FromNs)
    {
        // The depth is from the file: a damaged one must not make a line of gigabytes
        constexpr uint32 MaxIndentDepth = 64;
        const String Name = String(Math::Min(t_Scope.Depth, MaxIndentDepth) * 2, ' ') + t_Capture.NameOf(t_Scope) +
                            (t_Scope.Number != 0 ? " " + std::to_string(t_Scope.Number) : "");
        std::printf("  %9.4f  %9.4f  %9.4f  %7u  %s\n",
                    Ms(t_Scope.StartNs - t_FromNs),
                    Ms(t_Scope.DurationNs),
                    Ms(t_Scope.SelfNs),
                    t_Scope.SelfAllocations,
                    Name.c_str());
    }

    int Frame(const ProfileCapture& t_Capture, const uint32 t_Number)
    {
        const std::vector<const ProfileCapture::Scope*> Frames = t_Capture.Find(ProfilerBackend::FrameScope);
        const auto Found = std::ranges::find_if(
            Frames, [&](const ProfileCapture::Scope* t_Each) { return t_Each->Number == t_Number; });
        if (Found == Frames.end())
        {
            if (Frames.empty())
            {
                std::fprintf(stderr, "The capture has no frames\n");
            }
            else
            {
                std::fprintf(stderr,
                             "No frame %u: the capture has %llu to %llu\n",
                             t_Number,
                             static_cast<unsigned long long>(Frames.front()->Number),
                             static_cast<unsigned long long>(Frames.back()->Number));
            }
            return CannotRun;
        }
        const ProfileCapture::Scope& Whole = **Found;
        std::printf("Frame %u: %.4f ms\n", t_Number, Ms(Whole.DurationNs));
        std::printf("  %9s  %9s  %9s  %7s\n", "start ms", "ms", "self ms", "allocs");
        for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
        {
            bool bTitle = false;
            // On the thread of the frame, the tree says what is in it: the frame before can end at the time
            // that this one starts. Parents come first
            const bool bOwn = std::ranges::any_of(
                Thread.Scopes, [&](const ProfileCapture::Scope& t_Each) { return &t_Each == &Whole; });
            std::vector<bool> Inside(Thread.Scopes.size(), false);
            for (size_t i = 0; i < Thread.Scopes.size(); ++i)
            {
                const ProfileCapture::Scope& Each = Thread.Scopes[i];
                Inside[i] = &Each == &Whole || (Each.Parent != ProfileCapture::NoParent && Inside[Each.Parent]);
                if (bOwn ? Inside[i] : Each.StartNs <= Whole.EndNs() && Each.EndNs() >= Whole.StartNs)
                {
                    if (!bTitle)
                    {
                        std::printf("%s\n", Thread.Name.c_str());
                        bTitle = true;
                    }
                    PrintScope(t_Capture, Each, Whole.StartNs);
                }
            }
        }
        bool bTitle = false;
        for (const ProfileCapture::Scope& Each : t_Capture.Gpu.Scopes)
        {
            if (Each.Number == t_Number)
            {
                if (!bTitle)
                {
                    std::printf("GPU (the passes of this frame)\n");
                    bTitle = true;
                }
                PrintScope(t_Capture, Each, Whole.StartNs);
            }
        }
        if (t_Capture.HasNetwork)
        {
            uint64 Count[2] = {};
            uint64 Bytes[2] = {};
            for (const ProfileNetPacket& Each : ProfileNetPackets(t_Capture, 0, Whole.StartNs, Whole.EndNs()))
            {
                ++Count[Each.IsSent ? 0 : 1];
                Bytes[Each.IsSent ? 0 : 1] += Each.Bytes;
            }
            std::printf("Network: sent %llu packets with %llu bytes, received %llu with %llu. To see them:\n"
                        "  FlingProf net <capture> --packets --from %lld --to %lld\n",
                        static_cast<unsigned long long>(Count[0]),
                        static_cast<unsigned long long>(Bytes[0]),
                        static_cast<unsigned long long>(Count[1]),
                        static_cast<unsigned long long>(Bytes[1]),
                        static_cast<long long>(Whole.StartNs / 1'000'000),
                        static_cast<long long>(Whole.EndNs() / 1'000'000 + 1));
        }
        return Success;
    }

    int Scope(const ProfileCapture& t_Capture, const StringView t_Name)
    {
        std::vector<const ProfileCapture::Scope*> Calls = t_Capture.Find(t_Name);
        for (const ProfileCapture::Scope& Each : t_Capture.Gpu.Scopes)
        {
            if (t_Capture.NameOf(Each) == t_Name)
            {
                Calls.push_back(&Each);
            }
        }
        if (Calls.empty())
        {
            std::fprintf(stderr, "No scope '%s'. Names with it:\n", String(t_Name).c_str());
            for (const String& Each : t_Capture.Names)
            {
                if (!Each.empty() && Each.find(t_Name) != String::npos)
                {
                    std::fprintf(stderr, "  %s\n", Each.c_str());
                }
            }
            return CannotRun;
        }
        PrintTimes("calls", TimesOf(Calls));

        // Where it runs, by the scope around it
        std::map<String, uint64> Around;
        const auto CountParents = [&](const ProfileCapture::ThreadData& t_Thread)
        {
            for (const ProfileCapture::Scope& Each : t_Thread.Scopes)
            {
                if (t_Capture.NameOf(Each) == t_Name)
                {
                    ++Around[t_Thread.Name + " / " +
                             (Each.Parent == ProfileCapture::NoParent
                                  ? String("(top)")
                                  : t_Capture.NameOf(t_Thread.Scopes[Each.Parent]))];
                }
            }
        };
        std::ranges::for_each(t_Capture.Threads, CountParents);
        CountParents(t_Capture.Gpu);
        for (const auto& [Where, Count] : Around)
        {
            std::printf("in %-40s %8llu\n", Where.c_str(), static_cast<unsigned long long>(Count));
        }

        constexpr int64 Parts = 20;
        std::vector<std::vector<int64>> ByTime(Parts);
        const int64 LengthNs = std::max<int64>(t_Capture.DurationNs, 1);
        for (const ProfileCapture::Scope* Each : Calls)
        {
            const int64 Part = std::clamp<int64>(Each->StartNs * Parts / LengthNs, 0, Parts - 1);
            ByTime[static_cast<size_t>(Part)].push_back(Each->DurationNs);
        }
        std::printf("\n%10s %8s %9s %9s %9s\n", "from ms", "calls", "avg", "p95", "max");
        for (int64 i = 0; i < Parts; ++i)
        {
            const ProfileTimes Times = ProfileTimes::Of(ByTime[static_cast<size_t>(i)]);
            std::printf("%10.1f %8llu %9.4f %9.4f %9.4f\n",
                        Ms(LengthNs * i / Parts),
                        static_cast<unsigned long long>(Times.Count),
                        Times.AverageMs,
                        Times.P95Ms,
                        Times.MaxMs);
        }
        return Success;
    }

    double PerSecond(const uint64 t_Total, const ProfileNetStats& t_Net)
    {
        return t_Net.Seconds > 0.0 ? static_cast<double>(t_Total) / t_Net.Seconds : 0.0;
    }

    double Percent(const uint64 t_Part, const uint64 t_Whole)
    {
        return t_Whole == 0 ? 0.0 : 100.0 * static_cast<double>(t_Part) / static_cast<double>(t_Whole);
    }

    void PrintTraffic(const StringView t_What, const ProfileNetStats::Traffic& t_Traffic, const ProfileNetStats& t_Net)
    {
        const double Average = t_Traffic.Packets == 0
                                   ? 0.0
                                   : static_cast<double>(t_Traffic.Bytes) / static_cast<double>(t_Traffic.Packets);
        std::printf("%-28s %10llu %10.1f %12llu %10.2f %10.1f\n",
                    String(t_What).c_str(),
                    static_cast<unsigned long long>(t_Traffic.Packets),
                    PerSecond(t_Traffic.Packets, t_Net),
                    static_cast<unsigned long long>(t_Traffic.Bytes),
                    PerSecond(t_Traffic.Bytes, t_Net) / 1000.0,
                    Average);
    }

    struct NetOptions
    {
        bool IsJson = false;
        bool HasPackets = false;
        /** 0: all. */
        uint32 Link = 0;
        uint32 FromMs = 0;
        uint32 ToMs = std::numeric_limits<uint32>::max();

        /** False for an argument that is not one of net. */
        bool Read(const std::span<const StringView> t_Args)
        {
            bool HasTime = false;
            for (size_t i = 0; i < t_Args.size(); ++i)
            {
                const StringView Arg = t_Args[i];
                if (Arg == "--json")
                {
                    IsJson = true;
                    continue;
                }
                if (Arg == "--packets")
                {
                    HasPackets = true;
                    continue;
                }
                uint32* const Value = Arg == "--connection" ? &Link
                                      : Arg == "--from"     ? &FromMs
                                      : Arg == "--to"       ? &ToMs
                                                            : nullptr;
                ++i;
                if (Value == nullptr || i >= t_Args.size() || !StringUtils::TryParseUint32(t_Args[i], *Value))
                {
                    return false;
                }
                HasTime = HasTime || Value != &Link;
            }
            return HasPackets || !HasTime;
        }
    };

    int NetPackets(const ProfileCapture& t_Capture, const NetOptions& t_Options)
    {
        constexpr int64 NsPerMs = 1'000'000;
        const std::vector<ProfileNetPacket> Packets =
            ProfileNetPackets(t_Capture, t_Options.Link, t_Options.FromMs * NsPerMs, int64{t_Options.ToMs} * NsPerMs);
        if (t_Options.IsJson)
        {
            std::printf("%s", NetPacketsToJson(Packets).c_str());
            return Success;
        }
        std::printf("%12s %10s %-8s %-17s %8s %6s  %-24s %s\n",
                    "ms",
                    "connection",
                    "",
                    "type",
                    "number",
                    "bytes",
                    "result",
                    "streams, in bytes");
        for (const ProfileNetPacket& Each : Packets)
        {
            String Result(Each.Result == ProfileNetPacket::Fate::Unknown ? "-" : ToString(Each.Result));
            if (!Each.Reason.empty())
            {
                Result += ": " + Each.Reason;
            }
            else if (Each.Result != ProfileNetPacket::Fate::Unknown)
            {
                char After[32];
                std::snprintf(After, sizeof(After), " after %.1f ms", Ms(Each.FateNs));
                Result += After;
            }
            std::printf("%12.3f %10u %-8s %-17s %8llu %6llu  %-24s",
                        Ms(Each.TimeNs),
                        Each.Link,
                        Each.IsSent ? "sent" : "received",
                        Each.Type.c_str(),
                        static_cast<unsigned long long>(Each.Number),
                        static_cast<unsigned long long>(Each.Bytes),
                        Result.c_str());
            for (const ProfileNetPacket::Part& Part : Each.Parts)
            {
                std::printf(" %s %.1f", Part.Stream.c_str(), static_cast<double>(Part.Bits) / 8.0);
                if (Part.ResentBits != 0)
                {
                    std::printf(" (%.1f again)", static_cast<double>(Part.ResentBits) / 8.0);
                }
            }
            std::printf("\n");
        }
        return Success;
    }

    int Net(const ProfileCapture& t_Capture, const NetOptions& t_Options)
    {
        if (!t_Capture.HasNetwork)
        {
            std::fprintf(stderr, "The capture has no network events. Record it with --profile-net\n");
            return CannotRun;
        }
        if (t_Options.Link != 0 &&
            std::ranges::find(t_Capture.Network, t_Options.Link, &ProfileNetEvent::Link) == t_Capture.Network.end())
        {
            std::fprintf(stderr, "The capture has no connection %u\n", t_Options.Link);
            return CannotRun;
        }
        if (t_Options.HasPackets)
        {
            return NetPackets(t_Capture, t_Options);
        }
        if (t_Options.IsJson)
        {
            std::printf("%s", SummarizeNetwork(t_Capture, t_Options.Link).c_str());
            return Success;
        }
        const ProfileNetStats Net = ProfileNetwork(t_Capture, t_Options.Link);
        std::printf("%.2f s. 1 KB is 1000 bytes. Bytes count 28 for the IP and UDP headers of each packet\n\n",
                    Net.Seconds);
        std::printf("%-28s %10s %10s %12s %10s %10s\n", "traffic", "packets", "per s", "bytes", "KB/s", "bytes avg");
        PrintTraffic("sent", Net.Sent, Net);
        for (const auto& [Name, Traffic] : Net.SentByType)
        {
            PrintTraffic("  " + Name, Traffic, Net);
        }
        PrintTraffic("received", Net.Received, Net);
        for (const auto& [Name, Traffic] : Net.ReceivedByType)
        {
            PrintTraffic("  " + Name, Traffic, Net);
        }
        for (const auto& [Reason, Traffic] : Net.Refused)
        {
            PrintTraffic("  not used: " + Reason, Traffic, Net);
        }
        std::printf("Peak of one second: sent %.2f KB/s, received %.2f KB/s\n",
                    static_cast<double>(Net.PeakSentPerSecond) / 1000.0,
                    static_cast<double>(Net.PeakReceivedPerSecond) / 1000.0);
        std::printf("Packets lost: %llu of %llu (%.2f%%)\n",
                    static_cast<unsigned long long>(Net.Lost),
                    static_cast<unsigned long long>(Net.Lost + Net.Delivered),
                    Net.LossPercent());

        const auto CpuRate = [&Net](const int64 t_Ns)
        {
            return Net.Seconds > 0.0 ? Ms(t_Ns) / Net.Seconds : 0.0;
        };
        std::printf("\n%-28s %10s %10s %8s %10s %10s %10s",
                    "what was sent",
                    "packets",
                    "KB/s",
                    "share",
                    "again",
                    "lost",
                    "read KB/s");
        std::printf("%s\n", t_Options.Link == 0 ? "    write ms/s     read ms/s" : "");
        for (const ProfileNetStats::Stream& Each : Net.Streams)
        {
            std::printf("%-28s %10llu %10.2f %7.1f%% %9.1f%% %9.1f%% %10.2f",
                        Each.Name.c_str(),
                        static_cast<unsigned long long>(Each.Packets),
                        PerSecond(Each.SentBits / 8, Net) / 1000.0,
                        Percent(Each.SentBits / 8, Net.Sent.Bytes),
                        Percent(Each.ResentBits, Each.SentBits),
                        Percent(Each.LostBits, Each.SentBits),
                        PerSecond(Each.ReceivedBits / 8, Net) / 1000.0);
            // One call works for several connections, so nobody knows the time of one
            if (t_Options.Link == 0)
            {
                std::printf(" %13.3f %13.3f", CpuRate(Each.WriteNs), CpuRate(Each.ReadNs));
            }
            std::printf("\n");
        }
        for (const auto& [Name, Bytes] :
             {std::pair{"(headers of Fling)", Net.FlingHeaders}, {"(headers of IP and UDP)", Net.UdpHeaders}})
        {
            std::printf("%-28s %10s %10.2f %7.1f%%\n",
                        Name,
                        "",
                        PerSecond(Bytes, Net) / 1000.0,
                        Percent(Bytes, Net.Sent.Bytes));
        }

        std::printf("\n");
        PrintTimes("round trip", Net.RoundTrip);
        PrintTimes("wait to send", Net.WaitToSend);
        PrintTimes("wait to read", Net.WaitToRead);

        if (!Net.Threads.empty())
        {
            std::printf("\n%-28s %10s %10s %10s %10s\n", "CPU time", "ms per s", "streams", "socket", "other");
            for (const ProfileNetStats::ThreadCpu& Each : Net.Threads)
            {
                const String Name = Each.Count > 1 ? Each.Name + " x" + std::to_string(Each.Count) : Each.Name;
                std::printf("%-28s %10.3f %10.3f %10.3f %10.3f\n",
                            Name.c_str(),
                            CpuRate(Each.BusyNs),
                            CpuRate(Each.StreamNs),
                            CpuRate(Each.SocketNs),
                            CpuRate(Each.BusyNs - Each.StreamNs - Each.SocketNs));
            }
        }

        std::printf("\n%-12s %-9s %10s %9s %10s %10s %7s %9s %9s %9s %12s %12s  %s\n",
                    "connection",
                    "",
                    "from ms",
                    "seconds",
                    "sent KB/s",
                    "recv KB/s",
                    "loss",
                    "ping p50",
                    "ping p95",
                    "jitter",
                    "budget avg",
                    "budget min",
                    "ended");
        constexpr size_t MaxLinks = 40;
        for (size_t i = 0; i < std::min(Net.Links.size(), MaxLinks); ++i)
        {
            const ProfileNetStats::Link& Each = Net.Links[i];
            const auto Rate = [&Each](const uint64 t_Bytes)
            {
                return Each.Seconds > 0.0 ? static_cast<double>(t_Bytes) / Each.Seconds / 1000.0 : 0.0;
            };
            std::printf("%-12u %-9s %10.1f %9.2f %10.2f %10.2f %6.1f%% %9.2f %9.2f %9.2f %12.2f %12.2f  %s",
                        Each.Id,
                        Each.IsIncoming ? "incoming" : "outgoing",
                        Ms(Each.StartNs),
                        Each.Seconds,
                        Rate(Each.Sent.Bytes),
                        Rate(Each.Received.Bytes),
                        Each.LossPercent(),
                        Each.RoundTrip.P50Ms,
                        Each.RoundTrip.P95Ms,
                        Each.AverageJitterMs,
                        Each.AverageBudget / 1000.0,
                        static_cast<double>(Each.LowestBudget) / 1000.0,
                        Each.EndedFor.c_str());
            if (Each.Unanswered > 0)
            {
                std::printf(", %llu packets with no ack", static_cast<unsigned long long>(Each.Unanswered));
            }
            std::printf("\n");
        }
        if (Net.Links.size() > MaxLinks)
        {
            std::printf("and %zu more: --json has them all\n", Net.Links.size() - MaxLinks);
        }

        std::printf(
            "\n%10s %10s %10s %7s %9s %9s\n", "from ms", "sent KB/s", "recv KB/s", "lost", "ping p50", "ping p95");
        for (size_t i = 0; i < Net.Timeline.size(); ++i)
        {
            const ProfileNetStats::Part& Part = Net.Timeline[i];
            const double PartSeconds = Net.Seconds / static_cast<double>(Net.Timeline.size());
            const auto Rate = [PartSeconds](const uint64 t_Bytes)
            {
                return PartSeconds > 0.0 ? static_cast<double>(t_Bytes) / PartSeconds / 1000.0 : 0.0;
            };
            std::printf("%10.1f %10.2f %10.2f %7llu %9.2f %9.2f\n",
                        Ms(Net.StartNs) + PartSeconds * 1000.0 * static_cast<double>(i),
                        Rate(Part.SentBytes),
                        Rate(Part.ReceivedBytes),
                        static_cast<unsigned long long>(Part.Lost),
                        Part.RoundTrip.P50Ms,
                        Part.RoundTrip.P95Ms);
        }
        return Success;
    }

    int Diff(const std::span<const StringView> t_Args)
    {
        std::vector<ProfileCapture> Sides[2];
        size_t Side = 0;
        bool bAll = false;
        for (const StringView Each : t_Args)
        {
            if (Each == "--vs")
            {
                Side = 1;
            }
            else if (Each == "--all")
            {
                bAll = true;
            }
            else if (!Load(Each, Sides[Side].emplace_back()))
            {
                return CannotRun;
            }
        }
        if (Sides[0].empty() || Sides[1].empty())
        {
            std::fprintf(stderr, "diff needs captures of two builds: FlingProf diff a1 a2 a3 --vs b1 b2 b3\n");
            return CannotRun;
        }
        for (const StringView Key : {"build", "gpu", "level", "settings", "platform"})
        {
            const auto ValueOf = [Key](const ProfileCapture& t_Capture)
            {
                const auto Found = t_Capture.Metadata.find(String(Key));
                return Found != t_Capture.Metadata.end() ? Found->second : String{};
            };
            const String First = ValueOf(Sides[0].front());
            for (const std::vector<ProfileCapture>& Captures : Sides)
            {
                if (std::ranges::any_of(Captures,
                                        [&](const ProfileCapture& t_Each) { return ValueOf(t_Each) != First; }))
                {
                    std::printf("Warning: the runs do not have the same '%s'\n", String(Key).c_str());
                    break;
                }
            }
        }

        const bool HasNetwork = Sides[0].front().HasNetwork;
        for (const std::vector<ProfileCapture>& Captures : Sides)
        {
            if (std::ranges::any_of(Captures,
                                    [&](const ProfileCapture& t_Each) { return t_Each.HasNetwork != HasNetwork; }))
            {
                std::printf("Warning: only some of the runs recorded the network\n");
                break;
            }
        }

        size_t Changes = 0;
        size_t Unknown = 0;
        std::printf("%-9s %-52s %12s %12s %8s\n", "", "metric", "a", "b", "change");
        for (const ProfileDiffRow& Row : DiffProfiles(Sides[0], Sides[1]))
        {
            Changes += Row.Change == ProfileChange::Slower || Row.Change == ProfileChange::Faster ? 1 : 0;
            Unknown += Row.Change == ProfileChange::Unknown ? 1 : 0;
            if (Row.Change == ProfileChange::None && !bAll)
            {
                continue;
            }
            const bool bTime = Row.Unit == "ms";
            StringView Word = "same";
            switch (Row.Change)
            {
            case ProfileChange::Slower:
                Word = bTime ? "SLOWER" : "MORE";
                break;
            case ProfileChange::Faster:
                Word = bTime ? "FASTER" : "FEWER";
                break;
            case ProfileChange::Unknown:
                Word = "maybe";
                break;
            case ProfileChange::None:
                break;
            }
            char Percent[16] = "new";
            if (Row.A != 0.0 || Row.B == 0.0)
            {
                const double Ratio = Row.A != 0.0 ? (Row.B - Row.A) / Row.A : 0.0;
                std::snprintf(Percent, sizeof(Percent), "%+.1f%%", Ratio * 100.0);
            }
            std::printf("%-9s %-52s %12.4f %12.4f %8s %s\n",
                        String(Word).c_str(),
                        Row.Metric.c_str(),
                        Row.A,
                        Row.B,
                        Percent,
                        String(Row.Unit).c_str());
        }
        if (Unknown > 0)
        {
            std::printf("%zu numbers differ, but noise can do that: give %zu or more runs of each build\n",
                        Unknown,
                        MinDiffRuns);
        }
        else
        {
            std::printf(Changes == 0 ? "No change\n" : "%zu changes\n", Changes);
        }
        return Success;
    }

    int CheckOrder(const ProfileCapture& t_Capture)
    {
        const ProfileOrderCheck Check = CheckProfileOrder(t_Capture);
        for (const String& Each : Check.Notes)
        {
            std::printf("Note: %s\n", Each.c_str());
        }
        for (const String& Each : Check.Errors)
        {
            std::printf("Error: %s\n", Each.c_str());
        }
        if (Check.Checked == 0)
        {
            std::printf("Nothing to check: the capture has no tick and no frame with a declared order\n");
            return CannotRun;
        }
        std::printf("Order %s: %llu errors in %llu ticks and frames\n",
                    Check.Ok() ? "ok" : "WRONG",
                    static_cast<unsigned long long>(Check.ErrorCount),
                    static_cast<unsigned long long>(Check.Checked));
        return Check.Ok() ? Success : Failed;
    }

    int Export(const ProfileCapture& t_Capture, const StringView t_Path)
    {
        std::ofstream File(PathFromUtf8(t_Path), std::ios::binary | std::ios::trunc);
        File << ExportPerfetto(t_Capture);
        File.close();
        if (!File)
        {
            std::fprintf(stderr, "Cannot write %s\n", String(t_Path).c_str());
            return CannotRun;
        }
        return Success;
    }

    int Run(const std::span<const StringView> t_Args)
    {
        const StringView Command = t_Args.empty() ? StringView{} : t_Args[0];
        if (Command == "diff")
        {
            return Diff(t_Args.subspan(1));
        }
        ProfileCapture Capture;
        const bool bJson = t_Args.size() == 3 && t_Args[2] == "--json";
        uint32 Number = 0;
        if (Command == "summary" && (t_Args.size() == 2 || bJson))
        {
            return Load(t_Args[1], Capture) ? Summary(Capture, bJson) : CannotRun;
        }
        NetOptions Options;
        if (Command == "net" && t_Args.size() >= 2 && Options.Read(t_Args.subspan(2)))
        {
            return Load(t_Args[1], Capture) ? Net(Capture, Options) : CannotRun;
        }
        if (Command == "frame" && t_Args.size() == 3 && StringUtils::TryParseUint32(t_Args[2], Number))
        {
            return Load(t_Args[1], Capture) ? Frame(Capture, Number) : CannotRun;
        }
        if (Command == "scope" && t_Args.size() == 3)
        {
            return Load(t_Args[1], Capture) ? Scope(Capture, t_Args[2]) : CannotRun;
        }
        if (Command == "check-order" && t_Args.size() == 2)
        {
            return Load(t_Args[1], Capture) ? CheckOrder(Capture) : CannotRun;
        }
        if (Command == "export" && t_Args.size() == 3)
        {
            return Load(t_Args[1], Capture) ? Export(Capture, t_Args[2]) : CannotRun;
        }
        std::fputs(Usage, stderr);
        return CannotRun;
    }
} // namespace

int main(const int argc, const char* argv[])
{
    try
    {
        const std::vector<StringView> Args(argv + 1, argv + argc);
        return Run(Args);
    }
    catch (const std::exception& Error)
    {
        std::fprintf(stderr, "%s\n", Error.what());
        return CannotRun;
    }
}
