# NetGame plan: prediction, rollback, replication

Status: not started. Overview, module graph and order of work: [`networking.md`](networking.md). The packets and
streams below it: [`net-core.md`](net-core.md).

`NetGame` keeps one simulation the same on a server and its clients. The goal for a game programmer: **write a normal
fixed system, once.** It runs on the server, as a prediction on a client, and again in a resimulation, with no
special case.

**Words.** A sim frame is one fixed step. Code calls it a tick, so `SimTime::Tick` is the sim frame number.

## 1. What a game writes

This is all of the network code for a ball that a player pushes, with health that the server owns.

```cpp
// 1. The command: what the player wants in one sim frame. An ordinary component.
struct BallCommand
{
    static constexpr Fling::ComponentInfo Component{
        .Name = "BallCommand", .Transient = true, .Rollback = Fling::RollbackClass::Command};

    glm::vec2 Move{0.0f};
    bool Jump = false;
};

// 2. Keys to command. In Order::Input with .RunOn = NetSide::Client, so a resimulation never runs it
void BallInputSystem::FixedUpdate(Context& ctx) const
{
    const Fling::InputState& input = ctx.Singleton<const Fling::InputState>();
    const Fling::LocalPlayer& local = ctx.Singleton<const Fling::LocalPlayer>();
    if (BallCommand* command = ctx.TryGet<BallCommand>(local.Body))
    {
        command->Move = ReadMove(input);
        command->Jump = input.WasPressed(Fling::Keys::Space);
    }
}

// 3. Gameplay. In Order::Simulation. Nothing here knows about a network
void BallControlSystem::FixedUpdate(Context& ctx) const
{
    for (auto [entity, control, command] : ctx.Query<const BallControl, const BallCommand>())
    {
        ...
    }
}

// 4. What goes on the wire: one line per type
void SandboxNet::Register(Fling::NetRegistration& t_Net)
{
    t_Net.Command<BallCommand>().Range(&BallCommand::Move, -1.0f, 1.0f);
    t_Net.Replicate<Health>();
}
```

- **Steps 1 to 3 need no network module.** A single player game can use the same split. The only change from today's
  `BallControlSystem` is that it reads a command from the entity and not the global `InputState`.
- **`Replicate<T>()` needs no field list.** It takes the fields that the type already reflects for save, the
  editor and the state hash. A `Restore` type must reflect every member, so nothing can be forgotten.
- `Transform` and `RigidBody` are registered by NetGame itself.
- The network registration is apart from `Component<T>`, so a component header never includes a network
  header, and a single player build has none of it.

**Nothing is left out in silence.** At startup, each type with `RollbackClass::Restore` that a session can have must be one
of these. A type that is none of them is a startup error that names the type:

| Declared as | Meaning |
| --- | --- |
| `Replicate<T>()` | Sent as state when needed |
| `ServerOnly<T>()` | Clients never have it. A system that also runs on a client and reads it is an error |
| `Deterministic<T>()` | Each machine computes it. It is in the hash and in the join state, and is corrected with its entity |
| `NotCompared<T>()` | It is in the history, so a resimulation has it, but it is not hashed, sent or corrected. For state that may differ between machines |

This includes singletons, which today are easy to forget. On the wire, all singletons together are one entity, the **world entity**. It is always
relevant and `Exact`, so it is hashed, sent and corrected like any other. It has only the `Replicate` and `Deterministic` ones, so a secret such as the server's
random stream is never in it. The engine declares `ContactEvents` as `NotCompared`: contact points and impulses differ in the last bits between machines, and would
show where hidden players are. `SimProxy` is `NotCompared` too. A `Custom` field that holds an `Entity` needs a `NetSerializer`, or
the registration fails.

## 2. Two kinds of entity on a client

| Kind | Who computes it on the client | What the server sends | Default for |
| --- | --- | --- | --- |
| **Simulated** | The client, with the same systems as the server | Commands, and state only to correct | Players and what they make, physics bodies that they push |
| **Proxy** | Nobody. It takes the server's state | State, with a budget | AI, NPCs, server-only mechanics |

- **Each entity with rollback state is networked, with no work.** It is simulated unless its prefab or level says otherwise with
  the component `NetObject` (`Mode` and `Compare`, section 8). So a door that opens on a timer is checked by the hash and needs
  almost no traffic. `Mode = Local` turns networking off, for things that no rule of the game reads.
- The server can change the mode while the game runs. The change goes with the full state of that entity, so both sides
  start the new mode from the same values. The step that this makes on screen is smoothed (section 10).

### Why systems need no special case for proxies

On a client, a proxy has the tag `SimProxy` (in Engine). It is `RollbackClass::Restore`, because an entity can change its mode inside the
history, but it is not in the hash that goes over the network. One rule does the rest:

> In the resimulated groups (Simulation, Physics, ResolveDeferred), **every query skips entities with `SimProxy`**. A system
> that wants to see them says so with the filter `WithProxies{}`, and then all components of that query must be `const`
> (compile error if not).

So `EnemyAiSystem` finds no enemy on a client and costs nothing. On the server it finds all of them. A player's
system that looks for the nearest enemy writes `ctx.Query<const Transform, const Enemy>(WithProxies{})`. On the server, and in a
single player game, the filter does nothing.

- The rule does not depend on what the query writes. A system that only reads its query, and then pushes an event
  or spawns, would else run for proxies on the client, and make a second shot.
- The filter works per archetype, not per entity, so it is nearly free. With no proxy it does nothing.
- A write through `ctx.TryGet<T>(e)` to a proxy is allowed and does not last: the server's state replaces it in the next
  sim frame.
- A client system may also not end a proxy: a `Destroy`, `Add` or `Remove` on it is ignored when the deferred changes are applied. Only the net code
  may do that. (A predicted rocket that hits an AI does not remove it. The server decides.)
- A system with `RawStorage` gets no filter. It handles proxies itself, and `--dump-schedule` marks it. In the engine that is
  Physics: a proxy is a **kinematic** body, so it pushes others and nothing pushes it.
- A system that makes entities from nothing (a wave spawner) has no query to filter. It declares
  `.RunOn = NetSide::Server` in its `SystemInfo` (section 7, "Server only and client only").

### Which state a proxy has in a sim frame

The client is ahead of the server, so it cannot have the state of an AI for the frame that it predicts. The rule:

> For sim frame t, a proxy has the **newest server state whose frame is not after t**.

| Frame t | What the proxy has |
| --- | --- |
| The server's state for t is here | Exactly the server's state, also in a resimulation |
| t is predicted | The newest state, held still |

- **A newer proxy state alone causes no rollback.** Else each packet would cause one. A rollback that happens for another reason
  uses the best states known by then.
- **So touching an AI is predicted wrongly, by design.** A player who walks into a moving enemy meets it where it was one round
  trip ago, and the server corrects. For an AI that players push or ride all the time, use the simulated mode.
- What is **drawn** is another matter: a proxy is drawn smoothly, a little in the past (section 8). The simulation does not
  read that pose.

## 3. Sim frame numbers and time

**There is one numbering: the server's.** `SimTime::Tick` and `SimTime::ElapsedNs` are the same for one sim frame on all
machines, because systems and `SimRandom` use them. A client that joins at frame 50 000 starts its runner there. (Today
`SystemRunner::RestartTicks` always starts at 1, so it needs a start frame.)

A client's **commands** are ahead of the server, so that the one for frame N arrives just before the server runs N:

```
 lead = half the round trip + jitter margin + 1 or 2 sim frames of buffer

 server          ... 100 101 [102]                       runs 102 now
 client          ... 100 101  102  103  104  105 [106]   predicts 106 now
                      ^ newest state from the server
```

- **Feedback, not a guess.** In each packet the server tells the client its **margin**: how many sim frames early
  its commands arrive. The client steers to a small positive target.

| The client is | What it does |
| --- | --- |
| A little off (under 2 frames) | Makes its windows on the clock up to 5% shorter or longer (`TickTimeline`) |
| Behind | Runs extra sim frames, a few per wake, within a time budget |
| Too far ahead | Waits, and runs no new frame |
| So far off that the history has no common frame | Asks for the full state and starts again there |

- **Steering changes the pace, never the step.** `SimTime::FixedDeltaNs` does not change, so the result does not either.
- A server that falls behind and drops time tells all clients in the next packet, so they do not have to find out from the margin.
- The rate cannot change in a session. `World::RequestSimHz` refuses it, as it does during a recording.

### How far a client predicts

How many frames a correction goes back, about: the round trip in sim frames, plus one for the buffer and
one for the packet interval.

| Round trip | 30 Hz | 60 Hz |
| --- | --- | --- |
| 50 ms | 4 | 5 |
| 100 ms | 5 | 8 |
| 200 ms | 8 | 14 |

`MaxPredictedFrames` limits it (default: 250 ms of sim frames). It must not limit how early commands are sent, or a player with a
worse connection would send every command too late, and could not move at all. So there are two numbers:

```
 command frame = simulated frame + D          D = the lead that is over the limit, else 0
```

- With `D = 0`, the usual case, a key acts in the same sim frame.
- With a round trip of 400 ms, `D` is about 5 frames at 30 Hz. The key is stamped for a frame that the client simulates `D` frames later.
  The player feels that as **input delay**, and the command is still on time at the server.
- When `D` grows, the new places repeat the held values, without one-shot presses. When it shrinks, the input of the frames that
  are too many is dropped, and its one-shot presses go into the next command that was **not sent yet**. A command that was sent never
  changes, because the server uses the first one that arrives.
- The late look of the camera adds the mouse movement since the last sim frame. With `D` over 0 it must also add the commands that are waiting, or the view
  would snap back.

## 4. Commands

### On the client

After the Input group, the session takes the local command components, **quantizes them**, and stores them in the
history of the command frame. Before the Simulation group of frame N, it writes the commands of N into the components, for all players,
in a first run and in a resimulation. So the client simulates with exactly the bits that the server gets. Without this, each float
would cause a correction.

**The client keeps its own commands**, each with its sim frame, for as long as the state history, and at least until the server has acked them.
The same buffer has two uses: a resimulation of frame N reads command N from it, and the packets are filled from it.

Each packet has **every command that the server has not acked**, at most 32 frames, each as a difference from the one
before. An unchanged command is one bit. So a lost packet costs nothing as long as one of the next arrives in time. An
estimate for upload at 30 Hz: about 70 bytes a packet with all headers, so about 2 KB/s.

### Quantizing and checking a command

The client and the server run the same function: quantize, clamp, `Validate`. These rules keep it exact, and the
registration tests them once at startup:

- Clamp and decay work on the **quantized integers**, not on floats.
- A signed range is symmetric, and its middle step is exactly neutral. (With 256 steps from -1 to 1 there is no exact 0, and a
  player who does nothing would creep.)
- The default command does not change when it is quantized.
- Doing it twice gives the same as once. So the server never changes the command of an honest client. The one
  exception is the view frame of a shot (section 11).

### On the server

One command per player and sim frame. When frame N is due:

| Case | What the server uses |
| --- | --- |
| The command for N is there | It, after validation (section 11) |
| It is not there | The **decayed** last command ("Input decay", below). After about 250 ms it is neutral |
| It comes after N ran | Nothing. It is dropped and counted. **The server never goes back** |

The command that the server used is the truth, also when it replaced one. It goes to everyone, and to its own player,
who then corrects. So a jump whose packet comes too late does not happen, and the player presses again. That is the price for
a server that never waits. Sending each command several times makes it rare.

### Relay

The server sends each client the used commands of the other relevant players, with the same scheme: all that are not
acked. The client puts them on the command components of those players' entities. For sim frames that the
server has not run yet, the client has no command, so it **guesses with input decay**.

### Input decay

A client is always some sim frames ahead of the newest command that it has from another player (about 5 at 100 ms and
30 Hz), and the next packet can be late or lost. So a command from another player is never assumed to go on
forever. It fades to neutral with its **age**: the time from the last real command to the sim frame that needs one.

```
 strength  1 |########\
             |         \
           0 |          \__________
             0    hold   fade       age of the last real command
```

| Field | Default decay | Why |
| --- | --- | --- |
| Number or vector (move) | Full for `Hold`, then a straight fade to neutral in `Fade` | A player who really stopped overshoots only a little. One who runs on is only a little behind |
| `bool`, enum (sprint, fire held) | Kept for `Hold`, then neutral | It cannot be half pressed |
| `OneShot` (jump) | Neutral at once | A guess must never repeat a press |
| `KeepLast` (view angles) | Never fades | Neutral would turn the player's head to the north |

```cpp
t_Net.Command<PlayerCommand>()
    .Decay(&PlayerCommand::Move, {.Hold = 100ms, .Fade = 150ms})   // the default, written out
    .OneShot(&PlayerCommand::Jump)
    .KeepLast(&PlayerCommand::View);
```

Neutral is the value of a default-constructed command. The rules:

1. **Decay is a pure function of the base command and its age.** The **base** is the last command that the server **used as a real
   one**. It never decays an already decayed command. So a resimulation gets the same guess, whatever happened in between.
2. A command that came too late is **not** a base, on any machine: the other clients never hear of it.
3. Age is in sim time, not in frames, so 30 and 60 Hz feel the same. The result is quantized like a real command.
4. **The server uses the same function and settings** when a player's command is missing. The relay then sends one bit,
   "none", and not a value: each client makes the same decayed command from the same base. While a player's connection drops
   out, the other clients' guesses are exactly what the server does, so there are no corrections at all.
5. A client that lacks the base gets it, with its frame number: at a join, when a player becomes relevant again, and after a gap that the
   relay can no longer fill.
6. When a real command comes, the client compares it with the guess. If they differ, it rolls back to that frame (section 6),
   and the smoothing of section 10 hides the step.
7. A player's own client never decays its own commands: it has them all. It hears from the server if one was missing.

**Tuning.** A long hold makes a player who stops slide too far and snap back. A short hold makes a player who runs
steadily lag and be pulled forward. `Hold` should be near the normal guess depth. The numbers above are a start, not a
result. The server records every command, so a tool can replay real matches offline, try many settings, and
give the one with the smallest corrections. Do that in G4.

### Check at startup

`Schedule::ResimInputs` already lists what a resimulation reads that only the outside writes. Each entry must be `SimTime`,
`SimPass` or a type with `RollbackClass::Command`. A gameplay system that reads `InputState` directly is an error when the world
starts, with a message that says to read a command. This turns the most likely mistake into an immediate failure.

**Where the component comes from.** It is transient, so it is not in a level file. The component that the game places, here `BallControl`, requires
`BallCommand`, so each entity with one has the other. This is the same with and without a network.

`RollbackClass::Command` is new, in Engine: the history records the value per sim frame and gives it back in a resimulation. A
system in a resimulated group cannot write such a type.

## 5. State history

New in **Engine**, with no network in it. After each sim frame, `StateHistory` keeps what a resimulation needs to start from there.

**The structure counts too, not only the values.** The order of rows in the storage decides the order of a query, and so the order of
floating point sums and of random draws. A destroy moves the last row into the hole. So a restore must give back:

| Part | Restored |
| --- | --- |
| Entity slots, generations, the free list | Exactly |
| For each archetype that a simulation component is in: which entities, in which row. The order of sparse sets too | Exactly |
| Values of `Restore` components and singletons | Exactly |
| The on or off flag of an `Enableable` component | Exactly |
| A queue of the simulation that still has requests at the end of a frame (its consumer runs before the system that appends) | Exactly |
| Values of `Keep` components of an entity that lives now | Left as they are: a resimulation does not own them |
| All components of an entity that was destroyed since, `Keep` ones too | From the copy |
| `Rebuild` data | Made again by its owner after the restore, for example `HierarchyUtil::RebuildChildren` |

The history also has the state **before** the first sim frame, so that this frame can run again.

**A component that a resimulation does not make must not change the rows.** Today `Engine.Transform` adds `LocalToWorld` to each new entity in
`Finalize`, and that moves the entity to another archetype. A resimulation does not run `Finalize`, so the entity would be in another row than in the
first run. Two rules prevent this:

1. A fixed system in a group that is not resimulated (`Input`, `Finalize`) cannot spawn, destroy or defer, and can add or remove only `Sparse`
   components (compile errors in `ctx`). `Transform` requires `LocalToWorld`, so both are there from the start.
2. A `Keep` or `Rebuild` component that comes and goes during play is `Sparse`: `DisplayPose`, and `Children`, which `HierarchyUtil` adds and
   removes today as a normal component. So `HierarchyUtil` and `Engine.Transform` change in E1.

After a restore, the owner of outside links repairs them: the session sets `LocalPlayer::Body` again if the player's body was
destroyed and came back.

What has to be built, from the list in [`Docs/time-and-ticks.md`](../Docs/time-and-ticks.md) section 8 and the code:

| Part | Today | Needed |
| --- | --- | --- |
| Component state | Not kept | Copies per archetype chunk, for the last `MaxPredictedFrames + 2` frames. Later: skip chunks that did not change |
| Entities | `RestoreHandles` needs an empty storage | Restore in place, as in the table above |
| Module hook | None | `ModuleRegistration::Subsystem(save, restore)`: two functions, which Physics registers |
| What the runner writes before a frame | `InputState`, only in recordings | Each type in `Schedule::ResimInputs`, for each kept frame. In E1 that is `SimTime` and `InputState`; from E3 on, commands too |

Not known yet: the cost of the copies for types with strings, such as `MeshRenderer`. E1 measures it.

### Physics

Jolt has its own state, and today the ECS cannot change it: `CreateBodiesSystem` reads `Transform` only when it makes the body, and
`WriteBackSystem` writes the body's pose over `Transform` after each step. **So a correction that is written to `Transform` is lost one step
later.** E2 adds to `PhysicsScene`, for both providers:

| New | For |
| --- | --- |
| `SetBodyStates` (pose and velocity) and `Physics::PushFromComponents(entities)` | Corrections. Each writer of server state calls it |
| `MoveKinematic`, and the motion type `Kinematic` | Proxies. Only from the state of one frame to that of the next. After a gap in the updates, the body is **placed** with `SetBodyStates` and the velocity that the server sent. Else ten frames of movement in one step would launch what it touches |
| `SetMotionType` | A change of mode |
| Create a body with a **given** id | A restore must give the same ids, and Jolt's list of free ids is not in its saved state |
| A snapshot with the description of each body | `RestoreState` fails today if a body was destroyed since |

Bodies are created, and contacts are reported, in the order of `SimId` (section 9). Today it is the order of `Entity`, which
differs per machine.

### `--sync-test N`

It runs with no network: after each sim frame, restore the state of N frames ago, run them again, and
compare each frame's hash with the ledger. A difference names the first frame and the first component type that differ. It is a
CTest for every Sandbox level, and it is the first thing to build.

## 6. Rollback and resimulation

All of this is in one wake on the tick thread, before new sim frames run:

```
 1. Take the packets from the net thread. Put commands and states into the histories.
 2. Find the first frame to run again, R:
      - a used command for frame K differs from the one this client ran with     R = K
      - a state of the server for frame t is too far from the history of t       R = t + 1
        ("too far": section 8, "When is a prediction wrong enough?")
      - the server says that an entity is gone, or has another mode, from t on    R = t + 1
      - a hash for frame t differs, and there is a proxy state in the history
        that is newer than the one t ran with                                    R = that proxy state's frame
    Take the smaller one. Nothing differs: go to 5.
 3. Restore the state after frame R - 1.
    Apply what the server says about R - 1 (states, removals, modes), push it to physics, and save R - 1 again.
 4. For each frame t from R to the newest that ran:
      write SimTime(t), SimPass, the commands(t), the proxies(t)
      run Schedule::ResimRunOrder()          Simulation, Physics, ResolveDeferred
      apply the deferred changes, where a first run does
      if the server sent a state for t: write it over, push it to physics
      remove the entities that the server says are gone from t on
      save the state and the hash of t again
 5. Run the new sim frames that are due, all groups. If a server state for one is known already, use it as in 4.
 6. Publish one time.
```

Rules:

1. **Same systems, same order, same data.** A resimulated frame runs the code that a first run does. There is no
   `Resimulate()` function to write, and no way to opt out one system.
2. **One pass per wake.** All corrections that arrived are merged.
3. **Only in a wake that runs a new sim frame.** `Finalize` is not in the resimulation. It runs once, on the
   corrected state, as part of the new frame. This cannot get stuck: a client that waits at `MaxPredictedFrames` may run one more
   frame for each newer frame that it hears of from the server.
4. **Nothing is published in between.** The rendered frames see the state before or after, never half. The packet also has the
   previous frame for the blend, and that must be the corrected one too, so it comes from the history.
5. **No correction, no work.** If all guesses were right, steps 3 and 4 do not run.
6. **The server never resimulates.** Its frame N is final.
7. A server state that is older than the history cannot be used. The client asks for the full state.
8. The deferred changes are applied at the same places as in a first run (`FlushAfter`), not one time at the end of the frame.
9. **What the server says is on the timeline.** A removal, a spawn and a change of mode each have the sim frame from which they count, and stay in
   the history. Else the next rollback would restore a frame that still has the entity, or run the spawn again, and it would come back with its sounds.

**Confirmed.** Frame t is confirmed on a client when it has the used commands of all relevant players for every frame up to t, and has
used a packet of the server for a frame at or after t. Confirmed frames are always an unbroken row from the start. A hash is
not part of this: it only finds errors. A state correction can still come later for an entity that was wrong, because the
budget does not let the server send all entities in each packet.

## 7. Is this frame a first run or a resimulation?

`SimPass` is a singleton in Engine (`RollbackClass::Keep`, not in the hash). The runner writes it before each sim frame, like
`SimTime`:

```cpp
enum class SimPassKind : uint8
{
    Authoritative,  // A server, or a single player game. It runs once and is final
    Predicted,      // A client runs this sim frame for the first time
    Resimulated,    // A client runs this sim frame again, after a correction
};

struct SimPass
{
    SimPassKind Kind = SimPassKind::Authoritative;

    /** True the first time that this machine runs this sim frame. */
    bool IsFirstRun() const { return Kind != SimPassKind::Resimulated; }
};
```

**Gameplay should almost never read it.** A simulation that does something different in a resimulation gives a different
result, and that is the bug that rollback cannot have. It is for logs, counters and debug tools.

**The schedule checks this.** `SimPass`, `NetRole` and `LocalPlayer` are different on each machine or in each run. A system that
reads one of them, or that has `.RunOn = Client`, is **local**. The error `LocalInState` comes when a local system:

- writes a type with `RollbackClass::Restore`, or any type that a resimulated system reads, except a command type in `Order::Input`; or
- appends to a queue that a resimulated system consumes, unless the queue has `.Output` (below); or
- uses `RawStorage`.

The second line matters: without it, the system could write no state itself, and still change it through an event. A local system also cannot
`Destroy`, `Defer` or spawn. The schedule cannot see those calls, so they are a compile error in `ctx`.

The usual reason to want `SimPass` is a sound or an effect that must not play twice. The engine does that:

### Events: sounds, effects, UI

A system pushes to a queue as always. A queue that leaves the simulation declares how it treats a resimulation:

| `.Output` | What happens | Use |
| --- | --- | --- |
| `Immediate` | Sent at the first run. In a resimulation, the same event in the same sim frame is not sent again. One that is new is sent late, if it is not too old | Shots, footsteps, hit sparks |
| `FromServer` | A client's own event is dropped. The server's event is sent to the clients that may see it, reliably. Never wrong, one trip late | Kill sounds, score, achievements |

- "The same event" is the sim frame, the queue, the source's `SimId`, and the order for that source.
- **Too old** is a limit per queue. The default is 500 ms. It must be more than the deepest rollback: a new event is by nature
  about one round trip old, so a limit of 100 ms would drop nearly all of them at a ping of 150.
- An event that was sent and then turns out wrong stays. A sound cannot be taken back.
- In a single player game both kinds are sent at once.

The outbox of `World` drops each entry that is not newer than the last one applied. That number must go back when a session starts at a lower frame, or all
events stay silent until the old number is passed. The outbox keeps a record of what was sent, for as many frames as the history. Today's rule in
[`audio.md`](audio.md), "drop a cue whose tick is not newer than the last tick sent", would lose every event that only the corrected
run has, so it changes (section 14). Today a consumer outside the resimulated groups is an error in the schedule (`ResimAppendsOutput`), and it stays
one for a queue with no `.Output`.

### Server only and client only

A system says which side runs it, in its `SystemInfo`, next to its group:

```cpp
// Server only: makes enemies. Clients get them by replication
class WaveSpawnerSystem final : public Fling::System<WaveSpawnerSystem, ...>
{
public:
    static constexpr Fling::SystemInfo Info{
        .Name = "Sandbox.WaveSpawner", .In = Fling::Order::Simulation, .RunOn = Fling::NetSide::Server};
    void FixedUpdate(Context& ctx) const;
};

// An effect: a frame system. No markup needed, a server has no frames
class HitSparksSystem final : public Fling::System<HitSparksSystem, ...>
{
public:
    static constexpr Fling::SystemInfo Info{.Name = "Sandbox.HitSparks", .In = Fling::Order::Presentation};
    void Update(Context& ctx) const;
};
```

```cpp
/** Which sides of a network game run a system. A mask. */
enum class NetSide : uint8
{
    Server = 1 << 0,
    Client = 1 << 1,
    Both = Server | Client,     // the default
};
```

What each process is, and so what it runs (a system runs if the two masks share a side):

| Process | Side | `.RunOn = Server` | `.RunOn = Client` | Both | Frame systems |
| --- | --- | --- | --- | --- | --- |
| Single player | `Both` | yes | yes | yes | yes |
| Client | `Client` | no | yes | yes | yes |
| Dedicated server | `Server` | yes | no | yes | no |
| Player who hosts (later) | `Both` | yes | yes | yes | yes |

So a single player game runs everything, and nobody writes "server or single player". `NetSide` is only an enum in Engine's
`System.h`, beside `WorldRole`. It needs no network module.

**Which one do I want?**

| I want to | Use |
| --- | --- |
| Move, shoot, take damage: the rules of the game | Nothing: `Both`. The client then predicts it |
| Show sparks, shake the camera, play a sound, draw UI | A frame system, or a queue with `.Output`. **This is the usual "client only"** |
| Decide what a client must not decide or know: spawns, loot, AI director, match rules | `.RunOn = NetSide::Server` |
| Turn keys into a command | `.RunOn = NetSide::Client`, in `Order::Input` |

**Checked by the compiler**, in `Detail::CheckSystem`, like the rules on update rates:

| Mistake | Why it is an error |
| --- | --- |
| A fixed system with `.RunOn = Client` that writes rollback state, spawns, destroys, or uses `RawStorage` | The server would not do the same, so each run would be a wrong prediction. This is the big one |
| A frame system with `.RunOn = Server` | It would never run on a dedicated server |

What a system alone cannot show, such as a client-only system that pushes to a queue of the simulation, is the schedule error
`LocalInState` above. Two systems that write the same type, one for the server and one for the client, are not in conflict, because they never run together: the
pair checks of the schedule compare `RunOn` as they compare `RunIn`. In a process with side `Both`, such a pair does run together, so
it needs an order.

A server-only system may write any state. Clients see the result when it is replicated, one trip later, and an entity that they
simulate is corrected. So keep things that must feel instant in `Both`.

**How it runs.** The schedule is the same everywhere, and the runner skips systems of the other side, in
`SystemRunner::RunsIn`, which already does this for `RunIn` (edit and play worlds). Skipped systems do not run in a
resimulation either. `--dump-schedule` prints `[server]` or `[client]` after the name. The side is set when a session
starts, between two play sessions, and never during play.

**A check inside a function.** For the rare case: `ctx.Singleton<const NetRole>()` has `IsServer()`, `IsClient()` and
`IsDedicatedServer()`. Code outside the ECS uses `World::GetNetRole()`. A frame system may read it freely. A fixed system that reads
it is local (`LocalInState`), and the message says to split the system in two and set `.RunOn`.

**Effects of things that only the server runs.** An enemy shoots. On a client no system runs for that enemy, so nothing pushes the
shot to the effects queue there. For this, a game registers the queue: `t_Net.Event<AudioCues>()`. The server then sends an
event whose source entity is a proxy to the clients that can see it, unreliably, and the client plays it when the proxy is drawn
at that frame. An `Immediate` event of a simulated entity is not sent: each client makes it itself. The gameplay code pushes to the
queue in the same way in both cases.

**Code that must not ship to players.** `.RunOn` skips a system; its code is still in the client's executable. To leave it out, put
those systems in a source folder that only the server target compiles, with its own register function. That is a
build choice, with no macro in the code, and it can wait for the `SandboxServer` target (S2).

## 8. What the server sends

### Mostly commands

For simulated entities, each packet from the server has, for its newest sim frame:

1. the used commands of the relevant players (section 4);
2. the **state of the receiver's own player**, always: a wrong guess there is felt at once;
3. a 32-bit **hash of each other `Exact` entity**, as many as the budget allows, in turn;
4. the state of `Near` entities, in turn, and of those that need a correction.

The client compares a hash only for a confirmed frame. If it differs, the client first runs again what it can: a wrong command
or an old proxy state is the usual reason. If the hash still differs, it asks for the entity in its next packet, and the
server sends the state. In a good run, entities that follow from commands cost 32 bits now and then.

**This is not the engine's state hash.** `StateHash` has raw memory, local entity handles and all types in it, so it cannot be
equal on two machines that do not have the same entities. `NetStateHash` (32 bits per entity) has only replicated and deterministic types, in the order of a
stable type id, with each `Entity` as its `SimId`, as little-endian numbers. The engine's hash stays for `--sync-test` and for replays.

### When is a prediction wrong enough?

Each state from the server has the sim frame that it is for. The client compares it with **its own history of that same frame**, not with
what it has now. If the prediction was good enough, nothing runs again. If not, the client puts the server's state in that frame and runs the frames
since again, with its own recorded commands (section 6).

**The game says what "good enough" is**, as fine as it wants. The default is the same bits:

```cpp
t_Net.Replicate<Health>();                                          // each bit must be right
t_Net.Replicate<Stamina>().Tolerance(&Stamina::Value, 0.5f);        // one field
t_Net.Replicate<Grapple>().NeedsCorrection(&GrappleIsWrong);        // a rule for the whole component

/** A pure function: only these two values decide. */
bool GrappleIsWrong(const Grapple& t_Predicted, const Grapple& t_Server);
```

| Level | Set by | Wins over |
| --- | --- | --- |
| Component or field | `Tolerance` or `NeedsCorrection`, in the register function next to the system that owns the component | The default |
| Kind of entity | The prefab, or `NetObject::Compare` on one entity. For example a tighter tolerance for the ball that decides the match | The component |

- What has a tolerance cannot be in a hash, so it is sent as state, as a delta, when it changed.
- An error under the tolerance **stays**, and what is computed from it can differ too. So do not give a tolerance to a value that decides
  something at a limit, such as health at 0.
- When the client runs frames again for any reason, it takes all the server's values for those frames, also those within the tolerance. That
  removes small errors at no extra cost.
- `--net-graph` shows which component caused each correction, and by how much. This is how to find a good tolerance.

**Exact or near** is the default for each kind of entity:

| Compare | Default for | Sent |
| --- | --- | --- |
| `Exact` | All others | All bits of each field. If a value were rounded, the client would go on from a slightly different number, and each frame after would be wrong again |
| `Near(tolerance)` | An entity with a dynamic `RigidBody` | `Transform` and `RigidBody` as state in turn, and not in the hash. A correction only when the difference is over the tolerance. Its other components are `Exact` |

Physics needs `Near` because Jolt keeps contact data that is not in our components. After a correction, the client's
contacts differ a little from the server's, so the bits cannot agree until the bodies rest. **A character with its own
movement code has no dynamic body, and its `Transform` stays exact.**

What follows from a contact (damage from a hit by a ball) can also differ between the machines, although the health itself is
`Exact`. Compute it in a server-only system, or accept a correction.

### State for proxies

- The server quantizes each replicated component once per sim frame into a shared copy, finds what changed, and
  uses that work for all connections. This is the main idea of Iris, and it also keeps the storage out of the send code.
- It then sends each entity as a **delta** against what that client is known to have (next section).
- Quantization is per field, and only here: `t_Net.Replicate<Transform>().Quantize("pos", 0.001f)`. A simulated `Exact` entity is
  sent with all bits. So one entity can have two formats, and the format is part of the baseline. A change of mode starts again
  with the full state.

### Delta serialization

All replicated state goes as a delta, for proxies and for corrections of simulated entities. A property that did not change
costs one bit or less. The game writes nothing for it: `Replicate<T>()` makes it from the reflected fields.

**The baseline.** A delta is only readable if both sides have the same start value. That is the **baseline**: a **version** of the
entity that the client has confirmed to have. A version is the sim frame in which the entity last changed.

```
 server                                                client
 version 100: full state          ------------------>  keeps 100
                                  <------------------  ack
 version 103: delta from 100      ------- lost
 version 106: delta from 100      ------------------>  100 + delta = 106, keeps 106
                                  <------------------  ack
 version 109: delta from 106      ------------------>  106 + delta = 109
```

1. The server keeps the quantized versions of each entity **once for all clients**, newest first, up to 64. An entity that rests makes no
   new version, so its baseline never gets too old. Per client and entity it keeps the baseline version.
2. An update names its baseline. The baseline moves on when the packet with a newer version is acked
   (`NetStream::OnDelivered`). For this, the stream keeps a record of which versions each packet on its way has.
3. **The client keeps a baseline until an update names a newer one.** It cannot know which acks the server got.
4. **A lost packet needs no work.** The baseline did not move, so the next delta has the lost change in it, with
   its newest value.
5. A field that is not in the delta has the **baseline's** value, not the value that the client shows now. This matters when a
   value changes and changes back (A, B, A). The delta to the baseline A is then empty, but the client may have got B. So the
   server sends an entity while it differs from the baseline, **or** while a different value sent since then is
   not replaced by an acked update. That the packet counts as lost is not enough, because it may have arrived late. An update with no fields is valid: "you are at the baseline".
6. The first baseline is what both sides make with no message: the level's values or the net prefab's. So
   a spawn sends only what differs from the prefab.
7. If the baseline is no longer kept (a client with a very bad connection), the server starts again from the
   first baseline.

**Destroyed or no longer relevant.** The server sends a **tombstone**, with the sim frame from which the entity is gone, until it is acked. Each time that an entity
becomes relevant for a client it gets a new **epoch**, a small number in each update. So a late packet from before cannot bring an entity
back, and a baseline from before is never used. An update that the client
cannot use (it does not know the entity or the baseline) is skipped. Acks are for whole packets, so the server believes that it arrived. The client
therefore sends a `ResyncEntity` request (the entity's number and epoch) in each packet until it helps. The server then starts a new epoch, with the first baseline.

**The layout of one update**, from the outside in. Each level skips what did not change:

| Level | Bits |
| --- | --- |
| Entity: its number on this connection (as the difference from the one before), epoch, baseline version | About 8 to 16 |
| Component: changed? One bit for each replicated component. Added or removed? | 1 each |
| Field: changed? One bit for each field of a changed component | 1 each |
| Value of a changed field | By type, below |

| Type | Value |
| --- | --- |
| Quantized number, vector | The difference of the **quantized integers**, with a short prefix for small, medium or full size. Slow movement takes a few bits per axis |
| Integer | The same |
| Exact `float` | 32 bits. A difference of floats does not give the exact bits back |
| Rotation | Smallest three. Differences of its integers when the largest part is the same one |
| `bool` | None: the changed bit says it |
| Enum, `Name`, `Entity` | The new value (a short id for an `Entity`). A `Name` is its 64-bit hash, not an id of NetCore's name table: a client can skip an update, and its bits are copied to other clients ([`net-core.md`](net-core.md) section 7) |
| Array | The length, one bit per element, then the changed elements |
| Custom | `NetSerializer<T>::SerializeDelta(ar, value, baseline)` if it exists, else the whole value |

- **Quantize first, then subtract.** Both sides hold the same integers, so errors never add up.
- **Shared work.** Many clients have the same baseline for an entity. The bits for (entity, baseline, frame) are made once
  and copied. Owner-only fields are a separate block, so they do not break this.
- **Commands** use a delta too, against the command of the frame before, in the same packet. They need no baseline.
- A test compares each decoded state with the server's, field by field, under loss, for changes that go back.

**Priority.** Each entity gains priority with time since it was sent, more when it is near or in view. The writer fills the
budget from the top. Nothing starves; far things update less often.

**Relevance.** Per client, which entities exist for it: always, owner only, by team, or by distance (a grid). An entity
that stops being relevant is removed on that client. The commands of a player that is not relevant are not sent.

### How a client shows proxies

A proxy is **drawn** a little in the past, so that there are always two states to blend. This is only for the picture. The
simulation uses the rule of section 2.

- `DisplayPose` (Engine, `RollbackClass::Keep`, `Sparse`) is an optional component with the pose to draw. In `Finalize`, NetGame writes it for
  each proxy, from the two server states around the **view frame**.
- **Everything that draws must use `DisplayPose` where it exists**, and else `Transform`. That is more than one place. Today the rendered frames blend
  `Transform` itself: `BlendPairOf` and `LatestIfFarOutside` in `PublishSnapshotSystem.cpp`, the functions in `Interpolate.h` (with parents), and the
  drawing of colliders. `Engine.Transform` makes `LocalToWorld` for things that did not move. All of them change in E3, and `DisplayPose` is published with its
  previous value, for the blend.
- The view frame is behind the newest server frame by the packet interval plus the jitter, and moves at a steady pace.
- An entity far away gets updates less often, so it can run out of states. It then holds the last one.

## 9. Ids, spawn and destroy

**`SimId`** (uint64, in Engine) names an entity in the simulation, equal on all machines and in a resimulation. `Entity` handles differ per
machine, so they never go on the wire. An `Entity` field in a component or command is sent as an id. An unknown id gives `Entity::Null`.

| Entity | Its `SimId` is made from |
| --- | --- |
| In a level | Its place in the file. The highest bit is 0. Both sides load the same file, and its hash is part of the join. No spawn message |
| Spawned while playing | A 64-bit hash of the sim frame, the **source**, the prefab, and a count for that source, prefab and frame. The highest bit is 1 |

- **Spawn with `ctx.SpawnPrefab(prefab, source, overrides...)`.** The source is the entity that causes the spawn (the player who shoots, the barrel that
  explodes), or the system itself for a spawner. One count for all spawns of a frame would not do: two barrels that explode in the same frame can come in
  another order on another machine, and their ids would swap.
- A prefab is a function that the game registers with
  `t_Modules.Prefab(...)`, and it makes the entity on both sides. A debug build reports an error for a plain spawn of an entity with rollback state.
- **A client predicts a spawn** (its own rocket) by running the same system. The server's rocket gets the same `SimId`, because the
  frame, source, prefab and count are the same. So nothing has to be matched. If two ids are ever the same (a chance of about one in a billion for 100 000
  spawns), the server takes the next count, and the client is corrected.
- **A wrong prediction** is found like this: each packet of the server has a frame C: this client has acked every spawn up to C that it may see. A predicted
  entity from frame C or before that the server did not name goes, and counts as gone from its first frame. A spawn that waits for the send budget holds C back, so a
  correct prediction is not removed. An entity that lived so short that it was never sent is named with its first and last frame, so a rocket that hit at once keeps its hit. Entities with `Mode = Local` are left alone, because the server never names them.
- In a rollback, an entity that was made after the restored frame goes and is usually made again with the same handle, so the
  renderer sees no change.
- **Destroy.** A client may destroy a simulated entity as a prediction. If the server still sends a hash or a state for it, the
  client asks for the full state, and it comes back.
- **Order.** Two machines can have a different order of entities in a query. Logic that depends on order ("the first in
  range") sorts by `SimId`. A test mode, `--shuffle-rows`, changes the order on one of the machines, to find code that forgot.
- On the wire, an entity is a 16-bit number per connection, given with the first update, not the 64 bits.

## 10. Session, players, join and leave

### Connect and disconnect

`NetSession` is what a game calls. It is on top of the one `NetConnection` of a client, or all of them on a server.

```cpp
/** Call it on the main thread. */
class NETGAME_API NetSession
{
public:
    /** Start a server. */
    bool Listen(uint16 t_Port, String& t_OutError);

    /** Client: "192.168.0.10:7777", "[::1]:7777" or "play.example.com". Returns at once; watch Status. */
    void Connect(StringView t_Address, const PlayerProfile& t_Profile);
    void Connect(const NetEndpoint& t_Server, const PlayerProfile& t_Profile);

    void Disconnect();

    /** Server: remove a player. The text is shown to them. */
    void Kick(NetPlayerId t_Player, StringView t_Text);

    NetSessionStatus Status() const;               // Offline, Connecting, Joining, Playing, Unstable
    NetDisconnectReason LastDisconnect() const;
    NetPlayerId LocalPlayer() const;               // None on a dedicated server
    uint32 PingMs() const;                         // client: to the server

    std::span<const NetPlayerInfo> Players() const;
    const NetPlayerInfo* FindPlayer(NetPlayerId t_Player) const;

    /** What happened since the last call: status changes, players who came, left or changed. */
    std::vector<NetSessionEvent> TakeEvents();
};
```

- **Threads.** The simulation runs on another thread, so this class is only a front. `Connect`, `Disconnect` and `Kick` put a request in a
  queue to the tick thread. `Status`, `Players` and the pings read a copy that the main thread gets at the start of each
  rendered frame. So a pointer from `FindPlayer` is good until the next one.
- Command line: `--server --port 7777`, and `--connect 127.0.0.1:7777 --player-name Ben`.
- `Joining` is after the handshake: the level loads and the first state comes. `Playing` is when the player can move.
- When the connection ends, the world stops play, and the game shows `LastDisconnect`. The engine has a `DisplayText` for each
  reason.
- Frame systems get the status and pings in a Presentation singleton, `NetStatus`. **A fixed system cannot read a ping**
  (compile error): it is wall-clock time, and would break the simulation.

**Hooks in `World`** that the session needs. They are function hooks, set as `World::SetTickInputSource` is today, and Engine knows
nothing of a network:

| Hook | Used for |
| --- | --- |
| Before the sim frames of a wake | Packets, rollback, clock steering |
| Between Input and Simulation | Take the local commands, write the commands of all players |
| After a sim frame | Fill the streams (server), store the state |
| Load a level and start at frame N with a given state | Join |

### Players

In Unreal, one class (`UPlayer`) is the base of a local player and of a connection, and `APlayerState` is what
others can see. Here they are three separate things, because they live in different places:

| Type | What it is | Who has it |
| --- | --- | --- |
| `NetConnection` | The link: address, status, ping | A client: one. The server: one per client. **Clients have no connection to each other** |
| `NetPlayerInfo` | A person in the session: id, profile, ping, status | Everybody, for all players. Not in the simulation |
| `NetPlayer` component | The player as the simulation sees them | Everybody, on one entity per player |

**`NetPlayerId`** is the unique id of a player in a session.

- The server gives it out and sends it in the join answer, so a client never picks its own. It is a `uint32` that is not used
  again in the session. 0 is "none".
- Each player also has a **slot**, a small number (0 to 15 in a game for 16) that is used again. Packets use the slot, to save bits.
- It is not a secret and proves nothing. The server knows who sent a packet from its connection, and **ignores any
  player id that a client writes about itself**.

```cpp
/** One entity per player, made by the server. It stays when the player's body dies. */
struct NetPlayer
{
    static constexpr ComponentInfo Component{
        .Name = "NetPlayer", .Transient = true, .Rollback = RollbackClass::Restore};

    NetPlayerId Id;
    uint32 Slot = 0;
    bool Connected = true;      // false while we wait for them to come back
};

/** On each entity that a player drives: whose commands go into it. */
struct ControlledBy
{
    static constexpr ComponentInfo Component{
        .Name = "ControlledBy", .Transient = true, .Rollback = RollbackClass::Restore};

    NetPlayerId Player;
};
```

- The player entity is a proxy that is always relevant. A game puts its own per-player state on it, for example `Score`
  or `Team`, with `Replicate<Score>()`.
- **`LocalPlayer`** is a singleton in Engine (`RollbackClass::Keep`) with the entity that this machine's player controls, in `Body`.
  `NetSession` sets it. In a single player game the game sets it, and uses the same input system. It differs per
  machine, so simulation systems must not read it (`LocalInState`). A tag on the entity would not do: it would give the entity
  another archetype on each machine, and so another order in a query.
- `NetPlayerId` is in NetGame. To give a player another body, the server changes `ControlledBy`.
- A join, a leave, a kick, a change of `ControlledBy` and a change of `NetObject::Mode` happen **between two sim frames**, and go in the
  server's command recording. Else a replay would not have them.

### Profiles

`PlayerProfile` is who the person is outside of the match:

```cpp
/** The id of a person on a service, the same in each session. */
struct OnlineId
{
    Name Service;       // "Local", "MyBackend", later a platform
    String Value;
};

struct PlayerProfile
{
    OnlineId Id;
    String DisplayName;         // the gamer tag. Show it with DisplayText::AsInvariant
    String AvatarUrl;
    bool Verified = false;      // true only if the server checked the id with the service
};
```

```cpp
// From a player in the match to their gamer tag. No waiting: names come with the join
const NetPlayerInfo* info = session.FindPlayer(controlled.Player);
DrawNameplate(DisplayText::AsInvariant(info->Profile.DisplayName));

// More about a person, also one who is not in the match. The answer comes later
session.Profiles().Query(info->Profile.Id, [](const ProfileResult& t_Result) { ... });
```

- A client sends its profile when it joins. The server checks it (valid UTF-8, at most 32 characters, no control
  characters, a second "Ben" becomes "Ben (2)") and sends it to all, on a reliable channel. A change goes the same way.
- `OnlineProfileProvider` is where profiles come from. It is an interface, because the source differs per game and per
  platform:

| Provider | When | What |
| --- | --- | --- |
| `LocalProfileProvider` | Now (G1) | The name from `--player-name` or the config, and a random id that is saved on this machine |
| `HttpProfileProvider` | G7 | Asks the game's backend, with `HttpClient`. Keeps answers for 5 minutes and joins equal requests |
| A platform's | Later | Its own SDK, in a module of the game |

- Callbacks run on the frame side. A profile is never in the simulation, the state hash or a fixed system.
- **`Verified` is false for everyone in v1.** With no login and no encryption, a client can claim any id. So a ban list,
  purchases or ranks must wait for that. Names are fine.

### Join and leave

**Join**, step by step:

1. The handshake, then the level and settings check.
2. The server picks a frame F and holds its state for this client. That is all state with `RollbackClass::Restore` that the client may
   know, singletons and command bases too. It goes through `BulkStream`, while the match goes on.
3. When all of F is there, those values are the client's **baselines**.
4. The server sends **one complete delta** from F to its newest frame G. The client loads G and starts there. It does not
   run the frames from F to G, which could be seconds.
5. From there on it gets normal packets, and moves its lead to the target (section 3).

The delta from F to G can also take long. So step 4 repeats, each time from the last complete state, until one arrives within 16 sim frames. The server keeps the used
commands since the newest G for this client, because the normal relay has only the last 32 frames.

There is a limit on the size and on the time of a join, and on how many clients join at once, because the server must hold F for each.

These must be equal to join, and are in the schema hash: replicated types and fields, commands, quantization, decay settings, prefabs, sim rate, physics
provider and settings, build id.

- **Leave:** a `Disconnect`, a kick or a timeout. While the connection is silent, the player's commands decay to neutral
  (section 4), so the body stops. At the timeout `NetPlayer::Connected` becomes false, and the game decides what happens to the
  body.
- **Come back:** the join answer has a random 128-bit **reconnect key**, only for that client. A client that sends it
  within 60 s gets the same `NetPlayerId`, slot and body. The public id is not enough, or anyone could take the place.

### Corrections on screen

- **Smoothing:** the simulation takes a correction at once. In `Finalize`, NetGame adds the difference between what was drawn and
  the new place to an offset, writes `DisplayPose` with it, and fades the offset out in about 100 ms. Over a limit it
  jumps. It is the same component as for proxies, so a change of mode is smoothed too. The simulation cannot read it.
- Debug: `--net-graph` shows round trip, margin, input delay, loss, bytes per stream, corrections per second and their
  depth, and which component type caused each one.

## 11. Security and cheating

The client is in the hands of the player. Assume that all of it is changed. The design gives four lines of defense:

**1. The message format has no place for a lie.** A client can send commands and a few requests, nothing else. It cannot
send a position, a hit, damage, or "I picked this up". Speed, ammunition and cooldowns are state in the server's
simulation, so a changed client only spoils its own prediction.

**2. Each command is checked** before the simulation sees it:

| Check | Bad value |
| --- | --- |
| Bits: format, enum range, NaN | Close the connection |
| Frame: not already used, not more than the largest lead ahead | Drop, count |
| One command per sim frame. The first one that arrives counts | Drop, count |
| Declared limits: `Range`, `MaxLength` (a move vector longer than 1) | Clamp |
| The game's own `Validate(fn)`: for example weapon slot exists, entity is one that this player may use | Replace with neutral, count |

The limits and `Validate` run **on the client too**, before it predicts. So an honest player is never corrected by
them, and any command that needs them on the server is a sign of a changed client.

Whether an action is *possible* (is the weapon ready?) is not a check on the command. It is the normal rule in the
gameplay system, which runs on the server.

**3. Timing gives no advantage.**

- One command per server frame: a sped-up client only fills its queue, which has a limit.
- A late command is dropped, and the server never waits. Holding packets back (a lag switch) makes the player decay to a stop.
- **Shots at proxies:** the player sees them in the past, at the view frame. (An honest client on a bad connection can be over the limit below, so this clamp does not count as
  cheating.) The command has the view frame it was aimed at. The
  server **clamps it when it accepts the command**: at most 200 ms back, and only within what this client's round trip
  explains. The clamped value is part of the used command, so it is recorded, relayed, and equal in a replay. The hit test then uses the
  states of the proxies at that frame, from the history, on the server and in the client's prediction. This needs ray
  casts in the physics API ([`physics.md`](physics.md), next step 3).

**4. A client does not get what it should not know.**

- Relevance removes hidden entities from the packets, so there is nothing for a wallhack to draw.
- **`SimRandom` is predictable.** A client that knows the seed can compute every later draw. Use a predicted stream only
  for what the player may know at once (weapon spread). Loot, critical hits and AI use a server stream whose seed is
  never sent, and only the result is replicated.

**What this does not stop:** aim bots, scripts that press keys, and seeing relevant players through a wall. Simulating other
players on the client needs their position, so a tight relevance test (line of sight) is the only help, and it costs a
moment of late appearance. Those need statistics over many matches, or an anti-cheat product.

**Reaction.** Each failed check adds to a score per player that fades with time. Over a limit: log, then disconnect. The
server's command recording is the evidence, because it can be replayed exactly.

Protection of the server itself (floods, false addresses, memory limits) is in [`net-core.md`](net-core.md) sections 3, 4
and 7.

## 12. Rules for gameplay code

1. Read the player's wishes from a command component, never from `InputState`.
2. Put all state in components with `RollbackClass::Restore`. This is already the rule.
3. Put sounds and effects in a queue with `.Output`.
4. Code for one side goes in a system with `.RunOn`, not in a branch. Effects go in a frame system, which a server never
   runs.
5. Say `WithProxies{}` when a system must see AI and other proxies.
6. Spawn with `ctx.SpawnPrefab`. Sort by `SimId` when the order matters.
7. Take secrets from a server random stream.

If `--sync-test` passes and the system reads no `InputState`, it is ready for multiplayer.

## 13. Phases and tests

"Equal" below means: for the entities that are relevant to the client, `Exact` state has the same bits (`NetStateHash`) and `Near` state is within
its tolerance. An entity whose state or hash for a frame was never compared, because the budget did not reach it, can be wrong for a while. So the tests
ask two things: each entity is equal in each frame where it **was** compared after the correction, and when the traffic goes quiet, **all** are equal.

| Phase | Done when |
| --- | --- |
| **E1** State history, resimulation runner, `--sync-test`, `World` hooks, start at frame N, `SimId` for level entities and spawns, `SpawnPrefab`, the rules on rows (section 5) | Every Sandbox level **without physics** passes with N = 8, in all exec modes, with spawns and destroys inside the window, also of an entity with children. The query order after a restore is the same. A test system with a hidden static fails it. The published previous frame is the corrected one. The cost of a copy is measured |
| **E2** Physics | The physics levels pass too, while bodies are made and destroyed. A pose that a test writes is still there after the next step, on Jolt and Bullet. A kinematic body pushes and is not pushed |
| **E3** Commands, `LocalPlayer`, `SimPass`, `.RunOn`, `.Output`, `WithProxies`, `DisplayPose` and all that draws with it | **All** Sandbox simulation systems use commands: ball, look camera, toggles, stasis, app keys, test spawn. New pins only where the change is meant. A schedule test for each case of `LocalInState`, and compile-fail tests for both mistakes with `.RunOn`. An event plays once over a resimulation, and a new one plays late, at 200 ms depth |
| **G1** Session, players, frame sync, commands to the server | Each client knows its own `NetPlayerId` and the ids and names of the others. A leave, a kick, a timeout and a reconnect each give the right event on all machines. The margin settles at its target at 0 to 200 ms, with jitter. At 400 ms, every command is still on time. A server that stops for 1 s, and a client that stops for 200 ms, both recover with no full state. A replay of the server's recording gives the same hashes |
| **G2** Replication: ids, state deltas, join, proxies. The client watches | Entities spawn, change, change back, go and come back at 20% loss, and each decoded state equals the server's. An entity that rests for minutes sends nothing, and then a small delta. A client that joins late, while things move, is equal to the server. AI systems find no entity on a client. The shot of an AI makes one sound on each client that sees it. A proxy looks smooth |
| **G3** Own player: prediction, rollback, smoothing | At 150 ms the own ball moves on the same sim frame as the key. With no other influence there are **zero** corrections for a character with its own movement code. A push by the server is corrected in one pass, and stays. A predicted rocket is one rocket |
| **G4** Relay | Two clients and a server are equal on each confirmed frame, in a level with no AI, and stay equal by the test above in a level with AI. Input decay: a player whose packets stop fades to a halt with no correction on the other clients. The hard case too: command N comes too late, and N + 1 never. The decay settings are tuned on recorded matches. **First demo** |
| **G5** Budget, relevance, smaller values | Differences of quantized values, and shared bits between clients. 200 AI entities stay inside the budget, and none waits longer than a limit. A hidden player is not in the packets |
| **G6** Security, rewind for hits | A bot client that sends bad, early, late, repeated and too many commands: the server's result stays that of an honest one, or the bot is disconnected. A shot that hits on the client's screen hits on the server at 150 ms |
| **G7** Profiles | Against a local test server: a name comes, an answer is used again, a backend that is down does not stop a join |

**Tools and their phases:** server command recording and replay, clock steering: G1. `--net-graph`, `--shuffle-rows`, and a replay of the messages that a
client got: G2. The server sets `ControlledBy` from G1 on; a single player game sets only `LocalPlayer::Body`, in E3.

**To measure, not known now:** if different body ids on two machines change Jolt's results by more than the tolerance (G3).

## 14. Changes to earlier plans

- [`ecs-plan.md`](ecs-plan.md) section 1.5 keeps the history in components on the predicted entities and interpolates all
  other players. This plan keeps the history of the whole restore set, and simulates other players from relayed
  commands. The reasons are in [`networking.md`](networking.md) section 4. The proxy mode gives a game the old
  behavior per entity.
- [`Docs/time-and-ticks.md`](../Docs/time-and-ticks.md) section 8 suggests that remote commands go into `InputState`. Command
  components replace that: they give each player their own input, are small and typed, and are easy to check.
- [`audio.md`](audio.md): `Audio.SendCues` drops a cue whose tick is not newer than the last one sent. The record of sent events
  (section 7) replaces that rule.
- [`physics.md`](physics.md): bodies are created in the order of `SimId`, not of the entity index. The pinned physics hashes
  change one time.

## 15. Sources

- Timothy Ford, [*'Overwatch' Gameplay Architecture and Netcode*](https://gdcvault.com/play/1024001), GDC 2017. The recording
  needs a login, so the netcode facts used here (the client's lead, commands sent again until they are acked, time dilation,
  repeating the last input) were checked against
  [this summary by Edgegap](https://edgegap.com/blog/game-backend-deep-dive-overwatch-2016-netcode-architecture-rollback), not
  the talk itself.
- Iris: [filtering](https://dev.epicgames.com/documentation/unreal-engine/iris-filtering-in-unreal-engine),
  [prioritization](https://dev.epicgames.com/documentation/unreal-engine/iris-prioritization-in-unreal-engine), and the pages in
  [`net-core.md`](net-core.md) section 11.
- [Snapshot compression](https://www.gafferongames.com/post/snapshot_compression/), Gaffer On Games
