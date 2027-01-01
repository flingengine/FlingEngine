#include "MathUtils.h"
#include "NetSendBudget.h"

namespace Fling
{
    namespace
    {
        constexpr int64 NsPerMs = 1'000'000;
        constexpr int64 NsPerSecond = 1'000'000'000;

        /** The rate changes at most once in this time, or in one round trip when that is longer. */
        constexpr int64 MinPeriodNs = 100 * NsPerMs;

        /** To grow, this many packets must have arrived. */
        constexpr uint32 MinPackets = 4;

        /**
         * Losses above this are more than what a bad radio link has all the time. Of few packets, 10% says nothing:
         * with 5% loss, 2 of 10 are often lost. So this needs many.
         */
        constexpr uint32 MaxLossPercent = 10;
        constexpr uint32 LossPackets = 100;

        /** A link that is much too small must be seen sooner. Chance alone does not lose so many of 20. */
        constexpr uint32 BadLossPercent = 30;
        constexpr uint32 BadLossPackets = 20;

        /** A round trip that is twice the lowest and this much longer, and more than jitter explains, means a queue. */
        constexpr int64 QueueNs = 50 * NsPerMs;
    } // namespace

    NetSendBudget::NetSendBudget(const NetSettings& t_Settings, const int64 t_NowNs)
        : m_Min(t_Settings.MinBytesPerSecond),
          m_Start(t_Settings.StartBytesPerSecond),
          m_Max(t_Settings.MaxBytesPerSecond),
          m_Rate(t_Settings.StartBytesPerSecond),
          m_EarnedUntilNs(t_NowNs),
          m_PeriodStartNs(t_NowNs)
    {
    }

    int64 NetSendBudget::Earn(const int64 t_NowNs)
    {
        // After a long stop there is not more than a second to earn, which is more than can be saved up
        m_EarnedUntilNs = Math::Max(m_EarnedUntilNs, t_NowNs - NsPerSecond);
        const int64 Bytes = (t_NowNs - m_EarnedUntilNs) * m_Rate / NsPerSecond;
        if (Bytes <= 0)
        {
            return 0;
        }
        // The part of a byte that is left stays for the next call
        m_EarnedUntilNs += Bytes * NsPerSecond / m_Rate;
        return Bytes;
    }

    int64 NetSendBudget::BurstBytes() const
    {
        return Math::Max<int64>(m_Rate / 4, 4 * (MaxPacketBytes + HeaderBytes));
    }

    void NetSendBudget::OnAcks(const NetSendWindow::Result& t_Acks, const NetPing& t_Ping, const int64 t_NowNs)
    {
        m_Delivered += t_Acks.DeliveredCount;
        m_Known += t_Acks.DeliveredCount + t_Acks.LostCount;
        m_Lost += t_Acks.LostCount;
        const int64 Period = t_NowNs - m_PeriodStartNs;
        if (Period < Math::Max(MinPeriodNs, t_Ping.PingNs()))
        {
            return;
        }

        const bool IsBad = m_Known >= BadLossPackets && m_Lost * 100 > m_Known * BadLossPercent;
        const bool IsLossy = IsBad || (m_Known >= LossPackets && m_Lost * 100 > m_Known * MaxLossPercent);
        // So many packets are not enough to send less, but they are enough to not send more
        if (m_Known >= BadLossPackets)
        {
            m_IsHeld = m_Lost * 100 > m_Known * MaxLossPercent;
        }
        const int64 Queue = t_Ping.PingNs() - t_Ping.LowestNs();
        const bool HasQueue = Queue > t_Ping.LowestNs() && Queue > QueueNs + 2 * t_Ping.JitterNs();
        // A rate that is not used says nothing about a higher one
        const double Allowed = static_cast<double>(m_Rate) * static_cast<double>(Period) / NsPerSecond;
        if (IsLossy || HasQueue)
        {
            m_Rate = Math::Max(m_Min, m_Rate - m_Rate / 3);
        }
        else if (m_Delivered < MinPackets)
        {
            // Not enough to say anything yet
            return;
        }
        else if (!m_IsHeld && static_cast<double>(m_SentBytes) * 2 >= Allowed)
        {
            m_Rate = m_Max - m_Rate < MaxPacketBytes ? m_Max : m_Rate + MaxPacketBytes;
        }
        m_PeriodStartNs = t_NowNs;
        m_SentBytes = 0;
        m_Delivered = 0;
        if (IsLossy || HasQueue || m_Known >= LossPackets)
        {
            m_Known = 0;
            m_Lost = 0;
        }
    }

    void NetSendBudget::Reset()
    {
        m_Rate = Math::Min(m_Rate, m_Start);
    }
} // namespace Fling
