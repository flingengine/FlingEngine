#pragma once

#include "Ecs/Entity.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/Reflection.h"
#include "FlingTypes.h"
#include "Strings/Name.h"
#include "Strings/String.h"

#include <vector>

// Not in shipping builds (see WITH_DEV_TOOLS in Core/CMakeLists.txt)
#if WITH_DEV_TOOLS
namespace Fling
{
    /**
     * Which entities a tool asks for. The types are known only at run time, so this is not a
     * ctx.Query, but it reads the storage the same way: it skips the archetypes that cannot match,
     * and walks the columns of the others. Gameplay code uses ctx.Query.
     */
    struct EntitySearch
    {
        /** Only entities with exactly this name. None: any. */
        Fling::Name Named;

        /** Only entities with this text in their name. Empty: any. */
        String NamePart;

        /** Only entities with all of these component types. */
        std::vector<const TypeDesc*> With;

        /** Leave out the first ones, in handle order. */
        uint64 Skip = 0;

        /** At most this many. */
        uint64 Limit = 0;
    };

    struct EntitySearchResult
    {
        /** How many entities match, also the ones that Skip and Limit leave out. */
        uint64 Total = 0;

        /** In handle order. */
        std::vector<Entity> Entities;
    };

    /**
     * Find entities from outside the simulation. Call it between two ticks, on the thread that owns
     * the storage. It changes nothing in the storage, not even its list of cached queries.
     */
    EntitySearchResult FindEntities(const EntityStorage& t_Storage, const EntitySearch& t_Search);
} // namespace Fling
#endif // WITH_DEV_TOOLS
