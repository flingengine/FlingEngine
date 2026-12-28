#include "World.h"

#if WITH_HOT_RELOAD

#include "Ecs/detail/NativeStorage.h"
#include "Logger.h"
#include "PresentationLink.h"
#include "Profiler.h"
#include "Strings/String.h"
#include "WorldSetup.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Fling
{
    namespace
    {
        /** True if both types save, name and place the field in the same way, so its bytes can stay where they are. */
        bool IsSameField(const FieldDesc& t_Old, const FieldDesc& t_New)
        {
            return t_Old.Name == t_New.Name && t_Old.Offset == t_New.Offset && t_Old.Size == t_New.Size &&
                   t_Old.Kind == t_New.Kind && t_Old.EnumSigned == t_New.EnumSigned &&
                   std::ranges::equal(t_Old.EnumEntries,
                                      t_New.EnumEntries,
                                      [](const EnumEntry& a, const EnumEntry& b)
                                      { return a.Name == b.Name && a.Value == b.Value; });
        }

        /** True if a value of the old type is also a value of the new one. */
        bool IsSameLayout(const TypeDesc& t_Old,
                          const Detail::ComponentOps& t_OldOps,
                          const TypeDesc& t_New,
                          const Detail::ComponentOps& t_NewOps)
        {
            return t_OldOps.Size == t_NewOps.Size && t_OldOps.Align == t_NewOps.Align &&
                   t_OldOps.Empty == t_NewOps.Empty && t_OldOps.Trivial == t_NewOps.Trivial &&
                   t_Old.Version == t_New.Version &&
                   std::ranges::is_permutation(t_Old.Fields, t_New.Fields, IsSameField);
        }

        /** Copies the value of a field between two types that hold it as the same C++ type. False: load it from Json.
         */
        bool CopyField(const FieldDesc& t_From, const void* t_Old, const FieldDesc& t_To, void* t_New)
        {
            if (t_From.Kind != t_To.Kind || t_From.Size != t_To.Size)
            {
                return false;
            }
            switch (t_To.Kind)
            {
            case FieldKind::Custom:
            case FieldKind::Enum:
                // The Json has the text of an enum value, and the custom functions know their type
                return false;
            case FieldKind::String:
                t_To.Of<String>(t_New) = *static_cast<const String*>(t_From.Address(t_Old));
                return true;
            case FieldKind::Name:
                t_To.Of<Name>(t_New) = *static_cast<const Name*>(t_From.Address(t_Old));
                return true;
            default:
                std::memcpy(t_To.Address(t_New), t_From.Address(t_Old), t_To.Size);
                return true;
            }
        }

        /** Names every entity in the Json of a value, so that Entity fields convert too. */
        class EntityNames
        {
        public:
            explicit EntityNames(const EntityStorage& t_Storage) : m_Storage(t_Storage)
            {
                t_Storage.EachEntity(
                    [this](const Entity t_Entity)
                    {
                        const uint64 Id = t_Entity.ToBits() | (uint64{1} << 63);
                        m_Ids.emplace(t_Entity, Id);
                        m_Entities.emplace(Id, t_Entity);
                    });
            }

            SaveContext ToSave() const
            {
                SaveContext Context{&m_Storage, &m_Ids};
                Context.IncludeTransientFields = true;
                return Context;
            }

            LoadContext ToLoad() const { return LoadContext{&m_Entities, "Hot reload", true, false}; }

        private:
            const EntityStorage& m_Storage;
            std::unordered_map<Entity, uint64> m_Ids;
            std::unordered_map<uint64, Entity> m_Entities;
        };

        /** Fill a default object of the new type from an object of the old one. */
        void FillFromOld(const TypeDesc& t_OldType,
                         const void* t_Old,
                         const TypeDesc& t_NewType,
                         void* t_New,
                         const EntityNames& t_Names)
        {
            Json Saved = Json::Object();
            SaveObject(t_OldType, t_Old, Saved, t_Names.ToSave());
            LoadObject(t_NewType, t_New, Saved, t_Names.ToLoad());

            // The same values with every bit, not only what the Json keeps (a NaN, for example). An
            // upgrade gives a field a new meaning, so then only the Json is right.
            if (t_OldType.Version != t_NewType.Version || t_OldType.CustomSave || t_NewType.CustomLoad)
            {
                return;
            }
            for (const FieldDesc& To : t_NewType.Fields)
            {
                for (const FieldDesc& From : t_OldType.Fields)
                {
                    if (From.Name == To.Name || (t_OldType.FindField(To.Name) == nullptr &&
                                                 std::ranges::find(To.FormerNames, From.Name) != To.FormerNames.end()))
                    {
                        CopyField(From, t_Old, To, t_New);
                        break;
                    }
                }
            }
        }

        /** The component changes of one entity, and the memory of their values. */
        class EntityChanges
        {
        public:
            EntityChanges() = default;
            EntityChanges(const EntityChanges&) = delete;
            EntityChanges& operator=(const EntityChanges&) = delete;

            ~EntityChanges()
            {
                for (const auto& [Memory, Align] : m_Memory)
                {
                    ::operator delete(Memory, std::align_val_t{Align});
                }
            }

            bool Adds(const Detail::ComponentId t_Id) const
            {
                return std::ranges::any_of(m_Changes,
                                           [&](const Detail::PendingChange& t_Change)
                                           { return t_Change.IsAdd && t_Change.Id == t_Id; });
            }

            void Remove(const Detail::ComponentId t_Id)
            {
                m_Changes.push_back(Detail::PendingChange{.Id = t_Id, .IsAdd = false});
            }

            /** Adds a default value. Returns it, to fill it, or null for a tag. */
            void* Add(const TypeDesc& t_Type)
            {
                const Detail::ComponentOps Ops = t_Type.MakeOps();
                Detail::PendingChange Change{.Id = Detail::RegisterComponentType(Ops), .IsAdd = true};
                if (t_Type.Construct != nullptr)
                {
                    Change.Value = ::operator new(Ops.Size, std::align_val_t{Ops.Align});
                    Change.Destroy = Ops.Destroy;
                    m_Memory.emplace_back(Change.Value, Ops.Align);
                    t_Type.Construct(Change.Value);
                }
                m_Changes.push_back(Change);
                return Change.Value;
            }

            void Apply(EntityStorage& t_Storage, const Entity t_Entity)
            {
                if (!m_Changes.empty())
                {
                    t_Storage.Native().ApplyBatch(t_Entity, m_Changes);
                }
            }

        private:
            std::vector<Detail::PendingChange> m_Changes;
            std::vector<std::pair<void*, size_t>> m_Memory;
        };

        /** What a reload does to the component types. Made and checked before anything changes. */
        struct TypePlan
        {
            /** A type of the new game that has an id already. */
            struct Changed
            {
                /** Null: no module registered it before, so its values cannot be read. */
                const TypeDesc* Old = nullptr;
                const TypeDesc* New = nullptr;
                Detail::ComponentOps OldOps;
                bool Convert = false;
            };
            std::vector<Changed> Changes;

            /** Types of the old game that the new one does not have. */
            std::vector<const TypeDesc*> Dropped;

            /** Table types that require a type they did not require before. */
            std::vector<const TypeDesc*> Gained;
        };

        /** Fills the plan. Returns one line for each change that needs a restart. */
        String PlanTypes(const TypeRegistry& t_Old,
                         const TypeRegistry& t_New,
                         const SystemRegistry& t_NewSystems,
                         TypePlan& t_Plan)
        {
            String Errors;
            const auto CheckKind = [&Errors](const Detail::ComponentOps& t_Was,
                                             const ComponentKind t_Kind,
                                             const ComponentDomain t_Domain,
                                             const char* t_Name)
            {
                // A tag that gets a member (or a table that loses its last one) converts like any new layout
                const bool bBothInTables = (t_Was.Kind == ComponentKind::Table || t_Was.Kind == ComponentKind::Tag) &&
                                           (t_Kind == ComponentKind::Table || t_Kind == ComponentKind::Tag);
                if ((t_Was.Kind != t_Kind && !bBothInTables) || t_Was.Domain != t_Domain)
                {
                    Errors += fmt::format("Component '{}' has another Kind or Domain. Restart the game.\n", t_Name);
                    return false;
                }
                return true;
            };

            for (const TypeDesc& Type : t_New.All())
            {
                const TypeDesc* Old = t_Old.Find(Type.Hash);
                std::set<TypeHash> OldRequired;
                for (const TypeDesc* Each : Old != nullptr ? t_Old.WithRequired(*Old) : std::vector<const TypeDesc*>{})
                {
                    OldRequired.insert(Each->Hash);
                }
                if (Old != nullptr && !Type.IsSingleton() &&
                    std::ranges::any_of(t_New.WithRequired(Type),
                                        [&](const TypeDesc* t_Each) { return !OldRequired.contains(t_Each->Hash); }))
                {
                    t_Plan.Gained.push_back(&Type);
                }

                const Detail::ComponentId Id = Detail::FindComponentType(Type.Hash);
                if (Id == Detail::InvalidComponentId || (Old != nullptr && Old->MakeOps == Type.MakeOps))
                {
                    // New to this process, or an engine type
                    continue;
                }
                const Detail::ComponentOps& OldOps = Detail::GetComponentOps(Id);
                const Detail::ComponentOps NewOps = Type.MakeOps();
                if (!CheckKind(OldOps, NewOps.Kind, NewOps.Domain, NewOps.Name))
                {
                    continue;
                }
                if (OldOps.Storage != NewOps.Storage)
                {
                    Errors += fmt::format("Component '{}' has another Storage. Restart the game.\n", NewOps.Name);
                    continue;
                }
                TypePlan::Changed Change{.Old = Old, .New = &Type, .OldOps = OldOps};
                Change.Convert = Old != nullptr ? !IsSameLayout(*Old, OldOps, Type, NewOps)
                                                : OldOps.Size != NewOps.Size || OldOps.Align != NewOps.Align ||
                                                      OldOps.Trivial != NewOps.Trivial;
                if (Change.Convert && !NewOps.Empty && Type.Construct == nullptr)
                {
                    Errors += fmt::format("Component '{}' has a new layout and no default constructor, so its value "
                                          "cannot be converted. Restart the game.\n",
                                          NewOps.Name);
                    continue;
                }
                t_Plan.Changes.push_back(std::move(Change));
            }

            for (const TypeDesc& Type : t_Old.All())
            {
                if (t_New.Find(Type.Hash) == nullptr)
                {
                    t_Plan.Dropped.push_back(&Type);
                }
            }

            // No reload can convert a type that nothing registered: its layout must be the same
            std::set<TypeHash> Seen;
            for (const SystemDesc* Desc : t_NewSystems.Descs())
            {
                for (const AccessEntry& Row : Desc->Access)
                {
                    const Detail::ComponentId Id = Detail::FindComponentType(Row.Hash);
                    if (Id == Detail::InvalidComponentId || t_New.Find(Row.Hash) != nullptr ||
                        !Seen.insert(Row.Hash).second)
                    {
                        continue;
                    }
                    const Detail::ComponentOps& Ops = Detail::GetComponentOps(Id);
                    if (CheckKind(Ops, Row.Kind, Row.Domain, Row.Name) && Ops.Size != Row.Size)
                    {
                        Errors += fmt::format("Component '{}' changed from {} to {} bytes and is not registered. Add "
                                              "it with ModuleRegistration::Component<T>(), and restart the game.\n",
                                              Row.Name,
                                              Ops.Size,
                                              Row.Size);
                    }
                }
            }
            return Errors;
        }

        /** Changes the storage from the old types to the new ones. */
        void MigrateStorage(EntityStorage& t_Storage, const TypeRegistry& t_New, const TypePlan& t_Plan)
        {
            const EntityNames Names(t_Storage);

            // 1. Every id has its new functions first: the code of the new library may ask for any of them
            std::vector<Detail::TypeChange> Changes;
            for (const TypePlan::Changed& Each : t_Plan.Changes)
            {
                Detail::TypeChange& Change = Changes.emplace_back();
                Change.Id = Detail::ReplaceComponentType(Each.New->MakeOps());
                Change.Old = Each.OldOps;
                if (Each.Convert)
                {
                    Change.Convert = [&Each, &Names](void* t_New, const void* t_Old)
                    {
                        if (Each.New->Construct == nullptr)
                        {
                            return;
                        }
                        Each.New->Construct(t_New);
                        if (t_Old != nullptr && Each.Old != nullptr && !Each.Old->IsTag())
                        {
                            FillFromOld(*Each.Old, t_Old, *Each.New, t_New, Names);
                        }
                    };
                }
            }
            t_Storage.Native().ReplaceTypes(Changes);

            // 2. The entities lose the dropped types, and get the types that their components require now
            if (t_Plan.Dropped.empty() && t_Plan.Gained.empty())
            {
                return;
            }
            t_Storage.EachEntity(
                [&](const Entity t_Entity)
                {
                    EntityChanges Batch;
                    std::vector<const TypeDesc*> NeedRequired;
                    std::vector<std::pair<const RemovedComponentDesc*, Json>> ToConvert;
                    for (const TypeDesc* Old : t_Plan.Dropped)
                    {
                        const Detail::ComponentId OldId = Detail::FindComponentType(Old->Hash);
                        if (Old->IsSingleton() || OldId == Detail::InvalidComponentId ||
                            !t_Storage.Native().Has(t_Entity, OldId))
                        {
                            continue;
                        }
                        Batch.Remove(OldId);
                        const void* Value = Old->GetConst != nullptr ? Old->GetConst(t_Storage, t_Entity) : nullptr;
                        // Renamed: the new type has the old name in its FormerNames
                        if (const TypeDesc* Renamed = t_New.Find(Old->Name); Renamed && !Renamed->IsSingleton())
                        {
                            void* Added = Batch.Add(*Renamed);
                            if (Added != nullptr && Value != nullptr)
                            {
                                FillFromOld(*Old, Value, *Renamed, Added, Names);
                            }
                            NeedRequired.push_back(Renamed);
                        }
                        else if (const RemovedComponentDesc* Removed = t_New.FindRemoved(Old->Name);
                                 Removed && Removed->Convert)
                        {
                            Json Saved = Json::Object();
                            if (Value != nullptr)
                            {
                                SaveObject(*Old, Value, Saved, Names.ToSave());
                            }
                            ToConvert.emplace_back(Removed, std::move(Saved));
                        }
                    }
                    for (const TypeDesc* Type : t_Plan.Gained)
                    {
                        if (Type->Has(t_Storage, t_Entity))
                        {
                            NeedRequired.push_back(Type);
                        }
                    }
                    for (const TypeDesc* Type : NeedRequired)
                    {
                        for (const TypeDesc* Required : t_New.WithRequired(*Type))
                        {
                            const Detail::ComponentId Id = Detail::RegisterComponentType(Required->MakeOps());
                            if (!Batch.Adds(Id) && !t_Storage.Native().Has(t_Entity, Id))
                            {
                                Batch.Add(*Required);
                            }
                        }
                    }
                    Batch.Apply(t_Storage, t_Entity);
                    for (const auto& [Removed, Saved] : ToConvert)
                    {
                        if (t_Storage.IsValid(t_Entity))
                        {
                            Removed->Convert(t_Storage, t_Entity, Saved);
                        }
                    }
                });

            for (const TypeDesc* Old : t_Plan.Dropped)
            {
                const Detail::ComponentId OldId = Detail::FindComponentType(Old->Hash);
                if (!Old->IsSingleton() || OldId == Detail::InvalidComponentId)
                {
                    continue;
                }
                const void* Value = Old->GetSingletonConst(t_Storage);
                const TypeDesc* Renamed = t_New.Find(Old->Name);
                if (Value != nullptr && Renamed != nullptr && Renamed->EmplaceSingleton != nullptr)
                {
                    const std::function<void(void*)> Fill = [&](void* t_New)
                    {
                        FillFromOld(*Old, Value, *Renamed, t_New, Names);
                    };
                    Renamed->EmplaceSingleton(t_Storage, &Fill);
                }
                t_Storage.Native().RemoveSingleton(OldId);
            }
        }

        /** The names that are only in one of two lists of systems, with a sign before each. */
        String DescribeSystemChanges(const SystemRegistry& t_Old, const SystemRegistry& t_New)
        {
            const auto NamesOf = [](const SystemRegistry& t_Systems)
            {
                std::set<StringView> Names;
                for (const SystemDesc* Desc : t_Systems.Descs())
                {
                    Names.insert(Desc->Info.Name);
                }
                return Names;
            };
            const std::set<StringView> Old = NamesOf(t_Old);
            const std::set<StringView> New = NamesOf(t_New);
            String Text;
            for (const StringView Each : New)
            {
                Text += Old.contains(Each) ? String() : fmt::format(", +{}", Each);
            }
            for (const StringView Each : Old)
            {
                Text += New.contains(Each) ? String() : fmt::format(", -{}", Each);
            }
            return Text;
        }
    } // namespace

    bool World::ReloadGame(std::shared_ptr<Fling::Game> t_Game, String& t_OutReport)
    {
        assert(t_Game && t_Game != m_Game);
        const auto Refuse = [this, &t_OutReport](String t_Errors)
        {
            t_OutReport = std::move(t_Errors);
            SetHotReloadStatus("Refused: " + t_OutReport);
            F_LOG_ERROR("Hot reload refused. The game goes on with the old code. {}", t_OutReport);
            return false;
        };
        const bool bPlaying = m_CurrentState == WorldState::Playing;
        if (!bPlaying && m_CurrentState != WorldState::Initalized)
        {
            return Refuse("The world is not ready.");
        }

        FLING_PROFILE_SCOPE("HotReload.Swap");
        // 1. Everything on the side. Until the commit, nothing of the running game changes
        SystemRegistry NextSystems;
        ModuleRegistration NextModules(NextSystems);
        NextSystems.AddUpTo(m_Systems, m_EngineSystems);
        NextModules.AddUpTo(m_Modules, m_EngineModules);
        t_Game->Register(NextModules);
        WorldSetup::RegisterLevelTypes(NextModules);
        TypeRegistry NextTypes = TypeRegistry::Build(NextModules);
        ScheduleResult Schedule = NextSystems.BuildSchedule();
        if (!Schedule.Ok() || !NextTypes.Ok())
        {
            return Refuse(WorldSetup::LogErrors(Schedule, NextTypes));
        }
        TypePlan Plan;
        const String Errors = WorldSetup::CheckSystemTypes(NextSystems, NextTypes) +
                              WorldSetup::CheckPublishedTypes(Schedule.Value, NextTypes) +
                              PlanTypes(m_Types, NextTypes, NextSystems, Plan);
        if (!Errors.empty())
        {
            return Refuse(Errors);
        }

        t_OutReport = fmt::format("{} systems", NextSystems.Size()) + DescribeSystemChanges(m_Systems, NextSystems);
        for (const TypePlan::Changed& Each : Plan.Changes)
        {
            if (Each.Convert)
            {
                t_OutReport += fmt::format(", {} converted", Each.New->Name);
            }
        }
        for (const TypeDesc* Each : Plan.Dropped)
        {
            t_OutReport += fmt::format(", {} dropped", Each->Name);
        }

        // 2. Commit. The game thread joins, and the frame side goes to the simulation storage: a
        // mirror and the held blend values have the old types
        const bool bFrameRestarts = bPlaying && IsPresentingCopy();
        if (bFrameRestarts)
        {
            m_Runner->PlayEnd(WorldRole::Play, UpdateRate::Variable);
        }
        UseEditDriver();
        UseLink(std::make_unique<DirectLink>(m_Storage, *m_Runner, std::vector<Detail::ComponentId>{}));

        const SystemRunner::ReplaceOptions Options{
            .FixedPlaying = bPlaying, .VariablePlaying = bPlaying && !bFrameRestarts, .Role = WorldRole::Play};
        m_Runner->ReplaceSystems(NextSystems,
                                 std::move(Schedule.Value),
                                 Options,
                                 [&]()
                                 {
                                     // A moved registry keeps its descriptions where they are, so the plan stays valid
                                     const TypeRegistry OldTypes = std::exchange(m_Types, std::move(NextTypes));
                                     m_Systems = NextSystems;
                                     m_Modules.TakeFrom(std::move(NextModules));
                                     FLING_PROFILE_SCOPE("HotReload.Migrate");
                                     MigrateStorage(m_Storage, m_Types, Plan);
                                 });

        t_Game->m_OwningWorld = m_Game->m_OwningWorld;
        m_ReplacedGames.push_back(std::exchange(m_Game, std::move(t_Game)));

        m_Published = PublishedSet{};
        [[maybe_unused]] const String PublishErrors =
            WorldSetup::MakePublishedSet(m_Runner->GetSchedule(), m_Types, m_Published);
        assert(PublishErrors.empty() && "CheckPublishedTypes found no error");
        m_Blend.SetTypes(m_Published.Blended);
        m_Game->OnHotReload(m_Storage);

        // 3. The play session goes on, with a new link and a new game thread, as in StartGame
        if (bPlaying)
        {
            if (bFrameRestarts)
            {
                UseLink(std::make_unique<MirrorLink>(m_Published));
            }
            else
            {
                UseLink(std::make_unique<DirectLink>(m_Storage, *m_Runner, m_Published.Blended));
            }
            m_Link->Publish(m_Storage, *m_Runner);
            ShowLatest();
            if (bFrameRestarts)
            {
                m_Runner->PlayBegin(WorldRole::Play, UpdateRate::Variable);
            }
            m_Storage.SetOwnerLane(m_Link->SimulationOwner());
            // The caller can move the last tick before a reload (SetLastTick). The next wake looks again
            m_RanLastTick.store(false, std::memory_order_release);
            if (!StartPlayDriver())
            {
                F_LOG_ERROR("World: the game thread cannot start again after a hot reload; play stops");
                StopGame(RestoreSnapshot::Yes);
            }
        }
        SetHotReloadStatus(fmt::format("Tick {}: {}", m_TickCount.load(std::memory_order_acquire), t_OutReport));
        F_LOG_TRACE("Hot reload. {}", m_HotReloadStatus);
        return true;
    }
} // namespace Fling

#endif // WITH_HOT_RELOAD
