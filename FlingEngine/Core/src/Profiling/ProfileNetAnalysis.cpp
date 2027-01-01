#include "Profiling/ProfileCapture.h"

#if WITH_PROFILER

#include <algorithm>
#include <map>
#include <unordered_map>

namespace Fling
{
    namespace
    {
        using Kind = ProfileNetKind;
        using Stats = ProfileNetStats;

        constexpr int64 NsPerSecond = 1'000'000'000;
        constexpr int64 PeakStepNs = NsPerSecond / 10;
        constexpr uint32 MaxSameTime = 64;

        /** One packet of one connection, from one side. */
        struct PacketKey
        {
            uint32 Link = 0;
            uint64 Packet = 0;

            bool operator==(const PacketKey&) const = default;
        };

        struct PacketKeyHash
        {
            size_t operator()(const PacketKey& t_Key) const
            {
                return std::hash<uint64>{}(t_Key.Packet * 0x9E3779B97F4A7C15ull ^ t_Key.Link);
            }
        };

        /** What is known of a packet that streams filled. */
        struct FilledPacket
        {
            int64 WrittenNs = 0;
            uint64 Bits = 0;
            /** By the id of the name of the stream. */
            std::vector<std::pair<uint32, uint32>> Streams;
        };

        double LossOf(const uint64 t_Delivered, const uint64 t_Lost)
        {
            const uint64 Known = t_Delivered + t_Lost;
            return Known == 0 ? 0.0 : 100.0 * static_cast<double>(t_Lost) / static_cast<double>(Known);
        }

        void Add(Stats::Traffic& t_Out, const uint64 t_Bytes)
        {
            ++t_Out.Packets;
            t_Out.Bytes += t_Bytes;
        }

        /** The bytes of each tenth of a second, and the most in ten that follow each other. */
        class Peak
        {
        public:
            void Add(const int64 t_TimeNs, const uint64 t_Bytes)
            {
                m_Steps[std::max<int64>(t_TimeNs, 0) / PeakStepNs] += t_Bytes;
            }

            uint64 PerSecond(const double t_Seconds) const
            {
                uint64 Best = 0;
                uint64 Sum = 0;
                auto First = m_Steps.begin();
                for (const auto& [Step, Bytes] : m_Steps)
                {
                    Sum += Bytes;
                    for (; First->first <= Step - 10; ++First)
                    {
                        Sum -= First->second;
                    }
                    Best = std::max(Best, Sum);
                }
                return t_Seconds > 0.0 && t_Seconds < 1.0 ? static_cast<uint64>(static_cast<double>(Best) / t_Seconds)
                                                          : Best;
            }

        private:
            std::map<int64, uint64> m_Steps;
        };

        std::vector<Stats::ThreadCpu> CpuOf(const ProfileCapture& t_Capture)
        {
            std::vector<Stats::ThreadCpu> Threads;
            for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
            {
                Stats::ThreadCpu Cpu;
                Cpu.Name = Thread.Name;
                for (const ProfileCapture::Scope& Each : Thread.Scopes)
                {
                    const StringView Name = t_Capture.NameOf(Each);
                    if (!Name.starts_with("Net"))
                    {
                        continue;
                    }
                    // Self time, so a scope inside another one counts once
                    Cpu.BusyNs += Each.SelfNs;
                    Cpu.StreamNs += Name.starts_with("Net.Write ") || Name.starts_with("Net.Read ") ? Each.SelfNs : 0;
                    Cpu.SocketNs += Name.starts_with("Net.Socket") ? Each.SelfNs : 0;
                }
                if (Cpu.BusyNs <= 0)
                {
                    continue;
                }
                auto Same = std::ranges::find(Threads, Cpu.Name, &Stats::ThreadCpu::Name);
                if (Same == Threads.end())
                {
                    Same = Threads.insert(Threads.end(), Stats::ThreadCpu{.Name = Cpu.Name});
                }
                ++Same->Count;
                Same->BusyNs += Cpu.BusyNs;
                Same->StreamNs += Cpu.StreamNs;
                Same->SocketNs += Cpu.SocketNs;
            }
            std::ranges::stable_sort(Threads, std::ranges::greater{}, &Stats::ThreadCpu::BusyNs);
            return Threads;
        }

        /** The CPU time of each scope of a stream, by its name. */
        std::map<String, int64> StreamCpuOf(const ProfileCapture& t_Capture)
        {
            std::map<String, int64> Result;
            for (const ProfileCapture::ThreadData& Thread : t_Capture.Threads)
            {
                for (const ProfileCapture::Scope& Each : Thread.Scopes)
                {
                    const String& Name = t_Capture.NameOf(Each);
                    if (Name.starts_with("Net.Write ") || Name.starts_with("Net.Read "))
                    {
                        Result[Name] += Each.SelfNs;
                    }
                }
            }
            return Result;
        }

        int64 TimeOf(const std::map<String, int64>& t_Times, const StringView t_Name)
        {
            const auto Found = t_Times.find(String(t_Name));
            return Found == t_Times.end() ? 0 : Found->second;
        }

        bool IsOf(const ProfileNetEvent& t_Event, const uint32 t_Link)
        {
            return t_Link == 0 || t_Event.Link == t_Link;
        }
    } // namespace

    double ProfileNetStats::LossPercent() const
    {
        return LossOf(Delivered, Lost);
    }

    double ProfileNetStats::Link::LossPercent() const
    {
        return LossOf(Delivered, Lost);
    }

    ProfileNetStats ProfileNetwork(const ProfileCapture& t_Capture, const uint32 t_Link)
    {
        struct LinkTimes
        {
            Stats::Link Out;
            std::vector<int64> RoundTrips;
            double BudgetSum = 0.0;
            double JitterSumNs = 0.0;
            uint64 StateCount = 0;
            int64 LastNs = 0;
        };

        Stats Result;
        if (!t_Capture.HasNetwork)
        {
            return Result;
        }
        Result.Timeline.resize(Stats::Parts);

        std::unordered_map<PacketKey, FilledPacket, PacketKeyHash> Filled;
        std::unordered_map<PacketKey, int64, PacketKeyHash> ArrivedNs;
        std::map<uint32, Stats::Stream> Streams;
        std::map<uint32, LinkTimes> Links;
        std::vector<std::vector<int64>> PartRoundTrips(Stats::Parts);
        std::vector<int64> RoundTrips;
        std::vector<int64> WaitsToSend;
        std::vector<int64> WaitsToRead;
        Peak PeakSent;
        Peak PeakReceived;

        // Two threads can have the same time for two steps of one packet, so the first step gets a pass of its own
        for (const ProfileNetEvent& Each : t_Capture.Network)
        {
            if (!IsOf(Each, t_Link))
            {
                continue;
            }
            if (Each.Link != 0)
            {
                const auto [Found, IsNew] = Links.try_emplace(Each.Link);
                Found->second.Out.StartNs = IsNew ? Each.TimeNs : Found->second.Out.StartNs;
                Found->second.LastNs = Each.TimeNs;
            }
            const PacketKey Key{Each.Link, Each.Packet};
            if (Each.Kind == Kind::StreamWritten)
            {
                const auto [Found, IsNew] = Filled.try_emplace(Key);
                Found->second.WrittenNs = IsNew ? Each.TimeNs : Found->second.WrittenNs;
                Found->second.Bits += Each.Size;
                Found->second.Streams.emplace_back(Each.Name, Each.Size);
            }
            else if (Each.Kind == Kind::Received && Each.Packet != 0)
            {
                ArrivedNs.try_emplace(Key, Each.TimeNs);
            }
        }

        // A connection with two packets in a millisecond has no rate that means something, so a second is the least
        const int64 ShortestNs = std::min(NsPerSecond, t_Capture.DurationNs);
        for (auto& [Id, Link] : Links)
        {
            Link.Out.Seconds = static_cast<double>(std::max(Link.LastNs - Link.Out.StartNs, ShortestNs)) * 1e-9;
        }
        int64 LengthNs = std::max<int64>(t_Capture.DurationNs, 1);
        Result.Seconds = static_cast<double>(t_Capture.DurationNs) * 1e-9;
        std::map<String, int64> StreamCpu;
        if (t_Link == 0)
        {
            Result.Threads = CpuOf(t_Capture);
            StreamCpu = StreamCpuOf(t_Capture);
        }
        else if (const auto Found = Links.find(t_Link); Found != Links.end())
        {
            Result.StartNs = Found->second.Out.StartNs;
            Result.Seconds = Found->second.Out.Seconds;
            LengthNs = std::max<int64>({Found->second.LastNs - Result.StartNs, ShortestNs, 1});
        }
        for (const ProfileNetEvent& Each : t_Capture.Network)
        {
            if (!IsOf(Each, t_Link))
            {
                continue;
            }
            const PacketKey Key{Each.Link, Each.Packet};
            const String& Name = t_Capture.Names[Each.Name];
            const size_t Place = static_cast<size_t>(std::clamp<int64>(
                (Each.TimeNs - Result.StartNs) * int64{Stats::Parts} / LengthNs, 0, int64{Stats::Parts} - 1));
            Stats::Part& Part = Result.Timeline[Place];
            LinkTimes* const Link = Each.Link != 0 ? &Links[Each.Link] : nullptr;
            const uint64 WireBytes = uint64{Each.Size} + Stats::UdpHeaderBytes;
            switch (Each.Kind)
            {
            case Kind::Sent:
            {
                Add(Result.Sent, WireBytes);
                Add(Result.SentByType[Name], WireBytes);
                Part.SentBytes += WireBytes;
                PeakSent.Add(Each.TimeNs, WireBytes);
                if (Link != nullptr)
                {
                    Add(Link->Out.Sent, WireBytes);
                }
                uint64 StreamBytes = 0;
                if (const auto Found = Filled.find(Key); Each.Packet != 0 && Found != Filled.end())
                {
                    StreamBytes = std::min<uint64>(Found->second.Bits / 8, Each.Size);
                    WaitsToSend.push_back(std::max<int64>(Each.TimeNs - Found->second.WrittenNs, 0));
                }
                Result.UdpHeaders += Stats::UdpHeaderBytes;
                Result.FlingHeaders += Each.Size - StreamBytes;
                break;
            }
            case Kind::Received:
                Add(Result.Received, WireBytes);
                Add(Result.ReceivedByType[Name], WireBytes);
                Part.ReceivedBytes += WireBytes;
                PeakReceived.Add(Each.TimeNs, WireBytes);
                if (Link != nullptr)
                {
                    Add(Link->Out.Received, WireBytes);
                }
                break;
            case Kind::Refused:
                Add(Result.Refused[Name], WireBytes);
                break;
            case Kind::Delivered:
                ++Result.Delivered;
                if (Link != nullptr)
                {
                    ++Link->Out.Delivered;
                }
                break;
            case Kind::Lost:
                ++Result.Lost;
                ++Part.Lost;
                if (Link != nullptr)
                {
                    ++Link->Out.Lost;
                }
                if (const auto Found = Filled.find(Key); Each.Packet != 0 && Found != Filled.end())
                {
                    for (const auto& [Stream, Bits] : Found->second.Streams)
                    {
                        Streams[Stream].LostBits += Bits;
                    }
                }
                break;
            case Kind::RoundTrip:
                RoundTrips.push_back(static_cast<int64>(Each.Extra));
                PartRoundTrips[Place].push_back(static_cast<int64>(Each.Extra));
                if (Link != nullptr)
                {
                    Link->RoundTrips.push_back(static_cast<int64>(Each.Extra));
                }
                break;
            case Kind::StreamWritten:
            {
                Stats::Stream& Stream = Streams[Each.Name];
                Stream.SentBits += Each.Size;
                Stream.ResentBits += Each.Extra;
                ++Stream.Packets;
                break;
            }
            case Kind::StreamRead:
                Streams[Each.Name].ReceivedBits += Each.Size;
                // Once for each packet, whatever the number of streams
                if (const auto Found = ArrivedNs.find(Key); Found != ArrivedNs.end())
                {
                    WaitsToRead.push_back(std::max<int64>(Each.TimeNs - Found->second, 0));
                    ArrivedNs.erase(Found);
                }
                break;
            case Kind::State:
                if (Link != nullptr)
                {
                    Link->Out.IsIncoming = Name == "Incoming";
                    Link->Out.LowestBudget =
                        Link->StateCount == 0 ? Each.Size : std::min(Link->Out.LowestBudget, Each.Size);
                    Link->BudgetSum += Each.Size;
                    Link->JitterSumNs += static_cast<double>(Each.Packet);
                    ++Link->StateCount;
                }
                break;
            case Kind::Ended:
                if (Link != nullptr)
                {
                    Link->Out.EndedFor = Name;
                    Link->Out.Unanswered = Each.Packet;
                }
                break;
            }
        }

        Result.PeakSentPerSecond = PeakSent.PerSecond(Result.Seconds);
        Result.PeakReceivedPerSecond = PeakReceived.PerSecond(Result.Seconds);
        Result.RoundTrip = ProfileTimes::Of(std::move(RoundTrips));
        Result.WaitToSend = ProfileTimes::Of(std::move(WaitsToSend));
        Result.WaitToRead = ProfileTimes::Of(std::move(WaitsToRead));
        for (size_t Place = 0; Place < Stats::Parts; ++Place)
        {
            Result.Timeline[Place].RoundTrip = ProfileTimes::Of(std::move(PartRoundTrips[Place]));
        }
        for (auto& [Name, Stream] : Streams)
        {
            Stream.Name = t_Capture.Names[Name];
            Stream.WriteNs = TimeOf(StreamCpu, "Net.Write " + Stream.Name);
            Stream.ReadNs = TimeOf(StreamCpu, "Net.Read " + Stream.Name);
            Result.Streams.push_back(std::move(Stream));
        }
        std::ranges::stable_sort(Result.Streams,
                                 std::ranges::greater{},
                                 [](const Stats::Stream& t_Stream)
                                 { return t_Stream.SentBits + t_Stream.ReceivedBits; });
        for (auto& [Id, Link] : Links)
        {
            Link.Out.Id = Id;
            Link.Out.RoundTrip = ProfileTimes::Of(std::move(Link.RoundTrips));
            const double Count = static_cast<double>(std::max<uint64>(Link.StateCount, 1));
            Link.Out.AverageBudget = Link.BudgetSum / Count;
            Link.Out.AverageJitterMs = Link.JitterSumNs / Count * 1e-6;
            Result.Links.push_back(std::move(Link.Out));
        }
        return Result;
    }

    StringView ToString(const ProfileNetPacket::Fate t_Fate)
    {
        switch (t_Fate)
        {
        case ProfileNetPacket::Fate::Delivered:
            return "delivered";
        case ProfileNetPacket::Fate::Lost:
            return "lost";
        case ProfileNetPacket::Fate::Read:
            return "read";
        case ProfileNetPacket::Fate::Refused:
            return "refused";
        case ProfileNetPacket::Fate::Unknown:
            break;
        }
        return "unknown";
    }

    std::vector<ProfileNetPacket>
    ProfileNetPackets(const ProfileCapture& t_Capture, const uint32 t_Link, const int64 t_FromNs, const int64 t_ToNs)
    {
        using Fate = ProfileNetPacket::Fate;
        struct Known
        {
            std::vector<ProfileNetPacket::Part> Parts;
            int64 FateNs = 0;
            Fate Result = Fate::Unknown;
        };
        // What is known by the number of a packet can be earlier or later than the packet, and from another thread
        std::unordered_map<PacketKey, Known, PacketKeyHash> Written;
        std::unordered_map<PacketKey, Known, PacketKeyHash> Read;
        for (const ProfileNetEvent& Each : t_Capture.Network)
        {
            if (!IsOf(Each, t_Link) || Each.Packet == 0)
            {
                continue;
            }
            const PacketKey Key{Each.Link, Each.Packet};
            if (Each.Kind == Kind::StreamWritten)
            {
                Written[Key].Parts.push_back({t_Capture.Names[Each.Name], Each.Size, Each.Extra});
            }
            else if (Each.Kind == Kind::Delivered || Each.Kind == Kind::Lost)
            {
                Known& Packet = Written[Key];
                Packet.Result = Each.Kind == Kind::Lost ? Fate::Lost : Fate::Delivered;
                Packet.FateNs = Each.TimeNs;
            }
            else if (Each.Kind == Kind::StreamRead)
            {
                Known& Packet = Read[Key];
                Packet.FateNs = Packet.Result == Fate::Unknown ? Each.TimeNs : Packet.FateNs;
                Packet.Result = Fate::Read;
                Packet.Parts.push_back({t_Capture.Names[Each.Name], Each.Size, 0});
            }
        }

        std::vector<ProfileNetPacket> Result;
        for (const ProfileNetEvent& Each : t_Capture.Network)
        {
            if (!IsOf(Each, t_Link) || Each.TimeNs < t_FromNs || Each.TimeNs > t_ToNs)
            {
                continue;
            }
            const String& Name = t_Capture.Names[Each.Name];
            const uint64 Bytes = uint64{Each.Size} + Stats::UdpHeaderBytes;
            if (Each.Kind == Kind::Refused)
            {
                // It has the time of its Received. Other threads can have one at the same time, but not many
                uint32 Steps = 0;
                for (auto Packet = Result.rbegin();
                     Packet != Result.rend() && Packet->TimeNs == Each.TimeNs && Steps < MaxSameTime;
                     ++Packet, ++Steps)
                {
                    if (!Packet->IsSent && Packet->Number == 0 && Packet->Result == Fate::Unknown &&
                        Packet->Link == Each.Link && Packet->Bytes == Bytes)
                    {
                        Packet->Result = Fate::Refused;
                        Packet->Reason = Name;
                        break;
                    }
                }
                continue;
            }
            if (Each.Kind != Kind::Sent && Each.Kind != Kind::Received)
            {
                continue;
            }
            ProfileNetPacket Packet;
            Packet.TimeNs = Each.TimeNs;
            Packet.Number = Each.Packet;
            Packet.Bytes = Bytes;
            Packet.Link = Each.Link;
            Packet.IsSent = Each.Kind == Kind::Sent;
            Packet.Type = Name;
            auto& Packets = Packet.IsSent ? Written : Read;
            if (const auto Found = Packets.find({Each.Link, Each.Packet}); Found != Packets.end())
            {
                // Moved, because a number is used once. In a damaged file the other packets with it get none
                Packet.Parts = std::move(Found->second.Parts);
                Packet.Result = Found->second.Result;
                Packet.FateNs =
                    Packet.Result == Fate::Unknown ? 0 : std::max<int64>(Found->second.FateNs - Each.TimeNs, 0);
            }
            Result.push_back(std::move(Packet));
        }
        return Result;
    }
} // namespace Fling

#endif // WITH_PROFILER
