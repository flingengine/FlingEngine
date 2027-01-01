#include "DevTools/DevTools.h"
#include "Input/Input.h"
#include "Logger.h"
#include "PlatformTime.h"
#include "Profiler.h"

#include <utility>

#if WITH_DEV_TOOLS
namespace Fling
{
    DevTools::DevTools(const TypeRegistry& t_Types, std::function<void()> t_WakeTicks, World* t_World)
        : m_Types(t_Types), m_WakeTicks(std::move(t_WakeTicks)), m_World(t_World)
    {
    }

    DevTools::~DevTools() = default;

    void DevTools::CreateTools(const std::vector<DevToolFactory>& t_Factories)
    {
        for (const DevToolFactory& Make : t_Factories)
        {
            m_Tools.push_back(Make());
            m_Tools.back()->Register(*this);
        }
    }

    void DevTools::RequestRead(std::function<void(const WorldView&)> t_Read)
    {
        m_NewReads.Push(std::move(t_Read));
        m_WakeTicks();
    }

    void DevTools::RequestEdit(Json t_Edit, std::function<void(const WorldEditResult&)> t_OnDone)
    {
        m_NewEdits.Push(PendingEdit{std::move(t_Edit), std::move(t_OnDone)});
        m_WakeTicks();
    }

    void DevTools::OnFrame()
    {
        FLING_PROFILE_SCOPE("DevTools.Frame");
        for (const std::unique_ptr<DevTool>& Each : m_Tools)
        {
            Each->OnFrame();
        }
    }

    void DevTools::AfterTick(const WorldView& t_View)
    {
        FLING_PROFILE_SCOPE("DevTools.Tick");
        for (const std::unique_ptr<DevTool>& Each : m_Tools)
        {
            Each->OnTick(t_View);
        }
    }

    void DevTools::Close()
    {
        RefuseEdits("the game is closing");
        m_NewReads.Drain([](std::function<void(const WorldView&)>&) {});
        m_WaitingReads.clear();
    }

    void DevTools::OnWake(const WorldView& t_View)
    {
        m_NewReads.Drain([this](std::function<void(const WorldView&)>& t_Read)
                         { m_WaitingReads.push_back(std::move(t_Read)); });
        if (!m_WaitingReads.empty())
        {
            FLING_PROFILE_SCOPE("DevTools.Reads");
            const int64 MaxNs = m_RequestTimeNs.load(std::memory_order_relaxed);
            const int64 StartNs = PlatformTime::SteadyNanoseconds();
            do
            {
                m_WaitingReads.front()(t_View);
                m_WaitingReads.pop_front();
                // In a pause no tick is late, and no wake comes by itself for the others
            } while (!m_WaitingReads.empty() &&
                     (t_View.IsPaused || PlatformTime::SteadyNanoseconds() - StartNs < MaxNs));
        }
        if (t_View.IsPaused)
        {
            RefuseEdits("the game is paused. Edits work only while the ticks run: call resume first");
        }
        else
        {
            m_NewEdits.Drain([this](PendingEdit& t_Edit) { m_WaitingEdits.push_back(std::move(t_Edit)); });
        }
    }

    void DevTools::BeforeTick(EntityStorage& t_Storage, const uint64 t_Tick, const bool t_IsPlaying)
    {
#if WITH_INPUT_RECORDING
        if (t_IsPlaying && Input::Get().IsInitialized())
        {
            for (const String& Text : Input::Get().GetPlayback().TakeTickEdits())
            {
                const WorldEditResult Result = ApplyEdit(t_Storage, Json::Parse(Text), t_Tick, t_IsPlaying);
                if (!Result.Ok)
                {
                    F_LOG_ERROR(
                        "The replay made an edit before tick {} that failed: {} ({})", t_Tick, Result.Error, Text);
                    Input::Get().GetPlayback().NoteEditFailed();
                }
            }
        }
#endif
        if (m_WaitingEdits.empty())
        {
            return;
        }
        FLING_PROFILE_SCOPE("DevTools.Edits");
        const int64 MaxNs = m_RequestTimeNs.load(std::memory_order_relaxed);
        const int64 StartNs = PlatformTime::SteadyNanoseconds();
        do
        {
            const PendingEdit Next = std::move(m_WaitingEdits.front());
            m_WaitingEdits.pop_front();
            Next.OnDone(ApplyEdit(t_Storage, Next.Edit, t_Tick, t_IsPlaying));
        } while (!m_WaitingEdits.empty() && PlatformTime::SteadyNanoseconds() - StartNs < MaxNs);
    }

    WorldEditResult
    DevTools::ApplyEdit(EntityStorage& t_Storage, const Json& t_Edit, const uint64 t_Tick, const bool t_IsPlaying)
    {
        WorldEditResult Result = ApplyWorldEdit(t_Storage, m_Types, t_Edit);
        Result.Tick = t_Tick;
        if (Result.Ok)
        {
            F_LOG_TRACE("World edit before {} tick {}: {} (entity {})",
                        t_IsPlaying ? "play" : "edit",
                        t_Tick,
                        t_Edit.DumpShort(1000),
                        EntityToText(Result.Target));
#if WITH_INPUT_RECORDING
            // A recording is of play. What was edited before it is the level that play starts from
            if (t_IsPlaying && Input::Get().IsInitialized())
            {
                Input::Get().GetRecorder().NoteTickEdit(t_Edit.Dump(-1));
            }
#endif
        }
        return Result;
    }

    void DevTools::RefuseEdits(const StringView t_Reason)
    {
        m_NewEdits.Drain([this](PendingEdit& t_Edit) { m_WaitingEdits.push_back(std::move(t_Edit)); });
        for (const PendingEdit& Each : std::exchange(m_WaitingEdits, {}))
        {
            WorldEditResult Result;
            Result.Error = t_Reason;
            Each.OnDone(Result);
        }
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
