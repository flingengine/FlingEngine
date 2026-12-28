#include "Components/EntityGuid.h"
#include "Components/Name.hpp"
#include "Logger.h"
#include "WorldSetup.h"

#include <algorithm>
#include <set>
#include <vector>

namespace Fling::WorldSetup
{
    namespace
    {
        /** The type and, when it is registered, every type it requires. */
        std::vector<TypeHash> WithRequired(const TypeHash t_Hash, const TypeRegistry& t_Types)
        {
            std::vector<TypeHash> Hashes;
            if (const TypeDesc* Type = t_Types.Find(t_Hash))
            {
                for (const TypeDesc* Each : t_Types.WithRequired(*Type))
                {
                    Hashes.push_back(Each->Hash);
                }
            }
            else
            {
                Hashes.push_back(t_Hash);
            }
            return Hashes;
        }

        /** True if the modules already have a type with this name. */
        bool HasType(const ModuleRegistration& t_Modules, const char* t_Name)
        {
            for (const TypeDesc& Type : t_Modules.Types())
            {
                if (Type.Name == t_Name)
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    void RegisterLevelTypes(ModuleRegistration& t_Modules)
    {
        // The level format always has the entity name and id, so every world knows these two
        if (!HasType(t_Modules, NameComponent::Component.Name))
        {
            t_Modules.Component<NameComponent>([](TypeBuilder<NameComponent>& t_Type)
                                               { t_Type.Field("Name", &NameComponent::Name); });
        }
        if (!HasType(t_Modules, EntityGuid::Component.Name))
        {
            t_Modules.Component<EntityGuid>([](TypeBuilder<EntityGuid>& t_Type)
                                            { t_Type.Field("value", &EntityGuid::Value).ReadOnly(); });
        }
    }

    String LogErrors(const ScheduleResult& t_Schedule, const TypeRegistry& t_Types)
    {
        String Report = t_Schedule.Ok() ? String() : t_Schedule.ErrorReport();
        for (const ScheduleError& Error : t_Schedule.Errors)
        {
            F_LOG_ERROR("System schedule: {}", Error.Message);
        }
        for (const String& Error : t_Types.Errors())
        {
            F_LOG_ERROR("Component types: {}", Error);
            Report += "Component types: " + Error + "\n";
        }
        return Report;
    }

    String CheckSystemTypes(const SystemRegistry& t_Systems, const TypeRegistry& t_Types)
    {
        std::set<String> Reported;
        String UnregisteredState;
        for (const SystemDesc* Desc : t_Systems.Descs())
        {
            for (const AccessEntry& Entry : Desc->Access)
            {
                if (!Entry.Name || t_Types.Find(Entry.Name) || !Reported.insert(Entry.Name).second)
                {
                    continue;
                }
                if (IsRollbackState(Entry.Domain, Entry.Kind, Entry.Rollback))
                {
                    UnregisteredState += fmt::format("Component types: system {} uses {}, which a rollback restores "
                                                     "(RollbackClass::Restore) and which is not registered, so the "
                                                     "state hash cannot see it. Add it with "
                                                     "ModuleRegistration::Component<T>(), or give it another "
                                                     "RollbackClass.\n",
                                                     Desc->Info.Name,
                                                     Entry.Name);
                }
                else if (!Entry.Transient)
                {
                    F_LOG_WARN("System {} uses component {}, which is saved but not registered. Add it with "
                               "ModuleRegistration::Component<T>(), or mark it Transient.",
                               Desc->Info.Name,
                               Entry.Name);
                }
            }
        }
        return UnregisteredState;
    }

    String MakePublishedSet(const Schedule& t_Schedule, const TypeRegistry& t_Types, PublishedSet& t_Out)
    {
        String Errors;
        for (const PublishedType& Published : t_Schedule.Published)
        {
            for (const TypeHash Hash : WithRequired(Published.Hash, t_Types))
            {
                const Detail::ComponentId Id = Detail::FindComponentType(Hash);
                if (Id == Detail::InvalidComponentId)
                {
                    continue;
                }
                const String Reader(t_Schedule.Systems[Published.Readers.front()]->Info.Name);
                if (Detail::GetComponentOps(Id).Domain == ComponentDomain::Presentation)
                {
                    // Nothing copies a Presentation type to the mirror, so the mirror entity would lack it
                    Errors += Reader + " reads " + Published.Name + " at the frame rate, and it requires " +
                              Detail::GetComponentOps(Id).Name +
                              ", a Presentation type, which is never published. Remove the requirement.\n";
                    continue;
                }
                String Error;
                if (!t_Out.AddById(Id, &Error))
                {
                    Errors += Reader + " reads " + Published.Name + " at the frame rate, and " + Error +
                              ". Or read a copyable summary that a fixed system writes.\n";
                }
            }
            // Only the type a frame system blends: not the types it requires
            const Detail::ComponentId Id = Detail::FindComponentType(Published.Hash);
            if (Published.IsBlended() && Id != Detail::InvalidComponentId)
            {
                t_Out.KeepBlendedById(Id);
            }
        }
        return Errors;
    }

    String CheckPublishedTypes(const Schedule& t_Schedule, const TypeRegistry& t_Types)
    {
        String Errors;
        for (const PublishedType& Published : t_Schedule.Published)
        {
            const SystemDesc& Reader = *t_Schedule.Systems[Published.Readers.front()];
            for (const TypeHash Hash : WithRequired(Published.Hash, t_Types))
            {
                const char* Reason = nullptr;
                const char* Name = Published.Name;
                const auto Check =
                    [&Reason](const ComponentDomain t_Domain, const ComponentKind t_Kind, const bool t_Copyable)
                {
                    Reason = t_Domain == ComponentDomain::Presentation
                                 ? "is a Presentation type, which is never published"
                             : t_Kind == ComponentKind::Queue ? "is a queue, which is never published"
                             : !t_Copyable                    ? "cannot be copied"
                                                              : nullptr;
                };
                if (const TypeDesc* Type = t_Types.Find(Hash))
                {
                    const Detail::ComponentOps Ops = Type->MakeOps();
                    Name = Ops.Name;
                    Check(Ops.Domain, Ops.Kind, Ops.Copyable());
                }
                else if (const auto Row = std::ranges::find(Reader.Access, Hash, &AccessEntry::Hash);
                         Row != Reader.Access.end())
                {
                    Check(Row->Domain, Row->Kind, Row->Copyable);
                }
                if (Reason != nullptr)
                {
                    Errors += fmt::format(
                        "{} reads {} at the frame rate, and {} {}.\n", Reader.Info.Name, Published.Name, Name, Reason);
                }
            }
        }
        return Errors;
    }
} // namespace Fling::WorldSetup
