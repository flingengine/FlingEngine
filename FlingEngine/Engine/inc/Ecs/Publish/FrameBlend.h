#pragma once

#include "Ecs/Publish/HeldValues.h"
#include "Ecs/Publish/TickPacket.h"
#include "Ecs/TickStamp.h"
#include "FlingTypes.h"

#include <optional>
#include <vector>

namespace Fling
{
    /**
     * The latest two published ticks that a presentation link shows (PresentationLink::ShowLatest):
     * tick N, the newest tick the frame storage holds, and tick N - 1 when the link has it,
     * each with the tables that hold its values of the blended types. The tables belong to
     * the link and do not change until its next ShowLatest.
     */
    struct ShownTicks
    {
        TickStamp Latest;
        const std::vector<PacketTable>* LatestTables = nullptr;
        std::optional<TickStamp> Previous;
        const std::vector<PacketTable>* PreviousTables = nullptr;
    };

    /** A blend point to draw exactly: tick - 1 blended toward tick by Alpha (FrameBlend::SetOverride). */
    struct BlendOverride
    {
        uint64 Tick = 0;
        float Alpha = 0.0f;
    };

    /** What one Play frame draws (FrameBlend::Advance): BlendFrom, BlendTo and the factor between them. */
    struct BlendFrame
    {
        TickStamp FromStamp;
        TickStamp ToStamp;
        const HeldValues* From = nullptr;
        const HeldValues* To = nullptr;
        float Alpha = 1.0f;
    };

    /**
     * The renderer's interpolation state, on the frame side only (Docs/time-and-ticks.md,
     * "The blend factor"): the latest two published ticks it received, BlendFrom (tick
     * N - 1) and BlendTo (tick N), and the point it drew between them. The world owns one,
     * gives it what the link shows at each ShowLatest (Show), and moves it on once per Play
     * frame (Advance). Nothing on the simulation side reads it.
     *
     * The rule, the one place that computes BlendAlpha (AlphaAt): a function of the frame's
     * time and BlendTo's window only, with no state from earlier frames. The frame draws one
     * tick length behind its own time; BlendTo (tick N) runs when the clock reaches the end
     * of its window, so:
     *
     *     BlendAlpha = clamp((FrameNs - BlendTo.Window.EndNs) / TickLengthNs, 0, 1)
     *
     * So two frames at the same time after the same two ticks draw the same point, to the
     * bit, whatever frames came before (any frame rate, any exec mode): the same snapshots
     * and the same time give the same picture. While the ticks come on time the point moves
     * at the clock's speed. A late tick holds the frames at BlendTo (factor 1, no
     * extrapolation); when it comes, the point goes to where the clock says, a step forward of
     * at most one tick, never back. When the frame side receives several new ticks at once,
     * it draws between the latest two, a skip of the ticks it did not draw. Nothing waits.
     * With one state (the start of play), with interpolation off, or for a tick with no
     * clock window, the frame draws BlendTo (factor 1).
     */
    class FrameBlend
    {
    public:
        /** Hold the values of these types (PublishedSet::Blended). Forgets the states. */
        void SetTypes(const std::vector<Detail::ComponentId>& types);

        /** Blend between the two ticks (on, the default), or draw BlendTo (off). */
        void SetInterpolation(bool on) { m_Interpolation = on; }

        bool Interpolation() const { return m_Interpolation; }

        /** Forget the states and the drawn point (a new presentation link). */
        void Reset();

        /** Take the ticks a link shows. Ticks it has already taken change nothing. */
        void Show(const ShownTicks& ticks);

        /** The ticks held: 0 before the first Show, 1 without tick N - 1, else 2. */
        uint32 Count() const { return m_Count; }

        /** One Play frame at frameNs (the frame clock): the two ticks and the factor. Null before the first Show. */
        const BlendFrame* Advance(int64 frameNs);

        /** The factor of a frame at frameNs that draws toward `to` (see the rule above). */
        static double AlphaAt(const TickStamp& to, int64 frameNs);

        /**
         * Draw tick - 1 blended toward tick at this factor, instead of the factor of the frame
         * time, on each frame that holds exactly those two ticks (--screenshot-blend renders
         * an exact blend point). Empty: the rule.
         */
        void SetOverride(std::optional<BlendOverride> override) { m_Override = override; }

        /** True if the last Advance drew the override. */
        bool UsedOverride() const { return m_UsedOverride; }

    private:
        HeldValues m_From;
        HeldValues m_To;
        TickStamp m_FromStamp;
        TickStamp m_ToStamp;
        uint32 m_Count = 0;
        bool m_Interpolation = true;

        std::optional<BlendOverride> m_Override;
        bool m_UsedOverride = false;

        BlendFrame m_Frame;
    };
} // namespace Fling
