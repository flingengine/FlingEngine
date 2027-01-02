#include "MathUtils.h"
#include "NetAcks.h"

#include <algorithm>
#include <limits>

namespace Fling
{
    namespace
    {
        constexpr int64 AckDelayStepNs = 10'000;
        constexpr int64 LowestPartNs = 5'000'000'000;
    } // namespace

    bool NetReceiveWindow::Has(const uint64 t_Sequence) const
    {
        const uint64 Slot = t_Sequence % Size;
        return (m_Bits[Slot / 64] >> (Slot % 64) & 1) != 0;
    }

    std::optional<uint64> NetReceiveWindow::Check(const uint32 t_Wire) const
    {
        const uint64 Sequence = ExpandSequence(t_Wire, m_Newest);
        if (Sequence == 0 || Sequence + Size <= m_Newest || (Sequence <= m_Newest && Has(Sequence)))
        {
            return std::nullopt;
        }
        return Sequence;
    }

    void NetReceiveWindow::Record(const uint64 t_Sequence, const int64 t_NowNs)
    {
        if (t_Sequence > m_Newest)
        {
            // The slots of the packets in between still have the bits of old ones
            const uint64 Steps = Math::Min<uint64>(t_Sequence - m_Newest, Size);
            for (uint64 Step = 0; Step < Steps; ++Step)
            {
                const uint64 Slot = (t_Sequence - Step) % Size;
                m_Bits[Slot / 64] &= ~(uint64{1} << (Slot % 64));
            }
            const uint64 Moved = t_Sequence - m_Newest;
            m_Recent = Moved < 64 ? m_Recent << Moved : 0;
            m_Recent |= m_Newest != 0 && Moved <= 64 ? uint64{1} << (Moved - 1) : 0;
            m_Newest = t_Sequence;
            m_NewestNs = t_NowNs;
        }
        else if (const uint64 Back = m_Newest - t_Sequence; Back >= 1 && Back <= 64)
        {
            m_Recent |= uint64{1} << (Back - 1);
        }
        const uint64 Slot = t_Sequence % Size;
        m_Bits[Slot / 64] |= uint64{1} << (Slot % 64);
        ++m_Unacked;
    }

    void NetReceiveWindow::FillAcks(NetPacketHeader& t_Out, const int64 t_NowNs) const
    {
        t_Out.Ack = static_cast<uint32>(m_Newest);
        t_Out.AckBits = m_Recent;
        const int64 Steps = Math::Max<int64>(t_NowNs - m_NewestNs, 0) / AckDelayStepNs;
        t_Out.AckDelay = static_cast<uint16>(Math::Min<int64>(Steps, NetPacketHeader::MaxAckDelay));
    }

    void NetSendWindow::Result::Clear()
    {
        Delivered.clear();
        Lost.clear();
        DeliveredCount = 0;
        LostCount = 0;
        DeliveredBytes = 0;
        RoundTripNs.reset();
    }

    void NetSendWindow::MakeRoom(Result& t_Out)
    {
        while (IsFull())
        {
            if (m_Packets.front().Now == State::Pending)
            {
                Lose(m_Packets.front(), t_Out);
            }
            m_Packets.pop_front();
            ++m_FirstSequence;
        }
    }

    uint64 NetSendWindow::Add(const PacketId t_Id, const std::size_t t_Bytes, const int64 t_NowNs)
    {
        m_Packets.push_back({t_Id, t_Bytes, t_NowNs, State::Pending});
        return NextSequence() - 1;
    }

    NetSendWindow::Packet* NetSendWindow::Find(const uint64 t_Sequence)
    {
        return t_Sequence >= m_FirstSequence && t_Sequence - m_FirstSequence < m_Packets.size()
                   ? &m_Packets[t_Sequence - m_FirstSequence]
                   : nullptr;
    }

    void NetSendWindow::Deliver(Packet& t_Packet, Result& t_Out)
    {
        t_Packet.Now = State::Delivered;
        ++t_Out.DeliveredCount;
        t_Out.DeliveredBytes += t_Packet.Bytes;
        if (t_Packet.Id != 0)
        {
            t_Out.Delivered.push_back(t_Packet.Id);
        }
    }

    void NetSendWindow::Lose(Packet& t_Packet, Result& t_Out)
    {
        t_Packet.Now = State::Lost;
        ++t_Out.LostCount;
        if (t_Packet.Id != 0)
        {
            t_Out.Lost.push_back(t_Packet.Id);
        }
    }

    bool NetSendWindow::ReadAcks(const NetPacketHeader& t_Header, const int64 t_NowNs, Result& t_Out)
    {
        const uint64 LastSent = NextSequence() - 1;
        const uint64 Ack = ExpandSequence(t_Header.Ack, LastSent);
        if (Ack > LastSent)
        {
            return false;
        }
        if (Ack == 0)
        {
            // Nothing has arrived there yet. Any other number that gives 0 is one that was never sent
            return t_Header.Ack == 0 && t_Header.AckBits == 0;
        }
        if (Ack <= 64 && (t_Header.AckBits >> (Ack - 1)) != 0)
        {
            return false;
        }

        if (Packet* Newest = Find(Ack); Newest != nullptr && Newest->Now == State::Pending)
        {
            Deliver(*Newest, t_Out);
            if (t_Header.AckDelay != NetPacketHeader::MaxAckDelay)
            {
                const int64 Held = t_Header.AckDelay * AckDelayStepNs;
                t_Out.RoundTripNs = Math::Max<int64>(t_NowNs - Newest->SentNs - Held, 0);
            }
        }
        // Most of the 64 are of packets that this side has forgotten, because it knew already
        const uint64 Known = Ack > m_FirstSequence ? Math::Min<uint64>(Ack - m_FirstSequence, 64) : 0;
        for (uint64 Bit = 0; Bit < Known; ++Bit)
        {
            Packet* Found = (t_Header.AckBits >> Bit & 1) != 0 ? Find(Ack - 1 - Bit) : nullptr;
            if (Found != nullptr && Found->Now == State::Pending)
            {
                Deliver(*Found, t_Out);
            }
        }

        uint32 NewerAcks = 0;
        for (auto Item = m_Packets.rbegin(); Item != m_Packets.rend(); ++Item)
        {
            if (Item->Now == State::Delivered)
            {
                ++NewerAcks;
            }
            else if (Item->Now == State::Pending && NewerAcks >= NewerAcksForLoss)
            {
                Lose(*Item, t_Out);
            }
        }
        while (!m_Packets.empty() && m_Packets.front().Now != State::Pending)
        {
            m_Packets.pop_front();
            ++m_FirstSequence;
        }
        return true;
    }

    uint32 NetSendWindow::PendingCount() const
    {
        return static_cast<uint32>(std::ranges::count(m_Packets, State::Pending, &Packet::Now));
    }

    void NetSendWindow::LoseAll(Result& t_Out)
    {
        for (Packet& Item : m_Packets)
        {
            if (Item.Now == State::Pending)
            {
                Lose(Item, t_Out);
            }
        }
        m_FirstSequence += m_Packets.size();
        m_Packets.clear();
    }

    void NetPing::Add(const int64 t_SampleNs, const int64 t_NowNs)
    {
        if (!m_HasSample)
        {
            m_HasSample = true;
            m_PingNs = t_SampleNs;
            m_LastSampleNs = t_SampleNs;
            m_LowestNs.fill(t_SampleNs);
            m_PartStartNs = t_NowNs;
            return;
        }
        m_PingNs += (t_SampleNs - m_PingNs) / 8;
        // Against the sample before, not against the average: a queue that fills slowly is not jitter. The send budget
        // would take it for some, and wait until the queue is long
        const int64 Step = t_SampleNs - m_LastSampleNs;
        m_LastSampleNs = t_SampleNs;
        m_JitterNs += ((Step < 0 ? -Step : Step) - m_JitterNs) / 4;

        for (; t_NowNs - m_PartStartNs >= LowestPartNs; m_PartStartNs += LowestPartNs)
        {
            m_LowestNs[2] = m_LowestNs[1];
            m_LowestNs[1] = m_LowestNs[0];
            m_LowestNs[0] = std::numeric_limits<int64>::max();
        }
        m_LowestNs[0] = Math::Min(m_LowestNs[0], t_SampleNs);
    }

    int64 NetPing::LowestNs() const
    {
        return Math::Min(m_LowestNs[0], m_LowestNs[1], m_LowestNs[2]);
    }
} // namespace Fling
