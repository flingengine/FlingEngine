#pragma once

#include "Ecs/EngineOrder.h"

namespace Sandbox
{
    // The Sandbox systems that other Sandbox systems order against with SystemOf<T>.
    class LookCameraSystem;
    class MoverSystem;
    class OrbiterSystem;
    class RotatorSystem;
} // namespace Sandbox
