#pragma once

#include "Ecs/Component.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/Reflection.h"
#include "Json.h"
#include "Strings/String.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Fling
{
    /**
     * Every component type that one world knows: an immutable copy of the
     * descriptions in a ModuleRegistration. A world builds its own in Init, and a
     * test builds one from its own ModuleRegistration. There is no global registry.
     */
    class TypeRegistry
    {
    public:
        TypeRegistry() = default;

        /**
         * Copy the types out of a ModuleRegistration. Logs a warning for a saved type
         * whose reflected fields cover much less than the struct (unless it is Partial).
         * Names that cannot be told apart are errors (see Errors): two types with one
         * saved name, a former name that is another type's name or a removed component's
         * name, and a former name that two types claim. A type that requires a type which
         * is not registered, and types that require each other in a loop, are errors too.
         */
        static TypeRegistry Build(const ModuleRegistration& modules);

        /** The name errors that Build found. A world with any does not start. */
        const std::vector<String>& Errors() const { return m_Errors; }

        bool Ok() const { return m_Errors.empty(); }

        /** The type with this saved name or former name. Null if there is none. */
        const TypeDesc* Find(StringView name) const;

        const TypeDesc* Find(TypeHash hash) const;

        template <::Fling::Component T>
        const TypeDesc* Find() const
        {
            return Find(TypeHashOf<T>);
        }

        /** A deleted type with this name. Null if there is none. */
        const RemovedComponentDesc* FindRemoved(StringView name) const;

        const std::vector<TypeDesc>& All() const { return m_Types; }

        /**
         * The type and every type that it requires, directly or through another type. A
         * type comes after the types that it requires, so the list is the order to add
         * them in. The type itself is last.
         */
        std::vector<const TypeDesc*> WithRequired(const TypeDesc& type) const;

        /**
         * Add the type to the entity with default values (or with fill), after each type
         * that it requires and the entity does not have. The editor and level load add
         * components with this, so an entity never has a component without what it requires.
         */
        void AddWithRequired(EntityStorage& storage,
                             Entity entity,
                             const TypeDesc& type,
                             TypeDesc::FillFn fill = nullptr) const;

        /**
         * A component on the entity that requires the type, so the type cannot be removed
         * from the entity yet. Null if no component on it does.
         */
        const TypeDesc* RequiredBy(const EntityStorage& storage, Entity entity, const TypeDesc& type) const;

#if WITH_DEV_TOOLS
        /** Tell the modules that a component was changed from outside (ModuleRegistration::OnEdited). */
        void NotifyEdited(EntityStorage& storage, const Entity entity, const TypeDesc& type) const
        {
            for (const ComponentEditedFn& fn : m_OnEdited)
            {
                fn(storage, entity, type);
            }
        }
#endif

        bool Empty() const { return m_Types.empty(); }

    private:
        std::vector<TypeDesc> m_Types;
        std::vector<RemovedComponentDesc> m_Removed;
        std::unordered_map<String, size_t> m_ByName;
        std::unordered_map<TypeHash, size_t> m_ByHash;
        std::vector<String> m_Errors;
#if WITH_DEV_TOOLS
        std::vector<ComponentEditedFn> m_OnEdited;
#endif
    };

    /** What a save needs beyond the object: how to name another entity in the file. */
    struct SaveContext
    {
        /** For Entity fields: the storage that holds the targets' EntityGuid. Null saves every reference as 0. */
        const EntityStorage* Storage = nullptr;

        /** Ids that the save gives to entities with none (or a shared one): the document has them, the storage not. */
        const std::unordered_map<Entity, uint64>* NewGuids = nullptr;

        /** Write Transient fields too (World::SaveStateToJson): a state dump shows every field, a level does not. */
        bool IncludeTransientFields = false;
    };

    /** What a load needs beyond the object: how to find an entity from a saved EntityGuid. */
    struct LoadContext
    {
        /** For Entity fields. Null, or a guid that is not in the map, loads Entity::Null. */
        const std::unordered_map<uint64, Entity>* GuidToEntity = nullptr;

        /** The file name, for warnings. */
        String SourceName;
    };

    /**
     * Write one object of the type to out (a JSON object): "$v" when the version is
     * above 1, then every saved field. A custom Serialize writes the object instead.
     */
    void SaveObject(const TypeDesc& type, const void* object, Json& out, const SaveContext& context);

    /**
     * Read one object of the type from in. Runs the upgrades from the saved "$v" up to
     * the current version first, then loads each field by name (or former name). A
     * missing field keeps its value. Unknown keys log a warning, except removed ones.
     * Runs AfterLoad last.
     */
    void LoadObject(const TypeDesc& type, void* object, const Json& in, const LoadContext& context);

    /**
     * Write the entity's component of the type to out: SaveObject, and for an Enableable type
     * "$enabled", on or off. The entity must have the component. A tag writes nothing.
     */
    void SaveComponent(
        const TypeDesc& type, const EntityStorage& storage, Entity entity, Json& out, const SaveContext& context);

    /**
     * Turn the entity's component on or off as "$enabled" in its saved object says. Call it after
     * the component is on the entity. With no "$enabled" it stays on. Does nothing for a type that is not Enableable.
     */
    void LoadEnabled(
        const TypeDesc& type, EntityStorage& storage, Entity entity, const Json& in, const LoadContext& context);
} // namespace Fling
