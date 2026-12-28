#include "Interpolate.h"
#include "Profiler.h"
#include "Systems/DrawCollidersSystem.h"

#if WITH_DEBUG_DRAW

#include <algorithm>
#include <vector>

namespace Fling
{
    void DrawCollidersSystem::Update(Context& ctx) const
    {
        if (!ctx.Singleton<const DebugDrawSettings>().Colliders)
        {
            return;
        }
        constexpr DebugDraw::Style Style{.Color = glm::vec4(0.25f, 1.0f, 0.35f, 1.0f)};
        const float alpha = ctx.Singleton<const RealFrameTime>().BlendAlpha;
        DebugLines& lines = ctx.Singleton<DebugLines>();

        // In entity order. The order of a query depends on the storage, so on the exec mode, and the
        // pixels where two lines overlap depend on which line is drawn first
        std::vector<Entity> entities;
        {
            FLING_PROFILE_SCOPE("Physics.DrawColliders.Sort");
            for (auto [entity, transform, collider] : ctx.Query<const Transform, const Collider>())
            {
                entities.push_back(entity);
            }
            std::sort(entities.begin(), entities.end());
        }

        for (const Entity entity : entities)
        {
            const Transform& transform = ctx.Get<const Transform>(entity);
            const Collider& collider = ctx.Get<const Collider>(entity);
            glm::mat4 world{1.0f};
            uint32 version = 0;
            Interpolate::DrawnWorld(ctx, entity, transform, alpha, world, version);
            switch (collider.m_Shape)
            {
            case ColliderShape::Sphere:
                DebugDraw::Sphere(lines, world, collider.m_Radius, Style);
                break;
            case ColliderShape::Box:
                DebugDraw::Box(lines, world, collider.m_HalfExtents, Style);
                break;
            }
        }
    }
} // namespace Fling

#endif // WITH_DEBUG_DRAW
