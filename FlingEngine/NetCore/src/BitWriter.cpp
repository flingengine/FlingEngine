#include "BitWriter.h"
#include "MathUtils.h"

namespace Fling
{
    BitWriter::BitWriter(const std::span<uint8> t_Buffer) : m_Buffer(t_Buffer)
    {
    }

    void BitWriter::Bits(uint64 t_Value, uint32 t_Count)
    {
        if (t_Count > 64 || t_Count > BitsLeft())
        {
            m_Overflowed = true;
            return;
        }
        while (t_Count > 0)
        {
            const uint32 Used = static_cast<uint32>(m_Position % 8);
            const uint32 Taken = Math::Min(8 - Used, t_Count);
            const uint8 Piece = static_cast<uint8>((t_Value & ((1u << Taken) - 1)) << Used);
            uint8& Byte = m_Buffer[m_Position / 8];
            // The first bits of a byte also clear the rest of it
            Byte = Used == 0 ? Piece : static_cast<uint8>(Byte | Piece);
            t_Value >>= Taken;
            t_Count -= Taken;
            m_Position += Taken;
        }
    }

    void BitWriter::Bytes(const std::span<const uint8> t_Bytes)
    {
        if (t_Bytes.size() > BitsLeft() / 8)
        {
            m_Overflowed = true;
            return;
        }
        for (const uint8 Byte : t_Bytes)
        {
            Bits(Byte, 8);
        }
    }

    void BitWriter::Append(const BitWriter& t_Other)
    {
        if (t_Other.HasOverflowed() || t_Other.BitCount() > BitsLeft())
        {
            m_Overflowed = true;
            return;
        }
        const std::size_t WholeBytes = t_Other.BitCount() / 8;
        Bytes(t_Other.m_Buffer.first(WholeBytes));
        if (const uint32 Rest = static_cast<uint32>(t_Other.BitCount() % 8); Rest != 0)
        {
            Bits(t_Other.m_Buffer[WholeBytes], Rest);
        }
    }

    void BitWriter::Rewind(const std::size_t t_BitCount)
    {
        if (t_BitCount > m_Position)
        {
            m_Overflowed = true;
            return;
        }
        m_Position = t_BitCount;
        m_Overflowed = false;
        if (m_Position % 8 != 0)
        {
            uint8& Byte = m_Buffer[m_Position / 8];
            Byte = static_cast<uint8>(Byte & ((1u << (m_Position % 8)) - 1));
        }
    }
} // namespace Fling
