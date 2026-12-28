#pragma once

#include "CoreAPI.h"
#include "FlingTypes.h"
#include "Misc/SimulationCheck.h"
#include "Threading/ConditionVariable.h"
#include "Threading/Lane.h"
#include "Threading/Mutex.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <memory>
#include <type_traits>
#include <vector>

namespace Fling
{
    class Thread;

    /**
     * A pool of worker threads for fork and join. ParallelFor splits a range into jobs,
     * the workers and the calling thread run them, and the call returns when every job
     * has run. There are no futures and no fire and forget jobs.
     *
     * The split of a range depends only on its size and grain, never on the number of
     * workers or on timing. So work that writes only to its own part of the output gives
     * the same bits with any number of workers, also with none. A result that needs a
     * combining step must write one output for each job and combine them in job order
     * after the call, never in the order the jobs end.
     *
     * A job can call ParallelFor (nested use). A thread that waits for its jobs runs
     * the jobs of other calls. So do not hold a lock across ParallelFor that a job can
     * take.
     *
     * More than one thread can call ParallelFor at the same time (the game thread and
     * the main thread do). A job runs with the simulation check and the lane of the
     * thread that called ParallelFor, so the checks of a fixed system also apply to its
     * jobs.
     *
     * After the first call of each size, ParallelFor allocates no memory.
     */
    class JobSystem
    {
    public:
        /** The most worker threads that one pool starts. */
        static constexpr uint32 MaxWorkers = 63;

        /**
         * The workers to start when no setting gives a number: the CPUs that this process
         * may use, less two (the thread that calls ParallelFor runs jobs too, and one stays free for
         * input and audio), at most DefaultMaxWorkers.
         */
        static CORE_API uint32 DefaultWorkerCount();

        /** More workers than this do not help the small jobs of a frame, and each one costs a wake. */
        static constexpr uint32 DefaultMaxWorkers = 7;

        /**
         * A loop that is estimated to take less than this on one thread does not wake a
         * worker: to hand out jobs costs some microseconds. The parallel loops of queries
         * (ParallelRange) use it. ParallelFor does not: its caller gives the grain.
         */
        static constexpr uint32 DefaultMinParallelMicroseconds = 50;

        /** The measured cost of one loop in the code, which such a loop keeps between calls. */
        struct LoopCost
        {
            /** Time for one row on the calling thread alone, in picoseconds. 0: not measured. */
            std::atomic<uint64> SerialPicosPerRow{0};
            /** The same, start to end, when the loop was shared with the workers. */
            std::atomic<uint64> SharedPicosPerRow{0};
            std::atomic<uint32> Calls{0};
            /** The rows that the loop had when the measurement started. */
            std::atomic<uint64> Rows{0};
        };

        /** For tests: another threshold. 0: every loop is split, whatever it costs (--split-all-loops). */
        void SetMinParallelMicroseconds(const uint32 t_Microseconds)
        {
            m_MinParallelMicroseconds.store(t_Microseconds, std::memory_order_relaxed);
        }

        uint32 MinParallelMicroseconds() const { return m_MinParallelMicroseconds.load(std::memory_order_relaxed); }

        /**
         * Start the workers. With 0, every job runs on the calling thread. A worker that
         * the OS cannot start is left out.
         */
        CORE_API explicit JobSystem(uint32 t_WorkerCount);

        /** Join the workers. No ParallelFor may run. */
        CORE_API ~JobSystem();

        JobSystem(const JobSystem&) = delete;
        JobSystem& operator=(const JobSystem&) = delete;

        /** The worker threads that run. The thread that calls ParallelFor is not counted. */
        uint32 WorkerCount() const { return static_cast<uint32>(m_Workers.size()); }

        /** The number of jobs that ParallelFor makes for a range of t_Count in parts of t_Grain. */
        static constexpr size_t JobCount(const size_t t_Count, const size_t t_Grain)
        {
            const size_t Grain = t_Grain == 0 ? 1 : t_Grain;
            return t_Count / Grain + (t_Count % Grain != 0 ? 1 : 0);
        }

        /**
         * Call t_Fn(begin, end) for the parts [0, t_Grain), [t_Grain, 2 * t_Grain) and so
         * on of [0, t_Count), on the workers and the calling thread, and wait until all of
         * them have run. t_Fn is shared by the threads, so it must be const callable.
         *
         * When a job throws, the other jobs still run, and then one of the exceptions is
         * thrown on the calling thread.
         */
        template <typename Fn>
        void ParallelFor(const size_t t_Count, const size_t t_Grain, const Fn& t_Fn)
        {
            static_assert(std::is_invocable_v<const Fn&, size_t, size_t>,
                          "ParallelFor calls a const fn(size_t begin, size_t end)");
            const Ranges<Fn> Split{&t_Fn, t_Count, t_Grain == 0 ? 1 : t_Grain};
            Run(&Ranges<Fn>::Invoke, &Split, JobCount(t_Count, t_Grain));
        }

        /**
         * ParallelFor on t_Jobs, or, with no job system, the same parts in order on the
         * calling thread. InJob is true in t_Fn in both cases.
         */
        template <typename Fn>
        static void ParallelFor(JobSystem* t_Jobs, const size_t t_Count, const size_t t_Grain, const Fn& t_Fn)
        {
            if (t_Jobs != nullptr)
            {
                t_Jobs->ParallelFor(t_Count, t_Grain, t_Fn);
                return;
            }
            const Ranges<Fn> Split{&t_Fn, t_Count, t_Grain == 0 ? 1 : t_Grain};
            RunInline(&Ranges<Fn>::Invoke, &Split, JobCount(t_Count, t_Grain));
        }

        /**
         * For a ParallelFor that is worth sharing only from t_MinToShare items: t_Grain, or
         * one job for all of a shorter range. A MinParallelMicroseconds of 0 always gives t_Grain.
         */
        static size_t
        GrainToShare(const JobSystem* t_Jobs, const size_t t_Count, const size_t t_Grain, const size_t t_MinToShare)
        {
            const bool bShort = t_Count < t_MinToShare && t_Jobs != nullptr && t_Jobs->MinParallelMicroseconds() != 0;
            return bShort && t_Count > 0 ? t_Count : t_Grain;
        }

        /**
         * InJob is true while one is alive: for a loop that stays on its thread and does not go
         * through ParallelFor, so that the checks of a job still apply to it.
         */
        struct AsJob
        {
            CORE_API AsJob();
            CORE_API ~AsJob();
            AsJob(const AsJob&) = delete;
            AsJob& operator=(const AsJob&) = delete;
        };

        /**
         * True while this thread runs a job of a ParallelFor, on a worker or on the calling
         * thread, also with no workers. Code that must not run in a job checks it.
         */
        static CORE_API bool InJob();

    private:
        using JobFn = void (*)(const void* t_Context, size_t t_Job);

        /** The context of one ParallelFor: it makes the range of each job. */
        template <typename Fn>
        struct Ranges
        {
            const Fn* Function;
            size_t Count;
            size_t Grain;

            static void Invoke(const void* t_Context, const size_t t_Job)
            {
                const Ranges& Split = *static_cast<const Ranges*>(t_Context);
                const size_t Begin = t_Job * Split.Grain;
                const size_t Left = Split.Count - Begin;
                (*Split.Function)(Begin, Begin + (Left < Split.Grain ? Left : Split.Grain));
            }
        };

        /** One call that is running. It lives on the stack of the calling thread. */
        struct Batch
        {
            JobFn Invoke = nullptr;
            const void* Context = nullptr;
            size_t Jobs = 0;

            /** The next job that no thread has taken. */
            std::atomic<size_t> Next{0};

            /** The threads, other than the caller, that use this batch now. Changed only with m_Mutex held. */
            std::atomic<uint32> Users{0};

            /** Copied from the calling thread to each thread that helps. */
            bool Simulation = false;
            Lane CallerLane = Lane::None;

            /** The first exception that a job threw. Guarded by m_Mutex. */
            std::exception_ptr Error;
        };

        class Worker;

        CORE_API void Run(JobFn t_Invoke, const void* t_Context, size_t t_Jobs);

        static CORE_API void RunInline(JobFn t_Invoke, const void* t_Context, size_t t_Jobs);

        /**
         * How long an idle worker, or a caller that waits, spins before it sleeps. To wake a
         * sleeping thread takes about as long as a small job, and a tick runs its loops one
         * after the other.
         */
        static constexpr std::chrono::microseconds SpinTime{40};

        void WorkerLoop();

        /** Take and run the jobs of t_Batch until none is left. */
        void RunJobs(Batch& t_Batch);

        /** The newest batch that has a job left, or null. Nested calls are the newest. */
        Batch* FindBatch() FLING_REQUIRES(m_Mutex);

        /**
         * Help with t_Batch: count this thread as a user, run its jobs, and leave. It unlocks
         * the mutex while it runs them.
         */
        void Help(Batch& t_Batch) FLING_REQUIRES(m_Mutex);

        Mutex m_Mutex;

        /** Workers wait here for a batch with a job left. */
        ConditionVariable m_WorkCondition;

        /** Callers wait here for the users of their batch to leave. */
        ConditionVariable m_DoneCondition;

        std::vector<Batch*> m_Batches FLING_GUARDED_BY(m_Mutex);
        bool m_Stop FLING_GUARDED_BY(m_Mutex) = false;

        /** Goes up with each new batch, so a spinning worker sees it with no lock. */
        std::atomic<uint64> m_Pushed{0};

        std::atomic<uint32> m_MinParallelMicroseconds{DefaultMinParallelMicroseconds};

        std::vector<std::shared_ptr<Thread>> m_Workers;
    };
} // namespace Fling
