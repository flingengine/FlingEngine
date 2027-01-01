#pragma once

#include "FlingIntegers.h"
#include "NetAcks.h"
#include "NetCoreAPI.h"
#include "NetSettings.h"

namespace Fling
{
    /**
     * How many bytes per second one connection may send. The rate grows slowly while packets arrive, and drops by a
     * third when too many are lost, or when the round trip gets much longer, because then a queue fills on the way.
     * The loss is judged over many packets, so that bad luck with a few of them does not count.
     */
    class NETCORE_API NetSendBudget
    {
    public:
        /** What the IPv4 and UDP headers add to each packet. */
        static constexpr uint32 HeaderBytes = 28;

        NetSendBudget(const NetSettings& t_Settings, int64 t_NowNs);

        /** The bytes for the time since the last call. */
        int64 Earn(int64 t_NowNs);

        /** More than this is not saved up. */
        int64 BurstBytes() const;

        void OnSent(uint32 t_Bytes) { m_SentBytes += t_Bytes; }

        /** Changes the rate, at most once per round trip. Call it after the acks of a packet were read. */
        void OnAcks(const NetSendWindow::Result& t_Acks, const NetPing& t_Ping, int64 t_NowNs);

        /** Nothing came through for a while: not faster than at the start. */
        void Reset();

        uint32 BytesPerSecond() const { return m_Rate; }

    private:
        uint32 m_Min;
        uint32 m_Start;
        uint32 m_Max;
        uint32 m_Rate;
        int64 m_EarnedUntilNs;

        /** Since the last change. */
        int64 m_PeriodStartNs;
        uint64 m_SentBytes = 0;
        uint32 m_Delivered = 0;

        /** What became of the last packets, for the loss. This runs on over more than one change. */
        uint32 m_Known = 0;
        uint32 m_Lost = 0;
        /** The last packets lost too much, so the rate does not grow. */
        bool m_IsHeld = false;
    };
} // namespace Fling
