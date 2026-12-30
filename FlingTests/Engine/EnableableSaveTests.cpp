#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/StateHash.h"
#include "Game.h"
#include "Json.h"
#include "Logger.h"
#include "Strings/String.h"
#include "World.h"

#include <catch2/catch_all.hpp>
#include <memory>

// Whether an Enableable component is on is part of the state: levels, play sessions, the state hash and dumps have it.

using namespace Fling;

namespace
{
    struct Shield
    {
        static constexpr ComponentInfo Component{.Name = "Test.Shield", .Storage = ComponentStorage::Enableable};
        int32 Strength = 5;
    };

    struct Plain
    {
        static constexpr ComponentInfo Component{.Name = "Test.Plain"};
        int32 Value = 1;
    };

    class ShieldGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}

        void Register(ModuleRegistration& t_Modules) override
        {
            RegisterEngine(t_Modules);
            t_Modules.Component<Shield>([](TypeBuilder<Shield>& t_Type)
                                        { t_Type.Field("strength", &Shield::Strength); });
            t_Modules.Component<Plain>([](TypeBuilder<Plain>& t_Type) { t_Type.Field("value", &Plain::Value); });
        }

        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    std::shared_ptr<World> MakeWorld()
    {
        Logger::Get().Init();
        Logger::GetCurrentConsole()->set_level(spdlog::level::off);
        Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
        const std::shared_ptr<World> Made = std::make_shared<World>(std::make_shared<ShieldGame>());
        Made->SetExecMode(ExecMode::Direct);
        REQUIRE(Made->Init());
        return Made;
    }

    /** Load a level with one entity, which has a Shield with this object. */
    Entity LoadShield(World& t_World, const StringView t_Shield)
    {
        const Json Doc =
            Json::Parse(R"({"version": 1, "entities": [{"name": "A", "Test.Shield": )" + String(t_Shield) + "}]}");
        REQUIRE(t_World.LoadFromJson(Doc, "Test"));
        Entity Found = Entity::Null;
        t_World.GetStorage().EachEntity([&Found](const Entity t_Entity) { Found = t_Entity; });
        REQUIRE(t_World.GetStorage().Has<Shield>(Found));
        return Found;
    }
} // namespace

TEST_CASE("A level says whether an Enableable component starts on or off", "[ecs][level]")
{
    const std::shared_ptr<World> Level = MakeWorld();
    EntityStorage& Storage = Level->GetStorage();

    const Entity Off = LoadShield(*Level, R"({"strength": 7, "$enabled": false})");
    CHECK_FALSE(Storage.IsEnabled<Shield>(Off));
    CHECK(Storage.Get<Shield>(Off).Strength == 7);
    CHECK(Storage.View<Shield>().Empty());

    CHECK(Storage.IsEnabled<Shield>(LoadShield(*Level, R"({"strength": 7, "$enabled": true})")));
    // A level from before the key, and a value that is not a boolean
    CHECK(Storage.IsEnabled<Shield>(LoadShield(*Level, R"({"strength": 7})")));
    CHECK(Storage.IsEnabled<Shield>(LoadShield(*Level, R"({"strength": 7, "$enabled": 0})")));
}

TEST_CASE("A saved level has the state of each Enableable component", "[ecs][level]")
{
    const std::shared_ptr<World> Level = MakeWorld();
    EntityStorage& Storage = Level->GetStorage();
    const Entity Each = Storage.Create();
    Storage.Add<Shield>(Each);
    Storage.Add<Plain>(Each);

    for (const bool bOn : {true, false})
    {
        Storage.SetEnabled<Shield>(Each, bOn);
        Json Doc;
        REQUIRE(Level->SaveToJson(Doc, "Test"));
        const Json Saved = Doc.Get("entities").At(0);
        REQUIRE(Saved.Get("Test.Shield").Get("$enabled").IsBool());
        CHECK(Saved.Get("Test.Shield").GetBool("$enabled", !bOn) == bOn);
        CHECK_FALSE(Saved.Get("Test.Plain").Contains("$enabled"));

        Json Dump;
        REQUIRE(Level->SaveStateToJson(Dump, 0));
        CHECK(Dump.Get("entities").At(0).Get("Test.Shield").GetBool("$enabled", !bOn) == bOn);

        const std::shared_ptr<World> Copy = MakeWorld();
        REQUIRE(Copy->LoadFromJson(Json::Parse(Doc.Dump()), "Test"));
        CHECK(Copy->GetStorage().View<Shield>().Empty() == !bOn);
    }
}

TEST_CASE("The state hash has the state of an Enableable component", "[ecs][hash]")
{
    const std::shared_ptr<World> Level = MakeWorld();
    EntityStorage& Storage = Level->GetStorage();
    const Entity Each = Storage.Create();
    Storage.Add<Shield>(Each);

    const uint64 On = HashSimulationState(Storage, Level->GetTypes());
    Storage.SetEnabled<Shield>(Each, false);
    CHECK(HashSimulationState(Storage, Level->GetTypes()) != On);
    Storage.SetEnabled<Shield>(Each, true);
    CHECK(HashSimulationState(Storage, Level->GetTypes()) == On);
}

TEST_CASE("Stopping play gives back the state of an Enableable component", "[ecs][play]")
{
    const std::shared_ptr<World> Level = MakeWorld();
    const Entity Each = LoadShield(*Level, R"({"$enabled": false})");

    Level->RequestGameStart();
    Level->Update(0.05f);
    Level->GetStorage().SetEnabled<Shield>(Each, true);
    Level->RequestGameStop();
    Level->Update(0.05f);

    REQUIRE(Level->GetStorage().Has<Shield>(Each));
    CHECK_FALSE(Level->GetStorage().IsEnabled<Shield>(Each));
}
