#if WITH_DEV_TOOLS
#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/EntitySearch.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/SystemRegistry.h"
#include "Ecs/TypeRegistry.h"

#include <algorithm>
#include <catch2/catch_all.hpp>
#include <vector>

// The search that remote control uses, against a plain check of every entity.

namespace
{
    using namespace Fling;

    struct Marked
    {
        static constexpr ComponentInfo Component{.Name = "Marked", .Storage = ComponentStorage::Sparse};

        float Value = 0.0f;
    };
} // namespace

TEST_CASE("Entity search finds the same entities as a check of each one", "[remote][search]")
{
    SystemRegistry Systems;
    ModuleRegistration Modules(Systems);
    RegisterEngine(Modules);
    Modules.Component<Marked>([](TypeBuilder<Marked>& t_Type) { t_Type.Field("value", &Marked::Value); });
    const TypeRegistry Types = TypeRegistry::Build(Modules);
    REQUIRE(Types.Ok());

    // Several archetypes and chunks, with holes in the handles
    EntityStorage Storage;
    std::vector<Entity> Made;
    for (int i = 0; i < 5000; ++i)
    {
        const Entity Each = i % 3 == 0 ? Storage.Create(Transform{}) : Storage.Create();
        if (i % 4 != 0)
        {
            Storage.Add<NameComponent>(Each).Name = Name("Prop_" + std::to_string(i % 700));
        }
        if (i % 7 == 0)
        {
            Storage.Add<Marked>(Each);
        }
        Made.push_back(Each);
    }
    for (int i = 0; i < 5000; i += 11)
    {
        Storage.Destroy(Made[i]);
    }

    const TypeDesc* const TransformType = Types.Find<Transform>();
    const TypeDesc* const MarkedType = Types.Find<Marked>();
    const std::vector<EntitySearch> Searches{
        {},
        {.Named = Name("Prop_5")},
        {.Named = Name("Nobody")},
        {.NamePart = "_69"},
        {.With = {TransformType}},
        {.With = {MarkedType}},
        {.NamePart = "Prop", .With = {TransformType, MarkedType}},
    };
    for (const EntitySearch& Search : Searches)
    {
        std::vector<Entity> Expected;
        Storage.EachEntity(
            [&](const Entity t_Entity)
            {
                const NameComponent* Named = Storage.TryGet<NameComponent>(t_Entity);
                const StringView Text = Named != nullptr ? Named->Name.ToView() : StringView();
                if ((Search.Named.IsNone() || Text == Search.Named.ToView()) &&
                    (Search.NamePart.empty() || Text.find(Search.NamePart) != StringView::npos) &&
                    std::all_of(Search.With.begin(),
                                Search.With.end(),
                                [&](const TypeDesc* t_Type) { return t_Type->Has(Storage, t_Entity); }))
                {
                    Expected.push_back(t_Entity);
                }
            });
        std::sort(Expected.begin(), Expected.end());
        CAPTURE(Search.Named.ToView(), Search.NamePart, Search.With.size(), Expected.size());

        // The pages together are the whole list, in order
        std::vector<Entity> Found;
        EntitySearch Page = Search;
        Page.Limit = 97;
        do
        {
            Page.Skip = Found.size();
            const EntitySearchResult Result = FindEntities(Storage, Page);
            REQUIRE(Result.Total == Expected.size());
            REQUIRE(Result.Entities.size() == std::min<size_t>(97, Expected.size() - Found.size()));
            Found.insert(Found.end(), Result.Entities.begin(), Result.Entities.end());
        } while (Found.size() < Expected.size());
        REQUIRE(Found == Expected);

        // Past the end, and only the count
        Page.Skip = Expected.size() + 5;
        REQUIRE(FindEntities(Storage, Page).Entities.empty());
        REQUIRE(FindEntities(Storage, Search).Entities.empty());
        REQUIRE(FindEntities(Storage, Search).Total == Expected.size());
    }
}
#endif // WITH_DEV_TOOLS
