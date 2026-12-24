#pragma once

#include "Ecs/Access.h"
#include "Ecs/Entity.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/Query.h"
#include "Ecs/TypeList.h"
#include "FlingTypes.h"
#include "Threading/JobSystem.h"

#include <algorithm>
#include <cassert>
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
     * The rows are cut into slices of at most MaxRowsPerSlice rows of one chunk, and the
     * slices are grouped into jobs: at least MaxRowsPerSlice rows each, and more for a big
     * query, so that there are about TargetJobs of them. A job of a few cheap rows costs
     * more to hand out than to run. RowsPerJob changes this for expensive rows. The split
     * depends only on the storage, never on the workers, so a loop that writes only its
     * own rows gives the same bits with any number of workers. A query with one job runs
     * on the calling thread and wakes no worker.
     *
     * After the first use on a thread, a loop allocates nothing (Collect does, for its list).
     */
    template <typename A, typename Range>
    class ParallelRange
    {
    public:
        static constexpr uint32 MaxRowsPerSlice = 256;

        /** A big query is cut into about this many jobs: enough to even out the threads. */
        static constexpr size_t TargetJobs = 64;

        using Chunk = ChunkContext<A, Range>;

        ParallelRange(const Detail::ParallelReads& t_Reads, JobSystem* t_Jobs, Range&& t_Range)
            : m_Reads(t_Reads), m_Jobs(t_Jobs), m_Range(std::move(t_Range)), m_Cut(Borrow())
        {
            m_Range.AppendSlices(m_Cut.Slices, MaxRowsPerSlice);
            const size_t Total = m_Cut.Slices.empty() ? 0
                                                      : m_Cut.Slices.back().FirstRow +
                                                            (m_Cut.Slices.back().End - m_Cut.Slices.back().Begin);
            GroupIntoJobs(std::max<size_t>(MaxRowsPerSlice, Total / TargetJobs));
        }

        /**
         * Give each job about t_Rows rows, for a loop whose rows cost a lot: with the default,
         * MaxRowsPerSlice rows or fewer run on one thread. 1 makes one job for each row.
         *
         *     ctx.ParallelQuery<Path, const Goal>().RowsPerJob(8).ForEach(FindPaths);
         */
        ParallelRange& RowsPerJob(const uint32 t_Rows)
        {
            const uint32 Rows = std::max<uint32>(t_Rows, 1);
            m_Cut.Slices.clear();
            m_Range.AppendSlices(m_Cut.Slices, std::min(Rows, MaxRowsPerSlice));
            GroupIntoJobs(Rows);
            return *this;
        }

        ParallelRange(const ParallelRange&) = delete;
        ParallelRange& operator=(const ParallelRange&) = delete;

        ~ParallelRange()
        {
            m_Cut.Slices.clear();
            m_Cut.Jobs.clear();
            --Buffers().Depth;
        }

        /** The rows of the query. */
        size_t Size() const
        {
            static_assert(!Range::ChecksRows, "Rows of a Sparse or Enableable query can be skipped: use Collect");
            return m_Cut.Slices.empty()
                       ? 0
                       : m_Cut.Slices.back().FirstRow + (m_Cut.Slices.back().End - m_Cut.Slices.back().Begin);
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
            std::vector<std::vector<R>> Parts(m_Cut.Slices.size());
            ForEachSlice(
                [this, &t_Fn, &Parts](const size_t t_Slice)
                {
                    Chunk Rows(m_Range, m_Cut.Slices[t_Slice], m_Reads);
                    ChunkOutput<R> Out(Parts[t_Slice]);
                    t_Fn(Rows, Out);
                });

            std::vector<R> All;
            size_t Count = 0;
            for (const std::vector<R>& Part : Parts)
            {
                Count += Part.size();
            }
            All.reserve(Count);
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
        void GroupIntoJobs(const size_t t_Rows)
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

        template <typename Fn>
        void ForEachSlice(const Fn& t_Fn) const
        {
            const std::vector<uint32>& Jobs = m_Cut.Jobs;
            const size_t Slices = m_Cut.Slices.size();
            JobSystem::ParallelFor(m_Jobs,
                                   Jobs.size(),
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

        const Detail::ParallelReads m_Reads;
        JobSystem* m_Jobs;
        Range m_Range;
        Cut& m_Cut;
    };
} // namespace Fling
