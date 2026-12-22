#pragma once

#include "Ecs/Schedule.h"
#include "Ecs/System.h"
#include "Ecs/SystemBase.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace Fling
{
    /** The systems that one world runs. Each module's register file adds its systems here. */
    class SystemRegistry
    {
    public:
        /**
         * Adds one instance of the system T. This is where T is complete, so the
         * rules that need the whole class are checked here: no member state, the
         * group's update rate agrees with FixedUpdate or Update, and the clocks are used correctly.
         */
        template <typename T>
        void Add()
        {
            static_assert(Detail::CheckSystem<T>());
            m_Systems.push_back(std::make_shared<const T>());
        }

        /**
         * Adds a group that nothing refers to. A group that a system's In, or any In,
         * After, Before, or RunBefore refers to, is found without this.
         */
        void AddGroup(const GroupInfo& group) { m_Groups.push_back(&group); }

        /**
         * Runs first before second. Each is a group or a system (SystemOf<T>), in any
         * mix. Use it to order two modules that do not know about each other.
         */
        void RunBefore(const OrderRef first, const OrderRef second)
        {
            m_Orders.push_back(ScheduleOrder{first, second});
        }

        std::size_t Size() const { return m_Systems.size(); }

        const ISystem& At(const std::size_t index) const { return *m_Systems[index]; }

        /** How many systems, groups and orders were added so far. A hot reload keeps those before it. */
        struct Mark
        {
            std::size_t Systems = 0;
            std::size_t Groups = 0;
            std::size_t Orders = 0;
        };

        Mark GetMark() const { return Mark{m_Systems.size(), m_Groups.size(), m_Orders.size()}; }

        /** Adds what other had when it gave the mark. The two registries share the system instances. */
        void AddUpTo(const SystemRegistry& other, const Mark& mark);

        /** The description of each system, in the order they were added. */
        std::vector<const SystemDesc*> Descs() const;

        /** Builds the schedule for these systems. Indices in the result match the order they were added. */
        ScheduleResult BuildSchedule() const;

    private:
        /** Shared, so that a hot reload keeps the engine's instances in the next registry. */
        std::vector<std::shared_ptr<const ISystem>> m_Systems;
        std::vector<const GroupInfo*> m_Groups;
        std::vector<ScheduleOrder> m_Orders;
    };
} // namespace Fling
