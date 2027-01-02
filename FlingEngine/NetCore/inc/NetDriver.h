#pragma once

#include "FlingIntegers.h"
#include "HostResolver.h"
#include "NetConnection.h"
#include "NetCoreAPI.h"
#include "NetEndpoint.h"
#include "NetSettings.h"
#include "NetStream.h"
#include "NetTransport.h"
#include "Strings/String.h"

#include <map>
#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    namespace NetProfile
    {
        struct StreamNames;
    }

    class NetHost;
    class Thread;

    inline constexpr uint32 MaxNetStreams = 64;
    inline constexpr uint32 MaxSessionFactsBytes = 512;

    struct NetDriverDesc
    {
        NetSettings Settings;

        /** In the order in which they write, so the first one never starves. The same on both sides. */
        std::vector<NetStreamDesc> Streams;

        /** Whatever else both sides must have the same, as a hash. */
        uint64 Schema = 0;

        /** True on a server. */
        bool AcceptsConnections = false;

        /** More clients get ServerFull. */
        uint32 MaxConnections = 64;
        /** An IPv6 address counts with all others of its /56, because one site has that many. */
        uint32 MaxConnectionsPerAddress = 16;

        /** Each client gets these bytes when it connects. At most MaxSessionFactsBytes. */
        std::vector<uint8> SessionFacts;

        /** Finds the addresses of a host name. Empty: asks the OS. */
        HostResolver::LookupFn LookupHost;
    };

    /** The status of a connection changed. */
    struct NetEvent
    {
        std::shared_ptr<NetConnection> Connection;
        NetConnectionStatus Status = NetConnectionStatus::Disconnected;
        /** For Disconnected. */
        NetDisconnectReason Reason = NetDisconnectReason::None;
    };

    /**
     * The connections over one transport: those to a server, those of the clients of a server, or both.
     *
     * Its own thread receives, checks, acks and sends, after Start. Everything else here is for one other thread,
     * the tick thread, between two sim frames:
     *
     *     Driver->Receive();                          // streams read, the connections change
     *     while (Driver->PollEvent(Event)) { ... }
     *     ... a sim frame ...
     *     Driver->Send();                             // streams write
     *
     * Without Start, call Pump before Receive and after Send. Tests do that, with a virtual clock.
     */
    class NETCORE_API NetDriver
    {
    public:
        /** Null, and a text in t_OutError, when t_Desc is not valid or the OS gives no random key. */
        static std::unique_ptr<NetDriver>
        Create(std::unique_ptr<NetTransport> t_Transport, NetDriverDesc t_Desc, String& t_OutError);

        /**
         * Ends all connections, and tells the other sides. It waits for the lookup of a host name that still runs, also
         * when that connection was cancelled: see ~HostResolver.
         */
        ~NetDriver();

        NetDriver(const NetDriver&) = delete;
        NetDriver& operator=(const NetDriver&) = delete;

        /** Starts the net thread. False when the OS cannot. */
        bool Start();

        /** Does once what the net thread does all the time. Not after Start. */
        void Pump();

        /**
         * Connects to a server. At most one connection of a driver can go to one server: a new one ends the old one,
         * with LocalRequest. A try that has no answer yet ends at once.
         */
        std::shared_ptr<NetConnection> Connect(const NetEndpoint& t_Server);

        /** The same with a host name or an address. */
        std::shared_ptr<NetConnection> Connect(StringView t_Host, uint16 t_Port);

        /** Takes all that the net thread has: the streams read, and the connections change. */
        void Receive();

        /** Takes the oldest change of a status. False when there is none. */
        bool PollEvent(NetEvent& t_Out);

        /** Lets the streams fill packets, as many as the budget of each connection allows. */
        void Send();

        /** The ones that have not ended, the oldest first. */
        std::vector<std::shared_ptr<NetConnection>> Connections() const;

        NetEndpoint LocalEndpoint() const;

    private:
        friend class NetConnection;

        NetDriver(NetDriverDesc t_Desc, std::unique_ptr<NetHost> t_Host);

        std::shared_ptr<NetConnection> Add(uint32 t_Handle, std::shared_ptr<NetPeerShared> t_Shared, bool t_IsIncoming);
        void SetStatus(const std::shared_ptr<NetConnection>& t_Connection,
                       NetConnectionStatus t_Status,
                       NetDisconnectReason t_Reason = NetDisconnectReason::None);
        void End(const std::shared_ptr<NetConnection>& t_Connection, NetDisconnectReason t_Reason);
        void Disconnect(NetConnection& t_Connection, NetDisconnectReason t_Reason, StringView t_Text);
        void TakeLookups();
        void ReadPacket(NetConnection& t_Connection, std::span<const uint8> t_Data, uint64 t_Sequence);
        void SendTo(NetConnection& t_Connection, int64 t_NowNs);
        /** One packet, from the streams with a bit in t_MayWrite. False when they wrote nothing, or cannot. */
        bool FillPacket(NetConnection& t_Connection, uint64 t_MayWrite, int64 t_NowNs);

        NetDriverDesc m_Desc;
        std::unique_ptr<NetHost> m_Host;
        std::shared_ptr<Thread> m_Thread;

        /** Made for the first host name. */
        std::unique_ptr<HostResolver> m_Resolver;

        /** By handle. */
        std::map<uint32, std::shared_ptr<NetConnection>> m_Connections;
        std::vector<NetEvent> m_Events;

        /** When Send was called last, and the time between that and the call before it. */
        int64 m_LastSendNs = 0;
        int64 m_StepNs = 0;

        /** Where one stream writes, before its part goes into the packet. */
        std::vector<uint8> m_Scratch;
        /** As in NetDriverDesc::Streams. */
        std::vector<NetProfile::StreamNames> m_ProfileNames;
    };
} // namespace Fling
