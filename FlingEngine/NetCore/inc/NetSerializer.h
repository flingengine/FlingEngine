#pragma once

#include "BitReader.h"
#include "BitWriter.h"
#include "FlingIntegers.h"
#include "FlingMath.h"
#include "NetCoreAPI.h"
#include "NetNameTable.h"
#include "Quantize.h"
#include "Strings/Name.h"
#include "Strings/String.h"

#include <bit>
#include <concepts>
#include <cstddef>
#include <limits>
#include <span>
#include <type_traits>
#include <vector>

namespace Fling
{
    /**
     * How a type goes over the network. Specialize it, with one function for both directions, so that write and read
     * cannot disagree:
     *
     *     template <>
     *     struct NetSerializer<ChatMessage>
     *     {
     *         template <typename Archive>
     *         static void Serialize(Archive& t_Ar, ChatMessage& t_Value)
     *         {
     *             t_Ar.Bits(t_Value.Sender, 8);
     *             t_Ar.Text(t_Value.Text, 256);
     *         }
     *     };
     *
     * The archive is NetWriter or NetReader, which have the same calls. Archive::IsReading tells them apart. With
     * NetWriter, the function must not change the value.
     *
     * It can also have SerializeDelta(t_Ar, t_Value, t_Baseline), with a const baseline that both sides have. Give it
     * the same signature for both archives.
     *
     * A type can contain others through Object, Array and Delta, but at most MaxNetDepth deep.
     */
    template <typename T>
    struct NetSerializer;

    /** How deep one Object or Delta can be inside of another. A type that contains itself could else use all of the
     * stack. */
    inline constexpr uint32 MaxNetDepth = 32;

    template <typename T>
    concept NetUnsigned =
        std::same_as<T, uint8> || std::same_as<T, uint16> || std::same_as<T, uint32> || std::same_as<T, uint64>;

    template <typename T>
    concept NetSigned =
        std::same_as<T, int8> || std::same_as<T, int16> || std::same_as<T, int32> || std::same_as<T, int64>;

    /** Only the types with a fixed size. A long is not one: at most one platform takes it, so do not use it. */
    template <typename T>
    concept NetInteger = NetUnsigned<T> || NetSigned<T>;

    /**
     * For DeltaInt: the bits of a small and of a larger difference. One that fits in neither is sent as the whole
     * value. Medium is never more than the type has, and Small must not be more than Medium.
     */
    struct NetDeltaSizes
    {
        uint32 Small = 4;
        uint32 Medium = 10;
    };

    namespace NetDetail
    {
        /** Strict: no surrogates, no code point above 0x10FFFF, and only the shortest form. */
        NETCORE_API bool IsValidUtf8(StringView t_Text);

        /** False for NaN and the infinities. */
        constexpr bool IsFinite(const float t_Value)
        {
            return t_Value >= -std::numeric_limits<float>::max() && t_Value <= std::numeric_limits<float>::max();
        }

        /** The bits for a number from 0 to t_Largest. */
        constexpr uint32 BitsFor(const uint64 t_Largest)
        {
            return static_cast<uint32>(std::bit_width(t_Largest));
        }

        /** 0, -1, 1, -2, 2 become 0, 1, 2, 3, 4, so that small numbers of both signs are short. */
        template <std::unsigned_integral T>
        constexpr T ZigZag(const T t_Value)
        {
            const bool IsNegative = (t_Value >> (std::numeric_limits<T>::digits - 1)) != 0;
            const T Doubled = static_cast<T>(t_Value << 1);
            return IsNegative ? static_cast<T>(~Doubled) : Doubled;
        }

        template <std::unsigned_integral T>
        constexpr T UnZigZag(const T t_Value)
        {
            const T Half = static_cast<T>(t_Value >> 1);
            return (t_Value & 1) != 0 ? static_cast<T>(~Half) : Half;
        }

        /** Floating point values by their bits: 0 and -0 are not the same, and NaN is the same as itself. */
        constexpr bool IsSame(const float t_A, const float t_B)
        {
            return std::bit_cast<uint32>(t_A) == std::bit_cast<uint32>(t_B);
        }

        constexpr bool IsSame(const double t_A, const double t_B)
        {
            return std::bit_cast<uint64>(t_A) == std::bit_cast<uint64>(t_B);
        }

        constexpr bool IsSame(const glm::vec2& t_A, const glm::vec2& t_B)
        {
            return IsSame(t_A.x, t_B.x) && IsSame(t_A.y, t_B.y);
        }

        constexpr bool IsSame(const glm::vec3& t_A, const glm::vec3& t_B)
        {
            return IsSame(t_A.x, t_B.x) && IsSame(t_A.y, t_B.y) && IsSame(t_A.z, t_B.z);
        }

        constexpr bool IsSame(const glm::vec4& t_A, const glm::vec4& t_B)
        {
            return IsSame(t_A.x, t_B.x) && IsSame(t_A.y, t_B.y) && IsSame(t_A.z, t_B.z) && IsSame(t_A.w, t_B.w);
        }

        constexpr bool IsSame(const glm::quat& t_A, const glm::quat& t_B)
        {
            return IsSame(t_A.x, t_B.x) && IsSame(t_A.y, t_B.y) && IsSame(t_A.z, t_B.z) && IsSame(t_A.w, t_B.w);
        }

        /** Any other type by its own ==, which for a float in a struct is the normal one. */
        template <typename T>
        constexpr bool IsSame(const T& t_A, const T& t_B)
        {
            return t_A == t_B;
        }

        template <typename Archive, typename T>
        void SerializeDelta(Archive& t_Ar, T& t_Value, const T& t_Baseline)
        {
            if constexpr (requires { NetSerializer<T>::SerializeDelta(t_Ar, t_Value, t_Baseline); })
            {
                NetSerializer<T>::SerializeDelta(t_Ar, t_Value, t_Baseline);
            }
            else if (t_Ar.Changed(t_Value, t_Baseline))
            {
                t_Ar.Object(t_Value);
            }
        }
    } // namespace NetDetail

    /**
     * Writes values. A value that its call does not allow (out of its range, too long, NaN, text that is not UTF-8)
     * sets an error that stays. Check HasFailed at the end, and Rewind to take out what was written.
     */
    class NETCORE_API NetWriter
    {
    public:
        static constexpr bool IsReading = false;

        /** Without t_Names, names are sent as their hash. The other side must then have none too. */
        explicit NetWriter(BitWriter& t_Out, NetNameSender* t_Names = nullptr) : m_Out(t_Out), m_Names(t_Names) {}

        /** There was no room, or a value was bad. */
        bool HasFailed() const { return m_HasBadValue || m_Out.HasOverflowed(); }

        /** A value was bad, so more room does not help. */
        bool HasBadValue() const { return m_HasBadValue; }

        /** For a value that the caller does not accept. */
        void Fail() { m_HasBadValue = true; }

        /** A place to go back to. */
        struct Mark
        {
            std::size_t BitCount = 0;
            std::size_t NameCount = 0;
        };

        Mark GetMark() const { return {m_Out.BitCount(), m_Names != nullptr ? m_Names->SentCount() : 0}; }

        /** Takes out everything after the mark, and the errors. Only for a mark that was made with no error. */
        void Rewind(const Mark& t_Mark);

        void Bool(const bool t_Value) { m_Out.Bits(t_Value, 1); }

        /** An unsigned number of t_Count bits. */
        template <NetUnsigned T>
        void Bits(const T t_Value, const uint32 t_Count)
        {
            if (t_Count > static_cast<uint32>(std::numeric_limits<T>::digits) || NetDetail::BitsFor(t_Value) > t_Count)
            {
                Fail();
                return;
            }
            m_Out.Bits(t_Value, t_Count);
        }

        /** A whole number from t_Min to t_Max, both included. */
        template <NetInteger T>
        void Ranged(const T t_Value, const std::type_identity_t<T> t_Min, const std::type_identity_t<T> t_Max)
        {
            if (t_Value < t_Min || t_Value > t_Max)
            {
                Fail();
                return;
            }
            m_Out.Bits(static_cast<uint64>(t_Value) - static_cast<uint64>(t_Min),
                       NetDetail::BitsFor(static_cast<uint64>(t_Max) - static_cast<uint64>(t_Min)));
        }

        /** An enum whose values are 0 to t_Last, with no gaps. */
        template <typename T>
        requires std::is_enum_v<T> void Enum(const T t_Value, const std::type_identity_t<T> t_Last)
        {
            using Number = std::underlying_type_t<T>;
            Ranged(static_cast<Number>(t_Value), Number{0}, static_cast<Number>(t_Last));
        }

        /** 8 bits for each 7 bits of the number. */
        template <NetUnsigned T>
        void VarUint(const T t_Value)
        {
            WriteVarUint(t_Value);
        }

        template <NetSigned T>
        void VarInt(const T t_Value)
        {
            WriteVarUint(NetDetail::ZigZag(static_cast<std::make_unsigned_t<T>>(t_Value)));
        }

        /** All 32 bits. NaN and the infinities are errors. */
        void Float(float t_Value);

        /** A value outside of the range is moved into it. NaN is an error. */
        void Quantized(float t_Value, const QuantizedRange& t_Range);
        void Vec3Quantized(const glm::vec3& t_Value, const QuantizedRange& t_Range);

        /** 2 bits, and t_BitsPerPart (4 to 16) for each of three parts. The rotation gets length 1. */
        void QuatSmallest3(const glm::quat& t_Value, uint32 t_BitsPerPart = 10);

        /** Not the text: the other side knows the text, or can only compare the name. */
        void Name(Fling::Name t_Value);

        /** UTF-8. The limit is in bytes. */
        void Text(StringView t_Value, uint32 t_MaxBytes);
        void Bytes(std::span<const uint8> t_Value, uint32 t_MaxBytes);

        /** t_Element(archive, element) is called for each. It must write at least one bit. */
        template <typename T, typename Function>
        void Array(const std::vector<T>& t_Values, const uint32 t_MaxCount, const Function& t_Element)
        {
            if (!WriteCount(t_Values.size(), t_MaxCount))
            {
                return;
            }
            for (const T& Value : t_Values)
            {
                const std::size_t Before = m_Out.BitCount();
                t_Element(*this, const_cast<T&>(Value));
                if (HasFailed() || m_Out.BitCount() == Before)
                {
                    // An element of no bits: the reader takes the bits that are left as the limit of the count
                    m_HasBadValue = m_HasBadValue || !m_Out.HasOverflowed();
                    return;
                }
            }
        }

        template <typename T>
        void Array(const std::vector<T>& t_Values, const uint32 t_MaxCount)
        {
            Array(t_Values, t_MaxCount, [](NetWriter& t_Ar, const T& t_Value) { t_Ar.Object(t_Value); });
        }

        /** A type with a NetSerializer. */
        template <typename T>
        void Object(const T& t_Value)
        {
            if (!Enter())
            {
                return;
            }
            // Serialize is one function for both directions, so it takes a value that can be changed
            NetSerializer<T>::Serialize(*this, const_cast<T&>(t_Value));
            --m_Depth;
        }

        /**
         * Writes one bit: is it another value than the baseline? Write the value only when this gives true. Floats,
         * vectors and rotations are compared by their bits, and other types with ==.
         */
        template <typename T>
        bool Changed(const T& t_Value, const std::type_identity_t<T>& t_Baseline)
        {
            const bool IsChanged = !NetDetail::IsSame(t_Value, t_Baseline);
            Bool(IsChanged);
            return IsChanged;
        }

        /**
         * A whole number that is often near the baseline. 1 bit more than Small, else 2 more than Medium or than all of
         * T. The reader can get any value of T. Use DeltaRanged when not all of them are allowed.
         */
        template <NetInteger T>
        void DeltaInt(const T t_Value, const std::type_identity_t<T> t_Baseline, NetDeltaSizes t_Sizes = {})
        {
            using Unsigned = std::make_unsigned_t<T>;
            constexpr uint32 AllBits = std::numeric_limits<Unsigned>::digits;
            t_Sizes.Medium = Math::Min(t_Sizes.Medium, AllBits);
            if (t_Sizes.Small > t_Sizes.Medium)
            {
                Fail();
                return;
            }
            const Unsigned Difference = NetDetail::ZigZag(
                static_cast<Unsigned>(static_cast<Unsigned>(t_Value) - static_cast<Unsigned>(t_Baseline)));
            const uint32 Needed = NetDetail::BitsFor(Difference);
            const bool IsSmall = Needed <= t_Sizes.Small;
            Bool(IsSmall);
            if (IsSmall)
            {
                m_Out.Bits(Difference, t_Sizes.Small);
                return;
            }
            const bool IsMedium = Needed <= t_Sizes.Medium;
            Bool(IsMedium);
            m_Out.Bits(IsMedium ? Difference : static_cast<Unsigned>(t_Value), IsMedium ? t_Sizes.Medium : AllBits);
        }

        /** DeltaInt for a number from t_Min to t_Max, both included. */
        template <NetInteger T>
        void DeltaRanged(const T t_Value,
                         const std::type_identity_t<T> t_Baseline,
                         const std::type_identity_t<T> t_Min,
                         const std::type_identity_t<T> t_Max,
                         const NetDeltaSizes t_Sizes = {})
        {
            if (t_Value < t_Min || t_Value > t_Max)
            {
                Fail();
                return;
            }
            DeltaInt(t_Value, t_Baseline, t_Sizes);
        }

        /** SerializeDelta of the type, or one bit and then all of it when it changed (the type then needs ==). */
        template <typename T>
        void Delta(const T& t_Value, const std::type_identity_t<T>& t_Baseline)
        {
            if (!Enter())
            {
                return;
            }
            NetDetail::SerializeDelta(*this, const_cast<T&>(t_Value), t_Baseline);
            --m_Depth;
        }

    private:
        /** One level deeper. False, and the error, when that is too deep. The caller takes it back from m_Depth. */
        bool Enter()
        {
            if (m_Depth >= MaxNetDepth)
            {
                Fail();
                return false;
            }
            ++m_Depth;
            return true;
        }

        void WriteVarUint(uint64 t_Value);
        bool WriteCount(std::size_t t_Count, uint32 t_MaxCount);

        BitWriter& m_Out;
        NetNameSender* m_Names = nullptr;
        uint32 m_Depth = 0;
        bool m_HasBadValue = false;
    };

    /**
     * Reads what NetWriter wrote, and does not trust it. Data that a call does not allow sets the error of the
     * BitReader, which stays. From then on each call gives a harmless value: 0, the smallest value of its range, the
     * baseline, no rotation, or nothing. So check HasFailed once, at the end, and use nothing when it is set. Memory is
     * only taken for data that is really there.
     */
    class NETCORE_API NetReader
    {
    public:
        static constexpr bool IsReading = true;

        explicit NetReader(BitReader& t_In, NetNameReceiver* t_Names = nullptr) : m_In(t_In), m_Names(t_Names) {}

        bool HasFailed() const { return m_In.HasFailed(); }

        /** For a value that the caller does not accept. */
        void Fail() { m_In.Fail(); }

        void Bool(bool& t_Value) { t_Value = m_In.Bits(1) != 0; }

        template <NetUnsigned T>
        void Bits(T& t_Value, const uint32 t_Count)
        {
            if (t_Count > static_cast<uint32>(std::numeric_limits<T>::digits))
            {
                Fail();
            }
            t_Value = static_cast<T>(m_In.Bits(t_Count));
        }

        template <NetInteger T>
        void Ranged(T& t_Value, const std::type_identity_t<T> t_Min, const std::type_identity_t<T> t_Max)
        {
            const uint64 Size = static_cast<uint64>(t_Max) - static_cast<uint64>(t_Min);
            uint64 Offset = m_In.Bits(NetDetail::BitsFor(Size));
            if (t_Max < t_Min || Offset > Size)
            {
                Fail();
                Offset = 0;
            }
            t_Value = static_cast<T>(static_cast<uint64>(t_Min) + Offset);
        }

        template <typename T>
        requires std::is_enum_v<T> void Enum(T& t_Value, const std::type_identity_t<T> t_Last)
        {
            using Number = std::underlying_type_t<T>;
            Number Read{};
            Ranged(Read, Number{0}, static_cast<Number>(t_Last));
            t_Value = static_cast<T>(Read);
        }

        template <NetUnsigned T>
        void VarUint(T& t_Value)
        {
            t_Value = static_cast<T>(ReadVarUint(std::numeric_limits<T>::max()));
        }

        template <NetSigned T>
        void VarInt(T& t_Value)
        {
            using Unsigned = std::make_unsigned_t<T>;
            const uint64 Read = ReadVarUint(std::numeric_limits<Unsigned>::max());
            t_Value = static_cast<T>(NetDetail::UnZigZag(static_cast<Unsigned>(Read)));
        }

        void Float(float& t_Value);
        void Quantized(float& t_Value, const QuantizedRange& t_Range);
        void Vec3Quantized(glm::vec3& t_Value, const QuantizedRange& t_Range);
        void QuatSmallest3(glm::quat& t_Value, uint32 t_BitsPerPart = 10);

        /** Its text is not known when this process never made that name. */
        void Name(Fling::Name& t_Value);

        void Text(String& t_Value, uint32 t_MaxBytes);
        void Bytes(std::vector<uint8>& t_Value, uint32 t_MaxBytes);

        template <typename T, typename Function>
        void Array(std::vector<T>& t_Values, const uint32 t_MaxCount, const Function& t_Element)
        {
            t_Values.clear();
            // Each element has at least one bit, so a count above the bits that are left is a lie
            const uint32 Count = ReadCount(t_MaxCount, 1);
            // No reserve: an element can be much larger in memory than in the packet
            for (uint32 Index = 0; Index < Count; ++Index)
            {
                const std::size_t Before = m_In.BitsLeft();
                t_Element(*this, t_Values.emplace_back());
                if (HasFailed() || m_In.BitsLeft() == Before)
                {
                    Fail();
                    t_Values.clear();
                    return;
                }
            }
        }

        template <typename T>
        void Array(std::vector<T>& t_Values, const uint32 t_MaxCount)
        {
            Array(t_Values, t_MaxCount, [](NetReader& t_Ar, T& t_Value) { t_Ar.Object(t_Value); });
        }

        template <typename T>
        void Object(T& t_Value)
        {
            if (!Enter())
            {
                return;
            }
            NetSerializer<T>::Serialize(*this, t_Value);
            --m_Depth;
        }

        /** True when the value comes next. Else it is now the baseline. */
        template <typename T>
        bool Changed(T& t_Value, const std::type_identity_t<T>& t_Baseline)
        {
            if (m_In.Bits(1) != 0)
            {
                return true;
            }
            t_Value = t_Baseline;
            return false;
        }

        template <NetInteger T>
        void DeltaInt(T& t_Value, const std::type_identity_t<T> t_Baseline, NetDeltaSizes t_Sizes = {})
        {
            using Unsigned = std::make_unsigned_t<T>;
            constexpr uint32 AllBits = std::numeric_limits<Unsigned>::digits;
            t_Sizes.Medium = Math::Min(t_Sizes.Medium, AllBits);
            if (t_Sizes.Small > t_Sizes.Medium)
            {
                Fail();
            }
            const bool IsSmall = m_In.Bits(1) != 0;
            if (IsSmall || m_In.Bits(1) != 0)
            {
                const auto Difference = static_cast<Unsigned>(m_In.Bits(IsSmall ? t_Sizes.Small : t_Sizes.Medium));
                t_Value = static_cast<T>(
                    static_cast<Unsigned>(static_cast<Unsigned>(t_Baseline) + NetDetail::UnZigZag(Difference)));
            }
            else
            {
                t_Value = static_cast<T>(static_cast<Unsigned>(m_In.Bits(AllBits)));
            }
            if (HasFailed())
            {
                t_Value = T{0};
            }
        }

        template <NetInteger T>
        void DeltaRanged(T& t_Value,
                         const std::type_identity_t<T> t_Baseline,
                         const std::type_identity_t<T> t_Min,
                         const std::type_identity_t<T> t_Max,
                         const NetDeltaSizes t_Sizes = {})
        {
            DeltaInt(t_Value, t_Baseline, t_Sizes);
            if (HasFailed() || t_Value < t_Min || t_Value > t_Max)
            {
                Fail();
                t_Value = t_Min;
            }
        }

        template <typename T>
        void Delta(T& t_Value, const std::type_identity_t<T>& t_Baseline)
        {
            if (!Enter())
            {
                return;
            }
            NetDetail::SerializeDelta(*this, t_Value, t_Baseline);
            --m_Depth;
        }

    private:
        /** One level deeper. False, and the error, when that is too deep. The caller takes it back from m_Depth. */
        bool Enter()
        {
            if (m_Depth >= MaxNetDepth)
            {
                Fail();
                return false;
            }
            ++m_Depth;
            return true;
        }

        uint64 ReadVarUint(uint64 t_Largest);

        /** A count that is at most t_MaxCount, and for which there are enough bits. Else 0, and the error. */
        uint32 ReadCount(uint32 t_MaxCount, uint32 t_BitsForEach);

        BitReader& m_In;
        NetNameReceiver* m_Names = nullptr;
        uint32 m_Depth = 0;
    };
} // namespace Fling
