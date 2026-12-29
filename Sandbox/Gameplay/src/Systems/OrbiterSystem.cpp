#include "SimMath.h"
#include "Systems/OrbiterSystem.h"

namespace Sandbox
{
    void OrbiterSystem::FixedUpdate(Context& ctx) const
    {
        for (auto [entity, demo] : ctx.Query<const AudioDemo>())
        {
            if (demo.MenuOpen)
            {
                return;
            }
        }

        const float dt = ctx.Singleton<const Fling::SimTime>().DeltaSeconds();
        for (auto [entity, transform, orbiter] : ctx.Query<Fling::Transform, Orbiter>())
        {
            orbiter.Angle += orbiter.DegreesPerSecond * dt;
            if (orbiter.Angle >= 360.0f)
            {
                orbiter.Angle -= 360.0f;
            }
            const float radians = glm::radians(orbiter.Angle);
            transform.Position.x = orbiter.Radius * Fling::SimMath::Sin(radians);
            transform.Position.z = orbiter.Radius * Fling::SimMath::Cos(radians);
        }
    }
} // namespace Sandbox
