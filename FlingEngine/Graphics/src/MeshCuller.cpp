#include "MeshCuller.h"
#include "Threading/JobSystem.h"

#include <algorithm>

namespace Fling
{
    MeshCuller::SlotState& MeshCuller::At(const uint32 t_Slot)
    {
        if (t_Slot >= m_Slots.size())
        {
            m_Slots.resize(size_t{t_Slot} + 1);
        }
        return m_Slots[t_Slot];
    }

    void MeshCuller::SetSlot(const uint32 t_Slot, const bool t_Drawn, const Aabb& t_LocalBounds, const float t_Margin)
    {
        SlotState& Slot = At(t_Slot);
        Slot.LocalBounds = t_LocalBounds;
        Slot.Margin = t_Margin;
        Slot.Drawn = t_Drawn;
        // Not visible until the next Cull decides, so a new mesh counts as a change there
        Slot.Visible = false;
    }

    void MeshCuller::ClearSlot(const uint32 t_Slot)
    {
        if (t_Slot < m_Slots.size())
        {
            m_Slots[t_Slot] = SlotState{};
        }
    }

    void MeshCuller::Clear()
    {
        m_Slots.clear();
        m_Stats = {};
    }

    bool MeshCuller::Cull(const std::span<const MeshDrawItem> t_Items,
                          const std::span<const uint32> t_ItemSlots,
                          const std::span<const glm::mat4> t_Worlds,
                          const Frustum* t_Frustum,
                          JobSystem* t_Jobs)
    {
        // A shorter list is culled on one thread: to wake workers costs more than it gains
        constexpr size_t MinItemsToShare = 8192;
        const size_t Count = std::min({t_Items.size(), t_ItemSlots.size(), t_Worlds.size()});
        const size_t ItemsPerJob = JobSystem::GrainToShare(t_Jobs, Count, 1024, MinItemsToShare);
        m_Parts.assign(JobSystem::JobCount(Count, ItemsPerJob), PartStats{});
        // Each item has its own slot, and each job its own counts
        JobSystem::ParallelFor(t_Jobs,
                               Count,
                               ItemsPerJob,
                               [&, ItemsPerJob](const size_t t_Begin, const size_t t_End)
                               {
                                   PartStats Part;
                                   for (size_t i = t_Begin; i < t_End; ++i)
                                   {
                                       if (t_ItemSlots[i] >= m_Slots.size())
                                       {
                                           continue;
                                       }
                                       SlotState& Slot = m_Slots[t_ItemSlots[i]];
                                       if (!Slot.Drawn)
                                       {
                                           continue;
                                       }
                                       if (m_DeferBlended && t_Items[i].HasBlend)
                                       {
                                           // The GPU decides: the slot stays visible to the CPU (it is not skipped for
                                           // its matrix)
                                           Part.Changed |= !Slot.Visible;
                                           Slot.Visible = true;
                                           continue;
                                       }
                                       const bool bVisible =
                                           t_Frustum == nullptr ||
                                           t_Frustum->Intersects(Slot.LocalBounds, t_Worlds[i], Slot.Margin);
                                       Part.Changed |= bVisible != Slot.Visible;
                                       Slot.Visible = bVisible;
                                       ++(bVisible ? Part.Stats.Drawn : Part.Stats.Culled);
                                   }
                                   m_Parts[t_Begin / ItemsPerJob] = Part;
                               });

        bool bChanged = false;
        m_Stats = {};
        for (const PartStats& Part : m_Parts)
        {
            bChanged |= Part.Changed;
            m_Stats.Drawn += Part.Stats.Drawn;
            m_Stats.Culled += Part.Stats.Culled;
        }
        return bChanged;
    }
} // namespace Fling
