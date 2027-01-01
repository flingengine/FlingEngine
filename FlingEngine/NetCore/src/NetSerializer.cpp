#include "NetSerializer.h"

#include <bit>
#include <optional>

namespace Fling
{
    bool NetDetail::IsValidUtf8(const StringView t_Text)
    {
        std::size_t Index = 0;
        while (Index < t_Text.size())
        {
            const uint8 First = static_cast<uint8>(t_Text[Index]);
            ++Index;
            if (First < 0x80)
            {
                continue;
            }

            // The number of bytes that follow, and the smallest code point that needs that many
            const uint32 Following = First >= 0xF0 ? 3 : First >= 0xE0 ? 2 : 1;
            const uint32 Smallest = Following == 3 ? 0x10000 : Following == 2 ? 0x800 : 0x80;
            if (First < 0xC0 || First > 0xF7 || t_Text.size() - Index < Following)
            {
                return false;
            }
            uint32 CodePoint = First & (0x3Fu >> Following);
            for (uint32 Count = 0; Count < Following; ++Count, ++Index)
            {
                const uint8 Next = static_cast<uint8>(t_Text[Index]);
                if ((Next & 0xC0) != 0x80)
                {
                    return false;
                }
                CodePoint = (CodePoint << 6) | (Next & 0x3F);
            }
            if (CodePoint < Smallest || CodePoint > 0x10FFFF || (CodePoint >= 0xD800 && CodePoint <= 0xDFFF))
            {
                return false;
            }
        }
        return true;
    }

    void NetWriter::Rewind(const Mark& t_Mark)
    {
        m_Out.Rewind(t_Mark.BitCount);
        if (m_Names != nullptr)
        {
            m_Names->RewindSent(t_Mark.NameCount);
        }
        m_HasBadValue = false;
    }

    void NetWriter::Float(const float t_Value)
    {
        if (!NetDetail::IsFinite(t_Value))
        {
            Fail();
            return;
        }
        m_Out.Bits(std::bit_cast<uint32>(t_Value), 32);
    }

    void NetWriter::Quantized(const float t_Value, const QuantizedRange& t_Range)
    {
        if (t_Value != t_Value)
        {
            Fail();
            return;
        }
        m_Out.Bits(t_Range.Quantize(t_Value), t_Range.BitCount());
    }

    void NetWriter::Vec3Quantized(const glm::vec3& t_Value, const QuantizedRange& t_Range)
    {
        Quantized(t_Value.x, t_Range);
        Quantized(t_Value.y, t_Range);
        Quantized(t_Value.z, t_Range);
    }

    void NetWriter::QuatSmallest3(const glm::quat& t_Value, const uint32 t_BitsPerPart)
    {
        const std::optional<uint64> Code = QuatCode::Encode(t_Value, t_BitsPerPart);
        if (!Code.has_value())
        {
            Fail();
            return;
        }
        m_Out.Bits(*Code, QuatCode::BitCount(t_BitsPerPart));
    }

    void NetWriter::Name(const Fling::Name t_Value)
    {
        if (m_Names != nullptr)
        {
            m_Names->Write(m_Out, t_Value);
        }
        else
        {
            m_Out.Bits(t_Value.GetHash(), 64);
        }
    }

    void NetWriter::Text(const StringView t_Value, const uint32 t_MaxBytes)
    {
        if (!NetDetail::IsValidUtf8(t_Value))
        {
            Fail();
            return;
        }
        Bytes({reinterpret_cast<const uint8*>(t_Value.data()), t_Value.size()}, t_MaxBytes);
    }

    void NetWriter::Bytes(const std::span<const uint8> t_Value, const uint32 t_MaxBytes)
    {
        if (WriteCount(t_Value.size(), t_MaxBytes))
        {
            m_Out.Bytes(t_Value);
        }
    }

    void NetWriter::WriteVarUint(uint64 t_Value)
    {
        while (t_Value >= 0x80)
        {
            m_Out.Bits((t_Value & 0x7F) | 0x80, 8);
            t_Value >>= 7;
        }
        m_Out.Bits(t_Value, 8);
    }

    bool NetWriter::WriteCount(const std::size_t t_Count, const uint32 t_MaxCount)
    {
        if (t_Count > t_MaxCount)
        {
            Fail();
            return false;
        }
        m_Out.Bits(t_Count, NetDetail::BitsFor(t_MaxCount));
        return true;
    }

    void NetReader::Float(float& t_Value)
    {
        t_Value = std::bit_cast<float>(static_cast<uint32>(m_In.Bits(32)));
        if (!NetDetail::IsFinite(t_Value))
        {
            Fail();
            t_Value = 0.0f;
        }
    }

    void NetReader::Quantized(float& t_Value, const QuantizedRange& t_Range)
    {
        uint32 Code = static_cast<uint32>(m_In.Bits(t_Range.BitCount()));
        if (Code > t_Range.MaxCode())
        {
            Fail();
            Code = 0;
        }
        t_Value = t_Range.Dequantize(Code);
    }

    void NetReader::Vec3Quantized(glm::vec3& t_Value, const QuantizedRange& t_Range)
    {
        Quantized(t_Value.x, t_Range);
        Quantized(t_Value.y, t_Range);
        Quantized(t_Value.z, t_Range);
    }

    void NetReader::QuatSmallest3(glm::quat& t_Value, const uint32 t_BitsPerPart)
    {
        const uint64 Code = m_In.Bits(QuatCode::BitCount(t_BitsPerPart));
        const std::optional<glm::quat> Rotation = QuatCode::Decode(Code, t_BitsPerPart);
        if (HasFailed() || !Rotation.has_value())
        {
            Fail();
            t_Value = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            return;
        }
        t_Value = *Rotation;
    }

    void NetReader::Name(Fling::Name& t_Value)
    {
        t_Value = m_Names != nullptr ? m_Names->Read(m_In) : Fling::Name::FromHash(m_In.Bits(64));
    }

    void NetReader::Text(String& t_Value, const uint32 t_MaxBytes)
    {
        t_Value.resize(ReadCount(t_MaxBytes, 8));
        m_In.Bytes({reinterpret_cast<uint8*>(t_Value.data()), t_Value.size()});
        if (HasFailed() || !NetDetail::IsValidUtf8(t_Value))
        {
            Fail();
            t_Value.clear();
        }
    }

    void NetReader::Bytes(std::vector<uint8>& t_Value, const uint32 t_MaxBytes)
    {
        t_Value.resize(ReadCount(t_MaxBytes, 8));
        m_In.Bytes(t_Value);
    }

    uint64 NetReader::ReadVarUint(const uint64 t_Largest)
    {
        uint64 Value = 0;
        for (uint32 Shift = 0; Shift < 64; Shift += 7)
        {
            const uint64 Group = m_In.Bits(8);
            const uint64 Part = Group & 0x7F;
            const bool IsLast = (Group & 0x80) == 0;
            // Too large for 64 bits, or a last group of 0 that a writer leaves out
            if ((Part << Shift) >> Shift != Part || (IsLast && Part == 0 && Shift > 0))
            {
                break;
            }
            Value |= Part << Shift;
            if (IsLast)
            {
                if (Value > t_Largest)
                {
                    break;
                }
                return Value;
            }
        }
        Fail();
        return 0;
    }

    uint32 NetReader::ReadCount(const uint32 t_MaxCount, const uint32 t_BitsForEach)
    {
        const uint32 Count = static_cast<uint32>(m_In.Bits(NetDetail::BitsFor(t_MaxCount)));
        if (Count > t_MaxCount || Count > m_In.BitsLeft() / t_BitsForEach)
        {
            Fail();
            return 0;
        }
        return Count;
    }
} // namespace Fling
