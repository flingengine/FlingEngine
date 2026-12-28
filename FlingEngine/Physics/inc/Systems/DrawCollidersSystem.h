#pragma once

#include "WithDebugDraw.h"

#if WITH_DEBUG_DRAW

#include "Components/Transform.h"
#include "DebugDraw.h"
#include "Ecs/EngineOrder.h"
#include "Ecs/SimTime.h"
#include "Ecs/SystemBase.h"
#include "PhysicsComponents.h"

namespace Fling
{
    /**
     * Draws the wireframe of each Collider while DebugDrawSettings::Colliders is on, and always
     * that of DebugDrawSettings::Selected, in edit and in play. The size comes from the Collider and the Transform, as
     * in the physics scene, and not from the mesh. It is a frame system, so the shapes move as smoothly as the meshes
     * and the simulation cannot see them.
     *
     * Only with WITH_DEBUG_DRAW: reading Collider here makes it a published type, which costs a
     * copy each tick.
     */
    class DrawCollidersSystem final : public System<DrawCollidersSystem,
                                                    Access<Read<RealFrameTime>,
                                                           Read<DebugDrawSettings>,
                                                           Read<Collider>,
                                                           Read<Transform>,
                                                           ReadBlend<Transform>,
                                                           Read<Parent>,
                                                           Read<LocalToWorld>,
                                                           Write<DebugLines>>>
    {
    public:
        static constexpr SystemInfo Info{
            .Name = "Physics.DrawColliders", .In = Order::Presentation, .RunIn = WorldRole::All};

        void Update(Context& ctx) const;
    };
} // namespace Fling

#endif // WITH_DEBUG_DRAW
