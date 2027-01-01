#include "BitReader.h"
#include "MathUtils.h"

#include <algorithm>

namespace Fling
{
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
        uint64 Value = 0;
        uint32 Done = 0;
        while (Done < t_Count)
        {
            const uint32 Used = static_cast<uint32>(m_Position % 8);
            const uint32 Taken = Math::Min(8 - Used, t_Count - Done);
            const uint64 Piece = (m_Buffer[m_Position / 8] >> Used) & ((1u << Taken) - 1);
            Value |= Piece << Done;
            Done += Taken;
            m_Position += Taken;
        }
        return Value;
    }

    void BitReader::Bytes(const std::span<uint8> t_Out)
    {
        if (t_Out.size() > BitsLeft() / 8)
        {
            m_Failed = true;
            std::fill(t_Out.begin(), t_Out.end(), uint8{0});
            return;
        }
        for (uint8& Byte : t_Out)
        {
            Byte = static_cast<uint8>(Bits(8));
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
