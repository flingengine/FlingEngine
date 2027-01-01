#pragma once

#include "FlingIntegers.h"
#include "FlingMath.h"
#include "NetCoreAPI.h"

#include <bit>
#include <limits>
#include <optional>

namespace Fling
{
    /**
     * Turns a float of a known range into a small whole number, and back.
     *
     * Every platform gets the same number, and a value that was sent gives the same number again:
     * Quantize(Dequantize(q)) == q for every q up to MaxCode. The largest error is half
     * a step, and up to a quarter more near MaxSteps, where a float is less exact.
     *
     * Make gives nothing for a range that cannot hold that rule. With a constexpr range this is a compile error:
     *
     *     constexpr QuantizedRange Speed = *QuantizedRange::MakeSymmetric(50.0f, 0.01f);
     */
    class QuantizedRange
    {
    public:
        /**
         * The largest number of steps, for the size of the range and for its largest absolute value. A float has 24
         * bits, so up to here its own rounding is at most a quarter of a step.
         */
        static constexpr double MaxSteps = 4194304.0;

        /**
         * From t_Min to t_Max. Nothing when a number is not finite, the step is not positive, the range is smaller than
         * a step, or its size or largest absolute value is more than MaxSteps steps.
         */
        static constexpr std::optional<QuantizedRange> Make(const float t_Min, const float t_Max, const float t_Step)
        {
            const double Size = static_cast<double>(t_Max) - static_cast<double>(t_Min);
            if (!IsUsable(t_Min, t_Step) || !IsUsable(t_Max, t_Step) || !IsUsableSize(Size, t_Step))
            {
                return std::nullopt;
            }
            return QuantizedRange(t_Min, t_Max, t_Step, false, Round(Size / t_Step));
        }

        /** From -t_Largest to t_Largest. 0 comes back as exactly 0, and -x as minus the result of x. */
        static constexpr std::optional<QuantizedRange> MakeSymmetric(const float t_Largest, const float t_Step)
        {
            if (!IsUsable(t_Largest, t_Step) || !IsUsableSize(2.0 * t_Largest, t_Step) || t_Largest < t_Step)
            {
                return std::nullopt;
            }
            return QuantizedRange(
                -t_Largest, t_Largest, t_Step, true, 2 * Round(static_cast<double>(t_Largest) / t_Step));
        }

        /** The number for the nearest step. A value outside of the range is moved into it. NaN gives a value of the
         * range. */
        constexpr uint32 Quantize(const float t_Value) const
        {
            // Written so that NaN gives the minimum
            const float Low = t_Value >= m_Min ? t_Value : m_Min;
            const double Value = Low <= m_Max ? Low : m_Max;
            if (!m_IsSymmetric)
            {
                return Round((Value - m_Min) / m_Step);
            }
            const uint32 Middle = m_MaxCode / 2;
            return Value < 0.0 ? Middle - Round(-Value / m_Step) : Middle + Round(Value / m_Step);
        }

        /** The value of a number. One above MaxCode gives the maximum. */
        constexpr float Dequantize(const uint32 t_Code) const
        {
            const double Code = Math::Min(t_Code, m_MaxCode);
            const double Value = m_IsSymmetric ? (Code - m_MaxCode / 2) * m_Step : m_Min + Code * m_Step;
            return Math::Clamp(static_cast<float>(Value), m_Min, m_Max);
        }

        constexpr uint32 MaxCode() const { return m_MaxCode; }
        constexpr uint32 BitCount() const { return static_cast<uint32>(std::bit_width(m_MaxCode)); }
        constexpr float Min() const { return m_Min; }
        constexpr float Max() const { return m_Max; }

    private:
        constexpr QuantizedRange(
            const float t_Min, const float t_Max, const float t_Step, const bool t_IsSymmetric, const uint32 t_MaxCode)
            : m_Step(t_Step), m_Min(t_Min), m_Max(t_Max), m_MaxCode(t_MaxCode), m_IsSymmetric(t_IsSymmetric)
        {
        }

        /** All of these are false for NaN. */
        static constexpr bool IsUsable(const float t_Bound, const float t_Step)
        {
            const double Largest = MaxSteps * t_Step;
            return t_Step > 0.0f && t_Step <= std::numeric_limits<float>::max() && t_Bound >= -Largest &&
                   t_Bound <= Largest;
        }

        static constexpr bool IsUsableSize(const double t_Size, const float t_Step)
        {
            return t_Size >= t_Step && t_Size <= MaxSteps * t_Step;
        }

        /** To the nearest whole number, for a number that is not negative. */
        static constexpr uint32 Round(const double t_Value) { return static_cast<uint32>(t_Value + 0.5); }

        double m_Step = 1.0;
        float m_Min = 0.0f;
        float m_Max = 0.0f;
        uint32 m_MaxCode = 0;
        bool m_IsSymmetric = false;
    };

    /**
     * A rotation as the index of its largest part (2 bits) and the three others. The largest follows from them, because
     * the length is 1. Uses only sqrt and the basic operations, which are exact to the last bit on every platform.
     */
    namespace QuatCode
    {
        /** For each of the three parts. */
        inline constexpr uint32 MinBits = 4;
        inline constexpr uint32 MaxBits = 16;

        /** The size of a code. */
        constexpr uint32 BitCount(const uint32 t_BitsPerPart)
        {
            return 2 + 3 * t_BitsPerPart;
        }

        /**
         * The code of a rotation, which does not have to have length 1. A rotation and its negative are the same
         * rotation, and have the same code. Nothing when it has no direction (0, NaN or infinity), or for a wrong
         * number of bits.
         *
         * Encode(Decode(c)) == c for every code c that Encode gives. The largest error is about 5 steps of 1.41 /
         * 2^bits, as an angle in radians: 0.4 degrees for 10 bits.
         */
        NETCORE_API std::optional<uint64> Encode(const glm::quat& t_Rotation, uint32 t_BitsPerPart);

        /** The rotation of a code, with length 1. Nothing for a number that Encode never gives. */
        NETCORE_API std::optional<glm::quat> Decode(uint64 t_Code, uint32 t_BitsPerPart);
    } // namespace QuatCode
} // namespace Fling
