#include "Components/Transform.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/SystemBase.h"
#include "Ecs/SystemContext.h"
#include "Ecs/SystemRegistry.h"
#include "Ecs/SystemRunner.h"
#include "HierarchyUtil.h"
#include "Systems/TransformSystem.h"
#include "Threading/JobSystem.h"

#include <catch2/catch_all.hpp>
#include <cstring>
#include <memory>
#include <vector>

// ctx.ParallelForEach and ctx.ParallelCollect: the same results with any number of
// workers, in the order of a serial loop.

using namespace Fling;

namespace
{
    struct Value
    {
        static constexpr ComponentInfo Component{.Name = "Par.Value"};
        float X = 0.0f;
    };

    struct Step
    {
        static constexpr ComponentInfo Component{.Name = "Par.Step"};
        float X = 0.0f;
    };

    struct Skip
    {
        static constexpr ComponentInfo Component{.Name = "Par.Skip", .Kind = ComponentKind::Tag};
    };

    struct Switch
    {
        static constexpr ComponentInfo Component{.Name = "Par.Switch", .Storage = ComponentStorage::Enableable};
        int Unused = 0;
    };

    struct Found
    {
        static constexpr ComponentInfo Component{.Name = "Par.Found", .Kind = ComponentKind::Singleton};
        std::vector<Entity> Parallel;
        std::vector<Entity> Serial;
        std::vector<Entity> Switched;
        std::vector<Entity> SwitchedSerial;
        /** Rows whose FirstIndex did not agree with a serial count. */
        std::vector<size_t> Indices;
    };

    class ParallelSystem final
        : public System<ParallelSystem, Access<Read<Step>, Read<Skip>, Read<Switch>, Write<Value>, Write<Found>>>
    {
    public:
        static constexpr SystemInfo Info{.Name = "Test.Parallel", .In = Order::Simulation};

        void FixedUpdate(Context& ctx) const
        {
            ctx.ParallelForEach<Value, const Step>(
                [](auto& chunk)
                {
                    for (auto [entity, value, step] : chunk)
                    {
                        value.X = value.X * 0.5f + step.X;
                    }
                },
                Without<Skip>{});

            Found& found = ctx.Singleton<Found>();
            found.Parallel = ctx.ParallelCollect<Entity, const Value>(
                [](auto& chunk, ChunkOutput<Entity>& out)
                {
                    for (auto [entity, value] : chunk)
                    {
                        if (static_cast<uint32>(value.X) % 3 == 0)
                        {
                            out.Push(entity);
                        }
                    }
                });
            found.Serial.clear();
            for (auto [entity, value] : ctx.Query<const Value>())
            {
                if (static_cast<uint32>(value.X) % 3 == 0)
                {
                    found.Serial.push_back(entity);
                }
            }

            // Per-row checks: rows with Switch turned off are skipped
            found.Switched = ctx.ParallelCollect<Entity, const Value>(
                [](auto& chunk, ChunkOutput<Entity>& out)
                { chunk.Each([&out](const Entity entity, const Value&) { out.Push(entity); }); },
                With<Switch>{});
            found.SwitchedSerial.clear();
            for (auto [entity, value] : ctx.Query<const Value>(With<Switch>{}))
            {
                found.SwitchedSerial.push_back(entity);
            }

            auto rows = ctx.ParallelQuery<const Step>();
            found.Indices.assign(rows.Size(), 0);
            size_t* indices = found.Indices.data();
            rows.ForEach(
                [indices](auto& chunk)
                {
                    size_t index = chunk.FirstIndex();
                    for (auto [entity, step] : chunk)
                    {
                        indices[index++] = static_cast<size_t>(step.X);
                    }
                });
        }
    };

    struct World
    {
        EntityStorage Storage;
        SystemRegistry Systems;
        std::unique_ptr<JobSystem> Jobs;
        std::unique_ptr<SystemRunner> Runner;

        explicit World(const int workers)
        {
            if (workers >= 0)
            {
                Jobs = std::make_unique<JobSystem>(static_cast<uint32>(workers));
                // Split every loop, so that the workers take part whatever the loops cost
                Jobs->SetMinParallelMicroseconds(0);
            }
        }

        void Start()
        {
            ScheduleResult schedule = Systems.BuildSchedule();
            REQUIRE(schedule.ErrorReport() == "");
            Runner = std::make_unique<SystemRunner>(Systems, std::move(schedule.Value), Storage);
            Runner->SetJobSystem(Jobs.get());
            Runner->Create();
        }
    };

    /** Entities in several archetypes, enough for many chunks and many slices. */
    void Fill(EntityStorage& storage)
    {
        for (int i = 0; i < 5000; ++i)
        {
            const Entity e = storage.Create();
            storage.Add<Value>(e, Value{static_cast<float>(i % 17)});
            storage.Add<Step>(e, Step{static_cast<float>(i)});
            if (i % 11 == 0)
            {
                storage.Add<Skip>(e);
            }
            if (i % 4 == 0)
            {
                storage.Add<Switch>(e);
                storage.SetEnabled<Switch>(e, i % 8 == 0);
            }
        }
    }

    std::vector<float> Values(const EntityStorage& storage)
    {
        std::vector<float> values;
        storage.EachEntity(
            [&](const Entity e)
            {
                if (const Value* value = storage.TryGet<Value>(e))
                {
                    values.push_back(value->X);
                }
            });
        return values;
    }
} // namespace

TEST_CASE("A parallel loop gives the results of a serial loop, with any number of workers", "[ecs][parallel]")
{
    // -1: no job system
    std::vector<float> reference;
    std::vector<Entity> collected;
    for (const int workers : {-1, 0, 1, 7})
    {
        World world(workers);
        world.Systems.Add<ParallelSystem>();
        Fill(world.Storage);
        world.Start();
        for (int tick = 0; tick < 4; ++tick)
        {
            world.Runner->RunTick(WorldRole::Play);
        }

        const Found& found = world.Storage.Singleton<Found>();
        REQUIRE_FALSE(found.Parallel.empty());
        REQUIRE(found.Parallel == found.Serial);
        REQUIRE_FALSE(found.Switched.empty());
        REQUIRE(found.Switched == found.SwitchedSerial);

        // FirstIndex puts each row where a serial loop would
        std::vector<size_t> serial;
        for (const Entity e : world.Storage.View<Step>())
        {
            serial.push_back(static_cast<size_t>(world.Storage.Get<Step>(e).X));
        }
        REQUIRE(found.Indices == serial);

        if (reference.empty())
        {
            reference = Values(world.Storage);
            collected = found.Parallel;
        }
        REQUIRE(Values(world.Storage) == reference);
        REQUIRE(found.Parallel == collected);
    }
}

TEST_CASE("A parallel loop over no entities does nothing", "[ecs][parallel]")
{
    World world(2);
    world.Systems.Add<ParallelSystem>();
    world.Start();
    world.Runner->RunTick(WorldRole::Play);
    REQUIRE(world.Storage.Singleton<Found>().Parallel.empty());
    REQUIRE(world.Storage.Singleton<Found>().Indices.empty());
}

TEST_CASE("Engine.Transform gives the same matrices with any number of workers", "[ecs][parallel][transform]")
{
    std::vector<glm::mat4> reference;
    for (const int workers : {-1, 7})
    {
        World world(workers);
        world.Systems.Add<TransformSystem>();
        std::vector<Entity> entities;
        for (int i = 0; i < 3000; ++i)
        {
            const Entity e = world.Storage.Create();
            Transform local;
            local.Position = glm::vec3(static_cast<float>(i), 1.0f, -2.0f);
            local.Scale = glm::vec3(1.0f + static_cast<float>(i % 5));
            world.Storage.Add<Transform>(e, local);
            world.Storage.Add<LocalToWorld>(e);
            if (i % 100 == 1)
            {
                HierarchyUtil::SetParent(world.Storage, e, entities.back());
            }
            entities.push_back(e);
        }
        world.Start();
        world.Runner->RunTick(WorldRole::Play);

        std::vector<glm::mat4> matrices;
        for (const Entity e : entities)
        {
            matrices.push_back(world.Storage.Get<LocalToWorld>(e).Value);
        }
        if (reference.empty())
        {
            reference = matrices;
        }
        REQUIRE(matrices.size() == reference.size());
        REQUIRE(std::memcmp(matrices.data(), reference.data(), matrices.size() * sizeof(glm::mat4)) == 0);
    }
}

TEST_CASE("A loop that chooses by cost gives the results of a serial loop", "[ecs][parallel]")
{
    std::vector<float> reference;
    std::vector<Entity> collected;
    // 1 us: the loops are shared after their first tick. The default: they may stay serial
    for (const int threshold : {-1, 1, static_cast<int>(JobSystem::DefaultMinParallelMicroseconds)})
    {
        World world(threshold < 0 ? -1 : 3);
        if (threshold > 0)
        {
            world.Jobs->SetMinParallelMicroseconds(static_cast<uint32>(threshold));
        }
        world.Systems.Add<ParallelSystem>();
        Fill(world.Storage);
        world.Start();
        for (int tick = 0; tick < 6; ++tick)
        {
            world.Runner->RunTick(WorldRole::Play);
        }

        const Found& found = world.Storage.Singleton<Found>();
        REQUIRE(found.Parallel == found.Serial);
        REQUIRE(found.Switched == found.SwitchedSerial);
        if (threshold < 0)
        {
            reference = Values(world.Storage);
            collected = found.Parallel;
            continue;
        }
        const std::vector<float> values = Values(world.Storage);
        REQUIRE(values.size() == reference.size());
        REQUIRE(std::memcmp(values.data(), reference.data(), values.size() * sizeof(float)) == 0);
        REQUIRE(found.Parallel == collected);
    }
}

TEST_CASE("Engine.Transform gives the same matrices with any number of workers", "[ecs][parallel][hierarchy]")
{
    std::vector<glm::mat4> reference;
    // -1: no job system. 0 us splits every loop, so the workers walk the trees
    for (const int workers : {-1, 1, 7})
    {
        World world(workers);
        world.Systems.Add<TransformSystem>();
        std::vector<Entity> entities;
        const auto make = [&](const float x)
        {
            const Entity e = world.Storage.Create();
            world.Storage.Add<Transform>(e).Position = glm::vec3(x, 1.0f, 0.0f);
            entities.push_back(e);
            return e;
        };
        for (int tree = 0; tree < 500; ++tree)
        {
            const Entity root = make(static_cast<float>(tree));
            const Entity child = make(1.0f);
            REQUIRE(HierarchyUtil::SetParent(world.Storage, child, root));
            for (int leaf = 0; leaf < tree % 7; ++leaf)
            {
                REQUIRE(HierarchyUtil::SetParent(world.Storage, make(static_cast<float>(leaf)), child));
            }
        }
        // A child of a dead parent is a root, with its own tree
        const Entity gone = make(3.0f);
        const Entity orphan = make(4.0f);
        REQUIRE(HierarchyUtil::SetParent(world.Storage, orphan, gone));
        REQUIRE(HierarchyUtil::SetParent(world.Storage, make(5.0f), orphan));
        world.Storage.Destroy(gone);
        std::erase(entities, gone);
        world.Start();
        for (int tick = 0; tick < 3; ++tick)
        {
            world.Runner->RunTick(WorldRole::Play);
        }

        std::vector<glm::mat4> matrices;
        for (const Entity e : entities)
        {
            const LocalToWorld* out = world.Storage.TryGet<LocalToWorld>(e);
            REQUIRE(out != nullptr);
            matrices.push_back(out->Value);
        }
        if (workers < 0)
        {
            reference = matrices;
            continue;
        }
        REQUIRE(matrices.size() == reference.size());
        REQUIRE(std::memcmp(matrices.data(), reference.data(), matrices.size() * sizeof(glm::mat4)) == 0);
    }
}
