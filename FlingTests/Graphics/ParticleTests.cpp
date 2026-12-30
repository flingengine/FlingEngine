#include "Particles/ParticleSim.h"

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <vector>

using namespace Fling;

TEST_CASE("Particles are a function of the emitter and the time", "[rendering][particles]")
{
    ParticleEmitter Emitter;
    Emitter.Rate = 10.0f;
    Emitter.Lifetime = 2.0f;
    Emitter.Seed = 7;

    std::vector<ParticleInstance> First;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, First);
    // Ten a second that live two seconds
    CHECK(First.size() >= 20);
    CHECK(First.size() <= 21);
    std::vector<ParticleInstance> Again;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, Again);
    REQUIRE(Again.size() == First.size());
    CHECK(std::memcmp(Again.data(), First.data(), First.size() * sizeof(ParticleInstance)) == 0);

    Emitter.Seed = 8;
    std::vector<ParticleInstance> Other;
    ParticleSim::Emit(Emitter, {1, 2, 3}, 5.0, Other);
    REQUIRE(Other.size() == First.size());
    CHECK(std::memcmp(Other.data(), First.data(), First.size() * sizeof(ParticleInstance)) != 0);

    // The emitter has always been on, so it is full at the start of a level. A limit holds however high the rate is
    std::vector<ParticleInstance> Start;
    ParticleSim::Emit(Emitter, {}, 0.0, Start);
    CHECK(Start.size() == 20);
    Emitter.Rate = 1.0e6f;
    std::vector<ParticleInstance> Many;
    ParticleSim::Emit(Emitter, {}, 100.0, Many);
    CHECK(Many.size() <= ParticleSim::MaxPerEmitter);
    Emitter.Rate = 0.0f;
    std::vector<ParticleInstance> None;
    ParticleSim::Emit(Emitter, {}, 100.0, None);
    CHECK(None.empty());
}
