#pragma once

#include "FlingIntegers.h"
#include "NetAcks.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "NetStream.h"
#include "Strings/String.h"

#include <deque>
#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    class NetDriver;
    struct NetPacketBuffer;
    struct NetPeerShared;

    inline constexpr uint32 MaxDisconnectTextBytes = 255;

    enum class NetConnectionStatus : uint8
    {
        Disconnected,
        /** Looks up a host name. */
        Resolving,
        /** The handshake. */
        Connecting,
        Connected,
        /** Connected, but nothing has arrived for a while. Show a "connection problem" icon. */
        Unstable,
    };

    enum class NetDisconnectReason : uint8
    {
        None,
        /** This side called Disconnect. */
        LocalRequest,
        /** The other side left or shut down. */
        RemoteRequest,
        HostNotFound,
        /** The handshake got no answer. */
        NoAnswer,
        /** Was connected, then silence. Or the other side is there, and takes no messages. */
        TimedOut,
        ServerFull,
        /** Another build or schema. */
        VersionMismatch,
        /** With a text from the game. */
        Kicked,
        /** A packet that no correct build sends. */
        BadData,
    };

    NETCORE_API StringView ToString(NetConnectionStatus t_Status);
    NETCORE_API StringView ToString(NetDisconnectReason t_Reason);

    struct NetStats
    {
        /** The smoothed round trip time. 0 until the first ack. */
        float PingMs = 0.0f;
        float JitterMs = 0.0f;
        /** Of the last 10 to 15 s. */
        float LowestPingMs = 0.0f;

        /** Each of the last full second. */
        float LossPercent = 0.0f;
        uint32 SentBytesPerSecond = 0;
        uint32 ReceivedBytesPerSecond = 0;
        uint32 SentPacketsPerSecond = 0;
        uint32 ReceivedPacketsPerSecond = 0;

        /** What the send budget allows now. */
        uint32 BudgetBytesPerSecond = 0;
    };

    /** What one stream wrote and read, since the start. */
    struct NetStreamStats
    {
        uint64 SentBits = 0;
        uint64 ReceivedBits = 0;
        /** Of SentBits: what was sent before. */
        uint64 ResentBits = 0;
    };

    /**
     * One connection, seen from one end. A client has one, to the server. A server has one per client.
     *
     * It belongs to the tick thread. It is a copy that changes only in NetDriver::Receive, so it stays the same during
     * a sim frame. It can outlive its connection and its driver: then it is Disconnected.
     */
    class NETCORE_API NetConnection
    {
    public:
        ~NetConnection();

        NetConnection(const NetConnection&) = delete;
        NetConnection& operator=(const NetConnection&) = delete;

        NetConnectionStatus Status() const { return m_Status; }

        /** Connected or Unstable. */
        bool IsOpen() const;

        NetDisconnectReason DisconnectReason() const { return m_Reason; }

        /** From the other side, for Kicked. It comes from the network: show it as plain text only. */
        const String& DisconnectText() const { return m_ReasonText; }

        const NetEndpoint& Remote() const { return m_Remote; }

        /** True on the side that accepted the connection. */
        bool IsIncoming() const { return m_IsIncoming; }

        const NetStats& Stats() const { return m_Stats; }

        /** False when the other program answers, but its tick thread has done nothing for 2 s. */
        bool IsRemoteGameAlive() const { return m_IsRemoteGameAlive; }

        /** NetDriverDesc::SessionFacts of the server. Empty on the server, and until the client is connected. */
        std::span<const uint8> SessionFacts() const { return m_SessionFacts; }

        /** The stream at this place in NetDriverDesc::Streams. The caller knows its type. */
        NetStream& Stream(const uint32 t_Index) const { return *m_Streams[t_Index].Stream; }

        const NetStreamStats& StreamStats(const uint32 t_Index) const { return m_Streams[t_Index].Stats; }

        /**
         * Ends the connection. The status changes in the next NetDriver::Receive. Reliable data that is still on its
         * way is lost.
         *
         * @param t_Reason  LocalRequest, which the other side sees as RemoteRequest, or Kicked
         * @param t_Text    For the other side, at most MaxDisconnectTextBytes. What is longer is cut
         */
        void Disconnect(NetDisconnectReason t_Reason = NetDisconnectReason::LocalRequest, StringView t_Text = {});

    private:
        friend class NetDriver;

        struct StreamSlot
        {
            std::unique_ptr<NetStream> Stream;
            NetStreamBudget Budget = NetStreamBudget::Normal;
            bool WantsMore = false;
            /** When it last wrote something, or had nothing to write. */
            int64 LastServedNs = 0;
            NetStreamStats Stats;
        };

        /** A packet that is on its way, and a bit for each stream that wrote in it. */
        struct FilledPacket
        {
            PacketId Id = 0;
            uint64 Streams = 0;
        };

        NetConnection() = default;

        void ReportPacket(PacketId t_Id, bool t_Delivered);

        /** Reports all packets that are still on their way as lost. */
        void LoseAll();

        /** Null when the connection has ended. */
        NetDriver* m_Driver = nullptr;
        uint32 m_Handle = 0;
        /** Of the host name, while it is Resolving. */
        uint32 m_Lookup = 0;

        NetConnectionStatus m_Status = NetConnectionStatus::Disconnected;
        NetDisconnectReason m_Reason = NetDisconnectReason::None;
        String m_ReasonText;
        NetEndpoint m_Remote;
        NetStats m_Stats;
        bool m_IsIncoming = false;
        bool m_IsRemoteGameAlive = true;
        /** Disconnect was called. Nothing is read or written any more. */
        bool m_IsEnding = false;
        std::vector<uint8> m_SessionFacts;

        std::vector<StreamSlot> m_Streams;
        PacketId m_LastPacket = 0;
        /** When a stream that had waited too long got a packet of its own. */
        int64 m_LastTurnNs = 0;
        /** By id. */
        std::deque<FilledPacket> m_Filled;

        std::shared_ptr<NetPeerShared> m_Shared;
        /** Buffers for packets to send that are not in use. */
        std::vector<std::unique_ptr<NetPacketBuffer>> m_FreeBuffers;
        uint32 m_BufferCount = 0;
    };
} // namespace Fling
