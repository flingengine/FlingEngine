#include "UdpTransport.h"

#include <utility>

namespace Fling
{
    std::unique_ptr<UdpTransport> UdpTransport::Open(const UdpSocketDesc& t_Desc, String& t_OutError)
    {
        std::optional<UdpSocket> Socket = UdpSocket::Open(t_Desc, t_OutError);
        return Socket.has_value() ? std::make_unique<UdpTransport>(std::move(*Socket)) : nullptr;
    }

    UdpTransport::UdpTransport(UdpSocket t_Socket) : m_Socket(std::move(t_Socket))
    {
    }

    uint32 UdpTransport::Send(const std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        return m_Socket.Send(t_Datagrams, t_OutResult);
    }

    uint32 UdpTransport::Receive(const std::span<Datagram> t_Datagrams, SocketResult& t_OutResult)
    {
        return m_Socket.Receive(t_Datagrams, t_OutResult);
    }

    bool UdpTransport::Wait(const std::chrono::nanoseconds t_Timeout)
    {
        return m_Socket.Wait(t_Timeout);
    }

    void UdpTransport::Wake()
    {
        m_Socket.Wake();
    }

    NetEndpoint UdpTransport::LocalEndpoint() const
    {
        return m_Socket.LocalEndpoint();
    }
} // namespace Fling
