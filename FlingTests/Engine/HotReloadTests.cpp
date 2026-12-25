#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "Ecs/SystemBase.h"
#include "Game.h"
#include "GameLane.h"
#include "Logger.h"
#include "Strings/String.h"
#include "World.h"

#include <algorithm>
#include <catch2/catch_all.hpp>
#include <memory>
#include <vector>

// Two versions of one game's code. In a real reload each is in its own library; here they are
// two namespaces whose types have the same saved names, which is all that the world compares.

#if WITH_HOT_RELOAD

using Fling::Entity;
using Fling::String;

namespace
{
    constexpr uint32 TestSimHz = 60;
    constexpr float OneTickFrame = 0.017f;

    /** The calls that the systems and the games got, in order. */
    std::vector<String> g_Calls;

    bool Called(const char* t_Call)
    {
        return std::ranges::find(g_Calls, t_Call) != g_Calls.end();
    }

    class ReloadTestGame : public Fling::Game
    {
    public:
        void Init(Fling::EntityStorage&) override { g_Calls.push_back("Init"); }
        void OnStartGame(Fling::EntityStorage&) override { g_Calls.push_back("OnStartGame"); }
        void OnStopGame(Fling::EntityStorage&) override { g_Calls.push_back("OnStopGame"); }
        void Shutdown(Fling::EntityStorage&) override { g_Calls.push_back("Shutdown"); }
        void OnHotReload(Fling::EntityStorage&) override { g_Calls.push_back("OnHotReload"); }
    };
} // namespace

namespace HotOld
{
    using namespace Fling;

    struct Mover
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Mover"};
        float Speed = 1.0f;
        Entity Target;
        String Label;
        int32 Laps = 0;
    };

    struct Frozen
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Frozen", .Kind = ComponentKind::Tag};
    };

    struct Glow
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Glow", .Storage = ComponentStorage::Sparse};
        float Power = 0.0f;
    };

    struct Shield
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Shield", .Storage = ComponentStorage::Enableable};
        float Points = 0.0f;
    };

    struct Score
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Score", .Kind = ComponentKind::Singleton};
        int32 Points = 0;
    };

    /** Same in both versions. */
    struct Same
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Same"};
        float Value = 0.0f;
    };

    /** Not in the new version. */
    struct Dropped
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Dropped"};
        int32 Value = 0;
    };

    /** The new version calls it Hot.Armor. */
    struct Plate
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Plate"};
        int32 Points = 0;
    };

    class MoverSystem final : public System<MoverSystem, Access<Write<Mover>, Write<Score>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.MoverSystem", .In = Order::Simulation};
        void OnCreate(Setup&) const { g_Calls.push_back("old Mover create"); }
        void OnDestroy(Setup&) const { g_Calls.push_back("old Mover destroy"); }
        void OnPlayBegin(Context&) const { g_Calls.push_back("old Mover begin"); }
        void OnPlayEnd(Context&) const { g_Calls.push_back("old Mover end"); }
        void FixedUpdate(Context& ctx) const
        {
            ctx.Singleton<Score>().Points += 1;
            ctx.Query<Mover>().Each([](Entity, Mover& t_Mover) { t_Mover.Laps += 1; });
        }
    };

    class GoneSystem final : public System<GoneSystem, Access<Read<Dropped>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.GoneSystem", .In = Order::Simulation};
        void OnPlayEnd(Context&) const { g_Calls.push_back("Gone end"); }
        void FixedUpdate(Context&) const {}
    };

    class Game : public ReloadTestGame
    {
    public:
        void Register(ModuleRegistration& t_Modules) override
        {
            t_Modules.Component<Mover>(
                [](TypeBuilder<Mover>& t)
                {
                    t.Field("speed", &Mover::Speed);
                    t.Field("target", &Mover::Target);
                    t.Field("label", &Mover::Label);
                    t.Field("laps", &Mover::Laps).Transient();
                });
            t_Modules.Component<Frozen>();
            t_Modules.Component<Glow>([](TypeBuilder<Glow>& t) { t.Field("power", &Glow::Power); });
            t_Modules.Component<Shield>([](TypeBuilder<Shield>& t) { t.Field("points", &Shield::Points); });
            t_Modules.Component<Score>([](TypeBuilder<Score>& t) { t.Field("points", &Score::Points); });
            t_Modules.Component<Same>([](TypeBuilder<Same>& t) { t.Field("value", &Same::Value); });
            t_Modules.Component<Dropped>([](TypeBuilder<Dropped>& t) { t.Field("value", &Dropped::Value); });
            t_Modules.Component<Plate>([](TypeBuilder<Plate>& t) { t.Field("points", &Plate::Points); });
            t_Modules.System<MoverSystem>();
            t_Modules.System<GoneSystem>();
        }
    };
} // namespace HotOld

namespace HotNew
{
    using namespace Fling;

    /** Reordered, grown, and one field renamed. */
    struct Mover
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Mover"};
        String Label;
        glm::vec3 Axis{0.0f, 1.0f, 0.0f};
        float Velocity = 1.0f;
        int32 Laps = 0;
        Entity Target;
        float Height = 7.0f;
    };

    /** Was a tag. */
    struct Frozen
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Frozen"};
        float Seconds = 2.5f;
    };

    struct Glow
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Glow", .Storage = ComponentStorage::Sparse};
        glm::vec4 Color{1.0f};
        float Power = 0.0f;
    };

    struct Shield
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Shield", .Storage = ComponentStorage::Enableable};
        /** Was a float. */
        double Points = 0.0;
        int32 Level = 3;
        int32 Charges = 4;
    };

    struct Score
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Score", .Kind = ComponentKind::Singleton};
        int32 Best = 50;
        int32 Points = 0;
    };

    struct Same
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Same"};
        float Value = 0.0f;
    };

    /** New, and required by Armor. */
    struct Body
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Body"};
        float Mass = 12.0f;
    };

    struct Armor
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Armor"};
        using Requires = TypeList<Body>;
        int32 Points = 0;
        int32 Type = 9;
    };

    class MoverSystem final : public System<MoverSystem, Access<Write<Mover>, Write<Score>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.MoverSystem", .In = Order::Simulation};
        void OnCreate(Setup&) const { g_Calls.push_back("new Mover create"); }
        void OnDestroy(Setup&) const { g_Calls.push_back("new Mover destroy"); }
        void OnPlayBegin(Context&) const { g_Calls.push_back("new Mover begin"); }
        void OnPlayEnd(Context&) const { g_Calls.push_back("new Mover end"); }
        void FixedUpdate(Context& ctx) const
        {
            ctx.Singleton<Score>().Points += 100;
            ctx.Query<Mover>().Each([](Entity, Mover& t_Mover) { t_Mover.Laps += 1000; });
        }
    };

    class AddedSystem final : public System<AddedSystem, Access<Write<Body>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.AddedSystem", .In = Order::Simulation};
        void OnPlayBegin(Context&) const { g_Calls.push_back("Added begin"); }
        void FixedUpdate(Context&) const {}
    };

    /** A frame system, so that Inline and Threaded play publish the changed type. */
    class ShowSystem final : public System<ShowSystem, Access<Read<Mover>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.ShowSystem", .In = Order::Presentation};
        void Update(Context&) const {}
    };

    class Game : public ReloadTestGame
    {
    public:
        void Register(ModuleRegistration& t_Modules) override
        {
            t_Modules.Component<Mover>(
                [](TypeBuilder<Mover>& t)
                {
                    t.Field("label", &Mover::Label);
                    t.Field("axis", &Mover::Axis);
                    t.Field("velocity", &Mover::Velocity).FormerNames({"speed"});
                    t.Field("laps", &Mover::Laps).Transient();
                    t.Field("target", &Mover::Target);
                    t.Field("height", &Mover::Height);
                });
            t_Modules.Component<Frozen>([](TypeBuilder<Frozen>& t) { t.Field("seconds", &Frozen::Seconds); });
            t_Modules.Component<Glow>(
                [](TypeBuilder<Glow>& t)
                {
                    t.Field("color", &Glow::Color);
                    t.Field("power", &Glow::Power);
                });
            t_Modules.Component<Shield>(
                [](TypeBuilder<Shield>& t)
                {
                    t.Field("points", &Shield::Points);
                    t.Field("level", &Shield::Level);
                    t.Field("charges", &Shield::Charges);
                });
            t_Modules.Component<Score>(
                [](TypeBuilder<Score>& t)
                {
                    t.Field("best", &Score::Best);
                    t.Field("points", &Score::Points);
                });
            t_Modules.Component<Same>([](TypeBuilder<Same>& t) { t.Field("value", &Same::Value); });
            t_Modules.Component<Body>([](TypeBuilder<Body>& t) { t.Field("mass", &Body::Mass); });
            t_Modules.Component<Armor>(
                [](TypeBuilder<Armor>& t)
                {
                    t.FormerNames({"Hot.Plate"});
                    t.Field("points", &Armor::Points);
                    t.Field("type", &Armor::Type);
                });
            t_Modules.System<MoverSystem>();
            t_Modules.System<AddedSystem>();
            t_Modules.System<ShowSystem>();
        }
    };

    /** Two systems write one type with no order between them. */
    class OtherMoverSystem final : public System<OtherMoverSystem, Access<Write<Mover>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Hot.OtherMoverSystem", .In = Order::Simulation};
        void FixedUpdate(Context&) const {}
    };

    class BadScheduleGame : public Game
    {
    public:
        void Register(ModuleRegistration& t_Modules) override
        {
            Game::Register(t_Modules);
            t_Modules.System<OtherMoverSystem>();
        }
    };
} // namespace HotNew

/** Another Kind for a saved name of the old game. */
namespace HotBad
{
    using namespace Fling;

    struct Same
    {
        static constexpr ComponentInfo Component{.Name = "Hot.Same", .Kind = ComponentKind::Singleton};
        float Value = 0.0f;
    };

    class Game : public ReloadTestGame
    {
    public:
        void Register(ModuleRegistration& t_Modules) override
        {
            t_Modules.Component<Same>([](TypeBuilder<Same>& t) { t.Field("value", &Same::Value); });
        }
    };
} // namespace HotBad

namespace
{
    using namespace Fling;

    /** One process runs each case many times: the saved names go back to the old game's types. */
    template <typename... Ts>
    void UseTypes()
    {
        (Detail::ReplaceComponentType(Detail::MakeComponentOps<Ts>()), ...);
    }

    std::unique_ptr<World> MakeOldWorld(const ExecMode t_Mode)
    {
        Logger::Get().Init();
        Logger::GetCurrentConsole()->set_level(spdlog::level::off);
        Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
        UseTypes<HotOld::Mover,
                 HotOld::Frozen,
                 HotOld::Glow,
                 HotOld::Shield,
                 HotOld::Score,
                 HotOld::Same,
                 HotOld::Dropped,
                 HotOld::Plate>();
        g_Calls.clear();
        auto Made = std::make_unique<World>(std::make_shared<HotOld::Game>());
        RegisterEngine(Made->GetModules());
        Made->SetExecMode(t_Mode);
        Made->SetSystemRunnerConfig(SystemRunnerConfig{.SimHz = TestSimHz});
        Made->SetGameLaneDesc(GameLaneDesc{.Pacing = GameLanePacing::Stepped});
        REQUIRE(Made->Init());
        return Made;
    }

    /** One tick and one frame. */
    void RunTick(World& t_World)
    {
        t_World.Update(OneTickFrame);
        if (t_World.GetGameLane() != nullptr)
        {
            t_World.StepGameLane(1);
        }
    }
} // namespace

TEST_CASE("A hot reload keeps the entities and converts the changed components", "[world][hotreload]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    const std::unique_ptr<World> Game = MakeOldWorld(Mode);
    EntityStorage& Storage = Game->GetStorage();

    // More than one chunk of rows, with holes from destroyed entities
    std::vector<Entity> Movers;
    for (int i = 0; i < 1000; ++i)
    {
        const Entity Each = Storage.Create();
        HotOld::Mover& Added = Storage.Add<HotOld::Mover>(Each);
        Added.Speed = static_cast<float>(i) + 0.1f;
        Added.Label = "a label that is too long for the small buffer " + std::to_string(i);
        Added.Target = i > 0 ? Movers.back() : Entity::Null;
        Storage.Add<HotOld::Same>(Each).Value = static_cast<float>(i);
        if (i % 2 == 0)
        {
            Storage.Add<HotOld::Glow>(Each).Power = static_cast<float>(i);
            Storage.Add<HotOld::Frozen>(Each);
        }
        if (i % 3 == 0)
        {
            Storage.Add<HotOld::Shield>(Each).Points = 0.5f;
            Storage.SetEnabled<HotOld::Shield>(Each, i % 2 == 0);
        }
        if (i % 5 == 0)
        {
            Storage.Add<HotOld::Dropped>(Each);
            Storage.Add<HotOld::Plate>(Each).Points = i;
        }
        Movers.push_back(Each);
    }
    Storage.Destroy(Movers[7]);
    // An entity that loses a type or gets one moves to another archetype. The others keep their order
    const auto Stays = [&Movers](const Entity t_Entity)
    {
        return (std::ranges::find(Movers, t_Entity) - Movers.begin()) % 5 != 0;
    };
    std::vector<Entity> OrderBefore;
    Storage.View<HotOld::Mover>().Each(
        [&](const Entity e, HotOld::Mover&)
        {
            if (Stays(e))
            {
                OrderBefore.push_back(e);
            }
        });

    Game->RequestGameStart();
    for (int i = 0; i < 4; ++i)
    {
        RunTick(*Game);
    }
    const uint64 TicksBefore = Game->GetTickCount();
    REQUIRE(TicksBefore >= 3);
    g_Calls.clear();

    String Report;
    REQUIRE(Game->ReloadGame(std::make_shared<HotNew::Game>(), Report));
    INFO(Report);
    CHECK(Game->IsPlaying());
    CHECK(Game->GetTickCount() == TicksBefore);
    CHECK(Game->IsPresentingCopy() == (Mode != ExecMode::Direct));

    // The game thread has run nothing yet: Stepped waits. The check runs with no owner lane
    const Lane Owner = Storage.Native().OwnerLane();
    Storage.SetOwnerLane(Lane::None);
    std::vector<Entity> OrderAfter;
    Storage.View<HotNew::Mover>().Each(
        [&](const Entity e, HotNew::Mover&)
        {
            if (Stays(e))
            {
                OrderAfter.push_back(e);
            }
        });
    CHECK((OrderAfter == OrderBefore));
    bool AllSame = true;
    for (int i = 0; i < 1000; ++i)
    {
        if (i == 7)
        {
            CHECK_FALSE(Storage.IsValid(Movers[7]));
            continue;
        }
        const Entity Each = Movers[static_cast<size_t>(i)];
        const HotNew::Mover& Moved = Storage.Get<HotNew::Mover>(Each);
        AllSame = AllSame && Moved.Velocity == static_cast<float>(i) + 0.1f && Moved.Height == 7.0f &&
                  Moved.Axis == glm::vec3(0.0f, 1.0f, 0.0f) && Moved.Laps == static_cast<int32>(TicksBefore) &&
                  Moved.Label == "a label that is too long for the small buffer " + std::to_string(i) &&
                  Moved.Target == (i > 0 ? Movers[static_cast<size_t>(i - 1)] : Entity::Null);
        AllSame = AllSame && Storage.Get<HotNew::Same>(Each).Value == static_cast<float>(i);
        AllSame = AllSame && Storage.Has<HotNew::Glow>(Each) == (i % 2 == 0) &&
                  Storage.Has<HotNew::Frozen>(Each) == (i % 2 == 0);
        if (i % 2 == 0)
        {
            AllSame = AllSame && Storage.Get<HotNew::Glow>(Each).Power == static_cast<float>(i) &&
                      Storage.Get<HotNew::Glow>(Each).Color == glm::vec4(1.0f) &&
                      Storage.Get<HotNew::Frozen>(Each).Seconds == 2.5f;
        }
        if (i % 3 == 0)
        {
            const HotNew::Shield& Shield = Storage.Get<HotNew::Shield>(Each);
            AllSame = AllSame && Shield.Points == 0.5 && Shield.Level == 3 && Shield.Charges == 4 &&
                      Storage.IsEnabled<HotNew::Shield>(Each) == (i % 2 == 0);
        }
        // Renamed, with a component that the new type requires
        AllSame = AllSame && Storage.Has<HotNew::Armor>(Each) == (i % 5 == 0) &&
                  Storage.Has<HotNew::Body>(Each) == (i % 5 == 0) && !Storage.Has<HotOld::Dropped>(Each) &&
                  !Storage.Has<HotOld::Plate>(Each);
        if (i % 5 == 0)
        {
            AllSame = AllSame && Storage.Get<HotNew::Armor>(Each).Points == i &&
                      Storage.Get<HotNew::Armor>(Each).Type == 9 && Storage.Get<HotNew::Body>(Each).Mass == 12.0f;
        }
    }
    CHECK(AllSame);
    const int32 PointsBefore = static_cast<int32>(TicksBefore);
    CHECK(Storage.Singleton<HotNew::Score>().Points == PointsBefore);
    CHECK(Storage.Singleton<HotNew::Score>().Best == 50);
    Storage.SetOwnerLane(Owner);

    // The play session went on: only the systems that came or went began or ended it
    CHECK(Called("Gone end"));
    CHECK(Called("Added begin"));
    CHECK(Called("old Mover destroy"));
    CHECK(Called("new Mover create"));
    CHECK(Called("OnHotReload"));
    for (const char* Never : {"old Mover end", "new Mover begin", "Init", "OnStartGame", "OnStopGame", "Shutdown"})
    {
        CHECK_FALSE(Called(Never));
    }

    // The new code runs, on the next tick numbers
    for (int i = 0; i < 3; ++i)
    {
        RunTick(*Game);
    }
    const uint64 NewTicks = Game->GetTickCount() - TicksBefore;
    CHECK(NewTicks >= 2);
    Game->RequestGameStop();
    // Stop restores the entities of the play start, which the old game saved
    Game->Update(0.0f);
    REQUIRE_FALSE(Game->IsPlaying());
    CHECK(Called("new Mover end"));
    CHECK(Storage.Count<HotNew::Mover>() == 999);
    CHECK(Storage.Get<HotNew::Mover>(Movers[20]).Velocity == 20.1f);
    Game->Shutdown();
}

TEST_CASE("A hot reload that is refused does not change the running game", "[world][hotreload]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded);
    const std::unique_ptr<World> Game = MakeOldWorld(Mode);
    const Entity Each = Game->GetStorage().Create();
    Game->GetStorage().Add<HotOld::Mover>(Each).Speed = 3.0f;
    Game->RequestGameStart();
    RunTick(*Game);
    g_Calls.clear();

    String Report;
    CHECK_FALSE(Game->ReloadGame(std::make_shared<HotNew::BadScheduleGame>(), Report));
    CHECK(Report.find("Hot.OtherMoverSystem") != String::npos);
    CHECK_FALSE(Game->ReloadGame(std::make_shared<HotBad::Game>(), Report));
    CHECK(Report.find("'Hot.Same' has another Kind") != String::npos);

    CHECK(g_Calls.empty());
    const uint64 TicksBefore = Game->GetTickCount();
    RunTick(*Game);
    RunTick(*Game);
    CHECK(Game->GetTickCount() > TicksBefore);
    Game->RequestGameStop();
    Game->Update(0.0f);
    CHECK(Called("old Mover end"));
    CHECK(Game->GetStorage().Get<HotOld::Mover>(Each).Speed == 3.0f);
    Game->Shutdown();
}

TEST_CASE("A hot reload works in Edit, and back to the first version", "[world][hotreload]")
{
    const std::unique_ptr<World> Game = MakeOldWorld(ExecMode::Direct);
    EntityStorage& Storage = Game->GetStorage();
    const Entity Each = Storage.Create();
    Storage.Add<HotOld::Mover>(Each).Speed = 3.0f;
    Storage.Add<HotOld::Dropped>(Each).Value = 5;

    String Report;
    REQUIRE(Game->ReloadGame(std::make_shared<HotNew::Game>(), Report));
    CHECK_FALSE(Game->IsPlaying());
    CHECK_FALSE(Called("Added begin"));
    CHECK(Storage.Get<HotNew::Mover>(Each).Velocity == 3.0f);
    Storage.Get<HotNew::Mover>(Each).Label = "kept";

    // The old name has no former name in the old game, so the renamed field gets its default
    REQUIRE(Game->ReloadGame(std::make_shared<HotOld::Game>(), Report));
    CHECK(Storage.Get<HotOld::Mover>(Each).Speed == 1.0f);
    CHECK(Storage.Get<HotOld::Mover>(Each).Label == "kept");
    CHECK_FALSE(Storage.Has<HotOld::Dropped>(Each));
    // An archetype with the dropped type stays, with no rows. It must have the layout of the type now
    Storage.Add<HotOld::Dropped>(Each).Value = 6;
    CHECK(Storage.Get<HotOld::Dropped>(Each).Value == 6);
    Game->Shutdown();
}

#endif // WITH_HOT_RELOAD
