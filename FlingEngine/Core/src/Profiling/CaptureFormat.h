#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

/**
 * The bytes of a .flingprof file, for the writer (Profiler.cpp) and the reader (ProfileCapture.cpp).
 *
 * The file is Magic, Version, then blocks. A block is its type (4 bytes), the size of its content
 * (4 bytes) and the content. A run that crashes leaves whole blocks and no End block, so what
 * it recorded still loads. Integers are little endian. "var" is a variable length integer: 7 bits
 * in each byte, low bits first, with the top bit set on every byte but the last.
 *
 *   Meta     per entry: string key, string value
 *   Names    per name: var id, string name
 *   Thread   var index, string name, var allocations, frees, allocated bytes, dropped events
 *   Order    string parent, var count, then the names (strings)
 *   Events   var thread index, var count, then the events
 *   Net      var count, then the network events. Only with Profiler::SetRecordNetwork. The first one has none
 *   End      var length of the capture in nanoseconds, var names that were not recorded
 *
 * A string is a var length and its bytes. An event is one byte (EventKind and flags), var name
 * id, signed var start time (from the event before it in the block; the first one from the start
 * of the capture), then:
 *   Scope      var duration, var depth, [HasNumber: var], [HasMemory: var allocations, frees, bytes]
 *   GpuScope   the same
 *   Counter    8 bytes: a double
 *
 * A network event (ProfileNetEvent) is one byte (ProfileNetKind), var connection, signed var time as above, var name
 * id, var packet, var size, var extra. All kinds have the same values, so a loader can skip a kind that it does not
 * know.
 *
 * The scopes of a thread are in the order they ended, so a scope comes after what is inside it.
 * Meta, Thread and Order blocks come again at the end of the capture, and the last one counts.
 *
 * To change the format and still load old files:
 * - A new kind of block, or a new value at the end of a Thread or End block, needs no new version. A loader skips
 *   what it does not know. When it reads the new value, the value can be missing (Reader::AtEnd).
 * - Any other change raises Version. Keep the old way to read next to the new one, by ProfileCapture::Version, and
 *   add a capture of the new version to FlingTests/Core/Data. Raise MinVersion only to drop old files.
 */
namespace Fling::CaptureFormat
{
    inline constexpr char Magic[8] = {'F', 'L', 'I', 'N', 'G', 'P', 'R', 'F'};
    /** What the writer makes, and the oldest that the loader reads. */
    inline constexpr uint32 Version = 1;
    inline constexpr uint32 MinVersion = 1;

    enum class BlockType : uint32
    {
        Meta = 1,
        Names = 2,
        Thread = 3,
        Order = 4,
        Events = 5,
        End = 6,
        Net = 7,
    };

    enum class EventKind : uint8
    {
        Scope = 0,
        GpuScope = 1,
        Counter = 2,
        /** In the memory of the writer only. In the file it goes to a Net block. */
        Network = 3,
    };

    inline constexpr uint8 KindMask = 0x0F;
    inline constexpr uint8 HasNumber = 0x10;
    inline constexpr uint8 HasMemory = 0x20;

    /** Appends values to a block's content. */
    class Writer
    {
    public:
        void Byte(const uint8 t_Value) { m_Bytes.push_back(static_cast<char>(t_Value)); }

        void Fixed32(const uint32 t_Value)
        {
            for (int i = 0; i < 4; ++i)
            {
                Byte(static_cast<uint8>(t_Value >> (8 * i)));
            }
        }

        void Fixed64(const uint64 t_Value)
        {
            Fixed32(static_cast<uint32>(t_Value));
            Fixed32(static_cast<uint32>(t_Value >> 32));
        }

        void Var(uint64 t_Value)
        {
            while (t_Value >= 0x80)
            {
                Byte(static_cast<uint8>(t_Value | 0x80));
                t_Value >>= 7;
            }
            Byte(static_cast<uint8>(t_Value));
        }

        void SignedVar(const int64 t_Value)
        {
            Var((static_cast<uint64>(t_Value) << 1) ^ static_cast<uint64>(t_Value >> 63));
        }

        void Text(const StringView t_Value)
        {
            Var(t_Value.size());
            m_Bytes.append(t_Value);
        }

        const String& Bytes() const { return m_Bytes; }

        void Clear() { m_Bytes.clear(); }

    private:
        String m_Bytes;
    };

    /** Reads what Writer wrote. A read past the end gives 0 and makes Ok false, so check Ok after a group of reads. */
    class Reader
    {
    public:
        explicit Reader(const StringView t_Bytes) : m_Bytes(t_Bytes) {}

        bool Ok() const { return m_Ok; }
        bool AtEnd() const { return m_At >= m_Bytes.size(); }
        size_t Left() const { return m_Bytes.size() - m_At; }

        uint8 Byte()
        {
            if (AtEnd())
            {
                m_Ok = false;
                return 0;
            }
            return static_cast<uint8>(m_Bytes[m_At++]);
        }

        uint32 Fixed32()
        {
            uint32 Value = 0;
            for (int i = 0; i < 4; ++i)
            {
                Value |= static_cast<uint32>(Byte()) << (8 * i);
            }
            return Value;
        }

        uint64 Fixed64()
        {
            const uint64 Low = Fixed32();
            return Low | (static_cast<uint64>(Fixed32()) << 32);
        }

        uint64 Var()
        {
            uint64 Value = 0;
            for (int Shift = 0; Shift < 64; Shift += 7)
            {
                const uint8 Next = Byte();
                Value |= static_cast<uint64>(Next & 0x7F) << Shift;
                if ((Next & 0x80) == 0)
                {
                    return Value;
                }
            }
            m_Ok = false;
            return 0;
        }

        int64 SignedVar()
        {
            const uint64 Value = Var();
            return static_cast<int64>((Value >> 1) ^ (~(Value & 1) + 1));
        }

        StringView Bytes(const uint64 t_Size)
        {
            if (t_Size > Left())
            {
                m_Ok = false;
                return {};
            }
            const StringView Value = m_Bytes.substr(m_At, static_cast<size_t>(t_Size));
            m_At += static_cast<size_t>(t_Size);
            return Value;
        }

        StringView Text() { return Bytes(Var()); }

    private:
        StringView m_Bytes;
        size_t m_At = 0;
        bool m_Ok = true;
    };
} // namespace Fling::CaptureFormat
