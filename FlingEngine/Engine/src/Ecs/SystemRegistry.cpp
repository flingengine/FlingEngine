#include "Ecs/SystemRegistry.h"

namespace Fling
{
    void SystemRegistry::AddUpTo(const SystemRegistry& other, const Mark& mark)
    {
        m_Systems.insert(m_Systems.end(), other.m_Systems.begin(), other.m_Systems.begin() + mark.Systems);
        m_Groups.insert(m_Groups.end(), other.m_Groups.begin(), other.m_Groups.begin() + mark.Groups);
        m_Orders.insert(m_Orders.end(), other.m_Orders.begin(), other.m_Orders.begin() + mark.Orders);
    }

    std::vector<const SystemDesc*> SystemRegistry::Descs() const
    {
        std::vector<const SystemDesc*> descs;
        descs.reserve(m_Systems.size());
        for (const std::shared_ptr<const ISystem>& system : m_Systems)
        {
            descs.push_back(&system->Describe());
        }
        return descs;
    }

    ScheduleResult SystemRegistry::BuildSchedule() const
    {
        const std::vector<const SystemDesc*> descs = Descs();
        return Fling::BuildSchedule(ScheduleInput{descs, m_Groups, m_Orders});
    }
} // namespace Fling
