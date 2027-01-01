#include "LoopbackTransport.h"

#include <algorithm>
#include <utility>

namespace Fling
{
    std::shared_ptr<LoopbackNetwork::Mailbox> LoopbackNetwork::Find(const NetEndpoint& t_Endpoint)
    {
        ScopedLock Lock(m_Mutex);
        const auto Found = m_Mailboxes.find(t_Endpoint);
        return Found != m_Mailboxes.end() ? Found->second : nullptr;
    }

    std::unique_ptr<LoopbackTransport> LoopbackTransport::Open(std::shared_ptr<LoopbackNetwork> t_Network,
                                                               NetEndpoint t_Local)
    {
        if (t_Local.Address == IpAddress::Any() || t_Local.Address == IpAddress::FromV4(0, 0, 0, 0))
        {
            t_Local.Address = IpAddress::Loopback();
        }

        auto Mailbox = std::make_shared<LoopbackNetwork::Mailbox>();
        {
            ScopedLock Lock(t_Network->m_Mutex);
            const bool PicksPort = t_Local.Port == 0;
            constexpr uint32 PortCount = 65536 - 49152;
            for (uint32 Try = 0; Try < PortCount; ++Try)
            {
                if (PicksPort)
                {
                    t_Local.Port = t_Network->m_NextPort;
                    t_Network->m_NextPort = t_Local.Port == 65535 ? 49152 : static_cast<uint16>(t_Local.Port + 1);
                }
                if (t_Network->m_Mailboxes.try_emplace(t_Local, Mailbox).second)
                {
                    break;
                }
                if (!PicksPort || Try + 1 == PortCount)
                {
                    return nullptr;
                }
            }
        }
        return std::unique_ptr<LoopbackTransport>(
            new LoopbackTransport(std::move(t_Network), std::move(Mailbox), t_Local));
    }

    LoopbackTransport::LoopbackTransport(std::shared_ptr<LoopbackNetwork> t_Network,
                                         std::shared_ptr<LoopbackNetwork::Mailbox> t_Mailbox,
                                         const NetEndpoint& t_Local)
        : m_Network(std::move(t_Network)), m_Mailbox(std::move(t_Mailbox)), m_Local(t_Local)
    {
    }

    LoopbackTransport::~LoopbackTransport()
    {
        ScopedLock Lock(m_Network->m_Mutex);
        m_Network->m_Mailboxes.erase(m_Local);
    }

    uint32 LoopbackTransport::Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        uint32 Sent = 0;
        for (const Datagram& Item : t_Datagrams)
        {
            if (Item.Bytes.size() > MaxDatagramBytes)
            {
                t_OutResult = SocketResult::TooBig;
                return Sent;
            }
            ++Sent;

            // As with UDP, the sender does not hear that nobody is there or that a buffer is full
            const std::shared_ptr<LoopbackNetwork::Mailbox> Target = m_Network->Find(Item.Remote);
            if (Target == nullptr)
            {
                continue;
            }
            {
                ScopedLock Lock(Target->Lock);
                if (Target->Packets.size() < m_Network->m_MaxQueued)
                {
                    Target->Packets.push_back({m_Local, {Item.Bytes.begin(), Item.Bytes.end()}});
                }
            }
            Target->Changed.NotifyOne();
        }
        t_OutResult = SocketResult::Ok;
        return Sent;
    }

    uint32 LoopbackTransport::Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        uint32 Received = 0;
        ScopedLock Lock(m_Mailbox->Lock);
        while (Received < t_Datagrams.size() && !m_Mailbox->Packets.empty())
        {
            const LoopbackNetwork::Packet& From = m_Mailbox->Packets.front();
            Datagram& To = t_Datagrams[Received++];
            To.Local = m_Local.Address;
            To.Remote = From.From;
            To.Bytes = To.Bytes.first(From.Bytes.size() <= To.Bytes.size() ? From.Bytes.size() : 0);
            std::copy_n(From.Bytes.begin(), To.Bytes.size(), To.Bytes.begin());
            m_Mailbox->Packets.pop_front();
        }
        t_OutResult = Received > 0 ? SocketResult::Ok : SocketResult::WouldBlock;
        return Received;
    }

    bool LoopbackTransport::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        LoopbackNetwork::Mailbox& Box = *m_Mailbox;
        ScopedLock Lock(Box.Lock);
        Box.Changed.WaitFor(
            Lock, t_Timeout, [&Box]() FLING_REQUIRES(Box.Lock) { return !Box.Packets.empty() || Box.WakeRequested; });
        Box.WakeRequested = false;
        return !Box.Packets.empty();
    }

    void LoopbackTransport::Wake()
    {
        {
            ScopedLock Lock(m_Mailbox->Lock);
            m_Mailbox->WakeRequested = true;
        }
        m_Mailbox->Changed.NotifyOne();
    }
} // namespace Fling
