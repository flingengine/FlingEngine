#include "Logger.h"
#include "NativeThread.h"
#include "Profiler.h"
#include "Threading/CpuRelax.h"
#include "Threading/JobSystem.h"
#include "Threading/Thread.h"

#include <algorithm>
#include <optional>
#include <string>

namespace Fling
{
    namespace
    {
        thread_local uint32 t_JobDepth = 0;

        struct JobScope
        {
            JobScope() { ++t_JobDepth; }
            ~JobScope() { --t_JobDepth; }
        };

        /** Spin until t_Done is true, for at most t_Time. */
        template <typename Pred>
        void SpinUntil(const std::chrono::microseconds t_Time, const Pred& t_Done)
        {
            // The wall clock, not PlatformTime: this is only about how this machine runs
            const auto End = std::chrono::steady_clock::now() + t_Time;
            while (!t_Done() && std::chrono::steady_clock::now() < End)
            {
                for (int i = 0; i < 32; ++i)
                {
                    CpuRelax();
                }
            }
        }
    } // namespace

    uint32 JobSystem::DefaultWorkerCount()
    {
        const uint32 Cpus = NativeThread::AvailableCpuCount();
        return Cpus > 2 ? std::min(Cpus - 2, DefaultMaxWorkers) : 0;
    }

    JobSystem::AsJob::AsJob()
    {
        ++t_JobDepth;
    }

    JobSystem::AsJob::~AsJob()
    {
        --t_JobDepth;
    }

    bool JobSystem::InJob()
    {
        return t_JobDepth > 0;
    }

    JobSystem::JobSystem(const uint32 t_WorkerCount)
    {
        const uint32 Count = std::min(t_WorkerCount, MaxWorkers);
        m_Workers.reserve(Count);
        for (uint32 i = 0; i < Count; ++i)
        {
            ThreadDesc Desc;
            Desc.Name = "Job Worker " + std::to_string(i + 1);
            std::shared_ptr<Thread> Started = Thread::Create(Desc, [this]() { WorkerLoop(); });
            if (!Started)
            {
                // Fewer workers is still correct: the calling thread runs the jobs
                F_LOG_WARN("Could not start {}. The job system uses {} workers", Desc.Name, m_Workers.size());
                break;
            }
            m_Workers.push_back(std::move(Started));
        }
        ScopedLock Lock(m_Mutex);
        // One batch for each thread that can call, and some nesting, so a steady frame does not allocate
        m_Batches.reserve(Count + 8);
    }

    JobSystem::~JobSystem()
    {
        {
            ScopedLock Lock(m_Mutex);
            m_Stop = true;
        }
        m_WorkCondition.NotifyAll();
        for (const std::shared_ptr<Thread>& Each : m_Workers)
        {
            Each->Join();
        }
    }

    void JobSystem::RunInline(const JobFn t_Invoke, const void* t_Context, const size_t t_Jobs)
    {
        const JobScope InAJob;
        std::exception_ptr Error;
        for (size_t i = 0; i < t_Jobs; ++i)
        {
            try
            {
                t_Invoke(t_Context, i);
            }
            catch (...)
            {
                // The same rule as with workers: the other jobs still run
                if (!Error)
                {
                    Error = std::current_exception();
                }
            }
        }
        if (Error)
        {
            std::rethrow_exception(Error);
        }
    }

    void JobSystem::Run(const JobFn t_Invoke, const void* t_Context, const size_t t_Jobs)
    {
        // One job has nothing to share, and with no workers no thread can take one
        if (t_Jobs <= 1 || m_Workers.empty())
        {
            RunInline(t_Invoke, t_Context, t_Jobs);
            return;
        }

        Batch This;
        This.Invoke = t_Invoke;
        This.Context = t_Context;
        This.Jobs = t_Jobs;
        This.Simulation = SimulationCheck::IsActive();
        This.CallerLane = LaneCheck::Current();
        {
            ScopedLock Lock(m_Mutex);
            m_Batches.push_back(&This);
            m_Pushed.fetch_add(1, std::memory_order_relaxed);
        }
        // The caller takes a share, so one worker fewer than the jobs is enough
        const size_t Wanted = std::min<size_t>(t_Jobs - 1, m_Workers.size());
        if (Wanted == m_Workers.size())
        {
            m_WorkCondition.NotifyAll();
        }
        else
        {
            for (size_t i = 0; i < Wanted; ++i)
            {
                m_WorkCondition.NotifyOne();
            }
        }

        RunJobs(This);

        // The last jobs end soon after this thread's last one, most of the time
        SpinUntil(SpinTime, [&This]() { return This.Users.load(std::memory_order_relaxed) == 0; });
        {
            ScopedLock Lock(m_Mutex);
            // No thread can join now: every job is taken, and the batch leaves the list
            m_Batches.erase(std::find(m_Batches.begin(), m_Batches.end(), &This));
            while (This.Users != 0)
            {
                if (Batch* Other = FindBatch())
                {
                    Help(*Other);
                }
                else
                {
                    m_DoneCondition.Wait(Lock);
                }
            }
        }
        if (This.Error)
        {
            std::rethrow_exception(This.Error);
        }
    }

    void JobSystem::RunJobs(Batch& t_Batch)
    {
        const JobScope InAJob;
        for (size_t Job = t_Batch.Next.fetch_add(1, std::memory_order_relaxed); Job < t_Batch.Jobs;
             Job = t_Batch.Next.fetch_add(1, std::memory_order_relaxed))
        {
            try
            {
                t_Batch.Invoke(t_Batch.Context, Job);
            }
            catch (...)
            {
                ScopedLock Lock(m_Mutex);
                if (!t_Batch.Error)
                {
                    t_Batch.Error = std::current_exception();
                }
            }
        }
    }

    JobSystem::Batch* JobSystem::FindBatch()
    {
        for (auto It = m_Batches.rbegin(); It != m_Batches.rend(); ++It)
        {
            if ((*It)->Next.load(std::memory_order_relaxed) < (*It)->Jobs)
            {
                return *It;
            }
        }
        return nullptr;
    }

    void JobSystem::Help(Batch& t_Batch)
    {
        ++t_Batch.Users;
        m_Mutex.Unlock();
        {
            const LaneCheck::Scope AsCaller(t_Batch.CallerLane);
            std::optional<SimulationCheck::Scope> Simulation;
            if (t_Batch.Simulation)
            {
                Simulation.emplace();
            }
            // A capture shows what each thread took of other threads' loops
            FLING_PROFILE_SCOPE("Jobs.Run");
            RunJobs(t_Batch);
        }
        m_Mutex.Lock();
        // The mutex gives the caller every write of this thread's jobs
        if (--t_Batch.Users == 0)
        {
            m_DoneCondition.NotifyAll();
        }
    }

    void JobSystem::WorkerLoop()
    {
        ScopedLock Lock(m_Mutex);
        while (!m_Stop)
        {
            if (Batch* Found = FindBatch())
            {
                Help(*Found);
            }
            else
            {
                const uint64 Seen = m_Pushed.load(std::memory_order_relaxed);
                Lock.Unlock();
                SpinUntil(SpinTime, [this, Seen]() { return m_Pushed.load(std::memory_order_relaxed) != Seen; });
                Lock.Lock();
                // A push before this lock is seen by FindBatch, and one after it notifies the wait
                if (!m_Stop && FindBatch() == nullptr)
                {
                    m_WorkCondition.Wait(Lock);
                }
            }
        }
    }
} // namespace Fling
