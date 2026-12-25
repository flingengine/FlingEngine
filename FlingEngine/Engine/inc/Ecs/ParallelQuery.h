#pragma once

#include "Ecs/Access.h"
#include "Ecs/Entity.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/Query.h"
#include "Ecs/TypeList.h"
#include "FlingTypes.h"
#include "Threading/JobSystem.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace Fling
{
    class HeldValues;

    namespace Detail
    {
        /** HeldValues::Find, or null for no held values: the context's templates call it, so they need no HeldValues.
         */
        const void* FindHeld(const HeldValues* held, ComponentId id, Entity entity);

        /** What the jobs of a loop read, besides their rows. None of it changes while the loop runs. */
        struct ParallelReads
        {
            const EntityStorage* Storage = nullptr;
            /** SystemContextBase::BlendFrom and BlendTo. */
            const HeldValues* BlendFrom = nullptr;
            const HeldValues* BlendTo = nullptr;
        };
    } // namespace Detail

    /**
     * What one job of a parallel loop sees: a run of the query's rows in one chunk. It is
     * what keeps the jobs apart: it gives the rows of this run to write, and other
     * entities to read only.
     *
     * Iterate it with a range-for, as a query: `for (auto [entity, a, b] : chunk)`.
     */
    template <typename A, typename Range>
    class ChunkContext;

    template <typename A, typename... Ts, typename... Ws, typename... Xs>
    class ChunkContext<A, QueryRange<TypeList<Ts...>, TypeList<Ws...>, TypeList<Xs...>>>
    {
        using Range = QueryRange<TypeList<Ts...>, TypeList<Ws...>, TypeList<Xs...>>;

    public:
        using Item = typename Range::Item;

        class Iterator
        {
        public:
            Iterator(const ChunkContext* t_Chunk, const uint32 t_Row) : m_Chunk(t_Chunk), m_Row(t_Row) { Skip(); }

            Item operator*() const { return m_Chunk->m_Range.SliceItem(m_Chunk->m_Slice, m_Row); }

            Iterator& operator++()
            {
                ++m_Row;
                Skip();
                return *this;
            }

            bool operator!=(const Iterator& t_Other) const { return m_Row != t_Other.m_Row; }

        private:
            void Skip()
            {
                if constexpr (Range::ChecksRows)
                {
                    while (m_Row < m_Chunk->m_Slice.End && !m_Chunk->m_Range.SlicePasses(m_Chunk->m_Slice, m_Row))
                    {
                        ++m_Row;
                    }
                }
            }

            const ChunkContext* m_Chunk;
            uint32 m_Row;
        };

        ChunkContext(const Range& t_Range, const typename Range::Slice& t_Slice, const Detail::ParallelReads& t_Reads)
            : m_Range(t_Range), m_Slice(t_Slice), m_Reads(t_Reads)
        {
        }

        ChunkContext(const ChunkContext&) = delete;
        ChunkContext& operator=(const ChunkContext&) = delete;

        Iterator begin() const { return Iterator(this, m_Slice.Begin); }

        Iterator end() const { return Iterator(this, m_Slice.End); }

        /** Call fn(T&...) or fn(Entity, T&...) for each row. The fastest way through the rows. */
        template <typename Fn>
        void Each(Fn&& t_Fn) const
        {
            m_Range.EachInSlice(m_Slice, t_Fn);
        }

        /** The rows of this run. */
        size_t Size() const
        {
            static_assert(!Range::ChecksRows, "Rows of a Sparse or Enableable query can be skipped: count them");
            return m_Slice.End - m_Slice.Begin;
        }

        /**
         * The rows of the query before this run. So row FirstIndex() + i of an output of
         * ParallelRange::Size() elements belongs to this run alone, and the output is in the
         * order of a serial loop.
         */
        size_t FirstIndex() const
        {
            static_assert(!Range::ChecksRows, "Rows of a Sparse or Enableable query can be skipped: use Collect");
            return m_Slice.FirstRow;
        }

        /**
         * T on any entity, to read, or null. T needs Read<T> and must be const. It cannot be a
         * type that this loop writes: another job may be writing it now.
         */
        template <typename T>
        T* TryGet(const Entity t_Entity) const
        {
            using U = std::remove_const_t<T>;
            static_assert(std::is_const_v<T>, "A parallel loop reads other entities: TryGet<const T>.");
            static_assert(Allows<A, AccessMode::Read, U>,
                          "This system gets a component that its Access<...> does not allow. Add Read<T>.");
            static_assert(!(std::is_same_v<U, Ts> || ...),
                          "This loop writes T, so it cannot read the T of another entity: a job may be writing it.");
            return m_Reads.Storage->template TryGet<U>(t_Entity);
        }

        /** As SystemContext::BlendFrom, for a frame system's loop. */
        template <typename T>
        const T& BlendFrom(const Entity t_Entity) const
        {
            using U = std::remove_const_t<T>;
            static_assert(AllowsBlend<A, U>,
                          "This system blends a component that its Access<...> does not allow. Add ReadBlend<T>.");
            if (const void* Value = Detail::FindHeld(m_Reads.BlendFrom, Detail::ComponentIdOf<U>(), t_Entity))
            {
                return *static_cast<const U*>(Value);
            }
            return BlendTo<U>(t_Entity);
        }

        /** As SystemContext::BlendTo, for a frame system's loop. */
        template <typename T>
        const T& BlendTo(const Entity t_Entity) const
        {
            using U = std::remove_const_t<T>;
            static_assert(AllowsBlend<A, U>,
                          "This system blends a component that its Access<...> does not allow. Add ReadBlend<T>.");
            if (const void* Value = Detail::FindHeld(m_Reads.BlendTo, Detail::ComponentIdOf<U>(), t_Entity))
            {
                return *static_cast<const U*>(Value);
            }
            const U* Latest = TryGet<const U>(t_Entity);
            assert(Latest != nullptr && "BlendTo: the entity does not have this component");
            return *Latest;
        }

    private:
        const Range& m_Range;
        const typename Range::Slice& m_Slice;
        const Detail::ParallelReads& m_Reads;
    };

    /** The output of one job of ParallelRange::Collect. */
    template <typename R>
    class ChunkOutput
    {
    public:
        explicit ChunkOutput(std::vector<R>& t_Items) : m_Items(t_Items) {}

        template <typename V>
        void Push(V&& t_Value)
        {
            m_Items.push_back(std::forward<V>(t_Value));
        }

    private:
        std::vector<R>& m_Items;
    };

    /**
     * A query whose rows are shared by the workers of a JobSystem. Made by
     * ctx.ParallelQuery, and used where it is made: it cannot be moved or kept.
     *
     * The loop scales itself, so most loops need no setting:
     *
     * - The rows are cut into slices of one chunk: about TargetJobs of them, from
     *   MinRowsPerSlice to MaxRowsPerSlice rows. t_Fn gets one slice at a time, and the
     *   slices depend only on the storage.
     * - The loop measures what it costs. A loop that is estimated to take less than
     *   JobSystem::MinParallelMicroseconds runs on the calling thread and wakes no worker.
     *   A longer one is shared, in jobs big enough to be worth handing out, and stays
     *   shared only while that is measured to be faster than one thread.
     * - With no workers, the loop is a plain serial loop.
     *
     * Timing decides only which thread runs a slice, never what the slices are. So a loop
     * that writes only its own rows gives the same bits with any number of workers.
     *
     * After the first use on a thread, a loop allocates nothing (Collect does, for its list).
     */
    template <typename A, typename Range>
    class ParallelRange
    {
    public:
        static constexpr uint32 MaxRowsPerSlice = 256;

        static constexpr uint32 MinRowsPerSlice = 16;

        /** A big query is cut into about this many jobs: enough to even out the threads. */
        static constexpr size_t TargetJobs = 64;

        /** A loop that chooses by cost tries the slower way again after this many calls. */
        static constexpr uint32 ProbeCalls = 64;

        /** The first calls of a loop run on one thread: the first one has cold caches. */
        static constexpr uint32 WarmupCalls = 2;

        /** A serial try of a loop that is much faster shared happens only if it takes less than this. */
        static constexpr uint32 MaxProbeMicroseconds = 500;

        using Chunk = ChunkContext<A, Range>;

        ParallelRange(const Detail::ParallelReads& t_Reads, JobSystem* t_Jobs, Range&& t_Range)
            : m_Reads(t_Reads), m_Jobs(t_Jobs), m_Range(std::move(t_Range)), m_Rows(m_Range.RowCount()), m_Cut(Borrow())
        {
        }

        ParallelRange(const ParallelRange&) = delete;
        ParallelRange& operator=(const ParallelRange&) = delete;

        ~ParallelRange()
        {
            m_Cut.Slices.clear();
            m_Cut.Jobs.clear();
            --Buffers().Depth;
        }

        /**
         * Turn the automatic choice off, and give each job about t_Rows rows. Only for a loop
         * whose cost the measurement cannot follow: rows that cost much more in one call than
         * in the call before, or few rows that each cost a lot. 1 makes one job for each row.
         *
         *     ctx.ParallelQuery<Path, const Goal>().RowsPerJob(1).ForEach(FindPaths);
         */
        ParallelRange& RowsPerJob(const uint32 t_Rows)
        {
            m_RowsPerJob = std::max<uint32>(t_Rows, 1);
            m_Cut.Slices.clear();
            return *this;
        }

        /** The rows of the query. */
        size_t Size() const
        {
            static_assert(!Range::ChecksRows, "Rows of a Sparse or Enableable query can be skipped: use Collect");
            return m_Rows;
        }

        /**
         * Call t_Fn(T&...) or t_Fn(Entity, T&...) for every row (ctx.ParallelEach). When the
         * loop stays on this thread it is Query(...).Each, with no slices to cut.
         */
        template <typename Fn>
        void Each(const Fn& t_Fn) const
        {
            Choose([this, &t_Fn]() { m_Range.Each(t_Fn); },
                   [this, &t_Fn](const size_t t_Slice) { m_Range.EachInSlice(m_Cut.Slices[t_Slice], t_Fn); });
        }

        /** Call t_Fn(chunk) for every slice, on the workers and this thread, and wait. */
        template <typename Fn>
        void ForEach(const Fn& t_Fn) const
        {
            static_assert(std::is_invocable_v<const Fn&, Chunk&>,
                          "The loop takes (auto& chunk). It is shared by the threads, so it cannot be mutable.");
            ForEachSlice(
                [this, &t_Fn](const size_t t_Slice)
                {
                    Chunk Rows(m_Range, m_Cut.Slices[t_Slice], m_Reads);
                    t_Fn(Rows);
                });
        }

        /**
         * Call t_Fn(chunk, out) for every slice, and return what the slices pushed, in slice
         * order: the order of a serial loop, whatever order the jobs ran in.
         */
        template <typename R, typename Fn>
        std::vector<R> Collect(const Fn& t_Fn) const
        {
            static_assert(std::is_invocable_v<const Fn&, Chunk&, ChunkOutput<R>&>,
                          "The loop takes (auto& chunk, Fling::ChunkOutput<R>& out), and cannot be mutable.");
            CutSlices();
            std::vector<R> All;
            std::vector<std::vector<R>> Parts(m_Cut.Slices.size());
            const auto RunSlice = [this, &t_Fn](const size_t t_Slice, std::vector<R>& t_Out)
            {
                Chunk Rows(m_Range, m_Cut.Slices[t_Slice], m_Reads);
                ChunkOutput<R> Out(t_Out);
                t_Fn(Rows, Out);
            };
            Choose(
                [this, &RunSlice, &All]()
                {
                    for (size_t s = 0; s < m_Cut.Slices.size(); ++s)
                    {
                        RunSlice(s, All);
                    }
                },
                [&RunSlice, &Parts](const size_t t_Slice) { RunSlice(t_Slice, Parts[t_Slice]); });

            size_t Count = 0;
            for (const std::vector<R>& Part : Parts)
            {
                Count += Part.size();
            }
            All.reserve(All.size() + Count);
            for (std::vector<R>& Part : Parts)
            {
                for (R& Each : Part)
                {
                    All.push_back(std::move(Each));
                }
            }
            return All;
        }

    private:
        struct Cut
        {
            std::vector<typename Range::Slice> Slices;
            /** The first slice of each job. */
            std::vector<uint32> Jobs;
        };

        /**
         * The lists of the loops that are alive on this thread, a stack that keeps its memory.
         * Each is its own allocation, so a loop inside a loop does not move the outer lists.
         */
        struct Stack
        {
            std::vector<std::unique_ptr<Cut>> Cuts;
            size_t Depth = 0;
        };

        static Stack& Buffers()
        {
            thread_local Stack s_Stack;
            return s_Stack;
        }

        static Cut& Borrow()
        {
            Stack& All = Buffers();
            if (All.Depth == All.Cuts.size())
            {
                All.Cuts.push_back(std::make_unique<Cut>());
            }
            return *All.Cuts[All.Depth++];
        }

        /** A job takes neighbor slices until it has t_Rows rows: a new archetype's first chunks are small. */
        void GroupIntoJobs(const size_t t_Rows) const
        {
            m_Cut.Jobs.clear();
            size_t Rows = t_Rows;
            for (uint32 i = 0; i < m_Cut.Slices.size(); ++i)
            {
                if (Rows >= t_Rows)
                {
                    m_Cut.Jobs.push_back(i);
                    Rows = 0;
                }
                Rows += m_Cut.Slices[i].End - m_Cut.Slices[i].Begin;
            }
        }

        static int64 NowNanoseconds()
        {
            // The wall clock, not PlatformTime: it only chooses which threads do the work
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }

        void CutSlices() const
        {
            if (m_Cut.Slices.empty())
            {
                const size_t Rows = m_RowsPerJob != 0
                                        ? std::min(m_RowsPerJob, MaxRowsPerSlice)
                                        : std::clamp<size_t>(m_Rows / TargetJobs, MinRowsPerSlice, MaxRowsPerSlice);
                m_Range.AppendSlices(m_Cut.Slices, static_cast<uint32>(Rows));
            }
        }

        /** t_Whole on this thread, as a job would run it. */
        template <typename Fn>
        static void RunHere(const Fn& t_Whole)
        {
            JobSystem::ParallelFor(nullptr, 1, 1, [&t_Whole](size_t, size_t) { t_Whole(); });
        }

        /** The slices in jobs of t_Rows rows. */
        template <typename Fn>
        void RunShared(const Fn& t_Fn, const size_t t_Rows) const
        {
            GroupIntoJobs(t_Rows);
            const std::vector<uint32>& Jobs = m_Cut.Jobs;
            const size_t Slices = m_Cut.Slices.size();
            m_Jobs->ParallelFor(Jobs.size(),
                                1,
                                [&](const size_t t_Begin, const size_t t_End)
                                {
                                    const size_t Last = t_End < Jobs.size() ? Jobs[t_End] : Slices;
                                    for (size_t s = Jobs[t_Begin]; s < Last; ++s)
                                    {
                                        t_Fn(s);
                                    }
                                });
        }

        template <typename Fn>
        void ForEachSlice(const Fn& t_Fn) const
        {
            Choose(
                [this, &t_Fn]()
                {
                    CutSlices();
                    for (size_t s = 0; s < m_Cut.Slices.size(); ++s)
                    {
                        t_Fn(s);
                    }
                },
                t_Fn);
        }

        /**
         * Run the loop: all of it on this thread (t_Whole), or slice by slice on the workers
         * too (t_Slice).
         */
        template <typename Whole, typename Fn>
        void Choose(const Whole& t_Whole, const Fn& t_Fn) const
        {
            // Nothing to decide, and nothing to measure
            if (m_Jobs == nullptr || m_Jobs->WorkerCount() == 0 || m_Rows == 0)
            {
                RunHere(t_Whole);
                return;
            }
            const uint32 MinMicroseconds = m_Jobs->MinParallelMicroseconds();
            if (m_RowsPerJob != 0 || MinMicroseconds == 0)
            {
                CutSlices();
                RunShared(t_Fn, m_RowsPerJob != 0 ? m_RowsPerJob : std::max<size_t>(m_Rows / TargetJobs, 1));
                return;
            }

            // One for each loop in the code, as each has its own Fn
            static JobSystem::LoopCost s_Cost;
            ForgetIfTheSizeChanged(s_Cost);
            const uint64 Serial = s_Cost.SerialPicosPerRow.load(std::memory_order_relaxed);
            const uint64 Shared = s_Cost.SharedPicosPerRow.load(std::memory_order_relaxed);
            const uint64 MinPicos = static_cast<uint64>(MinMicroseconds) * 1'000'000;
            const uint32 Call = s_Cost.Calls.fetch_add(1, std::memory_order_relaxed);
            const bool bShare = Call >= WarmupCalls && ShouldShare(Call, Serial, Shared, MinPicos);

            const int64 Start = NowNanoseconds();
            if (bShare)
            {
                CutSlices();
                // A job of a quarter of the threshold is worth handing out
                RunShared(t_Fn, std::max<size_t>({m_Rows / TargetJobs, MinPicos / 4 / Serial, 1}));
            }
            else
            {
                RunHere(t_Whole);
            }
            const uint64 Taken = static_cast<uint64>(NowNanoseconds() - Start);

            std::atomic<uint64>& Cost = bShare ? s_Cost.SharedPicosPerRow : s_Cost.SerialPicosPerRow;
            const uint64 Before = bShare ? Shared : Serial;
            const uint64 Measured = std::max<uint64>(Taken * 1000 / m_Rows, 1);
            // A slow sample can be a cold cache or a preempted thread, so a fast one counts in full
            Cost.store(Before == 0 || Measured < Before ? Measured : (Before + Measured) / 2,
                       std::memory_order_relaxed);
        }

        /**
         * A level load or a spawn wave changes what the loop costs, and what sharing it
         * gains: measure again when it has less than half, or more than double, the rows.
         */
        void ForgetIfTheSizeChanged(JobSystem::LoopCost& t_Cost) const
        {
            const uint64 Rows = t_Cost.Rows.load(std::memory_order_relaxed);
            if (m_Rows <= Rows * 2 && m_Rows * 2 >= Rows)
            {
                return;
            }
            t_Cost.Rows.store(m_Rows, std::memory_order_relaxed);
            t_Cost.SerialPicosPerRow.store(0, std::memory_order_relaxed);
            t_Cost.SharedPicosPerRow.store(0, std::memory_order_relaxed);
            t_Cost.Calls.store(0, std::memory_order_relaxed);
        }

        /** Often while the loop is new, as its first samples are the least good. */
        static constexpr bool IsProbeCall(const uint32 t_Call)
        {
            return t_Call >= ProbeCalls ? t_Call % ProbeCalls == 0 : t_Call >= 4 && std::has_single_bit(t_Call);
        }

        /**
         * Share the loop only when that is faster. It is measured both ways: the other way
         * gets two calls at 4, 8, 16 and 32, then every ProbeCalls calls, so a change of
         * the world or the machine shows.
         */
        bool
        ShouldShare(const uint32 t_Call, const uint64 t_Serial, const uint64 t_Shared, const uint64 t_MinPicos) const
        {
            // Not measured yet, or too short to be worth a wake
            if (t_Serial == 0 || t_Serial * m_Rows < t_MinPicos)
            {
                return false;
            }
            if (t_Shared == 0)
            {
                return true;
            }
            // Sharing keeps other cores busy, so it must win by a fifth, not by the noise
            const bool bFaster = t_Shared + t_Shared / 4 < t_Serial;
            // Two calls in a row: the first finds the rows in the caches of the other way, so only
            // the second is a fair sample
            const bool bProbe = IsProbeCall(t_Call) || IsProbeCall(t_Call - 1);
            if (!bProbe)
            {
                return bFaster;
            }
            // Never run a long loop on one thread only to measure it: that is a hitch
            const bool bProbeSerialIsCheap =
                t_Serial < 2 * t_Shared || t_Serial * m_Rows < static_cast<uint64>(MaxProbeMicroseconds) * 1'000'000;
            return bFaster ? !bProbeSerialIsCheap : true;
        }

        const Detail::ParallelReads m_Reads;
        JobSystem* m_Jobs;
        Range m_Range;
        /** The rows of the query, with those that a per-row check skips. */
        size_t m_Rows;
        /** Empty until a loop needs the slices. */
        Cut& m_Cut;
        /** RowsPerJob. 0: the loop chooses. */
        uint32 m_RowsPerJob = 0;
    };
} // namespace Fling
