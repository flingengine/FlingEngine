#include "NetConnection.h"
#include "NetDriver.h"
#include "NetHost.h"

#include <algorithm>
#include <bit>

namespace Fling
{
    StringView ToString(const NetConnectionStatus t_Status)
    {
        switch (t_Status)
        {
        case NetConnectionStatus::Disconnected:
            return "Disconnected";
        case NetConnectionStatus::Resolving:
            return "Resolving";
        case NetConnectionStatus::Connecting:
            return "Connecting";
        case NetConnectionStatus::Connected:
            return "Connected";
        case NetConnectionStatus::Unstable:
            return "Unstable";
        }
        return "?";
    }

    StringView ToString(const NetDisconnectReason t_Reason)
    {
        switch (t_Reason)
        {
        case NetDisconnectReason::None:
            return "None";
        case NetDisconnectReason::LocalRequest:
            return "LocalRequest";
        case NetDisconnectReason::RemoteRequest:
            return "RemoteRequest";
        case NetDisconnectReason::HostNotFound:
            return "HostNotFound";
        case NetDisconnectReason::NoAnswer:
            return "NoAnswer";
        case NetDisconnectReason::TimedOut:
            return "TimedOut";
        case NetDisconnectReason::ServerFull:
            return "ServerFull";
        case NetDisconnectReason::VersionMismatch:
            return "VersionMismatch";
        case NetDisconnectReason::Kicked:
            return "Kicked";
        case NetDisconnectReason::BadData:
            return "BadData";
        }
        return "?";
    }

    NetConnection::~NetConnection() = default;

    bool NetConnection::IsOpen() const
    {
        return m_Status == NetConnectionStatus::Connected || m_Status == NetConnectionStatus::Unstable;
    }

    void NetConnection::Disconnect(const NetDisconnectReason t_Reason, const StringView t_Text)
    {
        if (m_Driver != nullptr)
        {
            const bool IsKick = t_Reason == NetDisconnectReason::Kicked;
            m_Driver->Disconnect(
                *this, IsKick ? NetDisconnectReason::Kicked : NetDisconnectReason::LocalRequest, t_Text);
        }
    }

    void NetConnection::ReportPacket(const PacketId t_Id, const bool t_Delivered)
    {
        const auto Found = std::ranges::lower_bound(m_Filled, t_Id, {}, &FilledPacket::Id);
        if (Found == m_Filled.end() || Found->Id != t_Id)
        {
            return;
        }
        // Taken out first, so that it is reported once, whatever the streams do
        const uint64 Streams = Found->Streams;
        m_Filled.erase(Found);
        for (uint64 Left = Streams; Left != 0; Left &= Left - 1)
        {
            NetStream& Stream = *m_Streams[static_cast<std::size_t>(std::countr_zero(Left))].Stream;
            if (t_Delivered)
            {
                Stream.OnDelivered(t_Id);
            }
            else
            {
                Stream.OnLost(t_Id);
            }
        }
    }

    void NetConnection::LoseAll()
    {
        while (!m_Filled.empty())
        {
            ReportPacket(m_Filled.front().Id, false);
        }
        for (const StreamSlot& Slot : m_Streams)
        {
            Slot.Stream->OnEnded();
        }
    }
} // namespace Fling
