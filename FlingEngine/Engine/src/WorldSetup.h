#pragma once

#include "Ecs/ModuleRegistration.h"
#include "Ecs/Publish/PublishedSet.h"
#include "Ecs/Schedule.h"
#include "Ecs/SystemRegistry.h"
#include "Ecs/TypeRegistry.h"
#include "Strings/String.h"

/** The steps that World::Init and World::ReloadGame share. */
namespace Fling::WorldSetup
{
    /** Adds NameComponent and EntityGuid if no module did: the level format always has them. */
    void RegisterLevelTypes(ModuleRegistration& t_Modules);

    /** Logs the errors of the schedule and of the types. Returns them as one text, with one line for each. */
    String LogErrors(const ScheduleResult& t_Schedule, const TypeRegistry& t_Types);

    /**
     * A component that a system uses must be registered when a rollback restores it (the
     * state hash reads the registered fields), so that is an error: one line for each. One
     * that is saved and not registered (levels and the play snapshot lose it) logs a warning.
     */
    String CheckSystemTypes(const SystemRegistry& t_Systems, const TypeRegistry& t_Types);

    /**
     * The storage-level published set (Docs/threading-model.md, "The published set"), by
     * component id: each type of Schedule::Published with the types it requires. A type
     * with no id is in no storage and is left out. Call it after SystemRunner::Create,
     * which gives every type in the access lists its id. Returns one line per type that
     * cannot be copied.
     */
    String MakePublishedSet(const Schedule& t_Schedule, const TypeRegistry& t_Types, PublishedSet& t_Out);

    /** The errors that MakePublishedSet would give, before the types have ids or the ids have the new types. */
    String CheckPublishedTypes(const Schedule& t_Schedule, const TypeRegistry& t_Types);
} // namespace Fling::WorldSetup
