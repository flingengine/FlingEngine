#include "Misc/SimulationCheck.h"
#include "Threading/Lane.h"
#include "Timing.h"

#include <chrono>
#include <cmath>

namespace Fling
{
    Timing& Timing::Get()
    {
        static Timing Instance;
        return Instance;
    }

    // The steady clock: high_resolution_clock is the wall clock in libstdc++, and a change of
    // the system time would then give a negative frame delta
    std::chrono::steady_clock::time_point sStartTime;

    void Timing::Init()
    {
        sStartTime = std::chrono::steady_clock::now();
    }

    void Timing::Update()
    {
        // The frame clock: the main thread's frame loop owns it
        FLING_LANE_CHECK(Lane::Frame);
        double currentTime = GetTime();

        m_deltaTime = (float)(currentTime - m_lastFrameStartTime);

        // Calculate a fall back delta time in case the engine ever gets out of sync
        const static float FallbackDeltaTime = 1.0f / 60.0f;
        const static float MaxDeltaTime = 1.0f;

        // If delta time is greater than 1 second, simulate it as 1/60 FPS
        // because we can assume that it is like that because of debugging
        if (m_deltaTime >= MaxDeltaTime)
        {
            m_deltaTime = FallbackDeltaTime;
        }

        m_lastFrameStartTime = currentTime;
        m_frameStartTimef = static_cast<float>(m_lastFrameStartTime);
    }

    float Timing::GetDeltaTime()
    {
        FLING_LANE_CHECK(Lane::Frame);
        FLING_SIMULATION_FORBID("Simulation code must not read the frame delta. Use the SimTime singleton.");
        return m_deltaTime;
    }

    void Timing::UpdateFps()
    {
        FLING_LANE_CHECK(Lane::Frame);
        m_fpsFrameCountTemp++;
        if (std::floor(GetTimeSinceStart()) > std::floor(m_fpsTimeElapsed))
        {
            m_fpsFrameCount = m_fpsFrameCountTemp;
            m_fpsFrameCountTemp = 0;
        }
        m_fpsTimeElapsed = GetTimeSinceStart();
    }

    double Timing::GetTime() const
    {
        FLING_SIMULATION_FORBID("Simulation code must not read the wall clock. Use the SimTime singleton.");
        auto now = std::chrono::steady_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - sStartTime).count();
        // a little uncool to then convert into a double just to go back, but oh well.
        return static_cast<double>(ms) / 1000;
    }
} // namespace Fling