#include "SphericalHarmonics.h"

#include <algorithm>
#include <cmath>

namespace Fling
{
    namespace
    {
        constexpr float Pi = 3.14159265358979f;

        /** The nine basis polynomials, without their constants */
        std::array<float, 9> Basis(const glm::vec3& t_N)
        {
            return {1.0f,
                    t_N.y,
                    t_N.z,
                    t_N.x,
                    t_N.x * t_N.y,
                    t_N.y * t_N.z,
                    3.0f * t_N.z * t_N.z - 1.0f,
                    t_N.x * t_N.z,
                    t_N.x * t_N.x - t_N.y * t_N.y};
        }

        /** The constant of each basis function */
        constexpr std::array<float, 9> Constants = {
            0.282095f, 0.488603f, 0.488603f, 0.488603f, 1.092548f, 1.092548f, 0.315392f, 1.092548f, 0.546274f};

        /** The cosine lobe of each band, divided by pi */
        constexpr std::array<float, 9> Lobe = {
            1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f};

        /** The direction of a point of a cube face, with u and v from -1 to 1 */
        glm::vec3 Direction(const uint32 t_Face, const float t_U, const float t_V)
        {
            switch (t_Face)
            {
            case 0:
                return {1.0f, -t_V, -t_U};
            case 1:
                return {-1.0f, -t_V, t_U};
            case 2:
                return {t_U, 1.0f, t_V};
            case 3:
                return {t_U, -1.0f, -t_V};
            case 4:
                return {t_U, -t_V, 1.0f};
            default:
                return {-t_U, -t_V, -1.0f};
            }
        }
    } // namespace

    glm::vec3 SphericalHarmonics::Irradiance(const glm::vec3& t_Normal) const
    {
        const std::array<float, 9> Values = Basis(t_Normal);
        glm::vec3 Sum{0.0f};
        for (size_t i = 0; i < Values.size(); ++i)
        {
            Sum += Coefficients[i] * Values[i];
        }
        return glm::max(Sum, glm::vec3(0.0f));
    }

    SphericalHarmonics SphericalHarmonics::FromColor(const glm::vec3& t_Color)
    {
        SphericalHarmonics Out;
        Out.Coefficients[0] = t_Color;
        return Out;
    }

    SphericalHarmonics SphericalHarmonics::FromCubemap(const std::array<const uint8*, 6>& t_Faces, const uint32 t_Size)
    {
        std::array<float, 256> Linear{};
        for (size_t i = 0; i < Linear.size(); ++i)
        {
            const float C = static_cast<float>(i) / 255.0f;
            Linear[i] = C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
        }

        // A sample of at most 64 x 64 points of each face is enough: the result has no detail
        const uint32 Step = std::max<uint32>(t_Size / 64, 1);
        std::array<glm::vec3, 9> Sums{};
        float Total = 0.0f;
        for (uint32 Face = 0; Face < 6; ++Face)
        {
            for (uint32 Y = Step / 2; Y < t_Size; Y += Step)
            {
                for (uint32 X = Step / 2; X < t_Size; X += Step)
                {
                    const float U = 2.0f * (static_cast<float>(X) + 0.5f) / static_cast<float>(t_Size) - 1.0f;
                    const float V = 2.0f * (static_cast<float>(Y) + 0.5f) / static_cast<float>(t_Size) - 1.0f;
                    // A texel near a corner covers less of the sphere
                    const float Square = 1.0f + U * U + V * V;
                    const float Weight = 1.0f / (Square * std::sqrt(Square));
                    const uint8* Texel = t_Faces[Face] + (static_cast<size_t>(Y) * t_Size + X) * 4;
                    const glm::vec3 Color(Linear[Texel[0]], Linear[Texel[1]], Linear[Texel[2]]);
                    const std::array<float, 9> Values = Basis(glm::normalize(Direction(Face, U, V)));
                    for (size_t i = 0; i < Values.size(); ++i)
                    {
                        Sums[i] += Color * (Values[i] * Weight);
                    }
                    Total += Weight;
                }
            }
        }

        SphericalHarmonics Out;
        for (size_t i = 0; i < Sums.size(); ++i)
        {
            // The weights cover the whole sphere (4 pi)
            Out.Coefficients[i] = Sums[i] * (4.0f * Pi / Total) * (Constants[i] * Constants[i] * Lobe[i]);
        }
        return Out;
    }
} // namespace Fling
