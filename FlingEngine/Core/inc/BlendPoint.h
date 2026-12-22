#pragma once

#include "FlingTypes.h"

namespace Fling
{
    /** A point between two ticks that a frame can draw: Tick - 1 blended toward Tick by Factor (0 to 1). */
    struct BlendPoint
    {
        uint64 Tick = 0;
        float Factor = 0.0f;
    };
} // namespace Fling
