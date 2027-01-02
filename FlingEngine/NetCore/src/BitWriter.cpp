#include "BitWriter.h"
#include "MathUtils.h"

#include <bit>
#include <cstring>

namespace Fling
{
    // Bytes moves words of 8 bytes, and the lowest bit is the first
    static_assert(std::endian::native == std::endian::little);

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
        uint8* Byte = m_Buffer.data() + m_Position / 8;
        const uint32 Used = static_cast<uint32>(m_Position % 8);
        m_Position += t_Count;
        if (Used != 0)
        {
            const uint32 Taken = Math::Min(8 - Used, t_Count);
            *Byte = static_cast<uint8>(*Byte | (t_Value & ((1u << Taken) - 1)) << Used);
            ++Byte;
            t_Value >>= Taken;
            t_Count -= Taken;
        }
        for (; t_Count >= 8; t_Count -= 8)
        {
            *Byte++ = static_cast<uint8>(t_Value);
            t_Value >>= 8;
        }
        if (t_Count > 0)
        {
            // This also clears the rest of the byte
            *Byte = static_cast<uint8>(t_Value & ((1u << t_Count) - 1));
        }
    }

    void BitWriter::Bytes(const std::span<const uint8> t_Bytes)
    {
        if (t_Bytes.size() > BitsLeft() / 8)
        {
            m_Overflowed = true;
            return;
        }
        if (t_Bytes.empty())
        {
            return;
        }
        uint8* const Out = m_Buffer.data() + m_Position / 8;
        const uint32 Used = static_cast<uint32>(m_Position % 8);
        m_Position += t_Bytes.size() * 8;
        if (Used == 0)
        {
            std::memcpy(Out, t_Bytes.data(), t_Bytes.size());
            return;
        }
        // Carry: the bits that the byte before had no room for
        uint64 Carry = Out[0];
        std::size_t Done = 0;
        for (; t_Bytes.size() - Done >= 8; Done += 8)
        {
            uint64 Word = 0;
            std::memcpy(&Word, t_Bytes.data() + Done, 8);
            const uint64 Shifted = Word << Used | Carry;
            std::memcpy(Out + Done, &Shifted, 8);
            Carry = Word >> (64 - Used);
        }
        for (; Done < t_Bytes.size(); ++Done)
        {
            Out[Done] = static_cast<uint8>(uint32{t_Bytes[Done]} << Used | Carry);
            Carry = t_Bytes[Done] >> (8 - Used);
        }
        Out[Done] = static_cast<uint8>(Carry);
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
