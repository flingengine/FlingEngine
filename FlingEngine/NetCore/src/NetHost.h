#pragma once

#include "BitReader.h"
#include "BitWriter.h"
#include "FlingIntegers.h"
#include "NetAcks.h"
#include "NetConnection.h"
#include "NetEndpoint.h"
#include "NetPacket.h"
#include "NetProfile.h"
#include "NetSendBudget.h"
#include "NetSettings.h"
#include "NetTransport.h"
#include "SipHash.h"
#include "Strings/String.h"
#include "Threading/Mutex.h"
#include "Threading/ThreadQueue.h"
#include "Threading/ThreadSafety.h"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Fling
{
    /** The memory of one packet. The same ones go back and forth between the two threads. */
    struct NetPacketBuffer
    {
        std::array<uint8, MaxPacketBytes> Bytes;
        /** With the header, which has its place at the start. */
        uint32 Size = 0;
    };

    /** What both threads see of one connection. */
    struct NetPeerShared
    {
        /** What the tick thread may send. The net thread adds to it and the tick thread takes from it. */
        std::atomic<int64> CreditBytes{0};
        /** For NetStreamBudget::Spare: the credit that must stay. */
        std::atomic<int64> ReserveBytes{0};
        /** Nothing comes through: only the streams with NetStreamBudget::Always may write. */
        std::atomic<bool> IsBlocked{false};
        std::atomic<bool> IsRemoteGameAlive{true};
        /** The number of the connection in a profile capture. */
        const uint32 ProfileLink = NetProfile::NewLink();

        Mutex Lock;
        NetStats Stats FLING_GUARDED_BY(Lock);
    };

    /** From the tick thread to the net thread. */
    struct NetCommand
    {
        enum class Kind : uint8
        {
            Connect,
            Disconnect,
            /** Buffer, with the data of the streams. */
            Send,
            /** Buffer, which was read. */
            Return,
        };

        Kind What = Kind::Return;
        uint32 Handle = 0;
        NetDisconnectReason Reason = NetDisconnectReason::None;
        PacketId Packet = 0;
        std::unique_ptr<NetPacketBuffer> Buffer;
        std::shared_ptr<NetPeerShared> Shared;
        std::vector<NetEndpoint> Endpoints;
        String Text;
    };

    /** From the net thread to the tick thread. */
    struct NetNotice
    {
        enum class Kind : uint8
        {
            /** A client connected: Remote and Shared. */
            Accepted,
            /** Status, and for some Reason, Text, Remote and Facts. */
            Status,
            /** The other side has a new address: Remote. */
            Moved,
            /** Buffer, to read, and Number, the sequence. */
            Packet,
            /** Number is a PacketId. */
            Delivered,
            Lost,
            /** Buffer, which was sent. */
            Return,
        };

        Kind What = Kind::Return;
        uint32 Handle = 0;
        NetConnectionStatus Status = NetConnectionStatus::Disconnected;
        NetDisconnectReason Reason = NetDisconnectReason::None;
        uint64 Number = 0;
        std::unique_ptr<NetPacketBuffer> Buffer;
        std::shared_ptr<NetPeerShared> Shared;
        NetEndpoint Remote;
        std::vector<uint8> Facts;
        String Text;
    };

    /** The numbers that are the same for each connection of a driver. */
    struct NetHostDesc
    {
        NetSettings Settings;
        /** Of the protocol, the streams and the user. */
        uint64 Schema = 0;
        bool AcceptsConnections = false;
        uint32 MaxConnections = 0;
        uint32 MaxConnectionsPerAddress = 0;
        std::vector<uint8> SessionFacts;
        /** Nobody else knows them. */
        SipKey CookieKey{};
        SipKey IdKey{};
    };

    /**
     * The part of a NetDriver that is on the net thread: the handshake, the headers, acks, times and the budget. It
     * does not look into the data of the streams.
     *
     * The public functions at the top are for the net thread, the others for any thread.
     */
    class NetHost
    {
    public:
        /** So many received packets of one connection can wait for the tick thread. */
        static constexpr uint32 MaxWaitingPackets = 256;

        NetHost(std::unique_ptr<NetTransport> t_Transport, NetHostDesc t_Desc);

        NetHost(const NetHost&) = delete;
        NetHost& operator=(const NetHost&) = delete;

        void Pump();

        /** Sleeps until there is something to do. */
        void Wait();

        /** Tells all other sides that it ends. Call it once, at the end. */
        void CloseAll();

        // From here on, for any thread

        uint32 NextHandle() { return m_LastHandle.fetch_add(1, std::memory_order_relaxed) + 1; }

        void Push(NetCommand t_Command) { m_Commands.Push(std::move(t_Command)); }

        /** Ends Wait, after commands. */
        void Wake()
        {
            FLING_PROFILE_SCOPE_ID(NetProfile::SocketWakeScope(), 0);
            m_Transport->Wake();
        }

        /** The tick thread is alive. */
        void OnGameSeen(const int64 t_NowNs) { m_GameSeenNs.store(t_NowNs, std::memory_order_relaxed); }

        NetEndpoint LocalEndpoint() const { return m_LocalEndpoint; }

        /** Only the tick thread drains it. */
        ThreadQueue<NetNotice>& Notices() { return m_Notices; }

    private:
        enum class Phase : uint8
        {
            /** Sends ConnectRequest. */
            Requesting,
            /** Has a cookie, and sends it back. */
            Responding,
            Open,
            /** Removed at the end of Pump. */
            Ended,
        };

        struct QueuedPacket
        {
            PacketId Id = 0;
            std::unique_ptr<NetPacketBuffer> Buffer;
        };

        struct Peer
        {
            Peer(const NetSettings& t_Settings, int64 t_NowNs) : Budget(t_Settings, t_NowNs) {}

            uint32 Handle = 0;
            Phase Now = Phase::Requesting;
            bool IsIncoming = false;
            bool IsUnstable = false;
            std::shared_ptr<NetPeerShared> Shared;

            /** The server. A host can have several addresses, which are tried in turn until one answers. */
            std::vector<NetEndpoint> Candidates;
            uint32 Attempts = 0;
            /** When the profiler gets its next NetProfile::OnState. */
            int64 NextProfileNs = 0;
            NetEndpoint Remote;
            /**
             * The server: its own address that this client talks to, and so the one to answer from. The client leaves
             * it to the OS, because its address can change.
             */
            IpAddress Local = IpAddress::Any();

            /** Random, from the client. It is the name of this try to connect. */
            uint64 Nonce = 0;
            uint64 Cookie = 0;
            uint32 CookieTime = 0;
            /** The server: when the newest cookie that came back was made. An older one is late, and changes nothing.
             */
            int64 AnswerMs = 0;
            /** The server: a client cannot change its address again before this time. */
            int64 NextMoveNs = 0;
            uint64 ConnectionId = 0;

            int64 StartNs = 0;
            /** When the handshake packet goes again. */
            int64 NextTryNs = 0;
            int64 CookieNs = 0;
            /** For a packet from a new address: not before this time. */
            int64 NextChallengeNs = 0;

            NetReceiveWindow Received;
            NetSendWindow Sent;
            NetPing Ping;
            NetSendBudget Budget;
            int64 LastSentNs = 0;
            int64 LastReceivedNs = 0;
            int64 LastDeliveredNs = 0;

            std::deque<QueuedPacket> Outgoing;
            std::vector<std::unique_ptr<NetPacketBuffer>> FreeBuffers;
            uint32 BufferCount = 0;

            NetStats Stats;
            bool StatsChanged = true;
            int64 SecondStartNs = 0;
            uint32 SentBytes = 0;
            uint32 SentPackets = 0;
            uint32 ReceivedBytes = 0;
            uint32 ReceivedPackets = 0;
            uint32 DeliveredPackets = 0;
            uint32 LostPackets = 0;
        };

        /** The Disconnect packet of a connection that has ended. Nobody answers it, so it goes more than once. */
        struct Farewell
        {
            NetEndpoint Remote;
            IpAddress Local = IpAddress::Any();
            std::vector<uint8> Bytes;
            uint32 Left = 0;
            int64 NextNs = 0;
        };

        struct ClosedNonce
        {
            uint64 Nonce = 0;
            int64 UntilNs = 0;
            NetEndpoint Remote;
            /** This side asked for a connection, and gave up. The server may have made it. */
            bool IsCancelled = false;
            /** The server ended it: the id, and the Disconnect packet, for a client that did not get its Accepted. */
            uint64 ConnectionId = 0;
            std::vector<uint8> Goodbye;
        };

        void TakeCommand(NetCommand& t_Command, int64 t_NowNs);
        void ReceiveAll();
        void OnDatagram(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);

        // The server side of the handshake
        void OnConnectRequest(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        void OnChallengeResponse(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        void SendChallenge(const NetEndpoint& t_To, uint64 t_Nonce, int64 t_NowNs);
        void SendAccepted(const NetEndpoint& t_To, uint64 t_Nonce, uint64 t_ConnectionId);
        void SendDenied(const NetEndpoint& t_To, uint64 t_Nonce, NetDisconnectReason t_Reason);
        uint64 MakeCookie(const NetEndpoint& t_Endpoint, uint64 t_Nonce, uint32 t_Time) const;
        uint32 CookieClock(int64 t_NowNs) const;
        /** False when too many new connections come from the network of this address. */
        bool AllowConnection(const IpAddress& t_Address, int64 t_NowNs);
        /** The open connections of clients from the same address, or the same site with IPv6. */
        uint32 CountFrom(const IpAddress& t_Address) const;

        // The client side
        void OnChallenge(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        void OnAccepted(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        void OnDenied(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        void SendHandshake(Peer& t_Peer, int64 t_NowNs);

        void OnConnectionPacket(const NetEndpoint& t_From, std::span<const uint8> t_Bytes, int64 t_NowNs);
        /** The server has a connection for a try that this side gave up: tells it. */
        void EndCancelled(const NetEndpoint& t_From, uint64 t_ConnectionId, int64 t_NowNs);
        void OnAcks(Peer& t_Peer, int64 t_NowNs);

        void UpdatePeer(Peer& t_Peer, int64 t_NowNs);
        void UpdateStats(Peer& t_Peer, int64 t_NowNs);
        void SendQueued(Peer& t_Peer, int64 t_NowNs);
        void SendHeartbeat(Peer& t_Peer, int64 t_NowNs);
        /** t_Packet has room for the header at its start. False when the OS takes nothing now. */
        bool SendPacket(Peer& t_Peer, NetPacketType t_Type, PacketId t_Id, std::span<uint8> t_Packet, int64 t_NowNs);
        /** With no connection. What the OS does not take is lost. */
        void SendRaw(const NetEndpoint& t_To, const IpAddress& t_From, std::span<const uint8> t_Bytes);

        void Open(Peer& t_Peer, uint64 t_ConnectionId, int64 t_NowNs);
        void Close(Peer& t_Peer, NetDisconnectReason t_Reason, StringView t_Text, bool t_TellRemote, int64 t_NowNs);
        /** t_Header has all but the type. Returns the packet. */
        const std::vector<uint8>& AddFarewell(const NetEndpoint& t_To,
                                              const IpAddress& t_From,
                                              NetPacketHeader t_Header,
                                              NetDisconnectReason t_Reason,
                                              StringView t_Text,
                                              int64 t_NowNs);
        void UpdateFarewells(int64 t_NowNs);

        Peer* FindByHandle(uint32 t_Handle);
        /** t_IsIncoming: of a client of this server, else of a try of this side. */
        Peer* FindByNonce(bool t_IsIncoming, uint64 t_Nonce);
        /** Nobody can guess it. Never 0. */
        uint64 NextSecret();
        int64 NextWakeNs(int64 t_NowNs) const;

        std::unique_ptr<NetTransport> m_Transport;
        const NetHostDesc m_Desc;
        /** A copy, because only the net thread may use the transport. */
        const NetEndpoint m_LocalEndpoint;
        const int64 m_StartNs;
        uint64 m_SecretCount = 0;

        /** By handle, so that all machines go through them in the same order. */
        std::map<uint32, std::unique_ptr<Peer>> m_Peers;
        /** The open ones. */
        std::unordered_map<uint64, Peer*> m_ById;
        /**
         * For FindByNonce, all that have not ended. Anybody can ask for a nonce with a false address, so the answer
         * must be fast. A tree, because clients pick their nonces, and could pick ones that collide in a hash table.
         */
        std::map<std::pair<bool, uint64>, Peer*> m_ByNonce;
        std::vector<Farewell> m_Farewells;
        /** Connections that ended while their cookie is still good. A late copy of it must not open a new one. */
        std::vector<ClosedNonce> m_ClosedNonces;
        /** For AllowConnection, at a hash of the network. When the next one comes at the allowed rate. */
        std::array<int64, 1024> m_ConnectTimes{};

        /** The address of this machine that the datagram came to that is read now. */
        IpAddress m_ArrivedAt = IpAddress::Any();
        /** What the profiler gets to know about the datagram that is read now. */
        NetProfile::Arrival m_Arrival;

        NetSendWindow::Result m_AckResult;
        std::vector<uint8> m_ReceiveMemory;

        ThreadQueue<NetCommand> m_Commands;
        ThreadQueue<NetNotice> m_Notices;
        std::atomic<uint32> m_LastHandle{0};
        std::atomic<int64> m_GameSeenNs;
    };
} // namespace Fling
