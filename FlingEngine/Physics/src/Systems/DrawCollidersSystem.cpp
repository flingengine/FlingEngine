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
        const DebugDrawSettings& settings = ctx.Singleton<const DebugDrawSettings>();
        // Null too for an entity that is gone, for example after a level load
        const bool selected = ctx.TryGet<const Collider>(settings.Selected) != nullptr;
        if (!settings.Colliders && !selected)
        {
            return;
        }
        constexpr DebugDraw::Style AllStyle{.Color = glm::vec4(0.25f, 1.0f, 0.35f, 1.0f)};
        // Nothing behind a mesh, so the selected model does not look transparent
        constexpr DebugDraw::Style SelectedStyle{
            .Color = DebugDraw::SelectedColor, .Width = 3.0f, .HiddenOpacity = 0.0f};
        const float alpha = ctx.Singleton<const RealFrameTime>().BlendAlpha;
        DebugLines& lines = ctx.Singleton<DebugLines>();

        const auto draw = [&ctx, &lines, alpha](const Entity entity, const DebugDraw::Style& style)
        {
            const Collider& collider = ctx.Get<const Collider>(entity);
            glm::mat4 world{1.0f};
            uint32 version = 0;
            Interpolate::DrawnWorld(ctx, entity, ctx.Get<const Transform>(entity), alpha, world, version);
            switch (collider.m_Shape)
            {
            case ColliderShape::Sphere:
                DebugDraw::Sphere(lines, world, collider.m_Radius, style);
                break;
            case ColliderShape::Box:
                DebugDraw::Box(lines, world, collider.m_HalfExtents, style);
                break;
            }
        };

        if (settings.Colliders)
        {
            // In entity order. The order of a query depends on the storage, so on the exec mode, and the
            // pixels where two lines overlap depend on which line is drawn first
            std::vector<Entity> entities;
            {
                FLING_PROFILE_SCOPE("Physics.DrawColliders.Sort");
                for (auto [entity, transform, collider] : ctx.Query<const Transform, const Collider>())
                {
                    if (entity != settings.Selected)
                    {
                        entities.push_back(entity);
                    }
                }
                std::sort(entities.begin(), entities.end());
            }
            for (const Entity entity : entities)
            {
                draw(entity, AllStyle);
            }
        }
        // Last, so it is on top where it overlaps another collider
        if (selected && ctx.TryGet<const Transform>(settings.Selected) != nullptr)
        {
            draw(settings.Selected, SelectedStyle);
        }
    }
} // namespace Fling

#endif // WITH_DEBUG_DRAW
