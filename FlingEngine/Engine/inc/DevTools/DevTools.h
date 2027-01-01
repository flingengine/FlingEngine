#pragma once

#include "DevTools/DevCommands.h"
#include "DevTools/DevTool.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/WorldEdit.h"
#include "FlingTypes.h"
#include "Json.h"
#include "Strings/String.h"
#include "Threading/ThreadQueue.h"

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

// Not in shipping builds (see WITH_DEV_TOOLS in Core/CMakeLists.txt)
#if WITH_DEV_TOOLS
namespace Fling
{
    class World;

    /**
     * The dev tools of one world (World::GetDevTools): the instances of the tools that the modules and
     * the game registered (ModuleRegistration::DevTool), their commands, and the one safe way from
     * outside to the simulation. The world does not know what the tools do. It only says when a
     * wake, a tick and a frame come.
     */
    class DevTools
    {
    public:
        /**
         * @param t_WakeTicks  Wakes a tick thread that sleeps, because a request waits. Any thread
         * @param t_World      @see GetWorld
         */
        DevTools(const TypeRegistry& t_Types, std::function<void()> t_WakeTicks, World* t_World = nullptr);
        ~DevTools();

        DevTools(const DevTools&) = delete;
        DevTools& operator=(const DevTools&) = delete;

        /** Make the tools, and let each register its commands. World::Init does it. */
        void CreateTools(const std::vector<DevToolFactory>& t_Factories);

        /** Every command of every tool. The list does not change after World::Init. */
        DevCommands& Commands() { return m_Commands; }

        /**
         * The world of these tools, for what the editor's menus do too: play, stop, pause, and level files.
         * Main thread (DevCommand::Run, DevTool::OnFrame). Null in a test with no world. To read or to change
         * entities use RequestRead and RequestEdit: another thread can own them.
         */
        World* GetWorld() const { return m_World; }

        /** The component types of the world. They do not change after World::Init. */
        const TypeRegistry& GetTypes() const { return m_Types; }

        /**
         * Read the simulation from outside it: t_Read runs once between two ticks, at the next
         * wake, on the thread that runs the ticks (the game thread in Threaded play). It works
         * in Edit, in play and while the ticks are paused. The ticks wait for it, so it must be
         * short. When many reads wait, some of them run at a later wake (SetRequestTime). If the
         * world shuts down first, it is destroyed and never called.
         *
         * Call it on the main thread, or in the function of another read.
         */
        void RequestRead(std::function<void(const WorldView&)> t_Read);

        /**
         * Change the simulation from outside it (Ecs/WorldEdit.h has the format of an edit). The
         * edit is made right before the next tick runs, so the tick sees all of it, and an input
         * recording keeps it with the tick. A replay makes it again before the same tick. When
         * many edits wait, the next ticks make some of them (SetRequestTime), in order.
         *
         * In Edit it changes the level itself: World::OutputLevelFile saves it, and no recording
         * has it. In play a stop puts the entities back as they were. In a pause it is
         * refused: no tick would show it.
         *
         * Call it on the main thread, or in the function of a read.
         *
         * @param t_OnDone  Called once, on the thread that runs the ticks or on the main thread
         */
        void RequestEdit(Json t_Edit, std::function<void(const WorldEditResult&)> t_OnDone);

        /** @see SetRequestTime */
        static constexpr int64 DefaultRequestTimeNs = 1'000'000;

        /**
         * Any thread: a wake starts no new read after this time, and a tick starts no new edit,
         * so that a client that asks for a lot does not make the ticks late. One of each
         * always runs, so 0 is one at a time.
         *
         * The clock can decide this: a read is not part of the simulation, and a recording has
         * the tick that each edit was made in, so a replay does not look at the clock.
         */
        void SetRequestTime(int64 t_Ns) { m_RequestTimeNs.store(t_Ns, std::memory_order_relaxed); }

    private:
        /** Only the world says when these come. */
        friend class World;

        /** Main thread, once per frame. */
        void OnFrame();

        /** Tick thread, at the start of a wake: run the waiting reads, and take the edits that came in. */
        void OnWake(const WorldView& t_View);

        /** Tick thread, right before a tick: make its edits, from the replay first and then from RequestEdit. */
        void BeforeTick(EntityStorage& t_Storage, uint64 t_Tick, bool t_IsPlaying);

        /** Tick thread, right after a tick. */
        void AfterTick(const WorldView& t_View);

        /** No tick will make the edits that wait: answer each with the reason. */
        void RefuseEdits(StringView t_Reason);

        /** The world shuts down, and no thread runs its ticks any more: drop every request. */
        void Close();

        /** An edit that waits for the next tick. */
        struct PendingEdit
        {
            Json Edit;
            std::function<void(const WorldEditResult&)> OnDone;
        };

        /** Make one edit, and give it to the recording if it changed something. */
        WorldEditResult ApplyEdit(EntityStorage& t_Storage, const Json& t_Edit, uint64 t_Tick, bool t_IsPlaying);

        const TypeRegistry& m_Types;
        const std::function<void()> m_WakeTicks;
        World* const m_World;
        std::atomic<int64> m_RequestTimeNs{DefaultRequestTimeNs};

        /** To the tick thread: @see RequestRead */
        ThreadQueue<std::function<void(const WorldView&)>> m_NewReads;

        /** To the tick thread: @see RequestEdit */
        ThreadQueue<PendingEdit> m_NewEdits;

        /** The reads that had no time in the last wake. As m_WaitingEdits. */
        std::deque<std::function<void(const WorldView&)>> m_WaitingReads;

        /** The edits for the next ticks. Tick thread, or the main thread while no tick thread runs. */
        std::deque<PendingEdit> m_WaitingEdits;

        DevCommands m_Commands;

        /** After the commands, which can refer to them: the tools go first. */
        std::vector<std::unique_ptr<DevTool>> m_Tools;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
