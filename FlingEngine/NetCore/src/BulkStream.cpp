#include "BulkStream.h"
#include "MathUtils.h"
#include "NetPacket.h"

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr uint32 IdBits = 16;

        /** Empty payloads need memory too. */
        constexpr uint64 PayloadOverhead = 64;

        /**
         * More than one NetDriver::Receive can bring: the 256 packets that wait at most, when the game was busy for a
         * while. The game cannot take anything in between.
         */
        constexpr uint64 OneReceiveBytes = 512 * 1024;
    } // namespace

    NetStreamDesc BulkStream::Describe(String t_Name, const BulkDirection t_Direction, const uint32 t_MaxBytes)
    {
        NetStreamDesc Desc;
        Desc.Name = std::move(t_Name);
        Desc.Schema = uint64{t_MaxBytes} << 8 | static_cast<uint64>(t_Direction);
        Desc.Budget = NetStreamBudget::Spare;
        // With a limit that is too large there is no Create, and NetDriver::Create fails
        if (t_MaxBytes <= LargestMaxBytes)
        {
            Desc.Create = [t_Direction, t_MaxBytes](const bool t_IsIncoming)
            {
                const BulkDirection FromHere = t_IsIncoming ? BulkDirection::ToClient : BulkDirection::ToServer;
                const bool IsBoth = t_Direction == BulkDirection::Both;
                return std::make_unique<BulkStream>(
                    t_MaxBytes, IsBoth || t_Direction == FromHere, IsBoth || t_Direction != FromHere);
            };
        }
        return Desc;
    }

    BulkStream::BulkStream(const uint32 t_MaxBytes, const bool t_MaySend, const bool t_MayReceive)
        : m_MaxBytes(t_MaxBytes),
          m_MaySend(t_MaySend),
          m_MayReceive(t_MayReceive),
          m_SizeBits(static_cast<uint32>(std::bit_width(t_MaxBytes)))
    {
    }

    uint32 BulkStream::BlockCount(const uint32 t_Bytes)
    {
        return Math::Max<uint32>(1, (t_Bytes + BlockBytes - 1) / BlockBytes);
    }

    uint32 BulkStream::BlockSize(const uint32 t_Bytes, const uint32 t_Block)
    {
        return Math::Min(t_Bytes - t_Block * BlockBytes, BlockBytes);
    }

    bool BulkStream::Send(std::vector<uint8> t_Bytes)
    {
        if (m_HasEnded || !m_MaySend || t_Bytes.size() > m_MaxBytes)
        {
            return false;
        }
        m_Outgoing.push_back(std::move(t_Bytes));
        return true;
    }

    bool BulkStream::Poll(std::vector<uint8>& t_Out)
    {
        if (m_Arrived.empty())
        {
            return false;
        }
        t_Out = std::move(m_Arrived.front());
        m_ArrivedBytes -= t_Out.size() + PayloadOverhead;
        m_Arrived.pop_front();
        return true;
    }

    uint32 BulkStream::ReceivedBytes() const
    {
        return m_HasIncoming ? Math::Min(m_IncomingStart * BlockBytes, m_IncomingSize) : 0;
    }

    StreamWriteResult BulkStream::Write(BitWriter& t_Out, const NetWriteInfo& t_Info)
    {
        if (m_Outgoing.empty())
        {
            return StreamWriteResult::NoData;
        }
        const std::vector<uint8>& Payload = m_Outgoing.front();
        const uint32 Size = static_cast<uint32>(Payload.size());
        const uint32 Count = BlockCount(Size);
        m_Window.resize(Math::Min(Count - m_WindowStart, WindowBlocks));

        const int64 ResendNs = NetPiece::ResendNs(t_Info.PingNs, t_Info.HeartbeatNs);
        const uint32 IndexBits = static_cast<uint32>(std::bit_width(Count - 1));
        std::vector<SentBlock> Sent;
        bool HasMore = false;
        for (uint32 Place = 0; Place < m_Window.size(); ++Place)
        {
            if (!m_Window[Place].IsDue(t_Info.NowNs, ResendNs))
            {
                continue;
            }
            const uint32 Block = m_WindowStart + Place;
            const uint32 Bytes = BlockSize(Size, Block);
            if (IdBits + m_SizeBits + IndexBits + Bytes * 8 > t_Out.BitsLeft())
            {
                HasMore = true;
                break;
            }
            t_Out.Bits(m_OutgoingId, IdBits);
            t_Out.Bits(Size, m_SizeBits);
            t_Out.Bits(Block, IndexBits);
            t_Out.Bytes(std::span(Payload).subspan(std::size_t{Block} * BlockBytes, Bytes));
            m_ResentBits += m_Window[Place].WasSent() ? IdBits + m_SizeBits + IndexBits + Bytes * 8 : 0;
            m_Window[Place].OnSent(t_Info.Packet, t_Info.NowNs);
            Sent.push_back({m_OutgoingId, Block});
        }
        if (!Sent.empty())
        {
            m_Sent.emplace(t_Info.Packet, std::move(Sent));
        }
        return HasMore ? StreamWriteResult::HasMore
                       : (t_Out.BitCount() > 0 ? StreamWriteResult::Done : StreamWriteResult::NoData);
    }

    NetPiece* BulkStream::FindPiece(const SentBlock& t_Sent)
    {
        const bool IsInWindow = t_Sent.Payload == m_OutgoingId && t_Sent.Block >= m_WindowStart &&
                                t_Sent.Block - m_WindowStart < m_Window.size();
        return IsInWindow ? &m_Window[t_Sent.Block - m_WindowStart] : nullptr;
    }

    void BulkStream::OnDelivered(const PacketId t_Packet)
    {
        const auto Found = m_Sent.find(t_Packet);
        if (Found == m_Sent.end())
        {
            return;
        }
        for (const SentBlock& Sent : Found->second)
        {
            if (NetPiece* Piece = FindPiece(Sent); Piece != nullptr)
            {
                Piece->OnDelivered();
            }
        }
        m_Sent.erase(Found);
        while (!m_Window.empty() && m_Window.front().IsDelivered())
        {
            m_Window.pop_front();
            ++m_WindowStart;
        }
        if (!m_Outgoing.empty() && m_WindowStart == BlockCount(static_cast<uint32>(m_Outgoing.front().size())))
        {
            m_Outgoing.pop_front();
            ++m_OutgoingId;
            m_WindowStart = 0;
        }
    }

    void BulkStream::OnLost(const PacketId t_Packet)
    {
        const auto Found = m_Sent.find(t_Packet);
        if (Found == m_Sent.end())
        {
            return;
        }
        for (const SentBlock& Sent : Found->second)
        {
            if (NetPiece* Piece = FindPiece(Sent); Piece != nullptr)
            {
                Piece->OnLost(t_Packet);
            }
        }
        m_Sent.erase(Found);
    }

    bool BulkStream::Read(BitReader& t_In, uint64)
    {
        if (!m_MayReceive)
        {
            return false;
        }
        while (t_In.BitsLeft() > 0)
        {
            const uint64 Id = ExpandSequence(static_cast<uint16>(t_In.Bits(IdBits)), m_IncomingId);
            const uint32 Size = static_cast<uint32>(t_In.Bits(m_SizeBits));
            if (t_In.HasFailed() || Id == 0 || Id > m_IncomingId || Size > m_MaxBytes)
            {
                return false;
            }
            const uint32 Count = BlockCount(Size);
            const uint32 Block = static_cast<uint32>(t_In.Bits(static_cast<uint32>(std::bit_width(Count - 1))));
            if (t_In.HasFailed() || Block >= Count)
            {
                return false;
            }
            std::array<uint8, BlockBytes> Memory;
            const std::span<uint8> Bytes = std::span(Memory).first(BlockSize(Size, Block));
            t_In.Bytes(Bytes);
            if (t_In.HasFailed())
            {
                return false;
            }
            if (Id < m_IncomingId)
            {
                // All of that payload is here
                continue;
            }

            if (!m_HasIncoming)
            {
                // The ones before it must have been taken
                if (m_ArrivedBytes > m_MaxBytes + OneReceiveBytes)
                {
                    return false;
                }
                m_HasIncoming = true;
                m_IncomingSize = Size;
            }
            if (Size != m_IncomingSize || (Block >= m_IncomingStart && Block - m_IncomingStart >= WindowBlocks))
            {
                return false;
            }
            if (Block < m_IncomingStart)
            {
                continue;
            }
            const uint32 Place = Block - m_IncomingStart;
            if (Place >= m_Received.size())
            {
                m_Received.resize(Place + 1, false);
            }
            if (m_Received[Place])
            {
                continue;
            }
            m_Received[Place] = true;
            // Memory for the blocks up to this one only. The size in the packet alone allocates nothing
            const std::size_t Start = std::size_t{Block} * BlockBytes;
            if (m_IncomingBytes.size() < Start + Bytes.size())
            {
                m_IncomingBytes.resize(Start + Bytes.size());
            }
            // Not std::ranges::copy, which GCC makes a loop over single bytes
            std::copy(Bytes.begin(), Bytes.end(), m_IncomingBytes.begin() + static_cast<std::ptrdiff_t>(Start));
            while (!m_Received.empty() && m_Received.front())
            {
                m_Received.pop_front();
                ++m_IncomingStart;
            }
            if (m_IncomingStart == Count)
            {
                m_ArrivedBytes += m_IncomingBytes.size() + PayloadOverhead;
                m_Arrived.push_back(std::move(m_IncomingBytes));
                m_IncomingBytes = {};
                m_HasIncoming = false;
                m_IncomingStart = 0;
                ++m_IncomingId;
            }
        }
        return !t_In.HasFailed();
    }
} // namespace Fling
