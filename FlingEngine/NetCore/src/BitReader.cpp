#include "BitReader.h"
#include "MathUtils.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace Fling
{
    // Bytes moves words of 8 bytes, and the lowest bit is the first
    static_assert(std::endian::native == std::endian::little);

    BitReader::BitReader(const std::span<const uint8> t_Buffer) : m_Buffer(t_Buffer), m_End(t_Buffer.size() * 8)
    {
    }

    BitReader::BitReader(const std::span<const uint8> t_Buffer, const std::size_t t_BitCount)
        : m_Buffer(t_Buffer), m_End(Math::Min(t_BitCount, t_Buffer.size() * 8)), m_Failed(t_BitCount > m_End)
    {
    }

    uint64 BitReader::Bits(const uint32 t_Count)
    {
        if (t_Count > 64 || t_Count > BitsLeft())
        {
            m_Failed = true;
            return 0;
        }
        if (t_Count == 0)
        {
            return 0;
        }
        const uint8* Byte = m_Buffer.data() + m_Position / 8;
        const uint32 Used = static_cast<uint32>(m_Position % 8);
        m_Position += t_Count;
        uint64 Value = uint64{*Byte++} >> Used;
        uint32 Done = 8 - Used;
        for (; Done < t_Count; Done += 8)
        {
            Value |= uint64{*Byte++} << Done;
        }
        return t_Count == 64 ? Value : Value & ((uint64{1} << t_Count) - 1);
    }

    void BitReader::Bytes(const std::span<uint8> t_Out)
    {
        if (t_Out.size() > BitsLeft() / 8)
        {
            m_Failed = true;
            std::fill(t_Out.begin(), t_Out.end(), uint8{0});
            return;
        }
        if (t_Out.empty())
        {
            return;
        }
        const uint8* const In = m_Buffer.data() + m_Position / 8;
        const uint32 Used = static_cast<uint32>(m_Position % 8);
        m_Position += t_Out.size() * 8;
        if (Used == 0)
        {
            std::memcpy(t_Out.data(), In, t_Out.size());
            return;
        }
        // The last bits are in one more byte, so In has t_Out.size() + 1 of them
        std::size_t Done = 0;
        for (; t_Out.size() - Done >= 8; Done += 8)
        {
            uint64 Word = 0;
            std::memcpy(&Word, In + Done, 8);
            Word = Word >> Used | uint64{In[Done + 8]} << (64 - Used);
            std::memcpy(t_Out.data() + Done, &Word, 8);
        }
        for (; Done < t_Out.size(); ++Done)
        {
            t_Out[Done] = static_cast<uint8>(In[Done] >> Used | uint32{In[Done + 1]} << (8 - Used));
        }
    }

    BitReader BitReader::Section(const std::size_t t_BitCount)
    {
        BitReader Result = *this;
        if (t_BitCount > BitsLeft())
        {
            m_Failed = true;
            Result.m_Failed = true;
            return Result;
        }
        m_Position += t_BitCount;
        Result.m_End = m_Position;
        return Result;
    }
} // namespace Fling
