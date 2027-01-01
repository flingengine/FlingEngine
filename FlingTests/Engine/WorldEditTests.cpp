#if WITH_DEV_TOOLS
#include "Components/EntityGuid.h"
#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "DevTools/DevTools.h"
#include "Ecs/WorldEdit.h"
#include "HierarchyUtil.h"
#include "ThreadedWorldHarness.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <tuple>

// Edits of the world from outside the simulation: the checks of each field, and that a recording
// keeps them and a replay makes them again before the same tick, in every exec mode.

namespace
{
    using namespace Fling;
    using namespace ThreadedTest;
    using Catch::Matchers::ContainsSubstring;

    enum class Color : uint8
    {
        Red,
        Green,
    };

    /** One field of each kind. */
    struct AllKinds
    {
        static constexpr ComponentInfo Component{.Name = "AllKinds"};
        using Requires = TypeList<Transform>;

        bool Flag = false;
        int32 Small = 0;
        uint32 Count = 0;
        int64 Big = 0;
        uint64 Huge = 0;
        float Ranged = 1.0f;
        double Exact = 0.0;
        Name Label;
        glm::vec2 Pair{0.0f};
        glm::vec3 Tint{0.0f};
        Color Paint = Color::Red;
        Entity Target = Entity::Null;
        float Fixed = 0.0f;
        float Cache = 0.0f;
    };

    class WorldEditFixture
    {
    public:
        WorldEditFixture()
        {
            Logger::Get().Init();
            Logger::GetCurrentConsole()->set_level(spdlog::level::off);
            RegisterEngine(m_Modules);
            m_Modules.Component<AllKinds>(
                [](TypeBuilder<AllKinds>& t_Type)
                {
                    t_Type.Version(3).Upgrade(1, [](Json& t_Data) { t_Data.Set("small", 99); });
                    t_Type.Upgrade(2, [](Json& t_Data) { t_Data.Set("small", 99); });
                    t_Type.Field("flag", &AllKinds::Flag);
                    t_Type.Field("small", &AllKinds::Small).Range(-5.0f, 5.0f);
                    t_Type.Field("count", &AllKinds::Count);
                    t_Type.Field("big", &AllKinds::Big);
                    t_Type.Field("huge", &AllKinds::Huge);
                    t_Type.Field("ranged", &AllKinds::Ranged).Range(0.5f, 2.0f);
                    t_Type.Field("exact", &AllKinds::Exact);
                    t_Type.Field("label", &AllKinds::Label);
                    t_Type.Field("pair", &AllKinds::Pair);
                    t_Type.Field("tint", &AllKinds::Tint).Range(0.0f, 1.0f);
                    t_Type.Field("paint", &AllKinds::Paint).Enum<Color>({{"red", Color::Red}, {"green", Color::Green}});
                    t_Type.Field("target", &AllKinds::Target);
                    t_Type.Field("fixed", &AllKinds::Fixed).ReadOnly();
                    t_Type.Field("cache", &AllKinds::Cache).Transient();
                });
            m_Modules.OnEdited([this](EntityStorage&, const Entity t_Entity, const TypeDesc& t_Type)
                               { Edited.push_back(EntityToText(t_Entity) + " " + t_Type.Name); });
            Types = TypeRegistry::Build(m_Modules);
            REQUIRE(Types.Ok());
        }

        WorldEditResult Edit(const StringView t_Text)
        {
            Json Doc;
            String Error;
            REQUIRE(Json::TryParse(t_Text, Doc, Error));
            return ApplyWorldEdit(Storage, Types, Doc);
        }

        Entity Make(const StringView t_Text)
        {
            const WorldEditResult Result = Edit(t_Text);
            INFO(Result.Error);
            REQUIRE(Result.Ok);
            return Result.Target;
        }

        String ErrorOf(const StringView t_Text)
        {
            const WorldEditResult Result = Edit(t_Text);
            REQUIRE_FALSE(Result.Ok);
            return Result.Error;
        }

        EntityStorage Storage;
        TypeRegistry Types;
        std::vector<String> Edited;

    private:
        SystemRegistry m_Systems;
        ModuleRegistration m_Modules{m_Systems};
    };
} // namespace

TEST_CASE("World edit: spawn sets the fields and adds what the components need", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Target = World.Make(R"({"op":"spawn","name":"Target"})");
    const Entity Made = World.Make(R"({"op":"spawn","name":"Made","components":{"AllKinds":{
        "flag":true,"small":-5,"count":4000000000,"big":-9000000000,"huge":18446744073709551615,"ranged":0.5,
        "exact":0.1,"label":"text","pair":[1,2],"tint":[0,0.5,1],"paint":"green","target":"Target"}}})");
    const AllKinds& Kinds = World.Storage.Get<AllKinds>(Made);
    CHECK(Kinds.Flag);
    CHECK(Kinds.Small == -5); // Not 99: the fields are at the version of now, so no upgrade runs
    CHECK(Kinds.Count == 4000000000u);
    CHECK(Kinds.Big == -9000000000);
    CHECK(Kinds.Huge == ~uint64(0));
    CHECK(Kinds.Ranged == 0.5f);
    CHECK(Kinds.Exact == 0.1);
    CHECK(Kinds.Label.ToView() == "text");
    CHECK(Kinds.Pair == glm::vec2(1, 2));
    CHECK(Kinds.Tint == glm::vec3(0, 0.5f, 1));
    CHECK(Kinds.Paint == Color::Green);
    CHECK(Kinds.Target == Target);
    CHECK(World.Storage.Has<Transform>(Made));
    CHECK(World.Storage.Get<NameComponent>(Made).Name.ToView() == "Made");
    CHECK(World.Edited == std::vector<String>{EntityToText(Made) + " AllKinds"});

    // What a read gives can go back in an edit
    const Json Shown = DescribeComponent(World.Storage, *World.Types.Find<AllKinds>(), Made);
    CHECK(Shown.GetString("target") == EntityToText(Target));
    CHECK(Shown.GetString("paint") == "green");
    CHECK(Shown.Contains("cache"));
    CHECK_FALSE(Shown.Contains("$v"));
}

TEST_CASE("World edit: set changes only the fields that it names", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Made =
        World.Make(R"({"op":"spawn","name":"A","components":{"AllKinds":{"count":3,"ranged":1.5,"target":null}}})");
    World.Make(R"({"op":"set","entity":"A","components":{"AllKinds":{"count":4},"Transform":{"position":[1,2,3]}}})");
    CHECK(World.Storage.Get<AllKinds>(Made).Count == 4);
    CHECK(World.Storage.Get<AllKinds>(Made).Ranged == 1.5f);
    CHECK(World.Storage.Get<Transform>(Made).Position == glm::vec3(1, 2, 3));
    CHECK(World.Storage.Get<Transform>(Made).Scale == glm::vec3(1, 1, 1));
    // Version 1 of a Transform had degrees: a quaternion must not go through that upgrade
    World.Make(R"({"op":"set","entity":"A","components":{"Transform":{"rotation":[0,1,0,0]}}})");
    CHECK(World.Storage.Get<Transform>(Made).Rotation == glm::quat(0, 0, 1, 0));
}

TEST_CASE("World edit: an edit with one mistake changes nothing, and the error says what is valid", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Made = World.Make(R"({"op":"spawn","name":"A","components":{"AllKinds":{"count":3}}})");
    const auto [Fields, Expected] = GENERATE(table<String, String>({
        {R"("flag":1)", "AllKinds.flag must be true or false, not 1"},
        {R"("small":6)", "AllKinds.small must be a whole number from -5 to 5, not 6"},
        {R"("small":1.5)", "AllKinds.small must be a whole number"},
        {R"("count":-1)", "AllKinds.count must be a whole number from 0 to 4294967295, not -1"},
        {R"("count":4294967296)", "AllKinds.count must be a whole number"},
        {R"("big":9223372036854775808)", "AllKinds.big must be a whole number"},
        {R"("ranged":2.5)", "AllKinds.ranged must be a number from 0.5 to 2, not 2.5"},
        {R"("ranged":true)", "AllKinds.ranged must be a number"},
        {R"("exact":"1")", "AllKinds.exact must be a number, not \"1\""},
        {R"("label":7)", "AllKinds.label must be text, not 7"},
        {R"("pair":[1,2,3])", "AllKinds.pair must be 2 numbers [x, y], not [1,2,3]"},
        {R"("pair":[1,1e39])", "AllKinds.pair must be 2 numbers"},
        {R"("tint":[0,0,1.1])", "AllKinds.tint must be 3 numbers [x, y, z], each from 0 to 1"},
        {R"("tint":[0,0,true])", "AllKinds.tint must be 3 numbers"},
        {R"("paint":"blue")", "AllKinds.paint must be one of: red, green, not \"blue\""},
        {R"("target":"B")", "AllKinds.target: there is no entity 'B'"},
        {R"("target":3)", "AllKinds.target must be an entity"},
        {R"("fixed":1)", "AllKinds.fixed is read-only"},
        {R"("cache":1)", "AllKinds.cache is read-only"},
        {R"("contu":1)", "AllKinds has no field 'contu'. The fields are: flag, small, count"},
    }));
    CAPTURE(Fields);
    const String Error = World.ErrorOf(R"({"op":"set","entity":"A","components":{"AllKinds":{"count":9,)" + Fields +
                                       R"(},"Transform":{"position":[1,1,1]}}})");
    CHECK_THAT(Error, ContainsSubstring(Expected));
    CHECK(World.Storage.Get<AllKinds>(Made).Count == 3);
    CHECK(World.Storage.Get<Transform>(Made).Position == glm::vec3(0, 0, 0));
}

TEST_CASE("World edit: the other mistakes", "[worldedit]")
{
    WorldEditFixture World;
    World.Make(R"({"op":"spawn","name":"A"})");
    World.Make(R"({"op":"spawn","name":"A"})");
    const auto [Edit, Expected] = GENERATE(table<String, String>({
        {R"({"op":"jump"})", "\"op\" must be one of: spawn, set, add, remove, rename, duplicate, destroy, not 'jump'"},
        {R"([1])", "\"op\" must be"},
        {R"({"op":"spawn","components":{"Nope":{}}})", "no component type 'Nope'. The types are: AllKinds"},
        {R"({"op":"spawn","components":{"Transform":1}})", "Transform must be an object"},
        {R"({"op":"spawn","components":[]})", "\"components\" must be an object"},
        {R"({"op":"spawn","components":{"LocalToWorld":{}}})", "LocalToWorld cannot be edited"},
        {R"({"op":"spawn","components":{"EntityGuid":{"value":1}}})", "EntityGuid cannot be edited"},
        {R"({"op":"spawn","components":{"AppRequests":{}}})", "AppRequests cannot be edited"},
        {R"({"op":"spawn","components":{"Transform":{"rotation":[0,0,0,2]}}})", "of length 1"},
        {R"({"op":"spawn","name":5})", "\"name\" must be text"},
        {R"({"op":"spawn","entity":"0:0"})", "a spawn has no \"entity\""},
        {R"({"op":"set","entity":"0:0"})", "\"components\" must be an object"},
        {R"({"op":"set","entity":"0:0","components":{"Transform":{}}})", "entity 0:0 has no Transform"},
        {R"({"op":"add","entity":"0:0","components":{"Nope":{}}})", "no component type 'Nope'"},
        {R"({"op":"remove","entity":"0:0","component":"Transform"})", "0:0 has no component 'Transform'"},
        {R"({"op":"rename","entity":"0:0","name":""})", "\"name\" must be text, and not empty"},
        {R"({"op":"duplicate","entity":"0:0","count":0})", "\"count\" must be a whole number from 1 to 1000"},
        {R"({"op":"duplicate","entity":"0:0","count":1001})", "\"count\" must be"},
        {R"({"op":"duplicate","entity":"0:0","count":-1})", "\"count\" must be"},
        {R"({"op":"duplicate","entity":"0:0","offset":[1,2]})", "\"offset\" must be 3 numbers"},
        {R"({"op":"batch","edits":[]})", "\"edits\" must be a list of 1 to 1000"},
        {R"({"op":"batch"})", "\"edits\" must be a list"},
        {R"({"op":"batch","edits":[{"op":"batch","edits":[]}]})", "edit 1 of the batch: \"op\" must be one of"},
        {R"({"op":"batch","edits":[7]})", "edit 1 of the batch"},
        {R"({"op":"destroy"})", "\"entity\" must be a handle"},
        {R"({"op":"destroy","entity":"0:7"})", "no entity 0:7"},
        {R"({"op":"destroy","entity":"99999999999:0"})", "no entity '99999999999:0'"},
        {R"({"op":"destroy","entity":""})", "no entity ''"},
        {R"({"op":"destroy","entity":"A"})", "2 entities have the name 'A'. Use a handle: 0:0, 1:0"},
    }));
    CAPTURE(Edit);
    CHECK_THAT(World.ErrorOf(Edit), ContainsSubstring(Expected));
    CHECK(World.Storage.EntityCount() == 2);
}

TEST_CASE("World edit: the parent and the children stay in step", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Top = World.Make(R"({"op":"spawn","name":"Top","components":{"Transform":{}}})");
    const Entity Child = World.Make(R"({"op":"spawn","name":"Child","components":{"Parent":{"value":"Top"}}})");
    REQUIRE(HierarchyUtil::GetParent(World.Storage, Child) == Top);
    REQUIRE(World.Storage.Get<Children>(Top).Value == std::vector<Entity>{Child});

    CHECK_THAT(World.ErrorOf(R"({"op":"set","entity":"Top","components":{"Parent":{"value":"Child"}}})"),
               ContainsSubstring("cannot be its parent"));
    World.Make(R"({"op":"set","entity":"Child","components":{"Parent":{"value":null}}})");
    REQUIRE(HierarchyUtil::GetParent(World.Storage, Child).IsNull());

    World.Make(R"({"op":"set","entity":"Child","components":{"Parent":{"value":"Top"}}})");
    World.Make(R"({"op":"destroy","entity":"Top"})");
    REQUIRE(World.Storage.EntityCount() == 0);
}

TEST_CASE("World edit: add, remove and rename", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Made = World.Make(R"({"op":"spawn","name":"One"})");
    World.Make(R"({"op":"add","entity":"One","components":{"AllKinds":{"count":4}}})");
    REQUIRE(World.Storage.Get<AllKinds>(Made).Count == 4);
    REQUIRE(World.Storage.Has<Transform>(Made));
    CHECK_THAT(World.ErrorOf(R"({"op":"add","entity":"One","components":{"AllKinds":{}}})"),
               ContainsSubstring("already has AllKinds. Use set"));

    CHECK_THAT(World.ErrorOf(R"({"op":"remove","entity":"One","component":"Transform"})"),
               ContainsSubstring("AllKinds needs Transform. Remove AllKinds first"));
    World.Edited.clear();
    World.Make(R"({"op":"remove","entity":"One","component":"AllKinds"})");
    CHECK(World.Edited == std::vector<String>{"0:0 AllKinds"});
    World.Make(R"({"op":"remove","entity":"One","component":"Transform"})");
    CHECK_FALSE(World.Storage.Has<Transform>(Made));

    World.Make(R"({"op":"rename","entity":"One","name":"Two"})");
    CHECK(World.Storage.Get<NameComponent>(Made).Name == Name("Two"));

    World.Make(R"({"op":"spawn","name":"Below","components":{"Parent":{"value":"Two"}}})");
    World.Make(R"({"op":"remove","entity":"Below","component":"Parent"})");
    CHECK_FALSE(World.Storage.Has<Children>(Made));
}

TEST_CASE("World edit: duplicate copies the children and keeps the references inside the copy", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Far = World.Make(R"({"op":"spawn","name":"Far"})");
    const Entity Top = World.Make(
        R"({"op":"spawn","name":"Top","components":{"Parent":{"value":"Far"},"AllKinds":{"count":9,"target":"Far"},
            "Transform":{"position":[1,0,0]}}})");
    World.Make(R"({"op":"spawn","name":"Low","components":{"Parent":{"value":"Top"},"AllKinds":{"target":"Top"}}})");
    World.Make(R"({"op":"spawn","name":"Top_2"})");

    const WorldEditResult Result = World.Edit(R"({"op":"duplicate","entity":"Top","offset":[0,2,0],"count":2})");
    INFO(Result.Error);
    REQUIRE(Result.Ok);
    REQUIRE(Result.Targets.size() == 2);
    // The name Top_2 is taken
    CHECK(World.Storage.Get<NameComponent>(Result.Targets[0]).Name == Name("Top_1"));
    CHECK(World.Storage.Get<NameComponent>(Result.Targets[1]).Name == Name("Top_3"));
    for (size_t i = 0; i < 2; ++i)
    {
        const Entity Copy = Result.Targets[i];
        CHECK(World.Storage.Get<Transform>(Copy).Position == glm::vec3(1, 2.0f * static_cast<float>(i + 1), 0));
        CHECK(World.Storage.Get<AllKinds>(Copy).Count == 9);
        CHECK(World.Storage.Get<AllKinds>(Copy).Target == Far);
        CHECK(HierarchyUtil::GetParent(World.Storage, Copy) == Far);
        const std::vector<Entity> Below = World.Storage.Get<Children>(Copy).Value;
        REQUIRE(Below.size() == 1);
        CHECK(World.Storage.Get<AllKinds>(Below[0]).Target == Copy);
        CHECK(World.Storage.Get<NameComponent>(Below[0]).Name == Name("Low"));
    }
    CHECK(World.Storage.Get<Children>(Top).Value.size() == 1);
    CHECK(World.Storage.EntityCount() == 8);
}

TEST_CASE("World edit: a batch can name what it makes, and is made completely or not at all", "[worldedit]")
{
    WorldEditFixture World;
    const Entity Old = World.Make(R"({"op":"spawn","name":"Old","components":{"AllKinds":{"count":1}}})");
    World.Make(R"({"op":"spawn","name":"OldChild","components":{"Parent":{"value":"Old"}}})");

    SECTION("Valid")
    {
        const WorldEditResult Result = World.Edit(R"({"op":"batch","edits":[
            {"op":"spawn","name":"Wall","components":{"Transform":{}}},
            {"op":"spawn","name":"Door","components":{"Parent":{"value":"Wall"},"AllKinds":{"target":"Wall"}}},
            {"op":"set","entity":"OldChild","components":{"Parent":{"value":"Door"}}},
            {"op":"set","entity":"Old","components":{"AllKinds":{"count":2}}},
            {"op":"destroy","entity":"Old"}]})");
        INFO(Result.Error);
        REQUIRE(Result.Ok);
        REQUIRE(Result.Targets.size() == 5);
        const Entity Wall = Result.Targets[0];
        const Entity Door = Result.Targets[1];
        CHECK(HierarchyUtil::GetParent(World.Storage, Door) == Wall);
        CHECK(World.Storage.Get<AllKinds>(Door).Target == Wall);
        // It got another parent before its old one went
        CHECK(HierarchyUtil::GetParent(World.Storage, Result.Targets[2]) == Door);
        CHECK_FALSE(World.Storage.IsValid(Old));
        CHECK(World.Storage.EntityCount() == 3);
    }
    SECTION("Not valid")
    {
        const auto [Second, Expected] = GENERATE(table<String, String>({
            {R"({"op":"set","entity":"Old","components":{"AllKinds":{"count":-1}}})", "AllKinds.count"},
            {R"({"op":"set","entity":"New","components":{"Transform":{}}})", "Put all of its components in its spawn"},
            {R"({"op":"destroy","entity":"Old"},{"op":"rename","entity":"Old","name":"x"})", "destroys 'Old'"},
            {R"({"op":"destroy","entity":"Old"},{"op":"rename","entity":"OldChild","name":"x"})",
             "edit 3 of the batch: an edit before it in this batch destroys 'OldChild'"},
            {R"({"op":"set","entity":"OldChild","components":{"Parent":{"value":null}}},
                {"op":"set","entity":"Old","components":{"Parent":{"value":"OldChild"}}},
                {"op":"set","entity":"OldChild","components":{"Parent":{"value":"Old"}}})",
             "edit 4 of the batch: Parent.value: entity Old is"},
            {R"({"op":"spawn","name":"New"},{"op":"spawn","components":{"Parent":{"value":"New"}}})",
             "more than one entity has the name 'New'"},
            {R"({"op":"remove","entity":"Old","component":"AllKinds"},
                {"op":"set","entity":"Old","components":{"AllKinds":{}}})",
             "Change it in the next batch"},
            {R"({"op":"duplicate","entity":"Old"})", "a batch cannot duplicate"},
        }));
        CAPTURE(Second);
        const String Batch = R"({"op":"batch","edits":[{"op":"spawn","name":"New"},)" + Second + "]}";
        CHECK_THAT(World.ErrorOf(Batch), ContainsSubstring(Expected));
        CHECK(World.Storage.EntityCount() == 2);
        CHECK(World.Storage.Get<AllKinds>(Old).Count == 1);
        // The next entity has the handle that it had without the batch, so a replay without it is the same
        CHECK(World.Make(R"({"op":"spawn"})") == Entity{2, 0});
    }
}

#if WITH_INPUT_RECORDING
TEST_CASE("World edits are recorded with their tick, and a replay makes them again in every exec mode",
          "[worldedit][InputRecording][threads]")
{
    const ExecMode RecordMode = GENERATE(ExecMode::Direct, ExecMode::Threaded);
    CAPTURE(ExecModeName(RecordMode));
    const String Path = PathToUtf8(std::filesystem::temp_directory_path() / "fling_world_edits.input.jsonl");

    // Edits before ticks 1, 21 and 22, two of them before the same tick
    std::vector<Row> Live;
    std::vector<uint64> Ticks;
    InputRecording Recording;
    {
        ThreadedWorldHarness Harness({.Mode = RecordMode, .RecordTo = Path});
        const auto Request = [&](const char* t_Text, const bool t_Valid = true)
        {
            Harness.GetWorld().GetDevTools().RequestEdit(Json::Parse(t_Text),
                                                         [&, t_Valid](const WorldEditResult& t_Result)
                                                         {
                                                             // The tick thread calls this while this thread waits in
                                                             // StepTicks
                                                             Ticks.push_back(t_Result.Ok == t_Valid ? t_Result.Tick
                                                                                                    : 0);
                                                         });
        };
        // One tick in each wake: a wake with too many ticks drops some
        const auto Step = [&](const int t_Ticks)
        {
            for (int i = 0; i < t_Ticks; ++i)
            {
                Harness.StepTicks(1);
            }
        };
        // On a slow computer too, the edits that are made together are for the same tick
        Harness.GetWorld().GetDevTools().SetRequestTime(std::numeric_limits<int64>::max());
        Harness.StartPlay();
        Request(R"({"op":"spawn","name":"Cone","components":{"Transform":{"position":[1,2,3]}}})");
        Step(20);
        Request(R"({"op":"set","entity":"Cone","components":{"Transform":{"position":[4,5,6]}}})");
        Request(R"({"op":"set","entity":"Cone","components":{"Transform":{"position":"no"}}})", false);
        Request(R"({"op":"spawn","name":"Second"})");
        Step(1);
        Request(R"({"op":"destroy","entity":"Cone"})");
        Step(18);
        Harness.StopPlay();
        Live = Harness.Rows();
        Recording = Harness.LoadRecording();
    }
    REQUIRE(Live.size() == 39);
    REQUIRE(Ticks.size() == 5);
    REQUIRE(Ticks[0] == 1);
    REQUIRE(Ticks[1] == 21);
    REQUIRE(Ticks[4] == 22);

    // The one that failed is not in the file
    REQUIRE(Recording.Edits.size() == 4);
    REQUIRE(Recording.Edits[0].Tick == 0);
    REQUIRE(Recording.Edits[1].Tick == 20);
    REQUIRE(Recording.Edits[2].Tick == 20);
    REQUIRE(Recording.Edits[3].Tick == 21);

    for (const ExecMode Mode : {ExecMode::Direct, ExecMode::Inline, ExecMode::Threaded})
    {
        CAPTURE(ExecModeName(Mode));
        ThreadedWorldHarness Harness({.Mode = Mode, .Replay = Recording});
        Harness.StartPlay();
        for (int i = 0; i < 13; ++i)
        {
            Harness.StepTicks(3);
        }
        REQUIRE_FALSE(Input::Get().GetPlayback().HasFailedEdit());
        Harness.StopPlay();
        REQUIRE(SameInputAndState(Live, Harness.Rows()));
    }

    // An edit that does not work makes the replay a failure
    {
        InputRecording Broken = Recording;
        Broken.Edits.back().Text = R"({"op":"destroy","entity":"Nobody"})";
        ThreadedWorldHarness Harness({.Replay = Broken});
        Harness.StartPlay();
        for (int i = 0; i < 13; ++i)
        {
            Harness.StepTicks(3);
        }
        REQUIRE(Input::Get().GetPlayback().HasFailedEdit());
        Harness.StopPlay();
    }

    // Without the edits the state is another one, so the rows above prove something
    Recording.Edits.clear();
    ThreadedWorldHarness Harness({.Replay = Recording});
    Harness.StartPlay();
    Harness.StepTicks(1);
    Harness.StopPlay();
    REQUIRE(Harness.Rows().front().StateHash != Live.front().StateHash);
}
#endif // WITH_INPUT_RECORDING

TEST_CASE("World edits and reads that no tick can serve are answered", "[worldedit][threads]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    ThreadedWorldHarness Harness({.Mode = Mode});
    std::vector<String> Errors;
    const auto Request = [&]()
    {
        Harness.GetWorld().GetDevTools().RequestEdit(Json::Parse(R"({"op":"spawn"})"),
                                                     [&](const WorldEditResult& t_Result)
                                                     { Errors.push_back(t_Result.Error); });
    };
    // In Edit a tick makes it
    Request();
    Harness.StepTicks(2);
    REQUIRE(Errors.size() == 1);
    CHECK(Errors[0].empty());

    // The stop of play comes before the next tick
    Harness.StartPlay();
    Harness.StepTicks(1);
    Request();
    Harness.GetWorld().RequestGameStop();
    Harness.GetWorld().Update(0.0f);
    REQUIRE(Errors.size() == 2);
    CHECK_THAT(Errors[1], ContainsSubstring("play stopped"));

    Request();
    bool bRead = false;
    Harness.GetWorld().GetDevTools().RequestRead([&](const WorldView&) { bRead = true; });
    Harness.GetWorld().Shutdown();
    REQUIRE(Errors.size() == 3);
    CHECK_THAT(Errors[2], ContainsSubstring("closing"));
    CHECK_FALSE(bRead);
}

TEST_CASE("A flood of reads and edits is spread over the ticks", "[worldedit][threads]")
{
    const ExecMode Mode = GENERATE(ExecMode::Direct, ExecMode::Threaded);
    CAPTURE(ExecModeName(Mode));
    ThreadedWorldHarness Harness({.Mode = Mode});
    Harness.StartPlay();
    Harness.StepTicks(1);

    // With no time each wake runs one read, and each tick makes one edit
    Harness.GetWorld().GetDevTools().SetRequestTime(0);
    int Reads = 0;
    for (int i = 0; i < 3; ++i)
    {
        Harness.GetWorld().GetDevTools().RequestRead([&](const WorldView&) { ++Reads; });
    }
    for (int i = 1; i <= 3; ++i)
    {
        Harness.StepTicks(1);
        REQUIRE(Reads == i);
    }

    std::vector<WorldEditResult> Edits;
    const auto Request = [&](const int t_Count)
    {
        for (int i = 0; i < t_Count; ++i)
        {
            Harness.GetWorld().GetDevTools().RequestEdit(
                Json::Parse(R"({"op":"spawn"})"), [&](const WorldEditResult& t_Result) { Edits.push_back(t_Result); });
        }
    };
    Request(3);
    for (size_t i = 1; i <= 3; ++i)
    {
        Harness.StepTicks(1);
        REQUIRE(Edits.size() == i);
        REQUIRE(Edits[i - 1].Tick == Edits[0].Tick + i - 1);
    }

    // With enough time one tick makes them all, in order
    Harness.GetWorld().GetDevTools().SetRequestTime(std::numeric_limits<int64>::max());
    Request(150);
    Harness.StepTicks(1);
    REQUIRE(Edits.size() == 153);
    REQUIRE(Edits[152].Tick == Edits[3].Tick);
    REQUIRE(std::is_sorted(Edits.begin(),
                           Edits.end(),
                           [](const WorldEditResult& a, const WorldEditResult& b) { return a.Target < b.Target; }));

    // Those that no tick took are answered when play stops
    Harness.GetWorld().GetDevTools().SetRequestTime(0);
    Request(5);
    Harness.StepTicks(1);
    Harness.StopPlay();
    REQUIRE(Edits.size() == 158);
    REQUIRE(Edits[153].Ok);
    REQUIRE_FALSE(Edits[154].Ok);
}
#endif // WITH_DEV_TOOLS
