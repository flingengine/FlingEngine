#pragma once

#include "Ecs/Entity.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/TypeRegistry.h"
#include "FlingTypes.h"
#include "Json.h"
#include "Strings/String.h"

#include <vector>

// Not in shipping builds (see WITH_DEV_TOOLS in Core/CMakeLists.txt)
#if WITH_DEV_TOOLS
namespace Fling
{
    /** How one edit went (ApplyWorldEdit, DevTools::RequestEdit). */
    struct WorldEditResult
    {
        bool Ok = false;

        /** Why nothing changed, when Ok is false. It names the component, the field and the values that are valid. */
        String Error;

        /** The entity that was made, changed or destroyed. The first one, if there are more. */
        Entity Target = Entity::Null;

        /** One for each edit of a batch, or for each copy of a duplicate. */
        std::vector<Entity> Targets;

        /** DevTools::RequestEdit only: the edit was made right before this tick ran. 0: no tick looked at it. */
        uint64 Tick = 0;
    };

    /** One edit makes at most this many entities, and a batch has at most this many edits: a tick waits for all of it.
     */
    inline constexpr size_t MaxEditEntities = 1000;

    /**
     * Change the world from outside the simulation: a person or an agent, through remote control.
     * The edit is a JSON object, so that an input recording can keep it:
     *
     *   {"op":"spawn", "name":"Cone", "components":{"Transform":{"position":[0,1,0]}}}
     *   {"op":"set", "entity":"12:0", "components":{"RigidBody":{"mass":2}}}
     *   {"op":"add", "entity":"12:0", "components":{"Collider":{}}}
     *   {"op":"remove", "entity":"12:0", "component":"RigidBody"}
     *   {"op":"rename", "entity":"12:0", "name":"Big cone"}
     *   {"op":"duplicate", "entity":"12:0", "offset":[2,0,0], "count":5}
     *   {"op":"destroy", "entity":"12:0"}
     *   {"op":"batch", "edits":[{"op":"spawn", ...}, {"op":"set", ...}]}
     *
     * "set" changes only the fields that it names. "spawn" and "add" also add the components that the
     * given ones require. "destroy" destroys the children too, and "duplicate" copies them: copy
     * n is moved by n times the offset, and its name is <name>_<number>. "entity" is a handle
     * (EntityToText) or a name that only one entity has, and so is an Entity field. A set of
     * Parent.value moves the entity in the hierarchy (null detaches it).
     *
     * Every field is checked before anything changes, so an edit is made completely or not
     * at all, also a batch: the type of the value, FieldDesc::Min and Max, the names of an enum, and
     * fields that are read-only. In a batch an edit can name, as a parent or in an Entity field, an entity
     * that a spawn before it makes. The same edit on the same world always gives the same result.
     *
     * Call it between two ticks, on the thread that owns the storage (DevTools::RequestEdit does).
     */
    WorldEditResult ApplyWorldEdit(EntityStorage& t_Storage, const TypeRegistry& t_Types, const Json& t_Edit);

    /** An entity handle as text: "index:generation". */
    String EntityToText(Entity t_Entity);

    /**
     * The entity with this handle ("index:generation") or name.
     *
     * @return Entity::Null, with the reason, if there is none or if more than one has the name
     */
    Entity FindEntity(const EntityStorage& t_Storage, StringView t_Text, String& t_OutError);

    /** The components of an entity (not its name and its id), in name order. */
    std::vector<const TypeDesc*>
    ComponentsOf(const EntityStorage& t_Storage, const TypeRegistry& t_Types, Entity t_Entity);

    /**
     * One component with every field, also the ones that a level does not save. Entity fields
     * are handles as text (or null), so each one can be given to another command.
     */
    Json DescribeComponent(const EntityStorage& t_Storage, const TypeDesc& t_Type, Entity t_Entity);
} // namespace Fling
#endif // WITH_DEV_TOOLS
