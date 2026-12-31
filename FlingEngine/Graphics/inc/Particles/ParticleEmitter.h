#pragma once

#include "Components/Transform.h"
#include "Ecs/Component.h"
#include "FlingMath.h"
#include "FlingTypes.h"

namespace Fling
{
    /**
     * A source of particles at the entity's position: smoke, fire, sparks. The particles are only a picture. Each frame
     * makes them again from these values and the time (ParticleSim.h), so there is no particle state: nothing is in
     * the state hash, and one blend point always gives the same picture.
     */
    struct ParticleEmitter
    {
        static constexpr ComponentInfo Component{.Name = "ParticleEmitter"};

        using Requires = TypeList<Transform>;

        /** Particles a second */
        float Rate = 20.0f;
        /** Seconds that each particle lives */
        float Lifetime = 2.0f;
        /** The speed at birth, in world units a second, upward */
        float Speed = 1.0f;
        /** How much the direction varies: 0 all straight up, 1 also sideways at the full speed */
        float Spread = 0.3f;
        /** The particles are born in a disc of this radius */
        float Radius = 0.1f;
        /** World units a second squared, up is positive */
        float Gravity = 0.0f;
        float StartSize = 0.2f;
        float EndSize = 0.5f;
        /** The color that covers what is behind, in linear color. Alpha 0: only the light below */
        glm::vec4 StartColor{0.5f, 0.5f, 0.5f, 0.5f};
        glm::vec4 EndColor{0.5f, 0.5f, 0.5f, 0.0f};
        /** The light that a particle gives by itself, at birth and at death. It glows */
        glm::vec3 StartEmissive{0.0f};
        glm::vec3 EndEmissive{0.0f};
        /** A particle fades where it is nearer than this to the geometry behind it */
        float Softness = 0.3f;
        /** Emitters with different seeds look different */
        uint32 Seed = 0;
    };
} // namespace Fling
