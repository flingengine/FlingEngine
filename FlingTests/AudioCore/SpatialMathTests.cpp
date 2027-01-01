#include "SpatialMath.h"

#include <catch2/catch_all.hpp>
#include <limits>

using namespace Fling;
using Catch::Approx;

namespace
{
    constexpr SpatialMath::Settings World{.SpatialBlend = 1.0f, .MinDistance = 1.0f, .MaxDistance = 11.0f};

    /** The gain of a mono clip in the two output channels. */
    float Left(const StereoGains& t_Gains)
    {
        return t_Gains.LeftToLeft + t_Gains.RightToLeft;
    }

    float Right(const StereoGains& t_Gains)
    {
        return t_Gains.LeftToRight + t_Gains.RightToRight;
    }
} // namespace

TEST_CASE("Falloff is full at the near distance and zero at the far one", "[audio][spatial]")
{
    CHECK(SpatialMath::Falloff(0.0f, 1.0f, 11.0f) == 1.0f);
    CHECK(SpatialMath::Falloff(1.0f, 1.0f, 11.0f) == 1.0f);
    CHECK(SpatialMath::Falloff(6.0f, 1.0f, 11.0f) == Approx(0.25f));
    CHECK(SpatialMath::Falloff(11.0f, 1.0f, 11.0f) == 0.0f);
    CHECK(SpatialMath::Falloff(1000.0f, 1.0f, 11.0f) == 0.0f);

    // Distances that make no sense give a number and not a division by zero
    CHECK(SpatialMath::Falloff(5.0f, 5.0f, 5.0f) == 1.0f);
    CHECK(SpatialMath::Falloff(5.1f, 5.0f, 5.0f) == 0.0f);
    CHECK(SpatialMath::Falloff(3.0f, 5.0f, 2.0f) == 1.0f);

    float Last = 1.0f;
    for (float Distance = 0.0f; Distance < 12.0f; Distance += 0.1f)
    {
        const float Now = SpatialMath::Falloff(Distance, 1.0f, 11.0f);
        CHECK(Now <= Last);
        Last = Now;
    }
}

TEST_CASE("A sound in the world pans to its side", "[audio][spatial]")
{
    const ListenerPose Listener{.Position = glm::vec3(10.0f, 2.0f, 3.0f)};
    const auto At = [&Listener](const glm::vec3& t_Offset)
    {
        return SpatialMath::Gains(World, Listener, Listener.Position + t_Offset, 1.0f);
    };

    const StereoGains OnRight = At({1.0f, 0.0f, 0.0f});
    CHECK(Left(OnRight) == Approx(0.0f).margin(1e-6));
    CHECK(Right(OnRight) == Approx(1.0f));

    const StereoGains OnLeft = At({-1.0f, 0.0f, 0.0f});
    CHECK(Left(OnLeft) == Approx(1.0f));
    CHECK(Right(OnLeft) == Approx(0.0f).margin(1e-6));

    for (const glm::vec3 Middle :
         {glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f)})
    {
        const StereoGains Center = At(Middle);
        CHECK(Left(Center) == Approx(std::sqrt(0.5f)));
        CHECK(Right(Center) == Approx(std::sqrt(0.5f)));
    }

    SECTION("The power is the same at each side")
    {
        for (float X = -1.0f; X <= 1.0f; X += 0.125f)
        {
            const StereoGains Gains = At(glm::normalize(glm::vec3(X, 0.0f, -1.0f)));
            CHECK(Left(Gains) * Left(Gains) + Right(Gains) * Right(Gains) == Approx(1.0f));
        }
    }

    SECTION("It does not jump when the listener walks through the source")
    {
        const StereoGains Before = At({-0.01f, 0.0f, 0.0f});
        const StereoGains After = At({0.01f, 0.0f, 0.0f});
        CHECK(std::abs(Left(Before) - Left(After)) < 0.02f);
        CHECK(std::abs(Right(Before) - Right(After)) < 0.02f);
    }

    SECTION("The rotation of the listener counts")
    {
        ListenerPose Turned = Listener;
        // Half a turn around Y: right is left now
        Turned.Rotation = glm::quat(0.0f, 0.0f, 1.0f, 0.0f);
        const StereoGains Gains =
            SpatialMath::Gains(World, Turned, Listener.Position + glm::vec3(1.0f, 0.0f, 0.0f), 1.0f);
        CHECK(Left(Gains) == Approx(1.0f));
        CHECK(Right(Gains) == Approx(0.0f).margin(1e-3));
    }
}

TEST_CASE("SpatialBlend goes from a 2D sound to a sound in the world", "[audio][spatial]")
{
    const ListenerPose Listener;
    const glm::vec3 FarRight(6.0f, 0.0f, 0.0f);
    const auto Blend = [&](const float t_Blend)
    {
        SpatialMath::Settings Settings = World;
        Settings.SpatialBlend = t_Blend;
        return SpatialMath::Gains(Settings, Listener, FarRight, 0.8f);
    };

    // 2D: the clip as it is, at its volume, with no cross feed
    CHECK(Blend(0.0f) == StereoGains{0.8f, 0.0f, 0.0f, 0.8f});
    CHECK(Blend(-1.0f) == Blend(0.0f));

    const StereoGains In3D = Blend(1.0f);
    CHECK(Left(In3D) == Approx(0.0f).margin(1e-6));
    CHECK(Right(In3D) == Approx(0.8f * 0.25f));
    // The mono mix: each source channel gives half
    CHECK(In3D.LeftToRight == Approx(In3D.RightToRight));

    const StereoGains Half = Blend(0.5f);
    CHECK(Half.LeftToLeft == Approx(0.4f).margin(1e-6));
    CHECK(Half.LeftToRight == Approx(0.5f * In3D.LeftToRight));
    CHECK(Half.RightToRight == Approx(0.4f + 0.5f * In3D.RightToRight));
}

TEST_CASE("Only a full 3D sound can be out of range", "[audio][spatial]")
{
    SpatialMath::Settings Settings = World;
    CHECK_FALSE(SpatialMath::IsOutOfRange(Settings, 10.9f));
    CHECK(SpatialMath::IsOutOfRange(Settings, 11.0f));
    Settings.SpatialBlend = 0.9f;
    CHECK_FALSE(SpatialMath::IsOutOfRange(Settings, 100.0f));
}
