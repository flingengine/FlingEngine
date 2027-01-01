#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
namespace Fling
{
    /**
     * The commands that read and change the entities of any world: status, types, entities and get, one for
     * each edit of Ecs/WorldEdit.h (spawn, set, destroy, ...), and batch for many edits at once.
     */
    class WorldDevTool final : public DevTool
    {
    public:
        void Register(DevTools& t_Tools) override;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
