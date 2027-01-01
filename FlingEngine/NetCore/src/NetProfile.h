#pragma once

#include "NetAcks.h"
#include "NetPacket.h"
#include "Profiling/ProfilerBackend.h"
#include "Strings/String.h"

/**
 * What NetCore gives to a profile capture that records the network (Core/inc/Profiling/NetProfile.h). Each function
 * does nothing while no such capture runs, and is empty when the profiler is compiled out, so the callers need no #if.
 */
namespace Fling::NetProfile
{
    /** The names of one stream, for the profiler. */
    struct StreamNames
    {
        uint32 Name = 0;
        uint32 WriteScope = 0;
        uint32 ReadScope = 0;
    };

    /** What became of a datagram that arrived. */
    struct Arrival
    {
        int64 TimeNs = 0;
        uint32 Link = 0;
        uint64 Sequence = 0;
        /** Why it was not used. Empty: it was. */
        StringView RefusedFor;
    };

#if WITH_PROFILER

    /** A number for a connection that no other one of this process has. */
    uint32 NewLink();

    StreamNames NamesOf(StringView t_Stream);

    /** The id for FLING_PROFILE_SCOPE_ID. These are many scopes, so only a capture with the network has them. */
    inline uint32 ScopeId(const uint32 t_Id)
    {
        return ProfilerBackend::IsRecordingNetwork() ? t_Id : ProfilerBackend::InvalidName;
    }

    /** Starts an Arrival, with the time. */
    Arrival OnDatagram();
    void OnReceived(const Arrival& t_Arrival, NetPacketType t_Type, std::size_t t_Bytes);
    void OnSent(uint32 t_Link, NetPacketType t_Type, PacketId t_Packet, std::size_t t_Bytes);
    void OnAcks(uint32 t_Link, const NetSendWindow::Result& t_Acks);
    void OnState(uint32 t_Link, bool t_IsIncoming, const NetPing& t_Ping, uint32 t_BudgetBytesPerSecond);
    void OnStreamWritten(
        uint32 t_Link, const StreamNames& t_Stream, PacketId t_Packet, std::size_t t_Bits, uint64 t_ResentBits);
    void OnStreamRead(uint32 t_Link, const StreamNames& t_Stream, uint64 t_Sequence, std::size_t t_Bits);
    void OnEnded(uint32 t_Link, StringView t_Reason, const NetSendWindow& t_Sent);

    /** As ScopeId, for the calls of the OS. */
    uint32 SocketSendScope();
    uint32 SocketReceiveScope();
    uint32 SocketWakeScope();

#else

    inline uint32 NewLink()
    {
        return 0;
    }
    inline StreamNames NamesOf(StringView)
    {
        return {};
    }
    inline Arrival OnDatagram()
    {
        return {};
    }
    inline void OnReceived(const Arrival&, NetPacketType, std::size_t)
    {
    }
    inline void OnSent(uint32, NetPacketType, PacketId, std::size_t)
    {
    }
    inline void OnAcks(uint32, const NetSendWindow::Result&)
    {
    }
    inline void OnState(uint32, bool, const NetPing&, uint32)
    {
    }
    inline void OnStreamWritten(uint32, const StreamNames&, PacketId, std::size_t, uint64)
    {
    }
    inline void OnStreamRead(uint32, const StreamNames&, uint64, std::size_t)
    {
    }
    inline void OnEnded(uint32, StringView, const NetSendWindow&)
    {
    }

#endif
} // namespace Fling::NetProfile
