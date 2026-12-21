#include "Ecs/Publish/FrameBlend.h"
#include "MathUtils.h"

#include <utility>

namespace Fling
{
    void FrameBlend::SetTypes(const std::vector<Detail::ComponentId>& types)
    {
        m_From = HeldValues(types);
        m_To = HeldValues(types);
        Reset();
    }

    void FrameBlend::Reset()
    {
        m_From.Clear();
        m_To.Clear();
        m_Count = 0;
        m_UsedOverride = false;
    }

    void FrameBlend::Show(const ShownTicks& ticks)
    {
        if (m_Count > 0 && ticks.Latest.Tick == m_ToStamp.Tick)
        {
            return;
        }
        if (ticks.Previous && ticks.PreviousTables != nullptr)
        {
            if (m_Count > 0 && ticks.Previous->Tick == m_ToStamp.Tick)
            {
                // The new BlendFrom is a copy of the BlendTo held: keep its index
                std::swap(m_From, m_To);
                m_From.ShowSameRows(*ticks.PreviousTables);
            }
            else
            {
                m_From.Show(*ticks.PreviousTables);
            }
            m_FromStamp = *ticks.Previous;
            m_Count = 2;
        }
        else
        {
            m_From.Clear();
            m_Count = 1;
        }
        m_ToStamp = ticks.Latest;
        m_To.Show(*ticks.LatestTables);
    }

    double FrameBlend::AlphaAt(const TickStamp& to, const int64 frameNs)
    {
        const int64 lengthNs = to.Window.EndNs - to.Window.StartNs;
        if (to.Window.Trigger != TickTrigger::Clock || lengthNs <= 0)
        {
            return 1.0;
        }
        // One integer difference and one division: the same offset gives the same bits
        const int64 sinceNs = frameNs - to.Window.EndNs;
        return Math::Clamp(static_cast<double>(sinceNs) / static_cast<double>(lengthNs), 0.0, 1.0);
    }

    const BlendFrame* FrameBlend::Advance(const int64 frameNs)
    {
        m_UsedOverride = false;
        if (m_Count == 0)
        {
            return nullptr;
        }
        const bool blends = m_Interpolation && m_Count == 2 && m_ToStamp.Window.Trigger == TickTrigger::Clock &&
                            m_ToStamp.Window.EndNs > m_ToStamp.Window.StartNs;
        double alpha = blends ? AlphaAt(m_ToStamp, frameNs) : 1.0;
        // A capture of an exact blend point (--screenshot-blend): only between that tick and the one before it
        if (m_Override && m_Count == 2 && m_ToStamp.Tick == m_Override->Tick && m_FromStamp.Tick + 1 == m_ToStamp.Tick)
        {
            alpha = m_Override->Alpha;
            m_UsedOverride = true;
        }
        const bool usesFrom = blends || m_UsedOverride;

        m_Frame.ToStamp = m_ToStamp;
        m_Frame.To = &m_To;
        m_Frame.FromStamp = usesFrom ? m_FromStamp : m_ToStamp;
        m_Frame.From = usesFrom ? &m_From : &m_To;
        m_Frame.Alpha = static_cast<float>(alpha);
        return &m_Frame;
    }
} // namespace Fling
