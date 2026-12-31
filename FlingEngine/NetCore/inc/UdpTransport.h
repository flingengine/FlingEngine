#pragma once

#include "NetCoreAPI.h"
#include "NetTransport.h"
#include "Strings/String.h"
#include "UdpSocket.h"

#include <memory>

namespace Fling
{
    /** The real network: one UdpSocket. */
    class NETCORE_API UdpTransport final : public NetTransport
    {
    public:
        /** Null, and a text in t_OutError, when the socket cannot be opened. */
        static std::unique_ptr<UdpTransport> Open(const UdpSocketDesc& t_Desc, String& t_OutError);

        explicit UdpTransport(UdpSocket t_Socket);

        uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        bool Wait(std::chrono::nanoseconds t_Timeout) override;
        void Wake() override;
        NetEndpoint LocalEndpoint() const override;

    private:
        UdpSocket m_Socket;
    };
} // namespace Fling
