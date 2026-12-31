#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "GraphicsAPI.h"
#include "Particles/ParticleEmitter.h"

#include <vector>

namespace Fling
{
    /** One particle of one frame, as Particles/particle.vert reads it */
    struct ParticleInstance
    {
        /** xyz: center, w: half of the width */
        glm::vec4 PosSize;
        glm::vec4 Color;
        /** rgb: the light it gives, a: the softness of its emitter */
        glm::vec4 Emissive;
    };

    namespace ParticleSim
    {
        /** The most particles that one emitter has alive at once */
        inline constexpr uint32 MaxPerEmitter = 2048;

        /**
         * Add the particles of t_Emitter that are alive at t_Time (seconds, 0 or more) to t_Out. A function of its
         * arguments only: particle number n is born at n / Rate and always moves the same way.
         */
        GRAPHICS_API void Emit(const ParticleEmitter& t_Emitter,
                               const glm::vec3& t_Position,
                               double t_Time,
                               std::vector<ParticleInstance>& t_Out);
    } // namespace ParticleSim
} // namespace Fling
