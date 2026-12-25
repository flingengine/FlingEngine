#pragma once

#include "FlingTypes.h"

/** For the renderer's profiler (GpuProfiler), and here so that a test needs no GPU. Not for game code. */
namespace Fling
{
    /**
     * Turns the timestamps of a GPU into times of the CPU clock.
     *
     * The driver says how long one tick of the GPU clock is, but the two clocks do not run at quite the
     * same rate: a Radeon was 0.19% off, which is 2 ms after one second. So the length of a tick is
     * measured between two moments that both clocks were read at (AddReference).
     */
    class GpuClock
    {
    public:
        /** Not valid: the GPU has no timestamps. */
        GpuClock() = default;

        /** t_ReportedPeriodNs: nanoseconds in a tick, from the driver. t_ValidBits: the bits of a timestamp that count.
         */
        GpuClock(const double t_ReportedPeriodNs, const uint32 t_ValidBits)
            : m_ReportedPeriodNs(t_ReportedPeriodNs),
              m_PeriodNs(t_ReportedPeriodNs),
              m_Mask(t_ValidBits >= 64 ? ~uint64{0} : (uint64{1} << t_ValidBits) - 1)
        {
        }

        bool IsValid() const { return m_PeriodNs > 0.0 && m_Mask != 0; }

        bool HasReference() const { return m_HasReference; }

        /** The CPU time of the last reference. */
        int64 ReferenceNs() const { return m_ReferenceNs; }

        /** Both clocks were read at one moment. */
        void AddReference(const uint64 t_Ticks, const int64 t_CpuNs)
        {
            const uint64 Ticks = t_Ticks & m_Mask;
            if (m_HasReference && t_CpuNs - m_ReferenceNs >= MinMeasureNs)
            {
                const uint64 Elapsed = (Ticks - m_ReferenceTicks) & m_Mask;
                const double Measured =
                    Elapsed > 0 ? static_cast<double>(t_CpuNs - m_ReferenceNs) / static_cast<double>(Elapsed) : 0.0;
                // Far from what the driver says: the clock wrapped around or was reset (a sleep) in between
                const double Ratio = Measured / m_ReportedPeriodNs;
                m_PeriodNs = Ratio > 1.0 - MaxError && Ratio < 1.0 + MaxError ? Measured : m_ReportedPeriodNs;
            }
            m_ReferenceTicks = Ticks;
            m_ReferenceNs = t_CpuNs;
            m_HasReference = true;
        }

        /**
         * With no way to read both clocks at once: the GPU was at t_Ticks at t_CpuNs or later (the start
         * of work that was submitted then). The times are as early as all such facts allow, so
         * they can be some milliseconds off.
         */
        void AddNotBefore(const uint64 t_Ticks, const int64 t_CpuNs)
        {
            if (!m_HasReference)
            {
                m_ReferenceTicks = t_Ticks & m_Mask;
                m_ReferenceNs = t_CpuNs;
                m_HasReference = true;
                return;
            }
            const int64 Early = t_CpuNs - ToCpuNs(t_Ticks);
            m_ReferenceNs += Early > 0 ? Early : 0;
        }

        /** Needs a reference. */
        int64 ToCpuNs(const uint64 t_Ticks) const
        {
            // The distance, sign included, on a clock that can wrap around
            const uint64 After = (t_Ticks - m_ReferenceTicks) & m_Mask;
            const uint64 Before = (m_ReferenceTicks - t_Ticks) & m_Mask;
            return After <= Before ? m_ReferenceNs + Length(After) : m_ReferenceNs - Length(Before);
        }

        int64 DurationNs(const uint64 t_StartTicks, const uint64 t_EndTicks) const
        {
            return Length((t_EndTicks - t_StartTicks) & m_Mask);
        }

    private:
        /** Closer together, the error of the two reads would be too large a part of what is measured. */
        static constexpr int64 MinMeasureNs = 20'000'000;

        /** How far a real clock can be from what the driver says. */
        static constexpr double MaxError = 0.02;

        int64 Length(const uint64 t_Ticks) const
        {
            return static_cast<int64>(static_cast<double>(t_Ticks) * m_PeriodNs);
        }

        double m_ReportedPeriodNs = 0.0;
        double m_PeriodNs = 0.0;
        uint64 m_Mask = 0;
        uint64 m_ReferenceTicks = 0;
        int64 m_ReferenceNs = 0;
        bool m_HasReference = false;
    };
} // namespace Fling
