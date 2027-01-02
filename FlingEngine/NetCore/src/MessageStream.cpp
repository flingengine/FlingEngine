#include "MathUtils.h"
#include "MessageStream.h"
#include "NetPacket.h"
#include "PlatformTime.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr uint32 IdBits = 16;
        constexpr uint32 PieceBits = 6;
        constexpr uint32 SizeBits = 9;

        /** Empty messages need memory too. */
        constexpr uint64 MessageOverhead = 64;

        /** An unreliable message that waits for longer is not sent any more. */
        constexpr int64 MaxUnreliableAgeNs = 250'000'000;

        /** A longer time between two writes is one in which the stream had to wait for budget. */
        constexpr int64 MaxWriteStepNs = 250'000'000;
        static_assert(MessageStream::MaxPieces == 1u << PieceBits);
        static_assert(NetReceiveWindow::Size * MessageStream::MaxWaiting <= 1u << (IdBits - 1));
        static_assert(MessageStream::PieceBytes < 1u << SizeBits);

        constexpr uint64 AllPieces(const uint32 t_Count)
        {
            return t_Count >= 64 ? ~uint64{0} : (uint64{1} << t_Count) - 1;
        }
    } // namespace

    NetStreamDesc
    MessageStream::Describe(String t_Name, std::vector<NetChannelMode> t_Channels, const NetStreamBudget t_Budget)
    {
        NetStreamDesc Desc;
        Desc.Name = std::move(t_Name);
        Desc.Budget = t_Budget;
        Desc.Schema = t_Channels.size();
        for (const NetChannelMode Mode : t_Channels)
        {
            Desc.Schema = Desc.Schema * 31 + static_cast<uint64>(Mode) + 1;
        }
        // With too many channels there is no Create, and NetDriver::Create fails
        if (!t_Channels.empty() && t_Channels.size() <= MaxChannels)
        {
            Desc.Create = [Channels = std::move(t_Channels)](bool)
            {
                return std::make_unique<MessageStream>(Channels);
            };
        }
        return Desc;
    }

    MessageStream::MessageStream(std::vector<NetChannelMode> t_Channels)
    {
        for (const NetChannelMode Mode : t_Channels)
        {
            m_Channels.emplace_back().Mode = Mode;
        }
        m_ChannelBits = m_Channels.empty() ? 0 : static_cast<uint32>(std::bit_width(m_Channels.size() - 1));
    }

    bool MessageStream::IncomingMessage::IsComplete() const
    {
        return PieceCount != 0 && Received == AllPieces(PieceCount);
    }

    uint32 MessageStream::PieceCount(const std::size_t t_Bytes)
    {
        return Math::Max<uint32>(1, static_cast<uint32>((t_Bytes + PieceBytes - 1) / PieceBytes));
    }

    bool MessageStream::Send(const uint32 t_Channel, const std::span<const uint8> t_Bytes)
    {
        if (m_HasEnded || t_Channel >= m_Channels.size() || t_Bytes.size() > MaxMessageBytes)
        {
            return false;
        }
        Channel& Item = m_Channels[t_Channel];
        const uint32 Pieces = PieceCount(t_Bytes.size());
        const uint32 Bytes = Pieces * PieceBytes;
        const auto IsFull = [&Item, Bytes]()
        {
            return Item.Outgoing.size() >= MaxWaiting || Item.OutgoingBytes + Bytes > MaxWaitingBytes;
        };
        if (Item.Mode == NetChannelMode::Unreliable)
        {
            // Old ones are worth less than this one
            while (IsFull())
            {
                DropOldest(Item);
            }
        }
        else if (IsFull())
        {
            Item.IsStuck = true;
            return false;
        }
        OutgoingMessage Message;
        Message.Bytes.assign(t_Bytes.begin(), t_Bytes.end());
        Message.Pieces.resize(Pieces);
        Message.SinceNs = PlatformTime::NowNanoseconds();
        Item.Outgoing.push_back(std::move(Message));
        Item.OutgoingBytes += Bytes;
        return true;
    }

    bool MessageStream::DropOldest(Channel& t_Channel)
    {
        // Not the one that is partly sent: what has gone would be for nothing, and a large message would never arrive.
        // The ones behind it have no number on the wire yet
        const std::size_t Place =
            t_Channel.Outgoing.empty() || t_Channel.Outgoing.front().Pieces.front().IsNew() ? 0 : 1;
        if (Place >= t_Channel.Outgoing.size())
        {
            return false;
        }
        const auto Oldest = t_Channel.Outgoing.begin() + static_cast<std::ptrdiff_t>(Place);
        t_Channel.OutgoingBytes -= static_cast<uint32>(Oldest->Pieces.size()) * PieceBytes;
        t_Channel.Outgoing.erase(Oldest);
        return true;
    }

    bool MessageStream::Poll(NetMessage& t_Out)
    {
        if (m_Arrived.empty())
        {
            return false;
        }
        t_Out = std::move(m_Arrived.front());
        m_ArrivedBytes -= t_Out.Bytes.size() + MessageOverhead;
        m_Arrived.pop_front();
        return true;
    }

    uint32 MessageStream::WaitingCount(const uint32 t_Channel) const
    {
        const bool IsReliable =
            t_Channel < m_Channels.size() && m_Channels[t_Channel].Mode != NetChannelMode::Unreliable;
        return IsReliable ? static_cast<uint32>(m_Channels[t_Channel].Outgoing.size()) : 0;
    }

    bool MessageStream::WritePiece(BitWriter& t_Out,
                                   const uint32 t_Channel,
                                   const uint64 t_Id,
                                   const OutgoingMessage& t_Message,
                                   const uint32 t_Piece)
    {
        const uint32 Count = static_cast<uint32>(t_Message.Pieces.size());
        const std::size_t Start = std::size_t{t_Piece} * PieceBytes;
        const std::size_t Size = Math::Min<std::size_t>(t_Message.Bytes.size() - Start, PieceBytes);
        const uint32 HeaderBits =
            m_ChannelBits + IdBits + 1 + (Count > 1 ? 2 * PieceBits : 0) + (t_Piece + 1 == Count ? SizeBits : 0);
        if (HeaderBits + Size * 8 > t_Out.BitsLeft())
        {
            return false;
        }
        t_Out.Bits(t_Channel, m_ChannelBits);
        t_Out.Bits(t_Id, IdBits);
        t_Out.Bits(Count > 1 ? 1 : 0, 1);
        if (Count > 1)
        {
            t_Out.Bits(Count - 1, PieceBits);
            t_Out.Bits(t_Piece, PieceBits);
        }
        if (t_Piece + 1 == Count)
        {
            t_Out.Bits(Size, SizeBits);
        }
        t_Out.Bytes(std::span(t_Message.Bytes).subspan(Start, Size));
        return true;
    }

    StreamWriteResult MessageStream::Write(BitWriter& t_Out, const NetWriteInfo& t_Info)
    {
        const int64 ResendNs = NetPiece::ResendNs(t_Info.PingNs, t_Info.HeartbeatNs);
        const int64 StepNs = Math::Min(t_Info.NowNs - m_LastWriteNs, MaxWriteStepNs);
        m_LastWriteNs = t_Info.NowNs;
        std::vector<SentPiece> Sent;
        bool HasMore = false;
        for (uint32 Index = 0; Index < m_Channels.size(); ++Index)
        {
            Channel& Item = m_Channels[Index];
            const bool IsReliable = Item.Mode != NetChannelMode::Unreliable;
            Item.StuckNs = Item.IsStuck ? Item.StuckNs + StepNs : 0;
            if (t_Info.TimeoutNs != 0 && Item.StuckNs >= t_Info.TimeoutNs)
            {
                return StreamWriteResult::Failed;
            }

            if (!IsReliable)
            {
                // With the step, because after a hitch this can be the first chance to send it
                const auto IsOld = [&Item, &t_Info](const std::size_t t_Place)
                {
                    return t_Place < Item.Outgoing.size() &&
                           t_Info.NowNs - Item.Outgoing[t_Place].SinceNs > MaxUnreliableAgeNs + t_Info.StepNs;
                };
                while (IsOld(!Item.Outgoing.empty() && !Item.Outgoing.front().Pieces.front().IsNew() ? 1 : 0))
                {
                    DropOldest(Item);
                }
            }
            for (std::size_t Place = 0; Place < Item.Outgoing.size() && !HasMore; ++Place)
            {
                OutgoingMessage& Message = Item.Outgoing[Place];
                for (uint32 Piece = 0; Piece < Message.Pieces.size(); ++Piece)
                {
                    // One of an unreliable channel goes once, also when the rest of its message has to wait
                    const NetPiece& State = Message.Pieces[Piece];
                    if (IsReliable ? !State.IsDue(t_Info.NowNs, ResendNs) : !State.IsNew())
                    {
                        continue;
                    }
                    const std::size_t BitsBefore = t_Out.BitCount();
                    if (!WritePiece(t_Out, Index, Item.FirstId + Place, Message, Piece))
                    {
                        HasMore = true;
                        break;
                    }
                    m_ResentBits += State.WasSent() ? t_Out.BitCount() - BitsBefore : 0;
                    Message.Pieces[Piece].OnSent(t_Info.Packet, t_Info.NowNs);
                    if (IsReliable)
                    {
                        Sent.push_back({Index, Item.FirstId + Place, Piece});
                    }
                }
            }
            while (!IsReliable && !Item.Outgoing.empty() && !Item.Outgoing.front().Pieces.back().IsNew())
            {
                Item.OutgoingBytes -= static_cast<uint32>(Item.Outgoing.front().Pieces.size()) * PieceBytes;
                Item.Outgoing.pop_front();
                ++Item.FirstId;
            }
            if (HasMore)
            {
                break;
            }
        }
        if (!Sent.empty())
        {
            m_Sent.emplace(t_Info.Packet, std::move(Sent));
        }
        return HasMore ? StreamWriteResult::HasMore
                       : (t_Out.BitCount() > 0 ? StreamWriteResult::Done : StreamWriteResult::NoData);
    }

    void MessageStream::OnDelivered(const PacketId t_Packet)
    {
        const auto Found = m_Sent.find(t_Packet);
        if (Found == m_Sent.end())
        {
            return;
        }
        for (const SentPiece& Sent : Found->second)
        {
            Channel& Item = m_Channels[Sent.Channel];
            if (Sent.Id < Item.FirstId)
            {
                continue;
            }
            OutgoingMessage& Message = Item.Outgoing[Sent.Id - Item.FirstId];
            NetPiece& Piece = Message.Pieces[Sent.Piece];
            if (!Piece.IsDelivered())
            {
                Piece.OnDelivered();
                ++Message.DeliveredPieces;
                Item.IsStuck = false;
                Item.StuckNs = 0;
            }
            while (!Item.Outgoing.empty() &&
                   Item.Outgoing.front().DeliveredPieces == Item.Outgoing.front().Pieces.size())
            {
                Item.OutgoingBytes -= static_cast<uint32>(Item.Outgoing.front().Pieces.size()) * PieceBytes;
                Item.Outgoing.pop_front();
                ++Item.FirstId;
            }
        }
        m_Sent.erase(Found);
    }

    void MessageStream::OnLost(const PacketId t_Packet)
    {
        const auto Found = m_Sent.find(t_Packet);
        if (Found == m_Sent.end())
        {
            return;
        }
        for (const SentPiece& Sent : Found->second)
        {
            Channel& Item = m_Channels[Sent.Channel];
            if (Sent.Id >= Item.FirstId)
            {
                Item.Outgoing[Sent.Id - Item.FirstId].Pieces[Sent.Piece].OnLost(t_Packet);
            }
        }
        m_Sent.erase(Found);
    }

    bool MessageStream::Read(BitReader& t_In, const uint64 t_Sequence)
    {
        while (t_In.BitsLeft() > 0)
        {
            if (!ReadPiece(t_In, t_Sequence) || m_ArrivedBytes > MaxUnreadBytes)
            {
                return false;
            }
        }
        return !t_In.HasFailed();
    }

    bool MessageStream::ReadPiece(BitReader& t_In, const uint64 t_Sequence)
    {
        const uint32 Index = static_cast<uint32>(t_In.Bits(m_ChannelBits));
        const uint16 WireId = static_cast<uint16>(t_In.Bits(IdBits));
        uint32 Count = 1;
        uint32 Piece = 0;
        const bool IsSplit = t_In.Bits(1) != 0;
        if (IsSplit)
        {
            Count = static_cast<uint32>(t_In.Bits(PieceBits)) + 1;
            Piece = static_cast<uint32>(t_In.Bits(PieceBits));
        }
        const bool IsLast = Piece + 1 == Count;
        const uint32 Size = IsLast ? static_cast<uint32>(t_In.Bits(SizeBits)) : PieceBytes;
        // A split message has more than one piece, and none of them is empty
        if (t_In.HasFailed() || Index >= m_Channels.size() || Piece >= Count || Size > PieceBytes ||
            (IsSplit && (Count == 1 || Size == 0)))
        {
            return false;
        }
        std::array<uint8, PieceBytes> Memory;
        const std::span<uint8> Bytes = std::span(Memory).first(Size);
        t_In.Bytes(Bytes);
        if (t_In.HasFailed())
        {
            return false;
        }

        Channel& Item = m_Channels[Index];
        if (Item.Mode == NetChannelMode::Unreliable)
        {
            ReadUnreliable(Index, WireId, Count, Piece, Bytes, t_Sequence);
            return true;
        }
        const uint64 Id = ExpandSequence(WireId, Item.NextId);
        if (Id == 0)
        {
            return false;
        }
        if (Id < Item.NextId)
        {
            // Here already
            return true;
        }

        const uint64 Place = Id - Item.NextId;
        if (Place >= MaxWaiting)
        {
            return false;
        }
        if (Place >= Item.Incoming.size())
        {
            Item.Incoming.resize(Place + 1);
        }
        IncomingMessage& Message = Item.Incoming[Place];
        if (Message.IsGiven)
        {
            return true;
        }
        if (Message.PieceCount == 0)
        {
            if (Item.IncomingBytes + Count * PieceBytes > MaxWaitingBytes)
            {
                return false;
            }
            Item.IncomingBytes += Count * PieceBytes;
        }
        if (!TakePiece(Message, Count, Piece, Bytes))
        {
            return false;
        }
        if (Item.Mode == NetChannelMode::ReliableUnordered && Message.IsComplete())
        {
            Give(Index, Message);
        }
        while (!Item.Incoming.empty() && Item.Incoming.front().IsComplete())
        {
            IncomingMessage& First = Item.Incoming.front();
            if (!First.IsGiven)
            {
                Give(Index, First);
            }
            Item.IncomingBytes -= First.PieceCount * PieceBytes;
            Item.Incoming.pop_front();
            ++Item.NextId;
        }
        return true;
    }

    void MessageStream::ReadUnreliable(const uint32 t_Channel,
                                       const uint16 t_Id,
                                       const uint32 t_Count,
                                       const uint32 t_Piece,
                                       const std::span<const uint8> t_Bytes,
                                       const uint64 t_Sequence)
    {
        // Each piece goes once, in order. So a newer packet never has an older message, and the id can only have gone
        // up, by any amount: many can be lost in one long silence. An older packet is of use for the current one only
        Channel& Item = m_Channels[t_Channel];
        const uint64 Last = Item.NextId - 1;
        const uint64 Id = Last + static_cast<uint16>(t_Id - static_cast<uint16>(Last));
        const bool IsCurrent = Id == Item.NextId && !Item.Incoming.empty();
        if (Id == Last || (t_Sequence < Item.NewestSequence && !IsCurrent))
        {
            return;
        }
        Item.NewestSequence = Math::Max(Item.NewestSequence, t_Sequence);
        if (!IsCurrent)
        {
            Item.Incoming.clear();
            Item.Incoming.emplace_back();
            Item.NextId = Id;
        }
        IncomingMessage& Message = Item.Incoming.front();
        if (!TakePiece(Message, t_Count, t_Piece, t_Bytes))
        {
            return;
        }
        if (Message.IsComplete())
        {
            Give(t_Channel, Message);
            Item.Incoming.clear();
            ++Item.NextId;
        }
    }

    bool MessageStream::TakePiece(IncomingMessage& t_Message,
                                  const uint32 t_Count,
                                  const uint32 t_Piece,
                                  const std::span<const uint8> t_Bytes)
    {
        if (t_Message.PieceCount != 0 && t_Message.PieceCount != t_Count)
        {
            return false;
        }
        t_Message.PieceCount = t_Count;
        if ((t_Message.Received >> t_Piece & 1) != 0)
        {
            return true;
        }
        t_Message.Received |= uint64{1} << t_Piece;
        const std::size_t Start = std::size_t{t_Piece} * PieceBytes;
        // At most MaxMessageBytes, and the caller has counted it. Only the last piece sets the end
        if (t_Message.Bytes.size() < Start + t_Bytes.size())
        {
            t_Message.Bytes.resize(Start + t_Bytes.size());
        }
        // Not std::ranges::copy, which GCC makes a loop over single bytes
        std::copy(t_Bytes.begin(), t_Bytes.end(), t_Message.Bytes.begin() + static_cast<std::ptrdiff_t>(Start));
        return true;
    }

    void MessageStream::Give(const uint32 t_Channel, IncomingMessage& t_Message)
    {
        t_Message.IsGiven = true;
        m_ArrivedBytes += t_Message.Bytes.size() + MessageOverhead;
        m_Arrived.push_back({t_Channel, std::move(t_Message.Bytes)});
    }
} // namespace Fling
