#include "Profiling/ProfileCapture.h"

#if WITH_PROFILER

#include "Profiling/ProfilerBackend.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>
#include <unordered_map>

namespace Fling
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        using Scope = ProfileCapture::Scope;

        constexpr size_t TopScopeCount = 40;
        constexpr size_t WorstFrameCount = 5;
        constexpr size_t MaxOrderErrors = 20;

        double Ms(const int64 t_Ns)
        {
            return static_cast<double>(t_Ns) * 1e-6;
        }

        /** Four decimals: a tenth of a microsecond, and short text. */
        double Rounded(const double t_Value)
        {
            return std::round(t_Value * 1e4) / 1e4;
        }

        Json ToJson(const ProfileTimes& t_Times)
        {
            return {{"count", t_Times.Count},
                    {"averageMs", Rounded(t_Times.AverageMs)},
                    {"p50Ms", Rounded(t_Times.P50Ms)},
                    {"p95Ms", Rounded(t_Times.P95Ms)},
                    {"p99Ms", Rounded(t_Times.P99Ms)},
                    {"maxMs", Rounded(t_Times.MaxMs)}};
        }

        std::vector<int64> DurationsOf(const std::vector<const Scope*>& t_Scopes)
        {
            std::vector<int64> Durations;
            Durations.reserve(t_Scopes.size());
            for (const Scope* Each : t_Scopes)
            {
                Durations.push_back(Each->DurationNs);
            }
            return Durations;
        }

        std::vector<int64> DurationsOf(const std::map<uint64, int64>& t_Frames)
        {
            std::vector<int64> Durations;
            for (const auto& [Frame, DurationNs] : t_Frames)
            {
                Durations.push_back(DurationNs);
            }
            return Durations;
        }

        Json ScopesToJson(const std::vector<ProfileScopeStats>& t_Table, const bool t_Gpu)
        {
            Json Rows = Json::array();
            for (const ProfileScopeStats& Each : t_Table)
            {
                if (Rows.size() == TopScopeCount)
                {
                    break;
                }
                Json Row = {{"name", Each.Name},
                            {"calls", Each.Calls},
                            {"selfMs", Rounded(Ms(Each.SelfNs))},
                            {"totalMs", Rounded(Ms(Each.TotalNs))},
                            {"averageMs", Rounded(Ms(Each.TotalNs) / static_cast<double>(Each.Calls))},
                            {"maxMs", Rounded(Ms(Each.MaxNs))}};
                if (!t_Gpu)
                {
                    Row["selfAllocations"] = Each.SelfAllocations;
                    Row["selfAllocatedBytes"] = Each.SelfAllocatedBytes;
                    Row["threads"] = Each.Threads;
                }
                Rows.push_back(std::move(Row));
            }
            return Rows;
        }

        /** The slowest frames, each with the scopes of its thread that took the most time. */
        Json WorstFrames(const ProfileCapture& t_Capture)
        {
            struct Frame
            {
                const ProfileCapture::ThreadData* Thread;
                size_t Index;
                int64 DurationNs;
            };
            std::vector<Frame> Frames;
            for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
            {
                for (size_t i = 0; i < Thread.Scopes.size(); ++i)
                {
                    if (t_Capture.NameOf(Thread.Scopes[i]) == ProfilerBackend::FrameScope)
                    {
                        Frames.push_back({&Thread, i, Thread.Scopes[i].DurationNs});
                    }
                }
            }
            const size_t Count = std::min(Frames.size(), WorstFrameCount);
            // Stable: frames with one duration stay in file order
            std::ranges::stable_sort(Frames, std::greater{}, &Frame::DurationNs);
            Json Rows = Json::array();
            for (size_t f = 0; f < Count; ++f)
            {
                const std::vector<Scope>& Scopes = Frames[f].Thread->Scopes;
                const Scope& Whole = Scopes[Frames[f].Index];
                std::unordered_map<uint32, int64> SelfNs;
                for (size_t i = Frames[f].Index; i < Scopes.size() && Scopes[i].StartNs <= Whole.EndNs(); ++i)
                {
                    if (i == Frames[f].Index || Scopes[i].Depth > Whole.Depth)
                    {
                        SelfNs[Scopes[i].Name] += Scopes[i].SelfNs;
                    }
                }
                std::vector<std::pair<uint32, int64>> Sorted(SelfNs.begin(), SelfNs.end());
                std::ranges::sort(Sorted,
                                  [](const auto& A, const auto& B)
                                  { return A.second != B.second ? A.second > B.second : A.first < B.first; });
                Json Top = Json::array();
                for (size_t i = 0; i < std::min<size_t>(Sorted.size(), 5); ++i)
                {
                    Top.push_back(
                        {{"name", t_Capture.Names[Sorted[i].first]}, {"selfMs", Rounded(Ms(Sorted[i].second))}});
                }
                Rows.push_back({{"frame", Whole.Number}, {"ms", Rounded(Ms(Whole.DurationNs))}, {"topScopes", Top}});
            }
            return Rows;
        }

        Json Counters(const ProfileCapture& t_Capture)
        {
            struct Numbers
            {
                uint64 Count = 0;
                double First = 0.0;
                double Last = 0.0;
                double Min = std::numeric_limits<double>::max();
                double Max = std::numeric_limits<double>::lowest();
                double Sum = 0.0;
            };
            std::map<StringView, Numbers> All;
            for (const ProfileCapture::Sample& Each : t_Capture.Samples)
            {
                Numbers& N = All[t_Capture.Names[Each.Name]];
                N.First = N.Count == 0 ? Each.Value : N.First;
                N.Last = Each.Value;
                N.Min = std::min(N.Min, Each.Value);
                N.Max = std::max(N.Max, Each.Value);
                N.Sum += Each.Value;
                ++N.Count;
            }
            Json Rows = Json::array();
            for (const auto& [Name, N] : All)
            {
                Rows.push_back({{"name", String(Name)},
                                {"samples", N.Count},
                                {"first", Rounded(N.First)},
                                {"last", Rounded(N.Last)},
                                {"min", Rounded(N.Min)},
                                {"max", Rounded(N.Max)},
                                {"average", Rounded(N.Sum / static_cast<double>(N.Count))}});
            }
            return Rows;
        }

        // ---------------------------------------------------------------- network

        double PerSecond(const double t_Total, const double t_Seconds)
        {
            return t_Seconds > 0.0 ? t_Total / t_Seconds : 0.0;
        }

        double KiloBytes(const double t_Bytes)
        {
            return t_Bytes / 1000.0;
        }

        Json ToJson(const ProfileNetStats::Traffic& t_Traffic, const double t_Seconds)
        {
            return {{"packets", t_Traffic.Packets},
                    {"bytes", t_Traffic.Bytes},
                    {"bytesPerSecond", Rounded(PerSecond(static_cast<double>(t_Traffic.Bytes), t_Seconds))}};
        }

        Json ToJson(const std::map<String, ProfileNetStats::Traffic>& t_ByName, const double t_Seconds)
        {
            Json Rows = Json::object();
            for (const auto& [Name, Traffic] : t_ByName)
            {
                Rows[Name] = ToJson(Traffic, t_Seconds);
            }
            return Rows;
        }

        /** What is special of one packet: not its time, type, direction and connection. */
        Json ToJson(const ProfileNetPacket& t_Packet)
        {
            Json Row = {{"number", t_Packet.Number},
                        {"bytes", t_Packet.Bytes},
                        {"result", ToString(t_Packet.Result)},
                        {"streams", Json::array()}};
            if (!t_Packet.Reason.empty())
            {
                Row["reason"] = t_Packet.Reason;
            }
            if (t_Packet.FateNs != 0)
            {
                Row["afterMs"] = Rounded(Ms(t_Packet.FateNs));
            }
            for (const ProfileNetPacket::Part& Part : t_Packet.Parts)
            {
                Row["streams"].push_back({{"name", Part.Stream}, {"bits", Part.Bits}, {"resentBits", Part.ResentBits}});
            }
            return Row;
        }

        Json NetworkToJson(const ProfileNetStats& t_Net)
        {
            Json Root;
            Root["startMs"] = Rounded(Ms(t_Net.StartNs));
            Root["seconds"] = Rounded(t_Net.Seconds);
            Root["sent"] = ToJson(t_Net.Sent, t_Net.Seconds);
            Root["sent"]["peakBytesPerSecond"] = t_Net.PeakSentPerSecond;
            Root["sent"]["udpHeaderBytes"] = t_Net.UdpHeaders;
            Root["sent"]["flingHeaderBytes"] = t_Net.FlingHeaders;
            Root["sent"]["types"] = ToJson(t_Net.SentByType, t_Net.Seconds);
            Root["received"] = ToJson(t_Net.Received, t_Net.Seconds);
            Root["received"]["peakBytesPerSecond"] = t_Net.PeakReceivedPerSecond;
            Root["received"]["types"] = ToJson(t_Net.ReceivedByType, t_Net.Seconds);
            Root["received"]["refused"] = ToJson(t_Net.Refused, t_Net.Seconds);
            Root["delivered"] = t_Net.Delivered;
            Root["lost"] = t_Net.Lost;
            Root["lossPercent"] = Rounded(t_Net.LossPercent());
            Root["roundTrip"] = ToJson(t_Net.RoundTrip);
            Root["waitToSend"] = ToJson(t_Net.WaitToSend);
            Root["waitToRead"] = ToJson(t_Net.WaitToRead);
            Root["streams"] = Json::array();
            for (const ProfileNetStats::Stream& Each : t_Net.Streams)
            {
                Root["streams"].push_back(
                    {{"name", Each.Name},
                     {"packets", Each.Packets},
                     {"sentBytes", Each.SentBits / 8},
                     {"sentBytesPerSecond", Rounded(PerSecond(static_cast<double>(Each.SentBits) / 8, t_Net.Seconds))},
                     {"resentBytes", Each.ResentBits / 8},
                     {"lostBytes", Each.LostBits / 8},
                     {"receivedBytes", Each.ReceivedBits / 8},
                     {"writeMs", Rounded(Ms(Each.WriteNs))},
                     {"readMs", Rounded(Ms(Each.ReadNs))}});
            }
            Root["cpu"] = Json::array();
            for (const ProfileNetStats::ThreadCpu& Each : t_Net.Threads)
            {
                Root["cpu"].push_back({{"thread", Each.Name},
                                       {"threads", Each.Count},
                                       {"ms", Rounded(Ms(Each.BusyNs))},
                                       {"msPerSecond", Rounded(PerSecond(Ms(Each.BusyNs), t_Net.Seconds))},
                                       {"streamsMs", Rounded(Ms(Each.StreamNs))},
                                       {"socketMs", Rounded(Ms(Each.SocketNs))}});
            }
            Root["connections"] = Json::array();
            for (const ProfileNetStats::Link& Each : t_Net.Links)
            {
                Root["connections"].push_back({{"id", Each.Id},
                                               {"incoming", Each.IsIncoming},
                                               {"startMs", Rounded(Ms(Each.StartNs))},
                                               {"seconds", Rounded(Each.Seconds)},
                                               {"endedFor", Each.EndedFor},
                                               {"unanswered", Each.Unanswered},
                                               {"sent", ToJson(Each.Sent, Each.Seconds)},
                                               {"received", ToJson(Each.Received, Each.Seconds)},
                                               {"lossPercent", Rounded(Each.LossPercent())},
                                               {"roundTrip", ToJson(Each.RoundTrip)},
                                               {"averageJitterMs", Rounded(Each.AverageJitterMs)},
                                               {"averageBudgetBytesPerSecond", Rounded(Each.AverageBudget)},
                                               {"lowestBudgetBytesPerSecond", Each.LowestBudget}});
            }
            return Root;
        }

        // ---------------------------------------------------------------- diff

        /** One number in each run of one side. */
        struct Samples
        {
            double Mean = 0.0;
            double Variance = 0.0;
            size_t Count = 0;
        };

        Samples MeanOf(const std::vector<double>& t_Values)
        {
            Samples S;
            S.Count = t_Values.size();
            for (const double Each : t_Values)
            {
                S.Mean += Each / static_cast<double>(S.Count);
            }
            for (const double Each : t_Values)
            {
                S.Variance += (Each - S.Mean) * (Each - S.Mean);
            }
            S.Variance = S.Count > 1 ? S.Variance / static_cast<double>(S.Count - 1) : 0.0;
            return S;
        }

        /** The t value that 99.9% of equal pairs stay under (two sided), by degrees of freedom. */
        double CriticalT(const double t_Freedom)
        {
            static constexpr double Table[] = {636.62, 31.60, 12.92, 8.61, 6.87, 5.96, 5.41, 5.04, 4.78, 4.59,
                                               4.44,   4.32,  4.22,  4.14, 4.07, 4.01, 3.97, 3.92, 3.88, 3.85};
            const size_t Index = static_cast<size_t>(std::max(t_Freedom, 1.0)) - 1;
            return Table[std::min(Index, std::size(Table) - 1)];
        }

        ProfileChange Compare(const Samples& t_A, const Samples& t_B, const double t_Floor)
        {
            const double Delta = t_B.Mean - t_A.Mean;
            const double Size = std::abs(Delta);
            if (Size < 0.05 * std::max(std::abs(t_A.Mean), std::abs(t_B.Mean)) || Size < t_Floor)
            {
                return ProfileChange::None;
            }
            if (std::min(t_A.Count, t_B.Count) < MinDiffRuns)
            {
                return ProfileChange::Unknown;
            }
            const double ErrorA = t_A.Variance / static_cast<double>(t_A.Count);
            const double ErrorB = t_B.Variance / static_cast<double>(t_B.Count);
            const double Error = ErrorA + ErrorB;
            if (Error > 0.0)
            {
                // Welch-Satterthwaite: the degrees of freedom of two sets with different spreads
                const double Freedom = Error * Error /
                                       (ErrorA * ErrorA / static_cast<double>(t_A.Count - 1) +
                                        ErrorB * ErrorB / static_cast<double>(t_B.Count - 1));
                if (Size / std::sqrt(Error) < CriticalT(Freedom))
                {
                    return ProfileChange::None;
                }
            }
            return Delta > 0.0 ? ProfileChange::Slower : ProfileChange::Faster;
        }

        /** The numbers of one capture, by metric. */
        struct RunNumbers
        {
            std::map<String, double> Times;
            std::map<String, double> Allocations;
            /** Of the network. Not of a frame, so a change need not be a part of one. */
            std::map<String, double> Latencies;
            /** In kilobytes (1000 bytes) per second. */
            std::map<String, double> Traffic;
            /** In percent. */
            std::map<String, double> Losses;
            /** The average frame or tick, the larger one: what a change must be 1% of. */
            double WholeMs = 0.0;
        };

        RunNumbers NumbersOf(const ProfileCapture& t_Capture)
        {
            RunNumbers Run;
            const auto AddWhole = [&Run](const StringView t_What, const ProfileTimes& t_Times)
            {
                if (t_Times.Count > 0)
                {
                    const String What(t_What);
                    Run.Times[What + " average"] = t_Times.AverageMs;
                    Run.Times[What + " p50"] = t_Times.P50Ms;
                    Run.Times[What + " p95"] = t_Times.P95Ms;
                    Run.WholeMs = std::max(Run.WholeMs, t_Times.AverageMs);
                }
            };
            const ProfileTimes Frames = ProfileTimes::Of(DurationsOf(t_Capture.Find(ProfilerBackend::FrameScope)));
            const ProfileTimes Ticks = ProfileTimes::Of(DurationsOf(t_Capture.Find(ProfilerBackend::TickScope)));
            const ProfileTimes GpuFrames = ProfileTimes::Of(DurationsOf(ProfileGpuFrames(t_Capture)));
            AddWhole("Frame", Frames);
            AddWhole("Tick", Ticks);
            AddWhole("GPU frame", GpuFrames);

            const auto Per = [](const double t_Total, const uint64 t_Count)
            {
                return t_Total / static_cast<double>(std::max<uint64>(t_Count, 1));
            };
            for (const ProfileScopeStats& Each : ProfileScopeTable(t_Capture))
            {
                // In threaded play the number of frames in a run changes from run to run, and the ticks do not
                const bool bTick = Each.CallsInTicks * 2 > Each.Calls;
                const uint64 Count = bTick ? Ticks.Count : Frames.Count;
                const String Metric = Each.Name + (bTick ? " (self, per tick)" : " (self, per frame)");
                Run.Times[Metric] = Per(Ms(Each.SelfNs), Count);
                Run.Allocations[Metric] = Per(static_cast<double>(Each.SelfAllocations), Count);
            }
            for (const ProfileScopeStats& Each : ProfileScopeTable(t_Capture, true))
            {
                Run.Times["GPU " + Each.Name + " (self, per frame)"] = Per(Ms(Each.SelfNs), GpuFrames.Count);
            }
            if (t_Capture.HasNetwork)
            {
                const ProfileNetStats Net = ProfileNetwork(t_Capture);
                const auto Rate = [&Net](const double t_Bytes)
                {
                    return KiloBytes(PerSecond(t_Bytes, Net.Seconds));
                };
                Run.Traffic["Net sent"] = Rate(static_cast<double>(Net.Sent.Bytes));
                Run.Traffic["Net received"] = Rate(static_cast<double>(Net.Received.Bytes));
                Run.Traffic["Net sent headers"] = Rate(static_cast<double>(Net.UdpHeaders + Net.FlingHeaders));
                for (const ProfileNetStats::Stream& Each : Net.Streams)
                {
                    Run.Traffic["Net sent by " + Each.Name] = Rate(static_cast<double>(Each.SentBits) / 8);
                    Run.Traffic["Net sent again by " + Each.Name] = Rate(static_cast<double>(Each.ResentBits) / 8);
                }
                Run.Traffic["Net sent, peak of one second"] = KiloBytes(static_cast<double>(Net.PeakSentPerSecond));
                Run.Losses["Net packets lost"] = Net.LossPercent();
                Run.Latencies["Net round trip p50"] = Net.RoundTrip.P50Ms;
                Run.Latencies["Net round trip p95"] = Net.RoundTrip.P95Ms;
                Run.Latencies["Net wait to send p95"] = Net.WaitToSend.P95Ms;
                Run.Latencies["Net wait to read p95"] = Net.WaitToRead.P95Ms;
                for (const ProfileNetStats::ThreadCpu& Each : Net.Threads)
                {
                    Run.Latencies["Net CPU per second, " + Each.Name] = PerSecond(Ms(Each.BusyNs), Net.Seconds);
                }
            }
            return Run;
        }

        void AddDiffRows(const std::vector<RunNumbers>& t_A,
                         const std::vector<RunNumbers>& t_B,
                         std::map<String, double> RunNumbers::*t_Part,
                         const StringView t_Unit,
                         const double t_Floor,
                         std::vector<ProfileDiffRow>& t_Out)
        {
            std::set<String> Metrics;
            for (const std::vector<RunNumbers>* Side : {&t_A, &t_B})
            {
                for (const RunNumbers& Run : *Side)
                {
                    for (const auto& [Metric, Value] : Run.*t_Part)
                    {
                        Metrics.insert(Metric);
                    }
                }
            }
            for (const String& Metric : Metrics)
            {
                const auto Side = [&](const std::vector<RunNumbers>& t_Runs)
                {
                    std::vector<double> Values;
                    for (const RunNumbers& Run : t_Runs)
                    {
                        // A scope that did not run took no time
                        const auto Found = (Run.*t_Part).find(Metric);
                        Values.push_back(Found != (Run.*t_Part).end() ? Found->second : 0.0);
                    }
                    return MeanOf(Values);
                };
                const Samples A = Side(t_A);
                const Samples B = Side(t_B);
                t_Out.push_back({Metric, t_Unit, A.Mean, B.Mean, Compare(A, B, t_Floor)});
            }
        }
    } // namespace

    ProfileTimes ProfileTimes::Of(std::vector<int64> t_DurationsNs)
    {
        ProfileTimes Times;
        Times.Count = t_DurationsNs.size();
        if (t_DurationsNs.empty())
        {
            return Times;
        }
        std::ranges::sort(t_DurationsNs);
        double SumMs = 0.0;
        for (const int64 Each : t_DurationsNs)
        {
            SumMs += Ms(Each);
        }
        // The nearest rank: a time that really happened
        const auto At = [&](const uint64 t_Percent)
        {
            const uint64 Rank = (Times.Count * t_Percent + 99) / 100;
            return Ms(t_DurationsNs[std::max<uint64>(Rank, 1) - 1]);
        };
        Times.AverageMs = SumMs / static_cast<double>(Times.Count);
        Times.P50Ms = At(50);
        Times.P95Ms = At(95);
        Times.P99Ms = At(99);
        Times.MaxMs = Ms(t_DurationsNs.back());
        return Times;
    }

    std::vector<ProfileScopeStats> ProfileScopeTable(const ProfileCapture& t_Capture, const bool t_Gpu)
    {
        std::map<uint32, ProfileScopeStats> ById;
        const auto AddThread = [&](const ProfileCapture::ThreadData& t_Thread)
        {
            // Parents come first, so one pass finds what is inside a tick
            std::vector<bool> InTick(t_Thread.Scopes.size(), false);
            for (size_t i = 0; i < t_Thread.Scopes.size(); ++i)
            {
                const Scope& Each = t_Thread.Scopes[i];
                InTick[i] = t_Capture.NameOf(Each) == ProfilerBackend::TickScope ||
                            (Each.Parent != ProfileCapture::NoParent && InTick[Each.Parent]);
                ProfileScopeStats& Stats = ById[Each.Name];
                ++Stats.Calls;
                Stats.CallsInTicks += InTick[i] ? 1 : 0;
                Stats.TotalNs += Each.DurationNs;
                Stats.SelfNs += Each.SelfNs;
                Stats.MaxNs = std::max(Stats.MaxNs, Each.DurationNs);
                Stats.SelfAllocations += Each.SelfAllocations;
                Stats.SelfAllocatedBytes += Each.SelfAllocatedBytes;
                if (std::ranges::find(Stats.Threads, t_Thread.Name) == Stats.Threads.end())
                {
                    Stats.Threads.push_back(t_Thread.Name);
                }
            }
        };
        if (t_Gpu)
        {
            AddThread(t_Capture.Gpu);
        }
        else
        {
            std::ranges::for_each(t_Capture.Threads, AddThread);
        }
        std::vector<ProfileScopeStats> Table;
        for (auto& [Id, Stats] : ById)
        {
            Stats.Name = t_Capture.Names[Id];
            Table.push_back(std::move(Stats));
        }
        std::ranges::sort(Table,
                          [](const ProfileScopeStats& A, const ProfileScopeStats& B)
                          { return A.SelfNs != B.SelfNs ? A.SelfNs > B.SelfNs : A.Name < B.Name; });
        return Table;
    }

    std::map<uint64, int64> ProfileGpuFrames(const ProfileCapture& t_Capture)
    {
        std::map<uint64, std::pair<int64, int64>> Spans;
        for (const Scope& Each : t_Capture.Gpu.Scopes)
        {
            const auto [Span, bNew] = Spans.try_emplace(Each.Number, Each.StartNs, Each.EndNs());
            Span->second.first = std::min(Span->second.first, Each.StartNs);
            Span->second.second = std::max(Span->second.second, Each.EndNs());
        }
        std::map<uint64, int64> Frames;
        for (const auto& [Frame, Span] : Spans)
        {
            Frames[Frame] = Span.second - Span.first;
        }
        return Frames;
    }

    String SummarizeCapture(const ProfileCapture& t_Capture)
    {
        const ProfileTimes Frames = ProfileTimes::Of(DurationsOf(t_Capture.Find(ProfilerBackend::FrameScope)));
        const std::vector<const Scope*> FrameScopes = t_Capture.Find(ProfilerBackend::FrameScope);

        Json Root;
        Root["format"] = "fling-profile-summary";
        Root["version"] = 1;
        Root["complete"] = t_Capture.Complete;
        Root["droppedEvents"] = t_Capture.DroppedEvents();
        Root["refusedNames"] = t_Capture.RefusedNames;
        Root["durationMs"] = Rounded(Ms(t_Capture.DurationNs));
        Root["run"] = Json::object();
        for (const auto& [Key, Value] : t_Capture.Metadata)
        {
            Root["run"][Key] = Value;
        }

        Root["frames"] = ToJson(Frames);
        // The pace, with what is between the Frame scopes. The time of a frame is in the numbers above
        const double SpanMs =
            FrameScopes.empty() ? 0.0 : Ms(FrameScopes.back()->EndNs() - FrameScopes.front()->StartNs);
        Root["frames"]["perSecond"] = SpanMs > 0.0 ? Rounded(static_cast<double>(Frames.Count) * 1000.0 / SpanMs) : 0.0;
        Root["frames"]["overTwiceP50"] = std::ranges::count_if(
            FrameScopes, [&](const Scope* t_Frame) { return Ms(t_Frame->DurationNs) > 2.0 * Frames.P50Ms; });
        Root["ticks"] = ToJson(ProfileTimes::Of(DurationsOf(t_Capture.Find(ProfilerBackend::TickScope))));
        Root["gpuFrames"] = ToJson(ProfileTimes::Of(DurationsOf(ProfileGpuFrames(t_Capture))));
        Root["scopes"] = ScopesToJson(ProfileScopeTable(t_Capture), false);
        Root["gpuPasses"] = ScopesToJson(ProfileScopeTable(t_Capture, true), true);
        Root["worstFrames"] = WorstFrames(t_Capture);

        Root["threads"] = Json::array();
        for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
        {
            int64 BusyNs = 0;
            for (const Scope& Each : Thread.Scopes)
            {
                BusyNs += Each.Parent == ProfileCapture::NoParent ? Each.DurationNs : 0;
            }
            Root["threads"].push_back({{"name", Thread.Name},
                                       {"scopes", Thread.Scopes.size()},
                                       {"inScopesMs", Rounded(Ms(BusyNs))},
                                       {"allocations", Thread.Allocations},
                                       {"frees", Thread.Frees},
                                       {"allocatedBytes", Thread.AllocatedBytes}});
        }
        Root["counters"] = Counters(t_Capture);
        if (t_Capture.HasNetwork)
        {
            Root["network"] = NetworkToJson(ProfileNetwork(t_Capture));
        }

        const ProfileOrderCheck Order = CheckProfileOrder(t_Capture);
        Root["order"] = {{"checked", Order.Checked}, {"errorCount", Order.ErrorCount}, {"errors", Order.Errors}};
        return Root.dump(1, ' ', false, Json::error_handler_t::replace) + "\n";
    }

    String SummarizeNetwork(const ProfileCapture& t_Capture, const uint32 t_Link)
    {
        return NetworkToJson(ProfileNetwork(t_Capture, t_Link)).dump(1, ' ', false, Json::error_handler_t::replace) +
               "\n";
    }

    String NetPacketsToJson(const std::vector<ProfileNetPacket>& t_Packets)
    {
        Json Root = Json::array();
        for (const ProfileNetPacket& Each : t_Packets)
        {
            Root.push_back(ToJson(Each));
            Root.back()["ms"] = Rounded(Ms(Each.TimeNs));
            Root.back()["connection"] = Each.Link;
            Root.back()["direction"] = Each.IsSent ? "sent" : "received";
            Root.back()["type"] = Each.Type;
        }
        return Root.dump(1, ' ', false, Json::error_handler_t::replace) + "\n";
    }

    ProfileOrderCheck CheckProfileOrder(const ProfileCapture& t_Capture)
    {
        ProfileOrderCheck Result;
        // For each scope name: its place in each parent that declares it
        struct Declared
        {
            const std::vector<String>* Names = nullptr;
            std::unordered_map<uint32, size_t> Places;
            std::vector<bool> Ran;
        };
        std::map<uint32, Declared> Parents;
        const auto IdOf = [&](const StringView t_Name)
        {
            return static_cast<uint32>(std::ranges::find(t_Capture.Names, t_Name) - t_Capture.Names.begin());
        };
        for (const auto& [Parent, Names] : t_Capture.Orders)
        {
            Declared& D = Parents[IdOf(Parent)];
            D.Names = &Names;
            D.Ran.resize(Names.size(), false);
            for (size_t i = 0; i < Names.size(); ++i)
            {
                D.Places[IdOf(Names[i])] = i;
            }
        }
        // Names that are nowhere in the file all have this id
        const uint32 NoName = static_cast<uint32>(t_Capture.Names.size());
        Parents.erase(NoName);
        for (auto& [Id, D] : Parents)
        {
            D.Places.erase(NoName);
        }

        for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
        {
            /** For an open parent, one more than the place of the last child that ran. */
            std::unordered_map<uint32, size_t> Next;
            for (uint32 i = 0; i < Thread.Scopes.size(); ++i)
            {
                const Scope& Each = Thread.Scopes[i];
                if (Parents.contains(Each.Name))
                {
                    Next[i] = 0;
                    ++Result.Checked;
                }
                for (uint32 Up = Each.Parent; Up != ProfileCapture::NoParent; Up = Thread.Scopes[Up].Parent)
                {
                    if (Thread.Scopes[Up].Name == Each.Name)
                    {
                        // Inside itself: a part of the same run, not a second one
                        break;
                    }
                    const auto Parent = Parents.find(Thread.Scopes[Up].Name);
                    if (Parent == Parents.end())
                    {
                        continue;
                    }
                    Declared& D = Parent->second;
                    const auto Place = D.Places.find(Each.Name);
                    if (Place == D.Places.end())
                    {
                        continue;
                    }
                    D.Ran[Place->second] = true;
                    size_t& After = Next[Up];
                    if (Place->second < After)
                    {
                        ++Result.ErrorCount;
                        if (Result.Errors.size() < MaxOrderErrors)
                        {
                            const String& Last = (*D.Names)[After - 1];
                            const String Where = t_Capture.NameOf(Thread.Scopes[Up]) + " " +
                                                 std::to_string(Thread.Scopes[Up].Number) + ": ";
                            Result.Errors.push_back(Last == t_Capture.NameOf(Each)
                                                        ? Where + Last + " ran twice"
                                                        : Where + t_Capture.NameOf(Each) + " ran after " + Last +
                                                              ", but is declared before it");
                        }
                        continue;
                    }
                    After = Place->second + 1;
                }
            }
        }
        for (const auto& [Id, D] : Parents)
        {
            for (size_t i = 0; i < D.Ran.size(); ++i)
            {
                if (!D.Ran[i])
                {
                    Result.Notes.push_back((*D.Names)[i] + " is declared in " + t_Capture.Names[Id] + " and never ran");
                }
            }
        }
        if (const uint64 Dropped = t_Capture.DroppedEvents(); Dropped > 0)
        {
            Result.Notes.push_back(std::to_string(Dropped) + " events were lost, so an error can be missing here");
        }
        return Result;
    }

    std::vector<ProfileDiffRow> DiffProfiles(const std::span<const ProfileCapture> t_A,
                                             const std::span<const ProfileCapture> t_B)
    {
        std::vector<ProfileDiffRow> Rows;
        if (t_A.empty() || t_B.empty())
        {
            return Rows;
        }
        double WholeMs = 0.0;
        const auto Numbers = [&](const std::span<const ProfileCapture> t_Runs)
        {
            std::vector<RunNumbers> Runs;
            for (const ProfileCapture& Each : t_Runs)
            {
                Runs.push_back(NumbersOf(Each));
                WholeMs += Runs.back().WholeMs / static_cast<double>(t_A.size() + t_B.size());
            }
            return Runs;
        };
        const std::vector<RunNumbers> A = Numbers(t_A);
        const std::vector<RunNumbers> B = Numbers(t_B);
        AddDiffRows(A, B, &RunNumbers::Times, "ms", 0.01 * WholeMs, Rows);
        AddDiffRows(A, B, &RunNumbers::Allocations, "allocs", 0.5, Rows);
        AddDiffRows(A, B, &RunNumbers::Traffic, "KB/s", 0.05, Rows);
        AddDiffRows(A, B, &RunNumbers::Losses, "%", 0.1, Rows);
        AddDiffRows(A, B, &RunNumbers::Latencies, "ms", 0.05, Rows);
        return Rows;
    }

    String ExportPerfetto(const ProfileCapture& t_Capture)
    {
        Json Events = Json::array();
        const auto Us = [](const int64 t_Ns)
        {
            return static_cast<double>(t_Ns) * 1e-3;
        };
        const auto AddThread = [&](const ProfileCapture::ThreadData& t_Thread, const size_t t_Id)
        {
            Events.push_back(
                {{"ph", "M"}, {"name", "thread_name"}, {"pid", 1}, {"tid", t_Id}, {"args", {{"name", t_Thread.Name}}}});
            for (const Scope& Each : t_Thread.Scopes)
            {
                Json Event = {{"ph", "X"},
                              {"name", t_Capture.NameOf(Each)},
                              {"pid", 1},
                              {"tid", t_Id},
                              {"ts", Us(Each.StartNs)},
                              {"dur", Us(Each.DurationNs)}};
                if (Each.Number != 0)
                {
                    Event["args"]["number"] = Each.Number;
                }
                if (Each.Allocations != 0)
                {
                    Event["args"]["allocations"] = Each.Allocations;
                }
                Events.push_back(std::move(Event));
            }
        };
        for (size_t i = 0; i < t_Capture.Threads.size(); ++i)
        {
            AddThread(t_Capture.Threads[i], i + 1);
        }
        if (!t_Capture.Gpu.Scopes.empty())
        {
            AddThread(t_Capture.Gpu, t_Capture.Threads.size() + 1);
        }
        for (const ProfileCapture::Sample& Each : t_Capture.Samples)
        {
            Events.push_back({{"ph", "C"},
                              {"name", t_Capture.Names[Each.Name]},
                              {"pid", 1},
                              {"ts", Us(Each.TimeNs)},
                              {"args", {{"value", Each.Value}}}});
        }
        // The traffic as curves: the rate of each tenth of a second, and the ping of each connection
        constexpr int64 StepNs = 100'000'000;
        std::map<int64, std::pair<uint64, uint64>> Steps;
        for (const ProfileNetEvent& Each : t_Capture.Network)
        {
            const uint64 Bytes = uint64{Each.Size} + ProfileNetStats::UdpHeaderBytes;
            if (Each.Kind == ProfileNetKind::Sent || Each.Kind == ProfileNetKind::Received)
            {
                const int64 Place = std::max<int64>(Each.TimeNs, 0) / StepNs;
                (Each.Kind == ProfileNetKind::Sent ? Steps[Place].first : Steps[Place].second) += Bytes;
                // A curve keeps its value until the next one, so silence needs a 0
                Steps.try_emplace(Place + 1);
            }
            if (Each.Kind == ProfileNetKind::State)
            {
                Events.push_back({{"ph", "C"},
                                  {"name", "Net ping ms, connection " + std::to_string(Each.Link)},
                                  {"pid", 1},
                                  {"ts", Us(Each.TimeNs)},
                                  {"args",
                                   {{"ping", Ms(static_cast<int64>(Each.Extra))},
                                    {"jitter", Ms(static_cast<int64>(Each.Packet))}}}});
            }
        }
        for (const auto& [Step, Bytes] : Steps)
        {
            Events.push_back({{"ph", "C"},
                              {"name", "Net KB/s"},
                              {"pid", 1},
                              {"ts", Us(Step * StepNs)},
                              {"args",
                               {{"sent", KiloBytes(static_cast<double>(Bytes.first) * 10)},
                                {"received", KiloBytes(static_cast<double>(Bytes.second) * 10)}}}});
        }
        // Each packet as a mark, in a process of its own with one line for each connection
        if (t_Capture.HasNetwork)
        {
            constexpr int64 Always = std::numeric_limits<int64>::max();
            Events.push_back(
                {{"ph", "M"}, {"name", "process_name"}, {"pid", 2}, {"args", {{"name", "Network packets"}}}});
            std::set<uint32> Links;
            for (const ProfileNetPacket& Each : ProfileNetPackets(t_Capture, 0, -Always, Always))
            {
                if (Links.insert(Each.Link).second)
                {
                    const String Name =
                        Each.Link == 0 ? String("No connection") : "Connection " + std::to_string(Each.Link);
                    Events.push_back({{"ph", "M"},
                                      {"name", "thread_name"},
                                      {"pid", 2},
                                      {"tid", Each.Link + 1ull},
                                      {"args", {{"name", Name}}}});
                }
                Events.push_back({{"ph", "i"},
                                  {"s", "t"},
                                  {"name", (Each.IsSent ? "Sent " : "Received ") + Each.Type},
                                  {"pid", 2},
                                  {"tid", Each.Link + 1ull},
                                  {"ts", Us(Each.TimeNs)},
                                  {"args", ToJson(Each)}});
            }
        }
        Json Root;
        Root["traceEvents"] = std::move(Events);
        return Root.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
    }
} // namespace Fling

#endif // WITH_PROFILER
