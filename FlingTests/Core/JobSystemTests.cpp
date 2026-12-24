#include "Misc/SimulationCheck.h"
#include "Platform.h"
#include "Threading/JobSystem.h"
#include "Threading/Lane.h"
#include "Threading/Mutex.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_all.hpp>
#include <stdexcept>
#include <thread>

#include <utility>
#include <vector>

#if FLING_LINUX
#include <sched.h>
#endif

using namespace Fling;

namespace
{
    /** The ranges that one ParallelFor ran, sorted. */
    std::vector<std::pair<size_t, size_t>> RangesOf(JobSystem* jobs, const size_t count, const size_t grain)
    {
        Mutex lock;
        std::vector<std::pair<size_t, size_t>> ranges;
        JobSystem::ParallelFor(jobs,
                               count,
                               grain,
                               [&](const size_t begin, const size_t end)
                               {
                                   ScopedLock held(lock);
                                   ranges.emplace_back(begin, end);
                               });
        std::sort(ranges.begin(), ranges.end());
        return ranges;
    }
} // namespace

TEST_CASE("ParallelFor runs every index one time", "[JobSystem][Threading]")
{
    const uint32 workers = GENERATE(0u, 1u, 3u, 8u);
    JobSystem jobs(workers);
    REQUIRE(jobs.WorkerCount() == workers);

    for (const size_t count : {0u, 1u, 7u, 64u, 1000u})
    {
        std::vector<std::atomic<int>> seen(count);
        jobs.ParallelFor(count,
                         7,
                         [&](const size_t begin, const size_t end)
                         {
                             for (size_t i = begin; i < end; ++i)
                             {
                                 seen[i].fetch_add(1);
                             }
                         });
        REQUIRE(std::all_of(seen.begin(), seen.end(), [](const auto& n) { return n.load() == 1; }));
    }
}

TEST_CASE("The ranges of ParallelFor do not depend on the workers", "[JobSystem][Threading]")
{
    JobSystem jobs(4);
    const auto serial = RangesOf(nullptr, 103, 10);
    REQUIRE(serial.size() == 11);
    REQUIRE(serial.back() == std::pair<size_t, size_t>{100, 103});
    REQUIRE(RangesOf(&jobs, 103, 10) == serial);
    // A grain of 0 is 1
    REQUIRE(RangesOf(&jobs, 3, 0).size() == 3);
}

TEST_CASE("A job can call ParallelFor", "[JobSystem][Threading]")
{
    const uint32 workers = GENERATE(0u, 1u, 4u);
    JobSystem jobs(workers);
    std::atomic<size_t> sum{0};
    for (int round = 0; round < 50; ++round)
    {
        jobs.ParallelFor(8,
                         1,
                         [&](size_t, size_t)
                         {
                             jobs.ParallelFor(8,
                                              1,
                                              [&](size_t, size_t)
                                              { jobs.ParallelFor(4, 1, [&](size_t, size_t) { sum.fetch_add(1); }); });
                         });
    }
    REQUIRE(sum.load() == 50u * 8u * 8u * 4u);
}

TEST_CASE("Two threads can call ParallelFor at the same time", "[JobSystem][Threading]")
{
    JobSystem jobs(3);
    const auto run = [&jobs]()
    {
        bool allRight = true;
        for (int round = 0; round < 500; ++round)
        {
            std::vector<int> out(64, 0);
            jobs.ParallelFor(out.size(),
                             4,
                             [&](const size_t begin, const size_t end)
                             {
                                 for (size_t i = begin; i < end; ++i)
                                 {
                                     out[i] = static_cast<int>(i) + round;
                                 }
                             });
            for (size_t i = 0; i < out.size(); ++i)
            {
                allRight &= out[i] == static_cast<int>(i) + round;
            }
        }
        return allRight;
    };
    bool other = false;
    std::thread second([&]() { other = run(); });
    const bool first = run();
    second.join();
    REQUIRE(first);
    REQUIRE(other);
}

TEST_CASE("A job has the simulation check and the lane of its caller", "[JobSystem][Threading]")
{
    JobSystem jobs(4);
    REQUIRE_FALSE(JobSystem::InJob());

    std::atomic<int> right{0};
    const auto check = [&](const bool simulation, const Lane lane)
    {
        right = 0;
        jobs.ParallelFor(200,
                         1,
                         [&](size_t, size_t)
                         {
                             // Long enough that the workers take a share
                             std::this_thread::yield();
                             if (JobSystem::InJob() && SimulationCheck::IsActive() == simulation &&
                                 LaneCheck::Current() == lane)
                             {
                                 right.fetch_add(1);
                             }
                         });
        return right.load();
    };
    {
        const SimulationCheck::Scope simulation;
        const LaneCheck::Scope game(Lane::Game);
        REQUIRE(check(true, Lane::Game) == 200);
    }
    // And the workers give both back
    REQUIRE(check(false, Lane::None) == 200);
    REQUIRE_FALSE(JobSystem::InJob());
}

TEST_CASE("An exception in a job reaches the caller after every job ran", "[JobSystem][Threading]")
{
    const uint32 workers = GENERATE(0u, 3u);
    JobSystem jobs(workers);
    std::atomic<int> ran{0};
    REQUIRE_THROWS_AS(jobs.ParallelFor(32,
                                       1,
                                       [&](const size_t begin, size_t)
                                       {
                                           ran.fetch_add(1);
                                           if (begin == 3)
                                           {
                                               throw std::runtime_error("job 3");
                                           }
                                       }),
                      std::runtime_error);
    REQUIRE(ran.load() == 32);
    REQUIRE_FALSE(JobSystem::InJob());

    // The pool still works
    jobs.ParallelFor(32, 1, [&](size_t, size_t) { ran.fetch_add(1); });
    REQUIRE(ran.load() == 64);
}

TEST_CASE("The default worker count leaves hardware threads free", "[JobSystem]")
{
    const uint32 hardware = std::thread::hardware_concurrency();
    REQUIRE(JobSystem::DefaultWorkerCount() <= JobSystem::DefaultMaxWorkers);
    REQUIRE((hardware < 3 || JobSystem::DefaultWorkerCount() <= hardware - 2));
}

#if FLING_LINUX
TEST_CASE("The default worker count follows the CPUs the thread may use", "[JobSystem]")
{
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    REQUIRE(sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
    int first = 0;
    while (!CPU_ISSET(first, &allowed))
    {
        ++first;
    }

    uint32 pinned = JobSystem::DefaultMaxWorkers;
    std::thread(
        [first, &pinned]()
        {
            cpu_set_t one;
            CPU_ZERO(&one);
            CPU_SET(first, &one);
            if (sched_setaffinity(0, sizeof(one), &one) == 0)
            {
                pinned = JobSystem::DefaultWorkerCount();
            }
        })
        .join();
    REQUIRE(pinned == 0);
}
#endif
