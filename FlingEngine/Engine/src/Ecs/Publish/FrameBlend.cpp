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
        m_DrewExactPoint = false;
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

    const BlendFrame* FrameBlend::Advance(const int64 frameNs)
    {
        m_DrewExactPoint = false;
        if (m_Count == 0)
        {
            return nullptr;
        }
        const TickWindow& window = m_ToStamp.Window;
        const int64 lengthNs = window.EndNs - window.StartNs;
        bool blends = m_Interpolation && m_Count == 2 && window.Trigger == TickTrigger::Clock && lengthNs > 0;
        double alpha = 1.0;
        if (m_ExactPoint && m_Count == 2 && m_ToStamp.Tick == m_ExactPoint->Tick &&
            m_FromStamp.Tick + 1 == m_ToStamp.Tick)
        {
            alpha = m_ExactPoint->Factor;
            blends = true;
            m_DrewExactPoint = true;
        }
        else if (blends)
        {
            // One integer difference and one division: the same time after the tick gives the same bits
            alpha = Math::Clamp(static_cast<double>(frameNs - window.EndNs) / static_cast<double>(lengthNs), 0.0, 1.0);
        }

        m_Frame.ToStamp = m_ToStamp;
        m_Frame.To = &m_To;
        m_Frame.FromStamp = blends ? m_FromStamp : m_ToStamp;
        m_Frame.From = blends ? &m_From : &m_To;
        m_Frame.Alpha = static_cast<float>(alpha);
        return &m_Frame;
    }
} // namespace Fling
