#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
namespace Fling
{
    /** The commands that work on every world: status, types, entities, get, spawn, move, set and destroy. */
    class WorldDevTool final : public DevTool
    {
    public:
        void Register(DevTools& t_Tools) override;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
