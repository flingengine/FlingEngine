#include "Quantize.h"

#include <array>
#include <cmath>

namespace Fling::QuatCode
{
    namespace
    {
        /** The largest that a part can be when another one is larger: 1 / sqrt(2). */
        constexpr double Limit = 0.70710678118654752;

        bool IsBitCount(const uint32 t_Bits)
        {
            return t_Bits >= MinBits && t_Bits <= MaxBits;
        }

        /** The steps on each side of 0. */
        uint32 StepCount(const uint32 t_Bits)
        {
            return (1u << (t_Bits - 1)) - 1;
        }

        /** The code of the nearest steps. Encoding its rotation again can give another code when two parts are nearly
         * equal. */
        std::optional<uint64> EncodeOnce(const glm::quat& t_Rotation, const uint32 t_Bits)
        {
            std::array<double, 4> Parts = {t_Rotation.x, t_Rotation.y, t_Rotation.z, t_Rotation.w};
            // As double, the squares of floats cannot be too large or become 0
            double Squares = 0.0;
            uint32 Largest = 0;
            for (uint32 Index = 0; Index < 4; ++Index)
            {
                Squares += Parts[Index] * Parts[Index];
                if (std::abs(Parts[Index]) > std::abs(Parts[Largest]))
                {
                    Largest = Index;
                }
            }
            if (!(Squares > 0.0) || !std::isfinite(Squares))
            {
                return std::nullopt;
            }

            const double Steps = StepCount(t_Bits);
            const double Scale = (Parts[Largest] < 0.0 ? -1.0 : 1.0) / std::sqrt(Squares) / Limit * Steps;
            uint64 Code = Largest;
            uint32 Shift = 2;
            for (uint32 Index = 0; Index < 4; ++Index)
            {
                if (Index != Largest)
                {
                    const double Value = Math::Clamp(Parts[Index] * Scale, -Steps, Steps);
                    const double Step = Value < 0.0 ? -std::floor(0.5 - Value) : std::floor(Value + 0.5);
                    Code |= static_cast<uint64>(Step + Steps) << Shift;
                    Shift += t_Bits;
                }
            }
            return Code;
        }

        /** Without the check that Encode gives this code. */
        std::optional<glm::quat> DecodeOnce(const uint64 t_Code, const uint32 t_Bits)
        {
            const uint32 Steps = StepCount(t_Bits);
            const uint32 Largest = static_cast<uint32>(t_Code & 3);
            std::array<double, 4> Parts{};
            double Squares = 0.0;
            uint32 Shift = 2;
            for (uint32 Index = 0; Index < 4; ++Index)
            {
                if (Index != Largest)
                {
                    const uint32 Step = static_cast<uint32>(t_Code >> Shift) & ((1u << t_Bits) - 1);
                    if (Step > 2 * Steps)
                    {
                        return std::nullopt;
                    }
                    Parts[Index] = (static_cast<double>(Step) - Steps) * Limit / Steps;
                    Squares += Parts[Index] * Parts[Index];
                    Shift += t_Bits;
                }
            }
            if (Squares > 1.0)
            {
                return std::nullopt;
            }
            Parts[Largest] = std::sqrt(1.0 - Squares);

            glm::quat Result;
            Result.x = static_cast<float>(Parts[0]);
            Result.y = static_cast<float>(Parts[1]);
            Result.z = static_cast<float>(Parts[2]);
            Result.w = static_cast<float>(Parts[3]);
            return Result;
        }
    } // namespace

    std::optional<uint64> Encode(const glm::quat& t_Rotation, const uint32 t_BitsPerPart)
    {
        if (!IsBitCount(t_BitsPerPart))
        {
            return std::nullopt;
        }
        std::optional<uint64> Code = EncodeOnce(t_Rotation, t_BitsPerPart);

        // Encode it again until it stays the same. When two parts are nearly equal, it can also go around in a small
        // circle: then the smallest code of the circle is the one
        constexpr uint32 MaxCircle = 8;
        for (uint32 Try = 0; Code.has_value() && Try < 64; ++Try)
        {
            uint64 Smallest = *Code;
            uint64 Next = *Code;
            for (uint32 Index = 0; Index < MaxCircle; ++Index)
            {
                const std::optional<glm::quat> Rotation = DecodeOnce(Next, t_BitsPerPart);
                if (!Rotation.has_value())
                {
                    return std::nullopt;
                }
                Next = *EncodeOnce(*Rotation, t_BitsPerPart);
                if (Next == *Code)
                {
                    return Smallest;
                }
                Smallest = Math::Min(Smallest, Next);
            }
            Code = Next;
        }
        return std::nullopt;
    }

    std::optional<glm::quat> Decode(const uint64 t_Code, const uint32 t_BitsPerPart)
    {
        if (!IsBitCount(t_BitsPerPart) || (t_Code >> BitCount(t_BitsPerPart)) != 0)
        {
            return std::nullopt;
        }
        const std::optional<glm::quat> Rotation = DecodeOnce(t_Code, t_BitsPerPart);
        if (!Rotation.has_value() || Encode(*Rotation, t_BitsPerPart) != t_Code)
        {
            return std::nullopt;
        }
        return Rotation;
    }
} // namespace Fling::QuatCode
