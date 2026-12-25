# Threading

The thread layer in Core (`FlingEngine/Core/inc/Threading/`). It is below the
ECS. Subsystems (audio, render, streaming) use it for their own threads.
Gameplay code does not use it directly.

The engine's own game thread (the fixed tick on its own thread, the frame on
the main thread, the published copy, the lane checks) is described in
[`Docs/threading-model.md`](../Docs/threading-model.md). A game programmer
chooses only the group of a system; the group decides the thread.

## Types

| Type | Header | What it does |
| --- | --- | --- |
| `Runnable` | `Threading/Runnable.h` | The work of a thread: `Init`, `Run`, `Stop`, `Exit` |
| `Thread` | `Threading/Thread.h` | One OS thread with an engine name and an engine `ThreadId` |
| `ThreadManager` | `Threading/ThreadManager.h` | Registry of the running threads (ID, name, OS ID). Diagnostics only |
| `ThreadQueue<T>` | `Threading/ThreadQueue.h` | Queue from many producer threads to one consumer thread |
| `CommandQueue` | `Threading/CommandQueue.h` | `ThreadQueue` of `std::function<void()>`, with `Execute` |
| `CommandRunnable` | `Threading/CommandRunnable.h` | A `Runnable` that runs the commands sent to it, then calls `Tick` |
| `TickLimiter` | `Threading/TickLimiter.h` | Waits for each tick of a fixed `TickRate` (for example 60 or 120 Hz) |
| `FrameLimiter` | `Threading/FrameLimiter.h` | Caps the main thread's frames at `RunControls::LimiterFps` (the cap with the present mode in use): sleeps with a `SleepTimer`, then spins at most 1 ms. Takes a clock and a sleep, so a test runs it on a virtual clock |
| `SleepTimer` | `Threading/SleepTimer.h` | Sleeps until a steady-clock time and never wakes early (the Windows high-resolution waitable timer when the OS has it) |
| `Mutex`, `ScopedLock` | `Threading/Mutex.h` | Exclusive lock. Clang `-Wthread-safety` can see it |
| `SharedMutex`, `ReadScopedLock`, `WriteScopedLock` | `Threading/Mutex.h` | Many readers, or one writer |
| `SpinLock`, `ScopedSpinLock` | `Threading/Mutex.h` | Spin lock for a critical section of a few instructions |
| `ConditionVariable` | `Threading/ConditionVariable.h` | Wait and notify on a `ScopedLock` |
| `Semaphore` | `Threading/Semaphore.h` | A counter of permits |
| `Event` | `Threading/Event.h` | A flag that threads can wait on. Auto or manual reset |
| `TripleBuffer<T>` | `Threading/TripleBuffer.h` | Latest-wins mailbox for one writer and one reader. Each side is one atomic exchange. The tick packet uses it |
| `Lane`, `LaneCheck` | `Threading/Lane.h` | The thread's lane (`Game`, `Frame`), set by `LaneCheck::Scope` in every build, and `FLING_LANE_CHECK(owner)`, which checks it in debug builds only |
| `ThreadJitter` | `Threading/ThreadJitter.h` | Random short sleeps at chosen points, with its own generator (`--thread-jitter`), to shake out races |

The OS code is in `src/Threading/NativeThreadPosix.cpp` and
`src/Threading/NativeThreadWindows.cpp`. No public header includes
`<pthread.h>` or `<Windows.h>`.

## Threads

```cpp
auto Audio = std::make_shared<AudioRunnable>();   // : public CommandRunnable
std::shared_ptr<Thread> AudioThread =
    Thread::Create(Audio, {.Name = "Audio Thread", .Priority = ThreadPriority::AboveNormal});

Audio->Enqueue([Request]() { PlayOneShot(Request); });

AudioThread->Kill(); // Stop, run the commands that are left, join
```

- `Thread::Create` waits until `Runnable::Init` returns. It returns null when
  the OS cannot start the thread or when `Init` returns false. `Run` is not
  called in those cases.
- `Thread::Create(desc, lambda)` runs a lambda one time. `Kill` cannot stop the
  lambda. Give it a flag of its own when it loops.
- `Kill` calls `Runnable::Stop`, then joins. The destructor joins a thread that
  is still running. Do not destroy a `Thread` on its own thread.
- The owner keeps the `std::shared_ptr<Thread>`. `ThreadManager` cannot find a
  `Thread`, so it is not a global path to a thread.

## Fixed tick rate

A thread can tick at a fixed rate. `TickRate::Hz(120)` gives a period of
8.33 ms.

```cpp
// A CommandRunnable at a fixed rate: commands, then Tick, 120 times each second
class MixerRunnable : public CommandRunnable
{
public:
    MixerRunnable() : CommandRunnable(TickRate::Hz(120)) {}
    void Tick() override { MixNextBuffer(); }
};

// Or only a lambda, with no commands
std::shared_ptr<Thread> Worker = Thread::Create({.Name = "Ticker"}, TickRate::Hz(60), []() { Step(); });
```

- Tick N is due at start + N × period. A late wake does not move the next
  ticks, so the rate does not drift.
- A wake is never early. It can be late by the OS timer resolution: about
  0.1 ms on Linux (a condition variable on the monotonic clock), and about
  0.5 ms on Windows 10 1803 and later (a high-resolution waitable timer). Older
  Windows falls back to a condition variable, with about 15.6 ms resolution.
- `TickRate::Hz(120, TickPrecision::Precise)` sleeps until `SpinWindow`
  (default 1 ms) before each tick, then spins until the tick. A wake is then
  late by only a few microseconds, but the thread uses a full CPU core for that
  window of every tick. The window is capped at half a period, so a high rate
  does not spin all the time. Without the Windows high-resolution timer, the
  window is at least 16 ms. `TickPrecision::Normal` is the default. On one
  Linux machine at 100 Hz, `Normal` woke a median of 66 µs late (max 395 µs)
  and `Precise` 0 µs late (max 1 µs). Measure your machine with
  `./build/FlingTests/bin/CoreTests "[TickPrecision]"`.
- When a `Tick` takes too long, the tick that is due runs at once. When a tick
  starts more than half a period late, the schedule starts again one period
  after that tick, so ticks do not run back to back to catch up. The ticks of
  the old schedule are counted in `GetMissedTicks()`.
- In fixed-rate mode, commands run only at the start of a tick. Every command
  sent before a tick is seen by that tick.
- `Kill` does not wait for the next tick. `Stop` interrupts the wait.
- A fixed-rate thread is not the simulation clock. Gameplay and physics tick
  in the world's wakes: `SystemRunner::RunFixedAt` runs the ticks that are due on
  the tick timeline, and writes `SimTime` for each (see
  [`Docs/time-and-ticks.md`](../Docs/time-and-ticks.md)). In threaded play the
  `GameLane` runs the wakes; it uses a `TickLimiter` only for its wait. Use a
  fixed-rate thread for work that has its own clock, for example audio mixing
  or device polling.

## IDs and names

- `ThreadId` is an engine ID, given in creation order. `InvalidThreadId` is 0.
  `MainThreadId` is 1. `Engine::Startup` calls `Thread::InitMainThread` first.
- `Thread::CurrentId()` and `Thread::CurrentName()` read thread-local values.
  They return `InvalidThreadId` and an empty name on a thread that the engine
  did not start.
- The engine keeps the full name. Linux keeps only 15 bytes of the OS name.
  Windows uses `SetThreadDescription` when it is available.
- `GetNativeId()` is the OS ID, for debuggers and profilers.
- Priority: Linux can only lower a priority without `CAP_SYS_NICE`.
  `SetPriority` returns false when the OS refuses.

## Queues

- Any thread can `Push`. Only the consumer calls `Drain`, `Execute`, and
  `WaitForItems`. Items come out in push order. An item that is pushed during a
  drain goes to the next drain.
- Use a data item (`ThreadQueue<PlaySoundRequest>`) when the work crosses into
  a subsystem. Data can be recorded and replayed. A lambda cannot.
- A command copies values. It must not capture a `World`, a registry, a
  component pointer, or a query.
- The queue uses `Fling::Mutex` and `Fling::ConditionVariable`. The API does not
  show the lock, so a lock-free queue can replace it later. `ThreadManager` also
  uses `Fling::Mutex`. See
  [`Plans/lockless-threading.md`](../Plans/lockless-threading.md) for both.

## Sync

First-party code uses the `Fling::` sync types, not `std::mutex`,
`std::shared_mutex`, `std::condition_variable`, `std::lock_guard`, or
`std::unique_lock`. Guard shared members with `FLING_GUARDED_BY`. The macros
are in `Threading/ThreadSafety.h`. Clang checks them with `-Wthread-safety`,
and a thread-safety warning fails the build.

`ScopedLock`, `WriteScopedLock` and `ScopedSpinLock` are aliases of one
template, `BasicScopedLock<T_Lock>`. A change to scoped lock behavior goes there.

Clang cannot check that the `ScopedLock` passed to a `ConditionVariable` wait
is locked. The wait checks it at run time, also in Release, and stops the
program when it is not locked.

The timed waits (`ConditionVariable::WaitFor`, `Event::WaitFor`,
`Semaphore::TryAcquireFor`) take any `std::chrono::duration`. A timeout too
long for the clock, for example `std::chrono::hours::max()`, waits with no
limit. It does not overflow to a time in the past.

`Event::Signal` notifies while it holds the mutex. So a thread can destroy an
`Event` as soon as its wait returns.

`Semaphore` is built on `Mutex` and `ConditionVariable`, not on
`std::counting_semaphore`: the GCC 13 libstdc++ one can miss a wake and hang.
On MinGW, `SharedMutex` uses `Detail::CondVarSharedMutex`, because the
winpthreads rwlock behind `std::shared_mutex` let two writers in at once on CI.
Other platforms use `std::shared_mutex`. Tests run `CondVarSharedMutex` on every
platform.

Use `SpinLock` only for a critical section of a few instructions. Do not hold
it across an allocation, IO, or a wait. `CpuRelax` (`Threading/CpuRelax.h`) is
the pause hint for a spin. Do not replace it with a yield.

## Rules with the ECS

These rules follow `Plans/ecs-plan.md` and the `gameplay-architecture` skill.

1. **Threads are subsystem internals.** A `Runnable` can have member state. It
   is never a component. ECS systems do not create or own threads.
2. **Gameplay does not send commands to a thread.** A gameplay system appends a
   request (for example `SoundCue`) to a queue singleton. One resolver system in
   `Order::ResolveDeferred` drains it and pushes the requests to the subsystem
   thread. A resimulation runs `ResolveDeferred` again (`GroupInfo::Resim`, with
   no per-system opt-out), so the resolver must not send the requests of a
   replayed tick a second time. Stamp each request with its tick and drop the
   ones whose tick is not newer than the last one sent, as the world's outbox
   does for `AppRequests` (`TickOutboxEntry`, `Engine/inc/TickEvents.h`). No
   subsystem resolver exists yet. The resolver gets the subsystem from a
   transient proxy singleton, not from a global.
3. **Other threads do not touch the world.** Results that come back (a voice
   ended, a load is done) go through a `ThreadQueue` that the tick's thread
   drains at a tick boundary, with a tick stamp (planned). The game thread
   itself shares only the tick packet, the input queue, the outbox and the clock
   commands with the main thread.
4. **Determinism.** Systems do not branch on `Thread::CurrentId()` or on thread
   timing. Thread IDs are not simulation state.
5. **No-thread mode.** Without a thread (tests, `--null-render`), the owner calls
   `CommandRunnable::ExecuteCommands` and `Tick` from its own loop. The same
   code then runs on one thread.
6. **ECS work does not run on named threads.** The job system (below) is a
   separate type. A system uses it only through `ctx.ParallelForEach` and the
   related calls ([`ecs.md`](ecs.md)). Running the systems of one stage in
   parallel is not built. Apart from that, the Jolt physics provider has its own pool, `JoltJobSystem`
   ("Physics Worker N", `[Physics] WorkerThreads`). It is fork and join inside
   `Physics::Tick`, and the workers run only Jolt jobs, never systems. See
   [`Plans/physics.md`](../Plans/physics.md) §Threading.

## The job system

`Threading/JobSystem.h`: a pool of worker threads (`Job Worker N`) for fork and
join. The engine makes one pool.

```cpp
jobs.ParallelFor(count, grain, [&](size_t begin, size_t end) { /* [begin, end) */ });
JobSystem::ParallelFor(jobsOrNull, count, grain, fn); // with no pool: in order, on this thread
```

- The call returns when every job ran. The calling thread runs jobs too.
- The ranges depend on `count` and `grain` only, never on the workers. Write one
  output for each index or range and the result is the same with any number.
- Nested calls work. A thread that waits runs other calls' jobs, so do not hold
  a lock across `ParallelFor` that a job can take.
- A job has the simulation check and the lane of its caller.
- To wake workers has a cost. A loop of the engine that is faster on one thread
  when it is short takes its grain from `JobSystem::GrainToShare(jobsOrNull,
  count, grain, minToShare)`: below `minToShare` items it is one job. The
  renderer and the hierarchy transforms set such a minimum from measurements.
  `ctx.ParallelEach` and the related calls measure the cost for themselves.
- `--workers N` or `[Engine] Workers` (0 to 63) sets the count. The default is
  the CPUs that the process may use less two, at most 7. 0 runs every job on the caller.
- An idle worker spins for 40 microseconds, then sleeps.

It is used by the parallel loops of systems, and by the renderer's loops over
the meshes (`OffscreenSubpass`, `MeshCuller`). The Jolt workers are still a
separate pool.

## Tests

The game thread's determinism tests (`[threads]` in EngineTests, and the
`Sandbox: tick dump exec modes` ctests) are described in
[`Docs/threading-model.md`](../Docs/threading-model.md), "The determinism tests".

`FlingTests/Core/ThreadTests.cpp`, `TickLimiterTests.cpp`, and `SyncTests.cpp`,
tag `[Threading]` (`[TickRate]` for the fixed-rate cases). Timing tests check only
that a tick is never early. Their upper bounds are large, so that a busy CI
machine does not make them fail. Synchronize with
`std::latch` and atomics, not with sleeps. To run them with ThreadSanitizer,
configure a separate tree with `-fsanitize=thread`. On kernels with high ASLR
entropy, TSan stops with "unexpected memory mapping". Run the test with
`setarch -R` in that case.
