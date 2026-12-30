#include "SphericalHarmonics.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

using namespace Fling;
using Catch::Approx;

namespace
{
    bool Near(const glm::vec3& t_A, const glm::vec3& t_B, const float t_Margin = 0.01f)
    {
        return glm::all(glm::lessThan(glm::abs(t_A - t_B), glm::vec3(t_Margin)));
    }
} // namespace

TEST_CASE("A sky of one color lights every side with that color", "[rendering]")
{
    const glm::vec3 Color(0.2f, 0.5f, 0.9f);
    const SphericalHarmonics Sky = SphericalHarmonics::FromColor(Color);
    for (const glm::vec3 Normal : {glm::vec3(0, 1, 0), glm::vec3(0, -1, 0), glm::vec3(1, 0, 0), glm::vec3(0, 0, -1)})
    {
        CHECK(Near(Sky.Irradiance(Normal), Color));
    }
}

TEST_CASE("The light of a cube map comes from its bright side, in linear color", "[rendering]")
{
    constexpr uint32 Size = 16;
    // +y is white, the rest is black
    const std::vector<uint8> White(Size * Size * 4, 255);
    const std::vector<uint8> Black(Size * Size * 4, 0);
    const SphericalHarmonics Sky = SphericalHarmonics::FromCubemap(
        {Black.data(), Black.data(), White.data(), Black.data(), Black.data(), Black.data()}, Size);
    const float Up = Sky.Irradiance({0, 1, 0}).r;
    const float Side = Sky.Irradiance({1, 0, 0}).r;
    const float Down = Sky.Irradiance({0, -1, 0}).r;
    CHECK(Up > Side);
    CHECK(Side > Down);
    CHECK(Up > 0.4f);
    CHECK(Down < 0.1f);

    // Half of the sRGB bytes is about a fifth of the light
    const std::vector<uint8> Half(Size * Size * 4, 128);
    const SphericalHarmonics Gray = SphericalHarmonics::FromCubemap(
        {Half.data(), Half.data(), Half.data(), Half.data(), Half.data(), Half.data()}, Size);
    CHECK(Gray.Irradiance({0, 1, 0}).r == Approx(0.2158f).margin(0.01f));
}
