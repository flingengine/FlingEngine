#include "ShadowMath.h"

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

using namespace Fling;
using Catch::Approx;

namespace
{
    bool Near(const glm::vec3& t_A, const glm::vec3& t_B, const float t_Margin = 0.01f)
    {
        return glm::all(glm::lessThan(glm::abs(t_A - t_B), glm::vec3(t_Margin)));
    }

    /** Where a world position is in a shadow map: x and y from -1 to 1, z from 0 to 1 */
    glm::vec3 Project(const glm::mat4& t_ViewProjection, const glm::vec3& t_Position)
    {
        const glm::vec4 Clip = t_ViewProjection * glm::vec4(t_Position, 1.0f);
        return glm::vec3(Clip) / Clip.w;
    }

    PointLight Light(const glm::vec3& t_Position, const float t_Intensity, const bool t_Casts)
    {
        PointLight Out;
        Out.Pos = glm::vec4(t_Position, 1.0f);
        Out.Intensity = t_Intensity;
        Out.Range = 5.0f;
        Out.CastShadows = t_Casts;
        return Out;
    }
} // namespace

TEST_CASE("The shadow cascades cover the view and move in whole texels", "[rendering][shadows]")
{
    const std::array<float, ShadowMath::CascadeCount> Splits = ShadowMath::CascadeSplits(0.1f, 60.0f);
    CHECK(Splits[0] > 0.1f);
    CHECK(Splits[1] > Splits[0]);
    CHECK(Splits[2] > Splits[1]);
    CHECK(Splits[2] == Approx(60.0f));

    const glm::vec3 Sun = glm::normalize(glm::vec3(1.0f, -1.0f, -0.5f));
    const float FovY = glm::radians(60.0f);
    constexpr uint32 Resolution = 1024;
    auto Make = [&](const glm::vec3& t_Eye, const glm::vec3& t_Look)
    {
        const glm::mat4 View = glm::lookAt(t_Eye, t_Eye + t_Look, glm::vec3(0, 1, 0));
        return ShadowMath::MakeCascade(View, FovY, 1.6f, 0.1f, 10.0f, Sun, Resolution);
    };
    const ShadowMath::Cascade First = Make({0, 1, 0}, {0, 0, -1});
    // A point on the view axis is in the map
    const glm::vec3 Inside = Project(First.ViewProjection, {0, 1, -5});
    CHECK(std::abs(Inside.x) < 1.0f);
    CHECK(std::abs(Inside.y) < 1.0f);
    CHECK(Inside.z > 0.0f);
    CHECK(Inside.z < 1.0f);

    // The camera moves and turns: the map keeps its texel size, and a point of the world keeps its place inside a texel
    const ShadowMath::Cascade Moved = Make({0.137f, 1.0f, -0.291f}, glm::normalize(glm::vec3(0.3f, -0.1f, -1.0f)));
    CHECK(Moved.TexelSize == Approx(First.TexelSize));
    const glm::vec3 Point(1.0f, 0.0f, -4.0f);
    const glm::vec2 Texels = glm::vec2(Project(First.ViewProjection, Point) - Project(Moved.ViewProjection, Point)) *
                             (static_cast<float>(Resolution) * 0.5f);
    CHECK(std::abs(Texels.x - std::round(Texels.x)) < 0.02f);
    CHECK(std::abs(Texels.y - std::round(Texels.y)) < 0.02f);
}

TEST_CASE("Each face of a point light shadow looks along its axis", "[rendering][shadows]")
{
    const glm::vec3 At(1.0f, 2.0f, 3.0f);
    const std::array<glm::mat4, 6> Faces = ShadowMath::PointViews(At, 8.0f);
    const glm::vec3 Axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (size_t i = 0; i < Faces.size(); ++i)
    {
        INFO(i);
        const glm::vec3 Seen = Project(Faces[i], At + Axes[i] * 4.0f);
        CHECK(std::abs(Seen.x) < 0.01f);
        CHECK(std::abs(Seen.y) < 0.01f);
        CHECK(Seen.z > 0.0f);
        CHECK(Seen.z < 1.0f);
    }
}

TEST_CASE("The point lights that light the view most get the shadows", "[rendering][shadows]")
{
    const std::vector<PointLight> Lights = {Light({0, 0, -20}, 1.0f, true),
                                            Light({0, 0, -2}, 1.0f, false),
                                            Light({0, 0, -3}, 1.0f, true),
                                            Light({0, 0, -20}, 100.0f, true)};
    CHECK(ShadowMath::ChoosePointShadows(Lights, {0, 0, 0}, 0).empty());
    CHECK(ShadowMath::ChoosePointShadows(Lights, {0, 0, 0}, 1) == std::vector<uint32>{3});
    CHECK(ShadowMath::ChoosePointShadows(Lights, {0, 0, 0}, 2) == std::vector<uint32>{3, 2});
    CHECK(ShadowMath::ChoosePointShadows(Lights, {0, 0, 0}, 4) == std::vector<uint32>{3, 2, 0});
}
