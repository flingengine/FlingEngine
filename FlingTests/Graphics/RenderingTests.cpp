#include "Particles/ParticleSim.h"
#include "RenderSettings.h"
#include "ShadowMath.h"
#include "SphericalHarmonics.h"

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <vector>

// The parts of the lighting that need no device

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

TEST_CASE("Render settings are read from text and keep to their limits", "[rendering]")
{
    RenderSettings Settings;
    String Error;
    REQUIRE(Settings.Apply("Shadows=off,LightCulling=false,PointShadows=99,AmbientColor=0.1 0.2 0.3", Error));
    CHECK_FALSE(Settings.Shadows);
    CHECK_FALSE(Settings.LightCulling);
    CHECK(Settings.PointShadows == RenderSettings::MaxPointShadows);
    CHECK(Near(Settings.AmbientColor, {0.1f, 0.2f, 0.3f}));
    CHECK(Settings.Apply("", Error));

    for (const char* Wrong : {"Shadow=off", "Shadows=maybe", "ShadowResolution=big", "LightCulling"})
    {
        INFO(Wrong);
        RenderSettings Same;
        CHECK_FALSE(Same.Apply(Wrong, Error));
        CHECK(Error == Wrong);
        CHECK(Same.Shadows);
        CHECK(Same.LightCulling);
    }
}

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

TEST_CASE("Particles are a function of the emitter and the time", "[rendering][particles]")
{
    ParticleEmitter Emitter;
    Emitter.Rate = 10.0f;
    Emitter.Lifetime = 2.0f;
    Emitter.Seed = 7;

    std::vector<ParticleInstance> First;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, First);
    // Ten a second that live two seconds
    CHECK(First.size() >= 20);
    CHECK(First.size() <= 21);
    std::vector<ParticleInstance> Again;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, Again);
    REQUIRE(Again.size() == First.size());
    CHECK(std::memcmp(Again.data(), First.data(), First.size() * sizeof(ParticleInstance)) == 0);

    Emitter.Seed = 8;
    std::vector<ParticleInstance> Other;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, Other);
    CHECK(std::memcmp(Other.data(), First.data(), First.size() * sizeof(ParticleInstance)) != 0);

    // The emitter has always been on, so it is full at the start of a level. A limit holds however high the rate is
    std::vector<ParticleInstance> Start;
    ParticleSim::Emit(Emitter, {}, 0.0, Start);
    CHECK(Start.size() == 20);
    Emitter.Rate = 1.0e6f;
    std::vector<ParticleInstance> Many;
    ParticleSim::Emit(Emitter, {}, 100.0, Many);
    CHECK(Many.size() <= ParticleSim::MaxPerEmitter);
    Emitter.Rate = 0.0f;
    std::vector<ParticleInstance> None;
    ParticleSim::Emit(Emitter, {}, 100.0, None);
    CHECK(None.empty());
}
