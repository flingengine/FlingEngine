#include "Quantize.h"
#include "SimRandom.h"

#include <array>
#include <catch2/catch_all.hpp>
#include <cmath>
#include <limits>
#include <optional>

using namespace Fling;

namespace
{
    constexpr float Infinity = std::numeric_limits<float>::infinity();
    constexpr float NotANumber = std::numeric_limits<float>::quiet_NaN();

    /** The first code that does not give itself back, or MaxCode + 1. */
    uint32 FirstBadCode(const QuantizedRange& t_Range)
    {
        for (uint32 Code = 0; Code <= t_Range.MaxCode(); ++Code)
        {
            const float Value = t_Range.Dequantize(Code);
            if (t_Range.Quantize(Value) != Code || Value < t_Range.Min() || Value > t_Range.Max())
            {
                return Code;
            }
        }
        return t_Range.MaxCode() + 1;
    }

    /** How far apart two rotations of length 1 are: about half of the angle. */
    double Distance(const std::array<double, 4>& t_A, const glm::quat& t_B)
    {
        const std::array<double, 4> B = {t_B.x, t_B.y, t_B.z, t_B.w};
        double Same = 0.0;
        double Negative = 0.0;
        for (std::size_t Index = 0; Index < 4; ++Index)
        {
            Same += (t_A[Index] - B[Index]) * (t_A[Index] - B[Index]);
            Negative += (t_A[Index] + B[Index]) * (t_A[Index] + B[Index]);
        }
        return std::sqrt(Math::Min(Same, Negative));
    }
} // namespace

TEST_CASE("Each step of a quantized range gives itself back", "[NetCore][Quantize]")
{
    // The last ones have the most steps that Make allows
    const std::array Ranges = {
        QuantizedRange::Make(0.0f, 1.0f, 0.1f),
        QuantizedRange::Make(-3.0f, 10.0f, 0.7f),
        QuantizedRange::Make(100.0f, 101.0f, 0.001f),
        QuantizedRange::Make(5.0f, 6.0f, 1.0f),
        QuantizedRange::MakeSymmetric(1.0f, 1.0f),
        QuantizedRange::MakeSymmetric(50.0f, 0.03f),
        QuantizedRange::Make(0.0f, 4194304.0f, 1.0f),
        QuantizedRange::Make(-4194304.0f, 0.0f, 1.0f),
        QuantizedRange::Make(4194.0f, 4194.3f, 0.001f),
        QuantizedRange::MakeSymmetric(2097.15f, 0.001f),
        QuantizedRange::Make(-2097.15f, 2097.15f, 0.001f),
    };
    for (std::size_t Index = 0; Index < Ranges.size(); ++Index)
    {
        CAPTURE(Index);
        REQUIRE(Ranges[Index].has_value());
        CHECK(FirstBadCode(*Ranges[Index]) == Ranges[Index]->MaxCode() + 1);
    }
}

TEST_CASE("A range that floats cannot hold is refused", "[NetCore][Quantize]")
{
    // Far from zero, a float is not exact enough
    CHECK_FALSE(QuantizedRange::Make(100000.0f, 100100.0f, 0.001f).has_value());
    CHECK_FALSE(QuantizedRange::Make(-100100.0f, -100000.0f, 0.001f).has_value());
    // Too many steps
    CHECK_FALSE(QuantizedRange::Make(-4194304.0f, 1.0f, 1.0f).has_value());
    CHECK_FALSE(QuantizedRange::MakeSymmetric(2097153.0f, 1.0f).has_value());
    CHECK(QuantizedRange::MakeSymmetric(2097152.0f, 1.0f).has_value());

    CHECK_FALSE(QuantizedRange::Make(1.0f, 1.0f, 0.1f).has_value());
    CHECK_FALSE(QuantizedRange::Make(2.0f, 1.0f, 0.1f).has_value());
    CHECK_FALSE(QuantizedRange::Make(0.0f, 1.0f, 2.0f).has_value());
    CHECK_FALSE(QuantizedRange::Make(0.0f, 1.0f, 0.0f).has_value());
    CHECK_FALSE(QuantizedRange::Make(0.0f, 1.0f, -0.1f).has_value());
    CHECK_FALSE(QuantizedRange::MakeSymmetric(-1.0f, 0.1f).has_value());
    for (const float Bad : {Infinity, -Infinity, NotANumber})
    {
        CHECK_FALSE(QuantizedRange::Make(Bad, 1.0f, 0.1f).has_value());
        CHECK_FALSE(QuantizedRange::Make(0.0f, Bad, 0.1f).has_value());
        CHECK_FALSE(QuantizedRange::Make(0.0f, 1.0f, Bad).has_value());
        CHECK_FALSE(QuantizedRange::MakeSymmetric(Bad, 0.1f).has_value());
        CHECK_FALSE(QuantizedRange::MakeSymmetric(1.0f, Bad).has_value());
    }
}

TEST_CASE("Quantized values are near, in the range, and exact in the middle", "[NetCore][Quantize]")
{
    constexpr QuantizedRange Speed = *QuantizedRange::MakeSymmetric(50.0f, 0.01f);
    STATIC_REQUIRE(Speed.MaxCode() == 10000);
    STATIC_REQUIRE(Speed.BitCount() == 14);
    STATIC_REQUIRE(Speed.Dequantize(Speed.Quantize(0.0f)) == 0.0f);

    CHECK_FALSE(std::signbit(Speed.Dequantize(Speed.Quantize(-0.0f))));
    CHECK(Speed.Dequantize(Speed.Quantize(0.004f)) == 0.0f);
    CHECK(Speed.Dequantize(Speed.Quantize(-0.004f)) == 0.0f);

    constexpr QuantizedRange Height = *QuantizedRange::Make(-10.0f, 90.0f, 0.01f);
    SimRandom Random(3, SimRandom::StreamOf("QuantizeTests"));
    bool IsNear = true;
    bool IsMirrored = true;
    for (int32 Count = 0; Count < 20000; ++Count)
    {
        const float Value = Random.Range(-50.0f, 50.0f);
        IsNear = IsNear && std::abs(Speed.Dequantize(Speed.Quantize(Value)) - Value) <= 0.00501f;
        IsMirrored = IsMirrored && Speed.Dequantize(Speed.Quantize(-Value)) == -Speed.Dequantize(Speed.Quantize(Value));
        const float Other = Value + 40.0f;
        IsNear = IsNear && std::abs(Height.Dequantize(Height.Quantize(Other)) - Other) <= 0.00502f;
    }
    CHECK(IsNear);
    CHECK(IsMirrored);

    // Outside of the range
    for (const QuantizedRange& Range : {Speed, Height})
    {
        CHECK(Range.Dequantize(Range.Quantize(1.0e30f)) == Range.Max());
        CHECK(Range.Dequantize(Range.Quantize(Infinity)) == Range.Max());
        CHECK(Range.Dequantize(Range.Quantize(-Infinity)) == Range.Min());
        CHECK(Range.Quantize(NotANumber) <= Range.MaxCode());
        CHECK(Range.Dequantize(0xFFFFFFFF) == Range.Max());
    }

    // A size that is not a whole number of steps: the ends are still exact
    constexpr QuantizedRange Uneven = *QuantizedRange::Make(0.0f, 1.0f, 0.3f);
    CHECK(Uneven.Dequantize(Uneven.Quantize(1.0f)) <= 1.0f);
    CHECK(Uneven.Dequantize(Uneven.Quantize(0.0f)) == 0.0f);
}

TEST_CASE("Rotations in smallest three", "[NetCore][Quantize]")
{
    const glm::quat Identity(1.0f, 0.0f, 0.0f, 0.0f);

    SECTION("every code of few bits is refused or gives itself back")
    {
        const uint32 Bits = GENERATE(4u, 5u, 6u);
        CAPTURE(Bits);
        uint64 Valid = 0;
        uint64 Wrong = 0;
        for (uint64 Code = 0; Code < (uint64{1} << QuatCode::BitCount(Bits)); ++Code)
        {
            const std::optional<glm::quat> Rotation = QuatCode::Decode(Code, Bits);
            if (Rotation.has_value())
            {
                ++Valid;
                Wrong += QuatCode::Encode(*Rotation, Bits) != Code;
            }
        }
        CHECK(Wrong == 0);
        CHECK(Valid > (uint64{1} << QuatCode::BitCount(Bits)) / 4);
    }

    SECTION("random rotations, also with parts that are nearly equal")
    {
        const uint32 Bits = GENERATE(4u, 9u, 10u, 15u, 16u);
        CAPTURE(Bits);
        SimRandom Random(11, SimRandom::StreamOf("QuantizeTests.Quat"));
        const double Step = 1.41421356 / ((1u << Bits) - 2);
        uint32 Wrong = 0;
        uint32 Far = 0;
        for (int32 Count = 0; Count < 20000; ++Count)
        {
            std::array<float, 4> Parts{};
            for (float& Part : Parts)
            {
                Part = Random.Range(-1.0f, 1.0f);
            }
            if (Count % 4 == 0)
            {
                Parts[1] = Parts[0] * (1.0f + Random.Range(-1.0f, 1.0f) * static_cast<float>(Step));
            }
            if (Count % 8 == 0)
            {
                Parts[2] = -Parts[0] * (1.0f + Random.Range(-1.0f, 1.0f) * static_cast<float>(Step));
            }
            if (Count % 16 == 0)
            {
                Parts[3] = Parts[0];
            }
            const glm::quat Value(Parts[3], Parts[0], Parts[1], Parts[2]);
            const std::optional<uint64> Code = QuatCode::Encode(Value, Bits);
            REQUIRE(Code.has_value());
            const std::optional<glm::quat> Back = QuatCode::Decode(*Code, Bits);
            REQUIRE(Back.has_value());
            Wrong += QuatCode::Encode(*Back, Bits) != Code;
            Wrong += QuatCode::Encode(glm::quat(-Value.w, -Value.x, -Value.y, -Value.z), Bits) != Code;

            std::array<double, 4> Unit = {Value.x, Value.y, Value.z, Value.w};
            double Squares = 0.0;
            for (const double Part : Unit)
            {
                Squares += Part * Part;
            }
            for (double& Part : Unit)
            {
                Part /= std::sqrt(Squares);
            }
            // The header says 5 steps for the angle, so half of that here. The rest is the rounding of floats
            Far += Distance(Unit, *Back) > 2.5 * Step + 2.0e-7;
        }
        CHECK(Wrong == 0);
        CHECK(Far == 0);
    }

    SECTION("values that are exact, too long or too short")
    {
        const uint64 Code = *QuatCode::Encode(Identity, 10);
        CHECK(*QuatCode::Decode(Code, 10) == Identity);
        CHECK(QuatCode::Encode(glm::quat(1.0e30f, 0.0f, 0.0f, 0.0f), 10) == Code);
        CHECK(QuatCode::Encode(glm::quat(-1.0e-40f, 0.0f, 0.0f, 0.0f), 10) == Code);
    }

    SECTION("no rotation, and codes that Encode never gives")
    {
        CHECK_FALSE(QuatCode::Encode(glm::quat(0.0f, 0.0f, 0.0f, 0.0f), 10).has_value());
        CHECK_FALSE(QuatCode::Encode(glm::quat(NotANumber, 0.0f, 0.0f, 1.0f), 10).has_value());
        CHECK_FALSE(QuatCode::Encode(glm::quat(1.0f, Infinity, 0.0f, 0.0f), 10).has_value());
        CHECK_FALSE(QuatCode::Encode(Identity, 3).has_value());
        CHECK_FALSE(QuatCode::Encode(Identity, 17).has_value());
        CHECK_FALSE(QuatCode::Decode(0, 3).has_value());
        CHECK_FALSE(QuatCode::Decode(0, 17).has_value());
        // All parts at their largest: longer than 1
        CHECK_FALSE(QuatCode::Decode(0, 10).has_value());
        // A step that does not exist, and a bit after the code
        const uint64 Code = *QuatCode::Encode(Identity, 10);
        CHECK_FALSE(QuatCode::Decode(Code | (uint64{0x3FF} << 2), 10).has_value());
        CHECK_FALSE(QuatCode::Decode(Code | (uint64{1} << 32), 10).has_value());
    }
}
