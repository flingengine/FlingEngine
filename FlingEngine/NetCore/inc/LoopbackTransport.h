#pragma once

#include "NetCoreAPI.h"
#include "NetTransport.h"
#include "Threading/ConditionVariable.h"
#include "Threading/Mutex.h"
#include "Threading/ThreadSafety.h"

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace Fling
{
    /**
     * A network in memory. LoopbackTransports that share one can send to each other. For tests: it needs no OS
     * socket, it keeps the order, and it loses a datagram only when nobody has the address or a queue is full.
     */
    class NETCORE_API LoopbackNetwork
    {
    public:
        /** t_MaxQueued: how many datagrams wait for one receiver, as the buffer of a socket. More are lost. */
        explicit LoopbackNetwork(uint32 t_MaxQueued = 4096) : m_MaxQueued(t_MaxQueued) {}

        LoopbackNetwork(const LoopbackNetwork&) = delete;
        LoopbackNetwork& operator=(const LoopbackNetwork&) = delete;

    private:
        friend class LoopbackTransport;

        struct Packet
        {
            NetEndpoint From;
            std::vector<uint8> Bytes;
        };

        /** What has arrived for one endpoint. */
        struct Mailbox
        {
            Mutex Lock;
            ConditionVariable Changed;
            std::deque<Packet> Packets FLING_GUARDED_BY(Lock);
            bool WakeRequested FLING_GUARDED_BY(Lock) = false;
        };

        std::shared_ptr<Mailbox> Find(const NetEndpoint& t_Endpoint);

        const uint32 m_MaxQueued;
        Mutex m_Mutex;
        std::map<NetEndpoint, std::shared_ptr<Mailbox>> m_Mailboxes FLING_GUARDED_BY(m_Mutex);
        uint16 m_NextPort FLING_GUARDED_BY(m_Mutex) = 49152;
    };

    /** One endpoint of a LoopbackNetwork. The network can be used from more than one thread. */
    class NETCORE_API LoopbackTransport final : public NetTransport
    {
    public:
        /**
         * Takes the endpoint t_Local. IpAddress::Any (and 0.0.0.0) becomes the loopback address, and port 0 the next
         * free port, so the same calls give the same endpoints. Null when another transport has the endpoint.
         */
        static std::unique_ptr<LoopbackTransport> Open(std::shared_ptr<LoopbackNetwork> t_Network,
                                                       NetEndpoint t_Local = {});

        /** Frees the endpoint. */
        ~LoopbackTransport() override;

        LoopbackTransport(const LoopbackTransport&) = delete;
        LoopbackTransport& operator=(const LoopbackTransport&) = delete;

        uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        bool Wait(std::chrono::nanoseconds t_Timeout) override;
        void Wake() override;

        NetEndpoint LocalEndpoint() const override { return m_Local; }

    private:
        LoopbackTransport(std::shared_ptr<LoopbackNetwork> t_Network,
                          std::shared_ptr<LoopbackNetwork::Mailbox> t_Mailbox,
                          const NetEndpoint& t_Local);

        std::shared_ptr<LoopbackNetwork> m_Network;
        std::shared_ptr<LoopbackNetwork::Mailbox> m_Mailbox;
        NetEndpoint m_Local;
    };
} // namespace Fling
