#pragma once

#include "FlingIntegers.h"
#include "NetAcks.h"

namespace Fling
{
    /**
     * What the sender knows of one piece of reliable data: whether it must go into the next packet. MessageStream and
     * BulkStream have one for each piece.
     */
    class NetPiece
    {
    public:
        /** An ack can wait at the other side for as long as the time between two heartbeats. */
        static constexpr int64 AckWaitNs = 100'000'000;

        /** When the round trip is not known yet. */
        static constexpr int64 UnknownPingNs = 120'000'000;

        /** How long to wait for an ack before the piece goes again. Most losses are reported much earlier. */
        static constexpr int64 ResendNs(const int64 t_PingNs)
        {
            const int64 Ping = t_PingNs > 0 ? t_PingNs : UnknownPingNs;
            return Ping + Ping / 4 + AckWaitNs;
        }

        bool IsDelivered() const { return m_IsDelivered; }

        bool IsDue(const int64 t_NowNs, const int64 t_ResendNs) const
        {
            return !m_IsDelivered && (m_Packet == 0 || t_NowNs - m_SentNs >= t_ResendNs);
        }

        void OnSent(const PacketId t_Packet, const int64 t_NowNs)
        {
            m_Packet = t_Packet;
            m_SentNs = t_NowNs;
        }

        /** In any of the packets that had it. */
        void OnDelivered() { m_IsDelivered = true; }

        /** It goes again at once, except when a later packet has it too. */
        void OnLost(const PacketId t_Packet)
        {
            if (m_Packet == t_Packet)
            {
                m_Packet = 0;
            }
        }

    private:
        /** The newest packet that has it. 0: it must be sent. */
        PacketId m_Packet = 0;
        int64 m_SentNs = 0;
        bool m_IsDelivered = false;
    };
} // namespace Fling
