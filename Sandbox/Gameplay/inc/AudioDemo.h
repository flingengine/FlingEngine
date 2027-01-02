#pragma once

#include "Components/Transform.h"
#include "Ecs/Component.h"

#include <cstddef>

/**
 * Shows the audio system in Levels/AudioTest.json. C plays a sound at this entity, and P opens and closes a pause menu
 * that has its own music. Sandbox.AudioDemo reads the keys.
 */
struct AudioDemo
{
    static constexpr Fling::ComponentInfo Component{.Name = "AudioDemo"};
    using Requires = Fling::TypeList<Fling::Transform>;

    /** The world stands still, and so do its sounds. The ticks go on, or nothing could close the menu again. */
    bool MenuOpen = false;
};
// The same layout on every platform: a build where this fails has drifted from the others
static_assert(sizeof(AudioDemo) == 1);

/** Moves an entity on a circle around the world's Y axis, at the height that it has. */
struct Orbiter
{
    static constexpr Fling::ComponentInfo Component{.Name = "Orbiter"};
    using Requires = Fling::TypeList<Fling::Transform>;

    float Radius = 6.0f;
    float DegreesPerSecond = 45.0f;

    /** Where it is now, in degrees. */
    float Angle = 0.0f;
};
// The same layout on every platform: a build where this fails has drifted from the others
static_assert(sizeof(Orbiter) == 12 && offsetof(Orbiter, Angle) == 8);
