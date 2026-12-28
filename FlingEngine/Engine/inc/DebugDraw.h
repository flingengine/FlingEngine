#pragma once

#include "WithDebugDraw.h"

#if WITH_DEBUG_DRAW

#include "Ecs/Component.h"
#include "Ecs/Entity.h"
#include "FlingMath.h"
#include "FlingTypes.h"

#include <vector>

namespace Fling
{
    /** One wide line in world space. */
    struct DebugLine
    {
        glm::vec3 From{0.0f};

        /** In pixels. */
        float Width = 2.0f;

        glm::vec3 To{0.0f};

        /** The opacity of the part that is behind a mesh, as a fraction of Color.a. 0 hides it, 1 draws it on top. */
        float HiddenOpacity = 0.25f;

        /** The color on the screen (no lighting or tone mapping), and the opacity. */
        glm::vec4 Color{1.0f};
    };

    /**
     * Presentation singleton: the debug lines of this frame. Frame systems in Order::Presentation
     * add shapes with the DebugDraw functions. Graphics.PublishSnapshot, which runs after them,
     * takes the lines and leaves this empty, so a shape is drawn for one frame. It is not
     * simulation state: no tick can read or write it.
     *
     * Add the shapes in an order that does not depend on the storage (sort the entities of a query):
     * the lines are blended in this order, and a frame must have the same pixels in every exec mode.
     */
    struct DebugLines
    {
        static constexpr ComponentInfo Component{.Name = "DebugLines",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Domain = ComponentDomain::Presentation,
                                                 .Transient = true};

        std::vector<DebugLine> Lines;
    };

    /**
     * Presentation singleton: which kinds of debug shapes are drawn. The world writes it before
     * the frame systems run (World::SetDebugDraw). A system that draws a kind reads its flag.
     */
    struct DebugDrawSettings
    {
        static constexpr ComponentInfo Component{.Name = "DebugDrawSettings",
                                                 .Kind = ComponentKind::Singleton,
                                                 .Domain = ComponentDomain::Presentation,
                                                 .Transient = true};

        /** The shape of each physics Collider (Physics.DrawColliders). */
        bool Colliders = false;

        /**
         * The entity that is selected in the editor, or Null. Its shapes are drawn also when the
         * flag of their kind is off, in SelectedColor.
         */
        Entity Selected = Entity::Null;
    };

    /**
     * Wireframe shapes for a frame system. A system that draws a new kind of volume needs
     * Write<DebugLines>, and an order against the other systems that write it.
     * Physics.DrawColliders is the example.
     */
    namespace DebugDraw
    {
        /** The look of a shape. Each call takes one, so each shape can have its own color and thickness. */
        struct Style
        {
            /** Red, green, blue and opacity, 0 to 1. */
            glm::vec4 Color{1.0f};
            /** The thickness of the lines in pixels, the same at every distance. */
            float Width = 2.0f;
            /** @see DebugLine::HiddenOpacity */
            float HiddenOpacity = 0.25f;
        };

        /** The color of the shapes of DebugDrawSettings::Selected. */
        inline constexpr glm::vec4 SelectedColor{1.0f, 0.6f, 0.1f, 1.0f};

        void Line(DebugLines& t_Out, const glm::vec3& t_From, const glm::vec3& t_To, const Style& t_Style);

        /** The 12 edges of a box around the origin of t_World, which places, turns and scales it. */
        void Box(DebugLines& t_Out, const glm::mat4& t_World, const glm::vec3& t_HalfExtents, const Style& t_Style);

        /** The segments of each of the three circles of a Sphere. */
        inline constexpr uint32 CircleSegments = 32;

        /**
         * Three circles around the axes of t_World. The sphere stays round: its radius is t_Radius
         * times the longest axis of t_World, the rule that physics has for a sphere collider.
         */
        void Sphere(DebugLines& t_Out, const glm::mat4& t_World, float t_Radius, const Style& t_Style);
    } // namespace DebugDraw
} // namespace Fling

#endif // WITH_DEBUG_DRAW
