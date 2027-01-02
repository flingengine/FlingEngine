#include "NetProfile.h"

#if WITH_PROFILER

#include "PlatformTime.h"

#include <array>
#include <atomic>

namespace Fling::NetProfile
{
    namespace
    {
        using ProfilerBackend::IsRecordingNetwork;
        using ProfilerBackend::RecordNetwork;
        using ProfilerBackend::RegisterName;

        uint32 NameOf(const NetPacketType t_Type)
        {
            // By the number of the type. 0 and everything after Disconnect is no type
            static const std::array<uint32, 9> s_Names = {RegisterName("Unknown"),
                                                          RegisterName("ConnectRequest"),
                                                          RegisterName("Challenge"),
                                                          RegisterName("ChallengeResponse"),
                                                          RegisterName("Accepted"),
                                                          RegisterName("Denied"),
                                                          RegisterName("Payload"),
                                                          RegisterName("Heartbeat"),
                                                          RegisterName("Disconnect")};
            static_assert(static_cast<uint32>(NetPacketType::Disconnect) == 8);
            const uint32 Index = static_cast<uint32>(t_Type);
            return s_Names[Index < s_Names.size() ? Index : 0];
        }
    } // namespace

    uint32 NewLink()
    {
        static std::atomic<uint32> s_Last{0};
        return s_Last.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    StreamNames NamesOf(const StringView t_Stream)
    {
        const String Name(t_Stream);
        return {RegisterName(Name), RegisterName("Net.Write " + Name), RegisterName("Net.Read " + Name)};
    }

    Arrival OnDatagram()
    {
        Arrival New;
        New.TimeNs = IsRecordingNetwork() ? PlatformTime::SteadyNanoseconds() : 0;
        return New;
    }

    void OnReceived(const Arrival& t_Arrival, const NetPacketType t_Type, const std::size_t t_Bytes)
    {
        if (!IsRecordingNetwork())
        {
            return;
        }
        ProfileNetEvent New;
        New.Kind = ProfileNetKind::Received;
        New.TimeNs = t_Arrival.TimeNs;
        New.Link = t_Arrival.Link;
        New.Name = NameOf(t_Type);
        New.Size = static_cast<uint32>(t_Bytes);
        if (!t_Arrival.RefusedFor.empty())
        {
            // With no sequence, because the game reads only the one that was used
            RecordNetwork(New);
            New.Kind = ProfileNetKind::Refused;
            New.Name = RegisterName(t_Arrival.RefusedFor);
        }
        else
        {
            New.Packet = t_Arrival.Sequence;
        }
        RecordNetwork(New);
    }

    void OnSent(const uint32 t_Link, const NetPacketType t_Type, const PacketId t_Packet, const std::size_t t_Bytes)
    {
        if (IsRecordingNetwork())
        {
            ProfileNetEvent New;
            New.Kind = ProfileNetKind::Sent;
            New.Link = t_Link;
            New.Name = NameOf(t_Type);
            New.Packet = t_Packet;
            New.Size = static_cast<uint32>(t_Bytes);
            RecordNetwork(New);
        }
    }

    void OnAcks(const uint32 t_Link, const NetSendWindow::Result& t_Acks)
    {
        if (!IsRecordingNetwork())
        {
            return;
        }
        ProfileNetEvent New;
        New.Link = t_Link;
        // Every event has a name
        New.Name = NameOf(NetPacketType::Payload);
        const auto RecordAll =
            [&New](const ProfileNetKind t_Kind, const std::vector<PacketId>& t_Packets, const uint32 t_Count)
        {
            New.Kind = t_Kind;
            for (std::size_t Index = 0; Index < t_Count; ++Index)
            {
                // After those with a number come the heartbeats
                New.Packet = Index < t_Packets.size() ? t_Packets[Index] : 0;
                RecordNetwork(New);
            }
        };
        RecordAll(ProfileNetKind::Delivered, t_Acks.Delivered, t_Acks.DeliveredCount);
        RecordAll(ProfileNetKind::Lost, t_Acks.Lost, t_Acks.LostCount);
        if (t_Acks.RoundTripNs.has_value())
        {
            New.Kind = ProfileNetKind::RoundTrip;
            New.Packet = 0;
            New.Extra = static_cast<uint64>(*t_Acks.RoundTripNs);
            RecordNetwork(New);
        }
    }

    void
    OnState(const uint32 t_Link, const bool t_IsIncoming, const NetPing& t_Ping, const uint32 t_BudgetBytesPerSecond)
    {
        if (IsRecordingNetwork())
        {
            static const uint32 s_Incoming = RegisterName("Incoming");
            static const uint32 s_Outgoing = RegisterName("Outgoing");
            ProfileNetEvent New;
            New.Kind = ProfileNetKind::State;
            New.Link = t_Link;
            New.Name = t_IsIncoming ? s_Incoming : s_Outgoing;
            New.Extra = static_cast<uint64>(t_Ping.PingNs());
            New.Packet = static_cast<uint64>(t_Ping.JitterNs());
            New.Size = t_BudgetBytesPerSecond;
            RecordNetwork(New);
        }
    }

    void OnStreamWritten(const uint32 t_Link,
                         const StreamNames& t_Stream,
                         const PacketId t_Packet,
                         const std::size_t t_Bits,
                         const uint64 t_ResentBits)
    {
        if (IsRecordingNetwork())
        {
            ProfileNetEvent New;
            New.Kind = ProfileNetKind::StreamWritten;
            New.Link = t_Link;
            New.Name = t_Stream.Name;
            New.Packet = t_Packet;
            New.Size = static_cast<uint32>(t_Bits);
            New.Extra = t_ResentBits;
            RecordNetwork(New);
        }
    }

    void
    OnStreamRead(const uint32 t_Link, const StreamNames& t_Stream, const uint64 t_Sequence, const std::size_t t_Bits)
    {
        if (IsRecordingNetwork())
        {
            ProfileNetEvent New;
            New.Kind = ProfileNetKind::StreamRead;
            New.Link = t_Link;
            New.Name = t_Stream.Name;
            New.Packet = t_Sequence;
            New.Size = static_cast<uint32>(t_Bits);
            RecordNetwork(New);
        }
    }

    void OnEnded(const uint32 t_Link, const StringView t_Reason, const NetSendWindow& t_Sent)
    {
        if (IsRecordingNetwork())
        {
            ProfileNetEvent New;
            New.Kind = ProfileNetKind::Ended;
            New.Link = t_Link;
            New.Name = RegisterName(t_Reason);
            New.Packet = t_Sent.PendingCount();
            RecordNetwork(New);
        }
    }

    uint32 SocketSendScope()
    {
        static const uint32 s_Id = RegisterName("Net.SocketSend");
        return ScopeId(s_Id);
    }

    uint32 SocketReceiveScope()
    {
        static const uint32 s_Id = RegisterName("Net.SocketReceive");
        return ScopeId(s_Id);
    }

    uint32 SocketWakeScope()
    {
        static const uint32 s_Id = RegisterName("Net.SocketWake");
        return ScopeId(s_Id);
    }
} // namespace Fling::NetProfile

#endif // WITH_PROFILER
