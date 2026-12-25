#include "Logger.h"
#include "MathUtils.h"
#include "Systems/TransformSystem.h"
#include "TransformUtil.h"

#include <atomic>

namespace Fling
{
    namespace
    {
        using Context = TransformSystem::Context;

        void SetWorld(LocalToWorld& t_Out, const glm::mat4& t_World)
        {
            if (t_Out.Value != t_World)
            {
                t_Out.Value = t_World;
                ++t_Out.Version;
            }
        }

        /**
         * A world with fewer children than this, or a job system with fewer workers, walks on
         * one thread: sharing the walk then gains nothing, or loses.
         */
        constexpr size_t MinChildrenToShare = 2000;
        constexpr uint32 MinWorkersToShare = 2;

        /** A big world is walked in about this many jobs. */
        constexpr size_t TargetJobs = 64;

        void QueueChildren(TransformWork::Walk& t_Walk,
                           const Entity t_Parent,
                           const Children& t_Children,
                           const glm::mat4& t_ParentWorld)
        {
            for (const Entity Child : t_Children.Value)
            {
                t_Walk.Pending.push_back(TransformWork::Item{Child, t_Parent, t_ParentWorld});
            }
        }

        /** It can run in a job: a LocalToWorld that is missing goes on a list, to add later. */
        void WriteWorld(Context& ctx, TransformWork::Walk& t_Walk, const Entity t_Entity, const glm::mat4& t_World)
        {
            if (LocalToWorld* Out = ctx.TryGet<LocalToWorld>(t_Entity))
            {
                SetWorld(*Out, t_World);
            }
            else
            {
                t_Walk.Missing.push_back(TransformWork::NewWorld{t_Entity, t_World});
            }
        }

        /** Not in a job. */
        void AddMissing(Context& ctx, TransformWork::Walk& t_Walk)
        {
            for (const TransformWork::NewWorld& New : t_Walk.Missing)
            {
                ctx.Add(New.Self, LocalToWorld{New.World, 1});
            }
            t_Walk.Missing.clear();
        }

        /**
         * Give every entity below the queued ones its matrix. A parent is always done before
         * its children. Adds the number of entities that got a matrix to t_Walk.Done.
         */
        void RunPending(Context& ctx, TransformWork::Walk& t_Walk)
        {
            while (!t_Walk.Pending.empty())
            {
                const TransformWork::Item Item = t_Walk.Pending.back();
                t_Walk.Pending.pop_back();

                // Parent is the one source of truth. A Children list that does not agree with it is ignored, so
                // each entity is done one time and bad data cannot make a loop.
                const Parent* Link = ctx.TryGet<const Parent>(Item.Child);
                const Transform* Local = ctx.TryGet<const Transform>(Item.Child);
                if (Link == nullptr || Link->Value != Item.Parent || Local == nullptr)
                {
                    continue;
                }

                const glm::mat4 World = Item.ParentWorld * TransformUtil::LocalMatrix(*Local);
                WriteWorld(ctx, t_Walk, Item.Child, World);
                ++t_Walk.Done;
                if (const Children* Below = ctx.TryGet<const Children>(Item.Child))
                {
                    QueueChildren(t_Walk, Item.Child, *Below, World);
                }
            }
        }

        /**
         * The entities below each root, parents first. Each entity is below one root (its
         * Parent says which), so the roots are shared by the workers when t_Children, the
         * entities with a Parent, are enough. Returns how many entities got a matrix.
         */
        size_t WalkRoots(Context& ctx, TransformWork& t_Work, const size_t t_Children)
        {
            t_Work.Roots.clear();
            for (auto [entity, local, children] : ctx.Query<const Transform, const Children>(Without<Parent>{}))
            {
                t_Work.Roots.push_back(TransformWork::Root{&local, &children, entity});
            }

            const size_t Count = t_Work.Roots.size();
            // With a threshold of 0 (tests of the split), every walk is shared
            const JobSystem* Jobs = ctx.Jobs();
            const bool bShare =
                Jobs != nullptr && (Jobs->MinParallelMicroseconds() == 0 ||
                                    (t_Children >= MinChildrenToShare && Jobs->WorkerCount() >= MinWorkersToShare));
            const size_t Grain = Math::Max<size_t>(bShare ? Count / TargetJobs : Count, 1);
            const size_t JobCount = JobSystem::JobCount(Count, Grain);
            // One more than the jobs: the last one is for the serial walks after them
            if (t_Work.Walks.size() < JobCount + 1)
            {
                t_Work.Walks.resize(JobCount + 1);
            }
            for (TransformWork::Walk& Walk : t_Work.Walks)
            {
                Walk.Done = 0;
            }

            JobSystem::ParallelFor(ctx.Jobs(),
                                   Count,
                                   Grain,
                                   [&ctx, &t_Work, Grain](const size_t t_Begin, const size_t t_End)
                                   {
                                       TransformWork::Walk& Walk = t_Work.Walks[t_Begin / Grain];
                                       for (size_t i = t_Begin; i < t_End; ++i)
                                       {
                                           const TransformWork::Root& Root = t_Work.Roots[i];
                                           QueueChildren(
                                               Walk, Root.Self, *Root.Below, TransformUtil::LocalMatrix(*Root.Local));
                                           RunPending(ctx, Walk);
                                       }
                                   });

            // In job order: the order of a serial walk
            size_t Reached = 0;
            for (TransformWork::Walk& Walk : t_Work.Walks)
            {
                AddMissing(ctx, Walk);
                Reached += Walk.Done;
            }
            return Reached;
        }
    } // namespace

    void TransformSystem::FixedUpdate(Context& ctx) const
    {
        TransformWork& Work = ctx.Singleton<TransformWork>();

        // 1. Roots: most entities. One pass over the two columns.
        ctx.ParallelEach<const Transform, LocalToWorld>([](const Transform& t_Local, LocalToWorld& t_Out)
                                                        { SetWorld(t_Out, TransformUtil::LocalMatrix(t_Local)); },
                                                        Without<Parent>{});

        // 2. Roots that are new this tick get their LocalToWorld at the end of the tick
        for (auto [entity, local] : ctx.Query<const Transform>(Without<Parent, LocalToWorld>{}))
        {
            ctx.Add(entity, LocalToWorld{TransformUtil::LocalMatrix(local), 1});
        }

        // 3. The entities below each root
        auto Links = ctx.ParallelQuery<const Transform, const Parent>();
        size_t Reached = WalkRoots(ctx, Work, Links.Size());

        // 4. A child whose parent is dead, or has no Transform, has nothing to be relative to: it is a root
        std::atomic<size_t> Orphans{0};
        Links.ForEach(
            [&Orphans](auto& t_Chunk)
            {
                for (auto [entity, local, link] : t_Chunk)
                {
                    if (t_Chunk.template TryGet<const Transform>(link.Value) == nullptr)
                    {
                        Orphans.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        // A count: it is the same whatever order the jobs added to it
        const size_t Expected = Links.Size() - Orphans.load(std::memory_order_relaxed);
        if (Orphans.load(std::memory_order_relaxed) != 0)
        {
            TransformWork::Walk& Walk = Work.Walks.back();
            Walk.Done = 0;
            for (auto [entity, local, link] : ctx.Query<const Transform, const Parent>())
            {
                if (ctx.TryGet<const Transform>(link.Value) != nullptr)
                {
                    continue;
                }
                const glm::mat4 World = TransformUtil::LocalMatrix(local);
                WriteWorld(ctx, Walk, entity, World);
                if (const Children* Below = ctx.TryGet<const Children>(entity))
                {
                    QueueChildren(Walk, entity, *Below, World);
                    RunPending(ctx, Walk);
                }
            }
            AddMissing(ctx, Walk);
            Reached += Walk.Done;
        }

        // 5. Every child was reached through Children, unless Children does not agree with Parent (a Parent
        //    set without HierarchyUtil, or a loop of links). Then Parent decides: walk up from each child.
        if (Reached != Expected)
        {
            if (!Work.WarnedOutOfStep)
            {
                Work.WarnedOutOfStep = true;
                F_LOG_WARN("Engine.Transform: {} entities have a Parent that the Children of that parent do not list. "
                           "Their matrices are right, but slower to make. Set parents with HierarchyUtil::SetParent.",
                           Expected - Math::Min(Reached, Expected));
            }
            TransformWork::Walk& Walk = Work.Walks.back();
            for (auto [entity, local, link] : ctx.Query<const Transform, const Parent>())
            {
                WriteWorld(ctx, Walk, entity, TransformUtil::WorldFromParents(ctx, local, link.Value));
            }
            AddMissing(ctx, Walk);
        }
    }
} // namespace Fling
