#include "Profiling/GpuClock.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdlib>

using namespace Fling;

namespace
{
    constexpr int64 Millisecond = 1'000'000;

    /** The timestamp of a GPU whose tick really takes t_PeriodNs. */
    uint64 TicksAt(const int64 t_CpuNs, const double t_PeriodNs, const uint64 t_Start = 0)
    {
        return t_Start + static_cast<uint64>(static_cast<double>(t_CpuNs) / t_PeriodNs);
    }

    int64 ErrorAt(const GpuClock& t_Clock, const int64 t_CpuNs, const uint64 t_Ticks)
    {
        return std::abs(t_Clock.ToCpuNs(t_Ticks) - t_CpuNs);
    }
} // namespace

TEST_CASE("GpuClock measures a clock that is not at the rate the driver says", "[Profiler][GpuClock]")
{
    // A Radeon (RADV Renoir): 10 ns in a tick by the driver, 10.01896 in truth
    constexpr double Real = 10.01896;
    GpuClock Clock(10.0, 64);
    REQUIRE(Clock.IsValid());
    REQUIRE_FALSE(Clock.HasReference());
    Clock.AddReference(TicksAt(0, Real), 0);
    // The rate of the driver: 1.9 ms late after a second
    REQUIRE(ErrorAt(Clock, 1000 * Millisecond, TicksAt(1000 * Millisecond, Real)) > Millisecond);

    for (int64 Now = 1000 * Millisecond; Now < 5000 * Millisecond; Now += 100 * Millisecond)
    {
        Clock.AddReference(TicksAt(Now, Real), Now);
        // A frame from before the reference, and one from after it
        for (const int64 At : {Now - 33 * Millisecond, Now + 99 * Millisecond})
        {
            REQUIRE(ErrorAt(Clock, At, TicksAt(At, Real)) < 1000);
        }
    }
    const int64 LengthNs = Clock.DurationNs(TicksAt(5000 * Millisecond, Real), TicksAt(5010 * Millisecond, Real));
    REQUIRE(std::abs(LengthNs - 10 * Millisecond) < 1000);
}

TEST_CASE("GpuClock does not believe a rate that cannot be", "[Profiler][GpuClock]")
{
    GpuClock Clock(1.0, 64);
    Clock.AddReference(1'000'000'000, 0);
    // The laptop slept, and the GPU clock started again
    Clock.AddReference(500, 1000 * Millisecond);
    REQUIRE(Clock.ToCpuNs(500 + 2'000'000) == 1002 * Millisecond);
    // Two references right after each other: too close to measure a rate
    Clock.AddReference(500 + 1'100'000, 1001 * Millisecond);
    REQUIRE(Clock.DurationNs(0, 1'000'000) == Millisecond);
}

TEST_CASE("GpuClock follows a counter that wraps around", "[Profiler][GpuClock]")
{
    // 36 bits, and the wrap is 50 ms after the first reference
    constexpr uint64 Wrap = uint64{1} << 36;
    const uint64 Start = Wrap - 5'000'000;
    const auto At = [&](const int64 t_CpuNs)
    {
        return (Start + static_cast<uint64>(t_CpuNs / 10)) % Wrap;
    };
    GpuClock Clock(10.0, 36);
    Clock.AddReference(At(0), 0);
    REQUIRE(ErrorAt(Clock, 80 * Millisecond, At(80 * Millisecond)) < 100);
    Clock.AddReference(At(100 * Millisecond), 100 * Millisecond);
    REQUIRE(ErrorAt(Clock, 20 * Millisecond, At(20 * Millisecond)) < 100);
    REQUIRE(Clock.DurationNs(At(40 * Millisecond), At(60 * Millisecond)) == 20 * Millisecond);
}

TEST_CASE("GpuClock with no references keeps the start of work after its submit", "[Profiler][GpuClock]")
{
    GpuClock Clock(1.0, 64);
    // In truth the CPU clock is 100 ms ahead of the ticks. The first submit waited 5 ms, the second one 1 ms
    Clock.AddNotBefore(15'000'000, 110 * Millisecond);
    REQUIRE(Clock.ToCpuNs(15'000'000) == 110 * Millisecond);
    Clock.AddNotBefore(31'000'000, 130 * Millisecond);
    REQUIRE(Clock.ToCpuNs(31'000'000) == 130 * Millisecond);
    // One that waited longer says nothing new
    Clock.AddNotBefore(60'000'000, 150 * Millisecond);
    REQUIRE(Clock.ToCpuNs(31'000'000) == 130 * Millisecond);
    REQUIRE_FALSE(GpuClock{}.IsValid());
}
