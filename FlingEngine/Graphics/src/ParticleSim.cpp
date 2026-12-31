#include "Particles/ParticleSim.h"

#include <algorithm>
#include <cmath>

namespace Fling::ParticleSim
{
    namespace
    {
        /** A value from 0 to 1 that depends only on its arguments, the same on every platform */
        float Random(const uint32 t_Seed, const uint64 t_Particle, const uint32 t_Which)
        {
            uint64 X = (uint64{t_Seed} << 32) ^ (t_Particle * 4 + t_Which);
            // SplitMix64
            X += 0x9E3779B97F4A7C15ull;
            X = (X ^ (X >> 30)) * 0xBF58476D1CE4E5B9ull;
            X = (X ^ (X >> 27)) * 0x94D049BB133111EBull;
            X ^= X >> 31;
            return static_cast<float>(X >> 40) / static_cast<float>(1u << 24);
        }
    } // namespace

    void Emit(const ParticleEmitter& t_Emitter,
              const glm::vec3& t_Position,
              const double t_Time,
              std::vector<ParticleInstance>& t_Out)
    {
        const double Rate = t_Emitter.Rate;
        const double Life = t_Emitter.Lifetime;
        // Also false for a NaN
        if (!(Rate > 0.0) || !(Life > 0.0) || !(t_Time >= 0.0) || !std::isfinite(t_Time))
        {
            return;
        }
        // The particles that are born at or before now, and after now - Life. The emitter has always been on
        const double Newest = std::floor(t_Time * Rate);
        const double Alive = std::min(std::ceil(Life * Rate), static_cast<double>(MaxPerEmitter));
        // Born before time 0 too, so a level does not start empty
        for (double Back = Alive - 1.0; Back >= 0.0; Back -= 1.0)
        {
            const double Number = Newest - Back;
            const float Age = static_cast<float>(t_Time - Number / Rate);
            if (Age < 0.0f || Age >= Life)
            {
                continue;
            }
            const uint64 Id = static_cast<uint64>(static_cast<int64>(Number));
            const float Turn = Random(t_Emitter.Seed, Id, 0) * 6.2831853f;
            const float Out = std::sqrt(Random(t_Emitter.Seed, Id, 1));
            const glm::vec3 Side(std::cos(Turn) * Out, 0.0f, std::sin(Turn) * Out);
            const float Fast = 0.75f + 0.5f * Random(t_Emitter.Seed, Id, 2);
            const glm::vec3 Velocity =
                (glm::vec3(0.0f, 1.0f, 0.0f) + Side * t_Emitter.Spread) * (t_Emitter.Speed * Fast);
            const glm::vec3 At = t_Position + Side * t_Emitter.Radius + Velocity * Age +
                                 glm::vec3(0.0f, 0.5f * t_Emitter.Gravity * Age * Age, 0.0f);

            const float Part = Age / static_cast<float>(Life);
            // A short fade in, so that a particle does not pop into view
            const float Born = std::min(Part * 8.0f, 1.0f);
            ParticleInstance& Each = t_Out.emplace_back();
            Each.PosSize = glm::vec4(At, 0.5f * glm::mix(t_Emitter.StartSize, t_Emitter.EndSize, Part));
            Each.Color = glm::mix(t_Emitter.StartColor, t_Emitter.EndColor, Part);
            Each.Color.a *= Born;
            Each.Emissive = glm::vec4(glm::mix(t_Emitter.StartEmissive, t_Emitter.EndEmissive, Part) * Born,
                                      std::max(t_Emitter.Softness, 0.0f));
        }
    }
} // namespace Fling::ParticleSim
